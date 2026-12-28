#include "local.hpp"

#include <sddl.h>
#include <shlobj.h>

#include <algorithm>
#include <array>

namespace s1 {
namespace {

using namespace s0;

struct LocalFreeValue {
    void operator()(void* pointer) const noexcept { LocalFree(pointer); }
};
using Local = std::unique_ptr<void, LocalFreeValue>;

std::wstring objectName(HANDLE handle) {
    wchar_t text[128]{};
    win(GetUserObjectInformationW(handle, UOI_NAME, text, sizeof(text), nullptr) != FALSE,
        "get desktop object name");
    return text;
}

Handle token(HANDLE process) {
    HANDLE value = nullptr;
    win(OpenProcessToken(process, TOKEN_QUERY, &value) != FALSE, "open process token");
    return Handle(value);
}

std::vector<std::byte> tokenInfo(HANDLE handle, TOKEN_INFORMATION_CLASS type) {
    DWORD size = 0;
    GetTokenInformation(handle, type, nullptr, 0, &size);
    check(size > 0 && size <= 16384, "token information length");
    std::vector<std::byte> result(size);
    win(GetTokenInformation(handle, type, result.data(), size, &size) != FALSE, "read token attributes");
    return result;
}

DWORD integrity(HANDLE handle) {
    const auto info = tokenInfo(handle, TokenIntegrityLevel);
    const auto sid = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(info.data())->Label.Sid;
    const auto count = *GetSidSubAuthorityCount(sid);
    check(count > 0, "integrity SID");
    return *GetSidSubAuthority(sid, count - 1);
}

bool tokenMatches(HANDLE own, HANDLE other, bool exact) {
    const auto ownSid = tokenInfo(own, TokenUser);
    const auto otherSid = tokenInfo(other, TokenUser);
    if (!EqualSid(reinterpret_cast<const TOKEN_USER*>(ownSid.data())->User.Sid,
                  reinterpret_cast<const TOKEN_USER*>(otherSid.data())->User.Sid)) return false;
    if (!exact) return integrity(other) <= integrity(own);
    if (integrity(other) != integrity(own) || tokenInfo(own, TokenSessionId) != tokenInfo(other, TokenSessionId))
        return false;
    const auto ownStatistics = tokenInfo(own, TokenStatistics);
    const auto otherStatistics = tokenInfo(other, TokenStatistics);
    const auto& a = reinterpret_cast<const TOKEN_STATISTICS*>(ownStatistics.data())->AuthenticationId;
    const auto& b = reinterpret_cast<const TOKEN_STATISTICS*>(otherStatistics.data())->AuthenticationId;
    return a.LowPart == b.LowPart && a.HighPart == b.HighPart;
}

struct CloseInputDesktop {
    void operator()(HDESK desktop) const noexcept { CloseDesktop(desktop); }
};

DWORD millisecondsLeft(ULONGLONG end) {
    const auto now = GetTickCount64();
    return now >= end ? 0 : static_cast<DWORD>(std::min<ULONGLONG>(end - now, 60000));
}

class Operation {
public:
    Operation() : event_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {
        win(event_ != nullptr, "create pipe event");
        io.hEvent = event_.get();
    }
    OVERLAPPED io{};

