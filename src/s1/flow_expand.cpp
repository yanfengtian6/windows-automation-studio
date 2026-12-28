#include "flow_expand.hpp"
#include "workflow.hpp"

#include <set>
#include <optional>

namespace s1 {
namespace {

Json appendGuard(Json guards, int index, bool value) {
    guards.items().push_back(Json::object({{"index", std::to_string(index)}, {"equals", value}}));
    return guards;
}

class Expansion {
public:
    Json run(const Json& flow) {
        validateNames(flow.at("steps"), 0);
        append(flow.at("steps"), Json::array(), 0, std::nullopt, false);
        return Json::object({{"steps", std::move(steps_)}, {"groups", std::move(groups_)}});
    }

private:
    void validateNames(const Json& sequence, unsigned depth) {
        require(depth <= 4, "Limit", "workflow nesting exceeds four levels");
        for (const auto& step : sequence.items()) {
            const auto id = textField(step, "id", 50);
            require(validId(id) && id.rfind("instance-", 0) != 0 && names_.insert(id).second,
                    "InvalidProject", "authored step IDs must be unique and cannot use the instance prefix");
            for (const auto* key : {"then", "else", "steps"})
                if (const auto children = step.find(key)) validateNames(*children, depth + 1);
            require(!step.find("guards") && !step.find("loopIndex") && !step.find("authoredStep"),
                    "InvalidProject", "unexpected internal workflow field");
        }
    }

    std::string nextInstance() const { return "instance-" + std::to_string(steps_.items().size()); }

    int push(Json node, const Json& guards) {
        const auto index = static_cast<int>(steps_.items().size());
        require(index < maxWorkflowSteps, "Limit", "expanded workflow exceeds its step budget");
        node["guards"] = guards;
        steps_.items().push_back(std::move(node));
        return index;
    }

    void append(const Json& sequence, const Json& guards, unsigned depth, std::optional<int> iteration,
                bool insideGroup) {
        require(depth <= 4, "Limit", "workflow nesting exceeds four levels");
        for (const auto& configured : sequence.items()) {
            auto node = configured.fields();
            const auto authored = textField(configured, "id", 50);
            const auto id = iteration ? nextInstance() : authored;
            const auto action = textField(configured, "action", 32);
            if (action == "If") {
                require(!insideGroup && node.size() == (configured.find("else") ? 5u : 4u),
                        "InvalidProject", "unexpected If fields or If inside a business action group");
                const auto index = decision(id, "Branch", configured.at("test"), guards, iteration, authored);
                append(configured.at("then"), appendGuard(guards, index, true), depth + 1, iteration, false);
                if (const auto alternative = configured.find("else"))
                    append(*alternative, appendGuard(guards, index, false), depth + 1, iteration, false);
                continue;
            }
            if (action == "Repeat" || action == "While") {
                const bool conditional = action == "While";
                require(!insideGroup && node.size() == (conditional ? 5u : 4u) && !configured.at("steps").items().empty(),
                        "InvalidProject", "invalid loop body or options");
                const int rounds = intField(configured, conditional ? "max" : "count", 1, 8);
                auto next = guards;
                for (int round = 0; round < rounds; ++round) {
                    if (conditional) {
                        const auto test = decision(nextInstance(), "Branch", configured.at("test"), next, round, authored);
                        next = appendGuard(next, test, true);
                    }
                    append(configured.at("steps"), next, depth + 1, round, false);
                }
                if (conditional) decision(nextInstance(), "LoopLimit", configured.at("test"), next, rounds, authored);
                continue;
            }
            if (action == "Group") {
                require(!insideGroup && node.size() == 4 && !configured.at("steps").items().empty(),
                        "InvalidProject", "invalid group body or options");
                const auto begin = steps_.items().size();
                append(configured.at("steps"), guards, depth + 1, iteration, true);
                groups_.items().push_back(Json::object({{"id", steps_.items().at(begin).at("id")},
                    {"first", steps_.items().at(begin).at("id")}, {"last", steps_.items().back().at("id")},
                    {"verify", configured.at("verify")}}));
                continue;
            }
            require(action != "Branch" && action != "LoopLimit", "InvalidProject", "reserved workflow action");
            const auto check = configured.find("verify");
            if (check) {
                require(!insideGroup && mutates(action), "InvalidProject", "invalid nested or read-only action verification");
                node.erase("verify");
                groups_.items().push_back(Json::object({{"id", id}, {"first", id}, {"last", id}, {"verify", *check}}));
            }
            node["id"] = id;
            node["authoredStep"] = authored;
            if (iteration) node["loopIndex"] = *iteration;
            push(std::move(node), guards);
        }
    }

    int decision(const std::string& id, const char* action, const Json& test, const Json& guards,
                 std::optional<int> iteration, const std::string& authored) {
        auto node = Json::object({{"id", id}, {"action", action}, {"test", test}, {"authoredStep", authored}});
        if (iteration) node["loopIndex"] = *iteration;
        return push(std::move(node), guards);
    }

    Json steps_ = Json::array();
    Json groups_ = Json::array();
    std::set<std::string> names_;
};

} // namespace

Json expandWorkflow(const Json& flow) { return Expansion{}.run(flow); }

} // namespace s1
