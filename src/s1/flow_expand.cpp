#include "flow_expand.hpp"
#include "workflow.hpp"

#include <set>

namespace s1 {
namespace {

Json appendGuard(Json guards, int index, bool value) {
    guards.items().push_back(Json::object({{"index", std::to_string(index)}, {"equals", value}}));
    return guards;
}

class Expansion {
public:
    Json run(const Json& flow) {
        append(flow.at("steps"), Json::array(), 0);
        return Json::object({{"steps", std::move(steps_)}, {"groups", std::move(groups_)}});
    }

private:
    int push(Json node, const Json& guards) {
        const auto index = static_cast<int>(steps_.items().size());
        require(index < maxWorkflowSteps, "Limit", "expanded workflow exceeds its step budget");
        node["guards"] = guards;
        steps_.items().push_back(std::move(node));
        return index;
    }

    void append(const Json& sequence, const Json& guards, unsigned depth) {
        require(depth <= 4, "Limit", "workflow nesting exceeds four levels");
        for (const auto& configured : sequence.items()) {
            auto node = configured.fields();
            const auto id = textField(configured, "id", 50);
            require(validId(id) && names_.insert(id).second, "InvalidProject", "step IDs must be unique");
            const auto action = textField(configured, "action", 32);
            if (action == "If") {
                require(node.size() == (configured.find("else") ? 5u : 4u), "InvalidProject", "unexpected If fields");
                const auto index = push(Json::object({{"id", id}, {"action", "Branch"}, {"test", configured.at("test")}}), guards);
                append(configured.at("then"), appendGuard(guards, index, true), depth + 1);
                if (const auto alternative = configured.find("else"))
                    append(*alternative, appendGuard(guards, index, false), depth + 1);
                continue;
            }
            require(action != "Branch", "InvalidProject", "reserved workflow action");
            const auto check = configured.find("verify");
            if (check) {
                require(mutates(action), "InvalidProject", "only business actions take an individual verification rule");
                node.erase("verify");
                groups_.items().push_back(Json::object({{"id", id}, {"first", id}, {"last", id}, {"verify", *check}}));
            }
            push(std::move(node), guards);
        }
    }

    Json steps_ = Json::array();
    Json groups_ = Json::array();
    std::set<std::string> names_;
};

} // namespace

Json expandWorkflow(const Json& flow) { return Expansion{}.run(flow); }

} // namespace s1