    DWORD settle(HANDLE pipe, BOOL success, ULONGLONG end, HANDLE cancel, HANDLE targetProcess = nullptr) {
        if (!success) {
            const DWORD error = GetLastError();
            if (error == ERROR_PIPE_CONNECTED) return 0;
            if (error != ERROR_IO_PENDING) {
                if (error == ERROR_BROKEN_PIPE || error == ERROR_NO_DATA)
                    throw Error("Disconnected", "named pipe peer disconnected");
                SetLastError(error);
                win(false, "named pipe operation");
            }
            const HANDLE events[]{event_.get(), cancel ? cancel : targetProcess, targetProcess};
            const DWORD count = 1 + (cancel ? 1 : 0) + (targetProcess ? 1 : 0);
            const auto status = WaitForMultipleObjects(count, events, FALSE, millisecondsLeft(end));
            if (status != WAIT_OBJECT_0) {
                CancelIoEx(pipe, &io);
                if (WaitForSingleObject(event_.get(), 1500) != WAIT_OBJECT_0) {
                    // Windows still owns the stack OVERLAPPED. Ending the owning process also closes its jobs.
                    TerminateProcess(GetCurrentProcess(), 98);
                    std::abort();
                }
                if (targetProcess && status == WAIT_OBJECT_0 + (cancel ? 2 : 1))
                    throw Error("WindowStale", "target process exited while Worker was active");
                if (cancel && status == WAIT_OBJECT_0 + 1) throw Error("Cancelled", "pipe request cancelled");
                throw Error("TimedOut", "pipe operation exceeded deadline");
            }
        }
        DWORD bytes = 0;
        if (!GetOverlappedResult(pipe, &io, &bytes, FALSE)) {
            const DWORD error = GetLastError();
            if (error == ERROR_BROKEN_PIPE || error == ERROR_NO_DATA)
                throw Error("Disconnected", "named pipe peer disconnected");
            SetLastError(error);
            win(false, "complete named pipe operation");
        }
        return bytes;
    }

private:
    Handle event_;
};

} // namespace

Scope::Scope() {
    win(ProcessIdToSessionId(GetCurrentProcessId(), &session) != FALSE, "current session");
    desktop = objectName(GetThreadDesktop(GetCurrentThreadId()));
    require(!desktop.empty() && desktop.size() <= 64, "Desktop", "invalid desktop name");
    for (const auto ch : desktop)
        require((ch >= L'A' && ch <= L'Z') || (ch >= L'a' && ch <= L'z') ||
                (ch >= L'0' && ch <= L'9') || ch == L'_' || ch == L'-',
                "Desktop", "unsupported desktop name");
    const auto ownToken = token(GetCurrentProcess());
    const auto info = tokenInfo(ownToken.get(), TokenUser);
    LPWSTR text = nullptr;
    win(ConvertSidToStringSidW(reinterpret_cast<const TOKEN_USER*>(info.data())->User.Sid, &text) != FALSE,
        "current user SID");
    Local owner(text);
    sid = text;
}

std::wstring Scope::pipe() const {
    return L"\\\\.\\pipe\\AutomationStudio.S1." + std::to_wstring(session) + L"." + desktop + L"." + sid;
}

std::wstring Scope::mutex() const { return L"Local\\AutomationStudio.S1." + std::to_wstring(session) + L"." + desktop; }

std::wstring uniqueName() {
    GUID value{};
    com(CoCreateGuid(&value), "CoCreateGuid");
    wchar_t text[40]{};
    check(StringFromGUID2(value, text, ARRAYSIZE(text)) > 0, "format GUID");
    return text;
}

std::wstring userDirectory() {
    wchar_t path[MAX_PATH]{};
    com(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, path), "local app data");
    std::wstring folder = std::wstring(path) + L"\\WindowsAutomationStudio";
    ensureDirectory(folder);
    return folder;
}

void ensureDirectory(const std::wstring& path) {
    if (!CreateDirectoryW(path.c_str(), nullptr)) {
        const auto attr = GetFileAttributesW(path.c_str());
        require(attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) &&
                !(attr & FILE_ATTRIBUTE_REPARSE_POINT), "Storage", "cannot create local data directory");
    }
}

bool activeDesktop() {
    std::unique_ptr<std::remove_pointer_t<HDESK>, CloseInputDesktop>
        input(OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS));
    if (!input) return false;
    try {
        return objectName(input.get()) == objectName(GetThreadDesktop(GetCurrentThreadId()))
               && objectName(GetProcessWindowStation()) == L"WinSta0";
    } catch (...) { return false; }
}

bool sameUserAtAllowedIntegrity(HANDLE process, bool exact) {
    try {
        const auto own = token(GetCurrentProcess());
        const auto other = token(process);
        return tokenMatches(own.get(), other.get(), exact);
    } catch (...) { return false; }
}

