#pragma once

#include "json.hpp"

#include <optional>
#include <set>

namespace s1 {

using OutputNames = std::set<std::string>;

bool workflowScalar(const Json& value);
Json bindOperand(const Json& value, const Json& inputs, const OutputNames& outputs, const Json& locals,
                 std::optional<int> loopIndex = std::nullopt);
Json bindLogic(const Json& rule, const Json& inputs, const OutputNames& outputs, const Json& locals,
               std::optional<int> loopIndex = std::nullopt, unsigned depth = 0);
Json workflowValue(const Json& operand, const Json& context);
bool evaluateLogic(const Json& rule, const Json& context);
Json initialWorkflowContext(const Json& plan);
bool workflowEnabled(const Json& step, const Json& context);
bool logicStep(std::string_view action);
Json evaluateWorkflowStep(const Json& step, const Json& context);
void updateWorkflowContext(Json& context, const Json& step, int index, const Json& detail);

} // namespace s1
