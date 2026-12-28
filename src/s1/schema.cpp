#include "schema.hpp"
#include "workflow.hpp"
#include "flow_logic.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>

namespace s1 {
namespace {

constexpr std::array actions{"Invoke", "Click", "DoubleClick", "SetValue", "GetValue",
                             "Select", "Toggle", "SendKeys", "ActivateWindow", "ReadProperty"};
constexpr std::array properties{"Name", "AutomationId", "ControlType", "ClassName", "ProcessId",
                                "BoundingRectangle", "IsEnabled", "IsOffscreen", "Value", "Patterns",
                                "ToggleState", "SelectionState", "LocalizedControlType"};

void validateSelector(const Json& selector) {
    require(!selector.fields().empty(), "InvalidRule", "selector must have a predicate");
    for (const auto& [key, value] : selector.fields()) {
        if (key == "type") intField(selector, key, 50000, 59999);
        else if (key == "id" || key == "name" || key == "class") textField(selector, key, 256);
        else throw Error("InvalidRule", "unknown locator predicate");
    }
}

std::string comparison(const Json& rule) {
    return hasField(rule, "comparison") ? textField(rule, "comparison", 16) : "Equal";
}

bool comparable(const Json& a, const Json& b) {
    return (a.isBool() && b.isBool()) || (a.isString() && b.isString()) || (a.isNumber() && b.isNumber());
}

bool sameValue(const Json& a, const Json& b) {
    if (a == b) return true;
    if (!a.isNumber() || !b.isNumber() || a.isInteger() == b.isInteger()) return false;
    const auto integer = a.isInteger() ? a.number() : b.number();
    return integer >= -9007199254740991LL && integer <= 9007199254740991LL && a.real() == b.real();
}

bool numeric(const Json& value, double& result) {
    if (value.isNumber()) {
        result = value.real();
        return std::isfinite(result);
    }
    if (!value.isString() || value.string().empty()) return false;
    const auto& text = value.string();
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), result);
    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() && std::isfinite(result);
}

} // namespace

void validateProperty(const Json& item) {
    const auto name = textField(item, "property", 32);
    require(std::find(properties.begin(), properties.end(), name) != properties.end(), "InvalidField", "unknown property");
}

void validateRule(const Json& rule) {
    version(rule);
    require(rule.fields().size() == 2, "InvalidRule", "unexpected locator fields");
    const auto& options = rule.at("candidates").items();
    require(!options.empty() && options.size() <= 4, "InvalidRule", "locator needs one to four strategies");
    for (const auto& alternative : options) {
        const auto& path = alternative.items();
        require(!path.empty() && path.size() <= 12, "InvalidRule", "locator path length is outside 1..12");
        for (const auto& selector : path) validateSelector(selector);
    }
}

bool mutates(std::string_view action) {
    return dispatches(action) && action != "ActivateWindow";
}

bool dispatches(std::string_view action) {
    return action != "GetValue" && action != "ReadProperty" && !windowStep(action) && !observationStep(action)
        && !logicStep(action);
}

bool settingsOnly(const Json& plan) {
    bool setting = false;
    for (const auto& step : plan.at("steps").items()) {
        const auto& action = step.at("action").string();
        if (mutates(action) && action != "SetValue") return false;
        setting |= action == "SetValue";
    }
    return setting;
}

bool requiresTransition(const Json& plan) {
    for (const auto& step : plan.at("steps").items()) {
        const auto& action = step.at("action").string();
        if (mutates(action) && action != "SetValue") return true;
    }
    return false;
}

bool changeVerification(const Json& rule) {
    return (hasField(rule, "mode") && rule.at("mode").string() == "Change") || comparison(rule) == "Changed";
}

bool skipSatisfied(const Json& rule) { return hasField(rule, "allowSatisfied") && rule.at("allowSatisfied").boolean(); }

void validateVerificationRule(const Json& rule) {
    for (const auto& [key, value] : rule.fields())
        require(key == "rule" || key == "property" || key == "expected" || key == "waitMs" ||
                key == "comparison" || key == "mode" || key == "allowSatisfied" || key == "artifact",
                "InvalidTask", "unexpected verification field");
    if (usesArtifact(rule)) {
        const auto file = textField(rule, "artifact", 54);
        require(file.size() > 4 && file.substr(file.size() - 4) == ".txt" &&
                validId(file.substr(0, file.size() - 4)) && !hasField(rule, "rule") &&
                rule.at("property") == Json("Value"), "InvalidTask", "invalid workflow text artifact");
    } else validateRule(rule.at("rule"));
    validateProperty(rule);
    intField(rule, "waitMs", 100, 5000);
    if (const auto mode = rule.find("mode"))
        require(*mode == Json("Target") || *mode == Json("Change"), "InvalidField", "unknown verification mode");
    const auto compare = comparison(rule);
    if (compare == "Changed") {
        require(!hasField(rule, "expected") && (!hasField(rule, "mode") || rule.at("mode") == Json("Change")),
                "InvalidField", "Changed uses a baseline and no expected operand");
    } else if (compare == "Range") {
        const auto& bounds = rule.at("expected").items();
        require(bounds.size() == 2 && bounds[0].isNumber() && bounds[1].isNumber() &&
                bounds[0].real() <= bounds[1].real(), "InvalidField", "range requires two ordered numbers");
    } else {
        require(compare == "Equal" || compare == "NotEqual" || compare == "Contains",
                "InvalidField", "unknown comparison");
        const auto& expected = rule.at("expected");
        if (expected.isString()) textField(rule, "expected", 1024, compare != "Contains");
        else require(compare != "Contains" && (expected.isBool() || expected.isNumber()),
                     "InvalidField", "invalid verification operand");
    }
    require(!skipSatisfied(rule) || !changeVerification(rule), "InvalidField", "change verification cannot skip work");
}

