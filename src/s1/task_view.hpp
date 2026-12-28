#pragma once

#include "local.hpp"
#include <functional>

namespace s1 {

namespace task_controls {
enum Id { refresh = 501, newer, older, cancel, rows, details, message };
inline constexpr wchar_t className[] = L"AutomationStudio.Tasks";
}

class TaskView {
public:
    using Reply = std::function<void(Json, std::string)>;
    using Send = std::function<void(Json, Reply)>;
    void open(HWND parent, Send send);
    bool dialog(MSG& message) const;
private:
    static LRESULT CALLBACK windowProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT receive(UINT, WPARAM, LPARAM);
    void list(const std::string& cursor);
    void query(bool cancel = false);
    void layout();
    void show(const std::wstring& message);
    HWND window_ = nullptr;
    HFONT font_ = nullptr;
    UINT fontDpi_ = 0;
    Send send_;
    Json::Array rows_;
    std::string cursor_, next_, selected_;
    bool listing_ = false, querying_ = false;
};

} // namespace s1
