#pragma once

#include "local.hpp"

#include <functional>
#include <memory>

namespace s1 {

class LoopbackServer {
public:
    using Dispatch = std::function<Json(const Json&)>;
    explicit LoopbackServer(int port, Dispatch dispatch);
    ~LoopbackServer();
    void stop();
    Json ticket();
    int port() const;
private:
    struct State;
    std::unique_ptr<State> state_;
};

Json callLoopback(const Scope& scope, const Json& message, DWORD timeout = 3200);
std::vector<Json> callLoopbackBatch(const Scope& scope, const std::vector<Json>& messages, DWORD timeout = 3200);

} // namespace s1