bool sameUser(HANDLE process) {
    const auto own = token(GetCurrentProcess());
    const auto other = token(process);
    const auto ownUser = tokenInfo(own.get(), TokenUser);
    const auto otherUser = tokenInfo(other.get(), TokenUser);
    return EqualSid(reinterpret_cast<const TOKEN_USER*>(ownUser.data())->User.Sid,
                    reinterpret_cast<const TOKEN_USER*>(otherUser.data())->User.Sid) != FALSE;
}

void checkPipeClient(HANDLE pipe) {
    const auto own = token(GetCurrentProcess());
    require(ImpersonateNamedPipeClient(pipe) != FALSE, "AccessDenied", "cannot identify the connecting pipe token");
    HANDLE identity = nullptr;
    const BOOL opened = OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &identity);
    if (!RevertToSelf()) {
        TerminateProcess(GetCurrentProcess(), 98);
        std::abort();
    }
    Handle client(identity);
    require(opened && tokenMatches(own.get(), client.get(), true),
            "AccessDenied", "pipe token differs in user, logon session or integrity");
}

DWORD verifyAgentServer(const Scope& scope, HANDLE pipe) {
    ULONG session = 0, pid = 0;
    DWORD flags = 0;
    require(GetNamedPipeInfo(pipe, &flags, nullptr, nullptr, nullptr) && !(flags & PIPE_SERVER_END) &&
            GetNamedPipeServerSessionId(pipe, &session) && session == scope.session &&
            GetNamedPipeServerProcessId(pipe, &pid), "AccessDenied", "unexpected named pipe server session or direction");
    const Handle endpoint(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    wchar_t image[1024]{};
    DWORD length = ARRAYSIZE(image);
    require(endpoint && sameUserAtAllowedIntegrity(endpoint.get(), true) &&
            QueryFullProcessImageNameW(endpoint.get(), 0, image, &length) &&
            _wcsicmp(image, platform::sibling(L"AutomationAgent.exe").c_str()) == 0,
            "AccessDenied", "named pipe server is not the matching Agent installation");
    return pid;
}

std::string fileRead(const std::wstring& path, bool missingAllowed) {
    const auto opened = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (opened == INVALID_HANDLE_VALUE && missingAllowed && GetLastError() == ERROR_FILE_NOT_FOUND) return {};
    win(opened != INVALID_HANDLE_VALUE, "open JSON file");
    Handle file(opened);
    BY_HANDLE_FILE_INFORMATION info{};
    win(GetFileInformationByHandle(file.get(), &info) != FALSE, "read file attributes");
    require(!(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT), "Storage", "refusing reparse-point file");
    LARGE_INTEGER size{};
    win(GetFileSizeEx(file.get(), &size) != FALSE, "file size");
    require(size.QuadPart > 0 && size.QuadPart <= maxDocument, "Storage", "invalid JSON file size");
    std::string result(static_cast<size_t>(size.QuadPart), '\0');
    DWORD count = 0;
    win(ReadFile(file.get(), result.data(), static_cast<DWORD>(result.size()), &count, nullptr) != FALSE,
        "read JSON file");
    require(count == result.size(), "Storage", "incomplete JSON file read");
    return result;
}

void writeAtomic(const std::wstring& path, std::string_view data) {
    require(!data.empty() && data.size() <= maxDocument, "Storage", "invalid snapshot size");
    const auto temp = path + uniqueName() + L".tmp";
    const auto opened = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                    FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
    win(opened != INVALID_HANDLE_VALUE, "create temporary snapshot");
    Handle file(opened);
    try {
        DWORD written = 0;
        win(WriteFile(file.get(), data.data(), static_cast<DWORD>(data.size()), &written, nullptr)
                != FALSE && written == data.size(), "write snapshot");
        win(FlushFileBuffers(file.get()) != FALSE, "flush snapshot");
        file.reset();
        win(MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE,
            "replace snapshot");
    } catch (...) {
        file.reset();
        DeleteFileW(temp.c_str());
        throw;
    }
}

Pipe Pipe::listen(const std::wstring& name, const Scope& scope) {
    const auto sddl = L"D:P(A;;GA;;;" + scope.sid + L")";
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    win(ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
                                                               &descriptor, nullptr) != FALSE, "set pipe ACL");
    Local owner(descriptor);
    SECURITY_ATTRIBUTES security{sizeof(security), descriptor, FALSE};
    const auto opened = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED |
                                         FILE_FLAG_FIRST_PIPE_INSTANCE, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE |
                                         PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 65536, 65536, 1000, &security);
    win(opened != INVALID_HANDLE_VALUE, "create local named pipe");
    return Pipe(Handle(opened));
}

