#pragma once

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

namespace s0 {

inline void check(bool ok, const char* detail) {
    if (!ok) throw std::runtime_error(detail);
}

inline void win(bool ok, const char* operation) {
    if (!ok) {
        const DWORD error = GetLastError();
        throw std::runtime_error(std::string(operation) + " Win32=" + std::to_string(error));
    }
}

inline void com(HRESULT result, const char* operation) {
    if (FAILED(result)) {
        throw std::runtime_error(std::string(operation) + " HRESULT=" + std::to_string(result));
    }
}

struct CloseHandleDeleter {
    void operator()(void* value) const noexcept { CloseHandle(value); }
};
using Handle = std::unique_ptr<void, CloseHandleDeleter>;

struct UnmapView {
    void operator()(void* value) const noexcept { UnmapViewOfFile(value); }
};

struct Skip : std::runtime_error { using std::runtime_error::runtime_error; };

inline ULONGLONG deadline(DWORD milliseconds) { return GetTickCount64() + milliseconds; }

template<class Predicate>
bool poll(DWORD milliseconds, Predicate test) {
    const auto end = deadline(milliseconds);
    do {
        if (test()) return true;
        Sleep(15);
    } while (GetTickCount64() < end);
    return false;
}

inline std::wstring executable() {
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    win(length != 0 && length < path.size(), "GetModuleFileNameW");
    path.resize(length);
    return path;
}

class Child {
public:
    Child(const std::wstring& path, const std::wstring& args) {
        std::wstring command = L"\"" + path + L"\" " + args;
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION info{};
        win(CreateProcessW(path.c_str(), command.data(), nullptr, nullptr, FALSE,
                           CREATE_SUSPENDED, nullptr, nullptr, &startup, &info) != FALSE,
            "CreateProcessW");
        process_.reset(info.hProcess);
        thread_.reset(info.hThread);
        pid_ = info.dwProcessId;
    }
    ~Child() {
        if (WaitForSingleObject(process_.get(), 0) == WAIT_TIMEOUT) {
            TerminateProcess(process_.get(), 99);
            WaitForSingleObject(process_.get(), 3000);
        }
    }
    Child(const Child&) = delete;
    Child& operator=(const Child&) = delete;

    DWORD pid() const { return pid_; }
    HANDLE get() const { return process_.get(); }
    void resume() { win(ResumeThread(thread_.get()) != DWORD(-1), "ResumeThread"); }
    DWORD exitCode(DWORD timeout = 3000) const {
        check(WaitForSingleObject(get(), timeout) == WAIT_OBJECT_0, "child did not exit");
        DWORD code = 0;
        win(GetExitCodeProcess(get(), &code) != FALSE, "GetExitCodeProcess");
        return code;
    }
    void terminate(DWORD code) {
        win(TerminateProcess(get(), code) != FALSE, "TerminateProcess");
    }

private:
    Handle process_;
    Handle thread_;
    DWORD pid_ = 0;
};

inline Handle killJob(const wchar_t* name = nullptr) {
    Handle job(CreateJobObjectW(nullptr, name));
    win(job != nullptr, "CreateJobObjectW");
    check(!name || GetLastError() != ERROR_ALREADY_EXISTS, "job identity already exists");
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    win(SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation,
                                &limits, sizeof(limits)) != FALSE, "set kill-on-close");
    return job;
}

inline UINT windowDpi(HWND window) {
    using GetDpi = UINT(WINAPI*)(HWND);
    // Win10 1607 and later. The manifest selects system awareness on Windows 7.
    const auto address = GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
    GetDpi getDpi = nullptr;
    static_assert(sizeof(getDpi) == sizeof(address));
    std::memcpy(&getDpi, &address, sizeof(getDpi));
    if (getDpi) return getDpi(window);
    const HDC dc = GetDC(window);
    if (!dc) return 0;
    const auto dpi = static_cast<UINT>(GetDeviceCaps(dc, LOGPIXELSX));
    ReleaseDC(window, dc);
    return dpi;
}

} // namespace s0
