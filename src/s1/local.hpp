#pragma once

#include "json.hpp"
#include "../platform/process.hpp"

namespace s1 {

struct Scope {
    DWORD session;
    std::wstring desktop;
    std::wstring sid;
    Scope();
    std::wstring pipe() const;
    std::wstring mutex() const;
};

std::wstring uniqueName();
std::wstring userDirectory();
void ensureDirectory(const std::wstring& path);
bool activeDesktop();
bool sameUserAtAllowedIntegrity(HANDLE process, bool exact = false);
bool sameUser(HANDLE process);
void checkPipeClient(HANDLE pipe);
DWORD verifyAgentServer(const Scope& scope, HANDLE pipe);
struct Rejected : Error { using Error::Error; };
std::string fileRead(const std::wstring& path, bool missingAllowed = false);
void writeAtomic(const std::wstring& path, std::string_view data);

class Pipe {
public:
    explicit Pipe(s0::Handle handle) : handle_(std::move(handle)) {}
    static Pipe listen(const std::wstring& name, const Scope& scope);
    static Pipe open(const std::wstring& name, DWORD wait);
    void accept(ULONGLONG end);
    void send(const Json& message, ULONGLONG end, HANDLE cancel = nullptr);
    Json receive(ULONGLONG end, HANDLE cancel = nullptr, HANDLE targetProcess = nullptr);
    HANDLE get() const { return handle_.get(); }
    void close() { handle_.reset(); }

private:
    void transfer(void* data, DWORD size, bool writing, ULONGLONG end, HANDLE cancel, HANDLE targetProcess = nullptr);
    s0::Handle handle_;
};

Json call(const Scope& scope, const Json& message, DWORD budget = 2000, bool delegateForeground = false);

} // namespace s1
