#pragma once

#include "schema.hpp"

namespace s1 {

inline constexpr int maxWorkflowSteps = 32;
inline constexpr int maxWorkflowMs = 30000;
void validateProject(const Json& project);
Json compileWorkflow(const Json& project, const std::string& flow, const Json& inputs);
Json resolveWorkflowStep(Json step, const Json& context);
bool windowStep(std::string_view action);
bool observationStep(std::string_view action);
bool usesArtifact(const Json& rule);
const Json* actionGroup(const Json& plan, int index);

} // namespace s1