Pipe Pipe::open(const std::wstring& name, DWORD wait) {
    const auto end = deadline(wait);
    do {
        const auto opened = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                        FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION,
                                        nullptr);
        if (opened != INVALID_HANDLE_VALUE) return Pipe(Handle(opened));
        const auto error = GetLastError();
        if (error == ERROR_ACCESS_DENIED) throw Error("AccessDenied", "local pipe access denied");
        if (error != ERROR_PIPE_BUSY && error != ERROR_FILE_NOT_FOUND) {
            SetLastError(error);
            win(false, "open local named pipe");
        }
        Sleep(15);
    } while (millisecondsLeft(end));
    throw Error("AgentUnavailable", "local pipe did not become available");
}

void Pipe::accept(ULONGLONG end) {
    Operation io;
    const BOOL immediate = ConnectNamedPipe(get(), &io.io);
    io.settle(get(), immediate, end, nullptr);
}

void Pipe::transfer(void* buffer, DWORD size, bool writing, ULONGLONG end, HANDLE cancel, HANDLE targetProcess) {
    auto* data = static_cast<char*>(buffer);
    while (size) {
        if (cancel && WaitForSingleObject(cancel, 0) == WAIT_OBJECT_0)
            throw Error("Cancelled", "pipe request cancelled");
        if (targetProcess && WaitForSingleObject(targetProcess, 0) == WAIT_OBJECT_0)
            throw Error("WindowStale", "target process exited while Worker was active");
        require(millisecondsLeft(end) != 0, "TimedOut", "pipe transfer deadline");
        Operation io;
        DWORD immediateBytes = 0;
        const BOOL immediate = writing ? WriteFile(get(), data, size, &immediateBytes, &io.io)
                                       : ReadFile(get(), data, size, &immediateBytes, &io.io);
        const auto bytes = io.settle(get(), immediate, end, cancel, targetProcess);
        require(bytes > 0 && bytes <= size, "Disconnected", "short pipe transfer");
        size -= bytes;
        data += bytes;
    }
}

void Pipe::send(const Json& message, ULONGLONG end, HANDLE cancel) {
    auto data = message.dump();
    const auto length = static_cast<uint32_t>(data.size());
    std::array<unsigned char, 4> header{static_cast<unsigned char>(length >> 24),
        static_cast<unsigned char>(length >> 16), static_cast<unsigned char>(length >> 8),
        static_cast<unsigned char>(length)};
    transfer(header.data(), 4, true, end, cancel);
    transfer(data.data(), length, true, end, cancel);
}

Json Pipe::receive(ULONGLONG end, HANDLE cancel, HANDLE targetProcess) {
    std::array<unsigned char, 4> header{};
    transfer(header.data(), 4, false, end, cancel, targetProcess);
    uint32_t length = 0;
    for (const auto byte : header) length = (length << 8) | byte;
    require(length > 0 && length <= maxDocument, "Limit", "invalid framed message size");
    std::string data(length, '\0');
    transfer(data.data(), length, false, end, cancel, targetProcess);
    auto message = Json::parse(data);
    version(message);
    return message;
}

Json call(const Scope& scope, const Json& message, DWORD budget, bool delegateForeground) {
    const auto end = deadline(budget);
    auto channel = Pipe::open(scope.pipe(), budget);
    const DWORD server = verifyAgentServer(scope, channel.get());
    if (delegateForeground) {
        DWORD foreground = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &foreground);
        if (foreground == GetCurrentProcessId()) AllowSetForegroundWindow(server);
    }
    channel.send(message, end);
    auto reply = channel.receive(end);
    if (!reply.at("ok").boolean()) throw Rejected(reply.at("code").string(), reply.at("message").string());
    return reply.at("data");
}

} // namespace s1
