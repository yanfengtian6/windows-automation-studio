#include "schema.hpp"

#include <algorithm>
#include <array>

namespace s1 {
namespace {

constexpr std::array actions{"Invoke", "Click", "DoubleClick", "SetValue", "GetValue",
                             "Select", "Toggle", "SendKeys", "ActivateWindow", "ReadProperty"};
constexpr std::array properties{"Name", "AutomationId", "ControlType", "ClassName", "ProcessId",
                                "BoundingRectangle", "IsEnabled", "IsOffscreen", "Value", "Patterns"};

void validateSelector(const Json& selector) {
    require(!selector.fields().empty(), "InvalidRule", "selector must have a predicate");
    for (const auto& [key, value] : selector.fields()) {
        if (key == "type") intField(selector, key, 50000, 59999);
        else if (key == "id" || key == "name" || key == "class") textField(selector, key, 256);
        else throw Error("InvalidRule", "unknown locator predicate");
    }
}

void validateProperty(const Json& item) {
    const auto name = textField(item, "property", 32);
    require(std::find(properties.begin(), properties.end(), name) != properties.end(), "InvalidField", "unknown property");
}

} // namespace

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
    return action != "GetValue" && action != "ReadProperty" && action != "ActivateWindow";
}

bool dispatches(std::string_view action) { return action != "GetValue" && action != "ReadProperty"; }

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
        require(verification->fields().size() == 4, "InvalidTask", "unexpected verification fields");
        validateRule(verification->at("rule"));
        validateProperty(*verification);
        textField(*verification, "expected", 1024, true);
        intField(*verification, "waitMs", 100, 5000);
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
