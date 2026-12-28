#include "workflow.hpp"
#include "flow_expand.hpp"
#include "flow_logic.hpp"

#include <algorithm>
#include <set>

namespace s1 {
namespace {

void fields(const Json& object, std::initializer_list<std::string_view> allowed) {
    for (const auto& field : object.fields())
        require(std::find(allowed.begin(), allowed.end(), field.first) != allowed.end(),
                "InvalidProject", "unexpected project or workflow field");
}

std::string identifier(const Json& object, const char* name) {
    const auto id = textField(object, name, 50);
    require(validId(id), "InvalidProject", "invalid workflow identifier");
    return id;
}

bool scalar(const Json& value) { return value.isString() || value.isNumber() || value.isBool(); }
std::string asText(const Json& value);

bool matchesType(const Json& value, const std::string& type) {
    return (type == "string" && value.isString() && value.string().size() <= 1024 &&
            value.string().find('\0') == std::string::npos) ||
           (type == "number" && value.isNumber()) || (type == "integer" && value.isInteger()) ||
           (type == "boolean" && value.isBool());
}

Json bind(const Json& expr, const Json& inputs, const std::set<std::string>& outputs, bool allowOutput) {
    if (scalar(expr)) return expr;
    const auto& members = expr.fields();
    const bool text = expr.find("as") && expr.at("as") == Json("text");
    require(members.size() == (text ? 2u : 1u), "InvalidProject", "expected an input or output reference");
    if (expr.find("input")) {
        const auto& value = inputs.at(identifier(expr, "input"));
        return text ? Json(asText(value)) : value;
    }
    require(allowOutput && outputs.count(identifier(expr, "output")) != 0,
            "InvalidProject", "output reference must point to an earlier step");
    return expr;
}

std::string asText(const Json& value) {
    require(scalar(value), "InvalidProject", "action value must be a string, number or boolean");
    auto text = value.isString() ? value.string() : value.dump();
    require(text.size() <= 1024 && text.find('\0') == std::string::npos,
            "InvalidProject", "action text exceeds limits");
    return text;
}

Json condition(const Json& value, const Json& elements, const Json& inputs,
               const std::set<std::string>& outputs, bool allowOutput) {
    fields(value, {"element", "artifact", "property", "comparison", "mode", "expected", "waitMs"});
    Json result = Json::object();
    if (const auto artifact = value.find("artifact")) {
        require(!value.find("element"), "InvalidProject", "verification needs exactly one source");
        result["artifact"] = *artifact;
    } else {
        result["rule"] = elements.at(identifier(value, "element"));
    }
    for (const auto* key : {"property", "comparison", "mode", "waitMs"})
        if (const auto part = value.find(key)) result[key] = *part;
    if (!result.find("comparison")) result["comparison"] = "Equal";
    if (!result.find("waitMs")) result["waitMs"] = 700;
    if (const auto expected = value.find("expected"))
        result["expected"] = scalar(*expected) || !value.find("comparison") || value.at("comparison") != Json("Range")
            ? bind(*expected, inputs, outputs, allowOutput) : *expected;
    auto check = result;
    if (const auto expected = result.find("expected");
        expected && !scalar(*expected) && result.at("comparison") != Json("Range"))
        check["expected"] = "unresolved";
    validateVerificationRule(check);
    return result;
}

Json sourceOf(const Json& item, const Json& property) {
    return usesArtifact(item) ? Json::object({{"artifact", item.at("artifact")}, {"property", property}}) :
        Json::object({{"rule", item.at("rule")}, {"property", property}});
}

void compileGroups(Json& plan, const Json& flow, const Json& elements, const Json& inputs) {
    const auto& steps = plan.at("steps").items();
    const auto groups = flow.find("groups");
    std::set<std::string> names;
    auto compiled = Json::array();
    size_t next = 0;
    for (const auto& group : groups ? groups->items() : Json::Array{}) {
        fields(group, {"id", "first", "last", "verify"});
        const auto id = identifier(group, "id");
        const auto first = identifier(group, "first"), last = identifier(group, "last");
        const auto byId = [](const std::string& name) {
            return [name](const Json& step) { return step.at("stepId") == Json(name); };
        };
        const auto begin = std::find_if(steps.begin() + next, steps.end(), byId(first));
        const auto end = std::find_if(begin, steps.end(), byId(last));
        require(end != steps.end() && names.insert(id).second, "InvalidProject", "invalid or overlapping action group");
        next = static_cast<size_t>(end - steps.begin()) + 1;
        const auto verify = condition(group.at("verify"), elements, inputs, {}, false);
        require(mutates(end->at("action").string()), "InvalidProject", "action group must end at a business action");
        for (auto step = begin; step != end; ++step) {
            const auto action = step->at("action").string();
            require(!mutates(action) || action == "SetValue" || action == "SendKeys",
                    "VerificationRequired", "an independent business action needs its own verification");
        }
        const bool change = end->at("action") != Json("SetValue") || begin != end || changeVerification(verify);
        compiled.items().push_back(Json::object({{"id", id}, {"first", static_cast<int>(begin - steps.begin())},
            {"last", static_cast<int>(end - steps.begin())}, {"verify", verify}, {"change", change}}));
    }
    size_t ungrouped = 0, edits = 0;
    for (size_t index = 0; index < steps.size(); ++index) {
        const auto& action = steps[index].at("action").string();
        if (!mutates(action)) continue;
        if (groups) {
            require(std::any_of(compiled.items().begin(), compiled.items().end(), [&](const Json& group) {
                return static_cast<int>(index) >= group.at("first").number() && static_cast<int>(index) <= group.at("last").number();
            }), "VerificationRequired", "every business action must belong to a verified group");
        } else if (action == "SetValue" || action == "SendKeys") {
            require(!ungrouped, "VerificationRequired", "edits after an independent commit need a new action group");
            ++edits;
        }
        else ++ungrouped;
    }
    if (!groups) require(ungrouped <= 1 && (ungrouped == 1 || edits <= 1),
                         "VerificationRequired", "independent business actions require separate action groups");
    if (!compiled.items().empty()) plan["groups"] = std::move(compiled);
}

Json compile(const Json& project, Json flow, const Json& supplied, bool templateOnly) {
    fields(flow, {"id", "name", "version", "inputs", "steps", "verify", "timeoutMs", "onError", "outputs", "groups", "locals"});
    const bool structured = project.at("v") == Json(2);
    if (structured) {
        require(!flow.find("groups"), "InvalidProject", "structured workflows declare verification at the action");
        const auto expanded = expandWorkflow(flow);
        flow["steps"] = expanded.at("steps");
        flow["groups"] = expanded.at("groups");
    }
    identifier(flow, "id");
    textField(flow, "name", 128);
    const int timeout = intField(flow, "timeoutMs", 500, maxWorkflowMs);
    require(flow.at("onError") == Json("Stop"), "InvalidProject", "unsupported error policy");
    const auto& definitions = flow.at("inputs");
    require(definitions.fields().size() <= 24, "InvalidProject", "too many workflow inputs");
    Json inputs = Json::object();
    for (const auto& [name, source] : definitions.fields()) {
        require(validId(name), "InvalidProject", "invalid input name");
        fields(source, {"type", "default"});
        const auto type = textField(source, "type", 12);
        const auto defaultValue = source.find("default");
        if (defaultValue) require(matchesType(*defaultValue, type), "InvalidProject", "bad input default");
        auto value = supplied.find(name);
        if (!value) value = defaultValue;
        if (!value && templateOnly)
            inputs[name] = type == "string" ? Json("text") : (type == "number" || type == "integer") ? Json(0) : Json(false);
        else {
            require(value && matchesType(*value, type), "InvalidProject", "missing input or incorrect input type");
            inputs[name] = *value;
        }
        require(matchesType(inputs.at(name), type), "InvalidProject", "unknown input type");
    }
    for (const auto& input : supplied.fields()) require(definitions.find(input.first), "InvalidProject", "unknown input");
    const auto& elements = project.at("elements");
    const auto& steps = flow.at("steps").items();
    require(!steps.empty() && steps.size() <= (structured ? maxWorkflowSteps : 20), "InvalidProject", "invalid step count");
    auto plan = Json::object({{"targetSpec", project.at("target")}, {"target", ""}, {"timeoutMs", timeout},
        {"steps", Json::array()}, {"inputs", inputs}, {"outputs", flow.at("outputs")},
        {"flowVersion", flow.find("version") ? Json(textField(flow, "version", 32)) : project.at("version")}});
    if (structured) plan["controlFlow"] = true;
    auto locals = Json::object();
    if (const auto localDefinitions = flow.find("locals")) {
        require(structured && localDefinitions->fields().size() <= 16, "InvalidProject", "invalid local variable definitions");
        plan["locals"] = Json::object();
        for (const auto& [name, definition] : localDefinitions->fields()) {
            require(validId(name), "InvalidProject", "invalid local variable name");
            fields(definition, {"type", "initial"});
            const auto type = textField(definition, "type", 10);
            const auto initial = bindOperand(definition.at("initial"), inputs, {}, Json::object());
            require(matchesType(initial, type), "InvalidProject", "local initial value does not match its type");
            locals[name] = type;
            plan["locals"][name] = initial;
        }
    }
    std::set<std::string> stepIds, available;
    std::map<std::string, std::string> outputOwners;
    auto sources = Json::object();
    int waitWindowMs = 0;
    bool sideEffect = false;
    for (const auto& item : steps) {
        fields(item, {"id", "action", "element", "value", "property", "waitMs", "retries", "output", "condition",
                      "baseline", "test", "guards", "loopIndex", "authoredStep", "name"});
        const auto action = textField(item, "action", 32);
        const auto id = identifier(item, "id");
        require(stepIds.insert(id).second, "InvalidProject", "duplicate step id");
        const bool read = !dispatches(action);
        const bool input = action == "SetValue" || action == "SendKeys" || action == "Shortcut";
        const bool assertion = action == "WaitChange" || action == "Assert";
        const bool needsElement = !assertion && !windowStep(action) && action != "ActivateWindow" && action != "Shortcut";
        auto step = Json::object({{"stepId", id}, {"action", action}});
        require(structured || (!item.find("test") && !item.find("guards") && !logicStep(action)),
                "InvalidProject", "control flow requires project version 2");
        if (structured) step["guards"] = item.at("guards");
        std::optional<int> loopIndex;
        if (structured) {
            step["authoredStep"] = item.at("authoredStep");
            if (item.find("loopIndex")) {
                loopIndex = intField(item, "loopIndex", 0, 8);
                step["loopIndex"] = *loopIndex;
            }
        } else require(!item.find("loopIndex") && !item.find("authoredStep") && !item.find("name"),
                       "InvalidProject", "loop metadata requires project version 2");
        if (logicStep(action)) {
            if (action == "SetLocal") {
                fields(item, {"id", "action", "guards", "loopIndex", "authoredStep", "name", "value", "output"});
                const auto name = identifier(item, "name");
                step["name"] = name;
                step["type"] = locals.at(name);
                step["operand"] = bindOperand(item.at("value"), inputs, available, locals, loopIndex);
                if (item.find("output")) {
                    const auto output = identifier(item, "output");
                    const auto owner = outputOwners.emplace(output, item.at("authoredStep").string());
                    require(owner.second || owner.first->second == item.at("authoredStep").string(),
                            "InvalidProject", "duplicate output");
                    available.insert(output);
                    step["output"] = output;
                }
            } else {
                step["test"] = bindLogic(item.at("test"), inputs, available, locals, loopIndex);
            }
            plan["steps"].items().push_back(std::move(step));
            continue;
        }
        require(hasField(item, "element") == needsElement && hasField(item, "value") == input &&
                hasField(item, "condition") == assertion && hasField(item, "property") == (action == "ReadProperty"),
                "InvalidProject", "step fields do not match the selected action");
        if (needsElement) step["rule"] = elements.at(identifier(item, "element"));
        if (input) {
            const auto& expr = item.at("value");
            const auto value = structured && !scalar(expr) && (expr.find("local") || expr.find("index")) ?
                bindOperand(expr, inputs, available, locals, loopIndex) : bind(expr, inputs, available, action != "Shortcut");
            if (action == "Shortcut") require(value == Json("Save"), "InvalidProject", "unsupported shortcut");
            step["value"] = scalar(value) ? Json(asText(value)) : value;
            if (action == "SendKeys" && step.at("value").isString())
                require(!step.at("value").string().empty(), "InvalidProject", "SendKeys requires nonempty text");
        }
        if (action == "ReadProperty") {
            validateProperty(item);
            step["property"] = item.at("property");
        }
        if (assertion) {
            step["condition"] = condition(item.at("condition"), elements, inputs, available, true);
            if (action == "WaitChange") require(changeVerification(step.at("condition")),
                                                "InvalidProject", "WaitChange requires Change mode");
        }
        if (const auto baseline = item.find("baseline")) {
            require(action == "WaitChange" && !scalar(*baseline) && baseline->fields().size() == 1 &&
                    hasField(*baseline, "output"),
                    "InvalidProject", "WaitChange baseline needs an earlier read output");
            step["baseline"] = bind(*baseline, inputs, available, true);
            const auto observed = sources.find(baseline->at("output").string());
            const auto& check = step.at("condition");
            require(observed && *observed == sourceOf(check, check.at("property")), "InvalidProject",
                    "WaitChange baseline must read the same element property or artifact");
        }
        const bool waits = action == "WaitElement" || action == "WaitWindow";
        require(!hasField(item, "waitMs") || waits, "InvalidProject", "waitMs needs a wait action");
        if (waits) step["waitMs"] = hasField(item, "waitMs") ? intField(item, "waitMs", 100, 10000) : 1500;
        if (windowStep(action)) {
            require(plan.at("steps").items().empty(), "InvalidProject", "resolve the window as the first step");
            if (waits) waitWindowMs = static_cast<int>(step.at("waitMs").number());
        }
        if (hasField(item, "retries")) {
            require(read && !windowStep(action) && !waits && !assertion,
                    "InvalidProject", "retries are limited to single read operations");
            step["retries"] = intField(item, "retries", 0, 3);
        }
        if (hasField(item, "output")) {
            require(read && !windowStep(action), "InvalidProject", "only observations produce outputs");
            const auto output = identifier(item, "output");
            const auto ownerId = structured ? item.at("authoredStep").string() : id;
            const auto owner = outputOwners.emplace(output, ownerId);
            require(owner.second || (structured && owner.first->second == ownerId),
                    "InvalidProject", "duplicate output");
            available.insert(output);
            step["output"] = output;
            if (assertion) sources[output] = sourceOf(step.at("condition"), step.at("condition").at("property"));
            else if (action == "GetValue" || action == "ReadProperty")
                sources[output] = sourceOf(step, action == "GetValue" ? Json("Value") : step.at("property"));
        }
        static const std::string_view standard[]{"ActivateWindow", "Invoke", "Click", "DoubleClick", "SetValue",
            "SendKeys", "GetValue", "ReadProperty", "Select", "Toggle", "Shortcut"};
        require(windowStep(action) || observationStep(action) ||
                std::find(std::begin(standard), std::end(standard), action) != std::end(standard),
                "InvalidProject", "unknown workflow action");
        sideEffect |= mutates(action);
        plan["steps"].items().push_back(std::move(step));
    }
    std::set<std::string> exported;
    for (const auto& output : flow.at("outputs").items())
        require(available.count(output.string()) && exported.insert(output.string()).second,
                "InvalidProject", "unknown or duplicate exported output");
    compileGroups(plan, flow, elements, inputs);
    if (auto verify = flow.find("verify")) plan["verify"] = condition(*verify, elements, inputs, {}, false);
    else require(!sideEffect || plan.find("groups"), "VerificationRequired", "workflow effects need verification");
    require(waitWindowMs < timeout, "InvalidProject", "window wait must fit inside the workflow deadline");
    plan["waitWindowMs"] = waitWindowMs;
    require(plan.dump().size() <= 40000, "InvalidProject", "compiled workflow exceeds its storage budget");
    return plan;
}

} // namespace

bool windowStep(std::string_view action) { return action == "FindWindow" || action == "WaitWindow"; }
bool observationStep(std::string_view action) {
    return action == "FindElement" || action == "WaitElement" || action == "Assert" || action == "WaitChange";
}
bool usesArtifact(const Json& rule) { return hasField(rule, "artifact"); }

const Json* actionGroup(const Json& plan, int index) {
    if (const auto groups = plan.find("groups")) {
        for (const auto& group : groups->items())
            if (index >= group.at("first").number() && index <= group.at("last").number()) return &group;
    }
    return nullptr;
}

void validateProject(const Json& project) {
    require(project.dump().size() <= 48000, "InvalidProject", "project is too large");
    fields(project, {"v", "name", "version", "target", "elements", "flows"});
    require(project.at("v") == Json(1) || project.at("v") == Json(2), "Version", "unsupported project version");
    textField(project, "name", 128);
    textField(project, "version", 32);
    const auto& target = project.at("target");
    fields(target, {"image", "class", "titleContains"});
    const auto image = textField(target, "image", 120);
    require(image.find_first_of("\\/:") == std::string::npos, "InvalidProject", "use an executable basename");
    textField(target, "class", 128);
    if (hasField(target, "titleContains")) textField(target, "titleContains", 128);
    const auto& elements = project.at("elements").fields();
    require(elements.size() <= 32, "InvalidProject", "too many element resources");
    for (const auto& [id, rule] : elements) {
        require(validId(id), "InvalidProject", "invalid element resource name");
        validateRule(rule);
    }
    const auto& flows = project.at("flows").items();
    require(!flows.empty() && flows.size() <= 10, "InvalidProject", "project needs one to ten flows");
    std::set<std::string> ids;
    for (const auto& flow : flows) {
        require(ids.insert(identifier(flow, "id")).second, "InvalidProject", "duplicate flow id");
        compile(project, flow, Json::object(), true);
    }
}

Json compileWorkflow(const Json& project, const std::string& flow, const Json& inputs) {
    validateProject(project);
    for (const auto& candidate : project.at("flows").items())
        if (candidate.at("id") == Json(flow)) return compile(project, candidate, inputs, false);
    throw Error("InvalidProject", "flow does not exist in the project");
}

Json resolveWorkflowStep(Json step, const Json& context) {
    const auto& outputs = context.at("observations");
    if (const auto value = step.find("value"); value && !value->isString())
        step["value"] = asText(workflowValue(*value, context));
    if (step.at("action") == Json("SendKeys"))
        require(!step.at("value").string().empty(), "InvalidProject", "SendKeys requires nonempty text");
    if (const auto condition = step.find("condition")) {
        if (const auto operand = condition->find("expected"); operand && !scalar(*operand) &&
            (!condition->find("comparison") || condition->at("comparison") != Json("Range"))) {
            const auto& value = outputs.at(operand->at("output").string()).at("value");
            step["condition"]["expected"] = operand->find("as") ? Json(asText(value)) : value;
        }
        validateVerificationRule(step.at("condition"));
    }
    if (const auto baseline = step.find("baseline")) {
        step["baseline"] = outputs.at(baseline->at("output").string());
    }
    return step;
}

} // namespace s1
