#pragma once

#include "local.hpp"

#include <atomic>
#include <map>
#include <mutex>

namespace s1 {

struct Target {
    HWND hwnd = nullptr;
    DWORD pid = 0;
    int64_t created = 0;
    std::wstring image;
    std::wstring className;
    std::wstring title;
    bool visible = false;
    bool enabled = false;

    Json toJson() const;
    static Target fromJson(const Json& value);
};

Target readWindow(HWND window);
void checkTarget(const Target& expected, bool action);

class WindowRegistry {
public:
    WindowRegistry();
    ~WindowRegistry();
    WindowRegistry(const WindowRegistry&) = delete;
    WindowRegistry& operator=(const WindowRegistry&) = delete;
    Json list();
    Target resolve(const std::string& id);

private:
    struct Entry { std::string id; Target identity; };
    static void CALLBACK onWindow(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD);
    static BOOL CALLBACK collect(HWND, LPARAM);
    void listen();
    void append(HWND, Json::Array&);

    std::mutex mutex_;
    std::map<HWND, Entry> entries_;
    s0::Handle started_;
    s0::Handle thread_;
    DWORD threadId_ = 0;
    std::atomic_bool ready_{false};
    static thread_local WindowRegistry* registry_;
};

} // namespace s1
