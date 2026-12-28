#include "flow_logic.hpp"
#include "schema.hpp"

#include <cmath>

namespace s1 {
namespace {

int compareIntToReal(int64_t integer, double number) {
    constexpr double upper = 9223372036854775808.0;
    if (number >= upper) return -1;
    if (number < -upper) return 1;
    const auto whole = static_cast<int64_t>(number);
    if (integer != whole) return integer < whole ? -1 : 1;
    const auto fraction = number - std::trunc(number);
    return fraction > 0 ? -1 : fraction < 0 ? 1 : 0;
}

int compareNumbers(const Json& left, const Json& right) {
    require(left.isNumber() && right.isNumber(), "ConditionUnknown", "ordered comparison requires two numbers");
    if (left.isInteger() && right.isInteger())
        return (left.number() > right.number()) - (left.number() < right.number());
    if (left.isInteger()) return compareIntToReal(left.number(), right.real());
    if (right.isInteger()) return -compareIntToReal(right.number(), left.real());
    return (left.real() > right.real()) - (left.real() < right.real());
}

} // namespace

bool workflowScalar(const Json& value) {
    return value.isString() || value.isBool() || value.isNumber();
}

Json bindOperand(const Json& value, const Json& inputs, const OutputNames& outputs, const Json& locals,
                 std::optional<int> loopIndex) {
    if (workflowScalar(value)) {
        require(!value.isString() || value.string().size() <= 1024, "InvalidProject", "operand exceeds text limit");
        return value;
    }
    require(value.fields().size() == 1, "InvalidProject", "operand must be a scalar or a single reference");
    const auto& [kind, reference] = *value.fields().begin();
    if (kind == "index") {
        require(loopIndex.has_value() && reference == Json(true), "InvalidProject", "index requires an enclosing loop");
        return *loopIndex;
    }
    const auto& name = reference.string();
    require(validId(name), "InvalidProject", "invalid operand reference");
    if (kind == "input") return inputs.at(name);
    if (kind == "output" && outputs.count(name)) return value;
    if (kind == "local" && locals.find(name)) return value;
    throw Error("InvalidProject", "operand references an unknown input, earlier output or local");
}

Json bindLogic(const Json& rule, const Json& inputs, const OutputNames& outputs, const Json& locals,
               std::optional<int> loopIndex, unsigned depth) {
    require(depth < 5, "Limit", "boolean condition nesting exceeds five levels");
    const auto op = textField(rule, "op", 24);
    auto result = Json::object({{"op", op}});
    if (op == "All" || op == "Any" || op == "Not") {
        require(rule.fields().size() == 2, "InvalidProject", "unexpected boolean condition fields");
        const auto& options = rule.at("conditions").items();
        require(!options.empty() && options.size() <= (op == "Not" ? 1u : 8u),
                "InvalidProject", "invalid number of boolean operands");
        result["conditions"] = Json::array();
        for (const auto& option : options)
            result["conditions"].items().push_back(bindLogic(option, inputs, outputs, locals, loopIndex, depth + 1));
        return result;
    }
    require(rule.fields().size() == 3 && (op == "Equal" || op == "NotEqual" || op == "GreaterThan" ||
            op == "LessThan" || op == "GreaterOrEqual" || op == "LessOrEqual" || op == "Contains" || op == "Range"),
            "InvalidProject", "unsupported comparison or unexpected fields");
    result["left"] = bindOperand(rule.at("left"), inputs, outputs, locals, loopIndex);
    const auto& right = rule.at("right");
    if (op == "Range") {
        require(right.items().size() == 2, "InvalidProject", "Range requires two bounds");
        result["right"] = Json::array({bindOperand(right.items()[0], inputs, outputs, locals, loopIndex),
                                      bindOperand(right.items()[1], inputs, outputs, locals, loopIndex)});
    } else result["right"] = bindOperand(right, inputs, outputs, locals, loopIndex);
    return result;
}

Json workflowValue(const Json& operand, const Json& context) {
    if (workflowScalar(operand)) return operand;
    const auto output = operand.find("output");
    const auto name = output ? output->string() : operand.at("local").string();
    const auto value = context.at(output ? "values" : "locals").find(name);
    require(value && workflowScalar(*value), "ConditionUnknown", "referenced value is not available as a scalar");
    return *value;
}

bool evaluateLogic(const Json& condition, const Json& context) {
    const auto& op = condition.at("op").string();
    if (op == "All" || op == "Any" || op == "Not") {
        bool all = true, any = false;
        for (const auto& rule : condition.at("conditions").items()) {
            const bool value = evaluateLogic(rule, context);
            all &= value;
            any |= value;
        }
        return op == "All" ? all : op == "Any" ? any : !any;
    }
    const auto left = workflowValue(condition.at("left"), context);
    if (op == "Range") {
        const auto& bounds = condition.at("right").items();
        const auto first = workflowValue(bounds[0], context), last = workflowValue(bounds[1], context);
        require(compareNumbers(first, last) <= 0, "ConditionUnknown", "Range bounds are reversed");
        return compareNumbers(left, first) >= 0 && compareNumbers(left, last) <= 0;
    }
    const auto right = workflowValue(condition.at("right"), context);
    if (op == "Equal" || op == "NotEqual") {
        require((left.isNumber() && right.isNumber()) || (left.isString() && right.isString()) ||
                (left.isBool() && right.isBool()), "ConditionUnknown", "equality operands have different types");
        const bool same = left.isNumber() ? compareNumbers(left, right) == 0 : left == right;
        return op == "Equal" ? same : !same;
    }
    if (op == "Contains") {
        require(left.isString() && right.isString(), "ConditionUnknown", "Contains requires two strings");
        return left.string().find(right.string()) != std::string::npos;
    }
    const auto order = compareNumbers(left, right);
    if (op == "GreaterThan") return order > 0;
    if (op == "LessThan") return order < 0;
    if (op == "GreaterOrEqual") return order >= 0;
    return order <= 0;
}

Json initialWorkflowContext(const Json& plan) {
    const auto locals = plan.find("locals");
    return Json::object({{"locals", locals ? *locals : Json::object()}, {"values", Json::object()},
                         {"branches", Json::object()}, {"observations", Json::object()}});
}

bool workflowEnabled(const Json& step, const Json& context) {
    if (const auto guards = step.find("guards")) {
        for (const auto& guard : guards->items()) {
            const auto decision = context.at("branches").find(guard.at("index").string());
            require(decision != nullptr, "ConditionUnknown", "a branch decision is missing");
            if (*decision != guard.at("equals")) return false;
        }
    }
    return true;
}

bool logicStep(std::string_view action) {
    return action == "Branch" || action == "SetLocal" || action == "LoopLimit";
}

Json evaluateWorkflowStep(const Json& step, const Json& context) {
    const auto& action = step.at("action").string();
    if (action == "SetLocal") {
        const auto value = workflowValue(step.at("operand"), context);
        const auto& type = step.at("type").string();
        require((type == "number" && value.isNumber()) || (type == "integer" && value.isInteger()) ||
                (type == "string" && value.isString()) || (type == "boolean" && value.isBool()),
                "ConditionUnknown", "local assignment has the wrong type");
        return Json::object({{"status", "Available"}, {"value", value}});
    }
    const auto decision = evaluateLogic(step.at("test"), context);
    require(action != "LoopLimit" || !decision, "LoopLimit", "conditional loop reached its iteration limit");
    return Json::object({{"status", "Available"}, {"value", decision}});
}

void updateWorkflowContext(Json& context, const Json& step, int index, const Json& detail) {
    if (detail.null() || !observationValue(detail)) return;
    if (step.at("action") == Json("Branch")) context["branches"][std::to_string(index)] = detail.at("value");
    if (step.at("action") == Json("SetLocal")) context["locals"][step.at("name").string()] = detail.at("value");
    if (const auto name = step.find("output")) {
        auto observation = Json::object({{"status", "Available"}, {"value", detail.at("value")}});
        if (const auto tick = detail.find("sampleTick")) observation["sampleTick"] = *tick;
        context["values"][name->string()] = detail.at("value");
        context["observations"][name->string()] = std::move(observation);
    }
}

} // namespace s1
