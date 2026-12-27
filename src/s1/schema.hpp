#pragma once

#include "json.hpp"

namespace s1 {

void validateRule(const Json& rule);
void validateTask(const Json& plan);
void validateVerificationRule(const Json& rule);
void validateProperty(const Json& item);
bool settingsOnly(const Json& plan);
bool requiresTransition(const Json& plan);
bool changeVerification(const Json& rule);
bool skipSatisfied(const Json& rule);
enum class Match { Unknown, No, Yes };
Match compareObservation(const Json& rule, const Json& observation);
const Json* observationValue(const Json& observation);
Json verificationEvidence(const Json& rule, const Json& before, const Json& after,
                          bool needsChange, bool skipped = false);
bool mutates(std::string_view action);
bool dispatches(std::string_view action);
bool terminal(std::string_view state);
bool validId(std::string_view id);

} // namespace s1
