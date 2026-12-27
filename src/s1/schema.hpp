#pragma once

#include "json.hpp"

namespace s1 {

void validateRule(const Json& rule);
void validateTask(const Json& plan);
bool mutates(std::string_view action);
bool dispatches(std::string_view action);
bool terminal(std::string_view state);
bool validId(std::string_view id);

} // namespace s1