const Json* observationValue(const Json& observation) {
    const auto status = observation.null() ? nullptr : observation.find("status");
    return status && *status == Json("Available") ? observation.find("value") : nullptr;
}

Match compareObservation(const Json& rule, const Json& observation) {
    const auto actual = observationValue(observation);
    if (!actual) return Match::Unknown;
    const auto compare = comparison(rule);
    if (compare == "Changed") return Match::Yes;
    const auto& expected = rule.at("expected");
    if (compare == "Range") {
        double value = 0;
        if (!numeric(*actual, value)) return Match::Unknown;
        const auto& limits = expected.items();
        return value >= limits[0].real() && value <= limits[1].real() ? Match::Yes : Match::No;
    }
    if (!comparable(*actual, expected)) return Match::Unknown;
    if (compare == "Contains")
        return actual->isString() && actual->string().find(expected.string()) != std::string::npos ? Match::Yes : Match::No;
    const bool equal = sameValue(*actual, expected);
    return (compare == "Equal" ? equal : !equal) ? Match::Yes : Match::No;
}

Json verificationEvidence(const Json& rule, const Json& before, const Json& after, bool needsChange, bool skipped) {
    const auto prior = observationValue(before);
    const auto current = observationValue(after);
    const bool changed = prior && current && comparable(*prior, *current) && !sameValue(*prior, *current);
    const auto match = compareObservation(rule, after);
    const bool enough = !(needsChange || changeVerification(rule)) || changed;
    const char* status = !enough || match == Match::Unknown ? "Unknown" : match == Match::Yes ? "Passed" : "Failed";
    return Json::object({{"status", status}, {"property", rule.at("property")}, {"before", before}, {"after", after},
        {"actual", after}, {"mode", changeVerification(rule) ? "Change" : "Target"}, {"comparison", comparison(rule)},
        {"transitionRequired", needsChange || changeVerification(rule)},
        {"expected", hasField(rule, "expected") ? rule.at("expected") : Json{}},
        {"outcome", skipped ? "AlreadySatisfied" : "Observed"}, {"source", usesArtifact(rule) ? "Artifact" : "UIA"}});
}

void validateTask(const Json& plan) {
    require(plan.fields().size() <= 4, "InvalidTask", "too many task fields");
    for (const auto& field : plan.fields())
        require(field.first == "target" || field.first == "steps" || field.first == "verify" || field.first == "timeoutMs",
                "InvalidTask", "unexpected task field");
    textField(plan, "target", 48);
    const auto& steps = plan.at("steps").items();
    require(!steps.empty() && steps.size() <= 8, "InvalidTask", "task requires one to eight steps");
    intField(plan, "timeoutMs", 500, 15000);
    bool needsVerification = false;
    for (const auto& step : steps) {
        const auto action = textField(step, "action", 32);
        require(std::find(actions.begin(), actions.end(), action) != actions.end(), "Unsupported", "unknown action");
        for (const auto& field : step.fields())
            require(field.first == "action" || field.first == "rule" || field.first == "value" || field.first == "property",
                    "InvalidTask", "unexpected step field");
        if (action != "ActivateWindow") validateRule(step.at("rule"));
        if (action == "SetValue" || action == "SendKeys") textField(step, "value", 1024, action == "SetValue");
        if (action == "ReadProperty") validateProperty(step);
        needsVerification |= mutates(action);
    }
    if (const auto verification = plan.find("verify")) {
        validateVerificationRule(*verification);
        require(!usesArtifact(*verification), "InvalidTask", "artifact verification requires a workflow");
        require(!skipSatisfied(*verification) || settingsOnly(plan), "InvalidTask",
                "only explicit idempotent SetValue tasks can skip as already satisfied");
    } else {
        require(!needsVerification, "VerificationRequired", "a side-effecting task needs an independent readback");
    }
}

bool terminal(std::string_view state) {
    return state == "Succeeded" || state == "Failed" || state == "Cancelled" ||
           state == "TimedOut" || state == "Interrupted";
}

bool validId(std::string_view id) {
    if (id.empty() || id.size() > 50) return false;
    return std::all_of(id.begin(), id.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
               (c >= 'A' && c <= 'Z') || c == '-' || c == '_' || c == '{' || c == '}';
    });
}

} // namespace s1
