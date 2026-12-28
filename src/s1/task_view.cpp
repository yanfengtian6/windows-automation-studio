#include "task_view.hpp"
#include "schema.hpp"

#include <algorithm>

namespace s1 {
namespace {

std::wstring display(const Json& record) {
    std::wstring value;
    for (const auto* key : {"id", "status", "business", "resource", "received", "started", "finished",
                            "progress", "code", "reason", "outputs", "verification", "groupEvidence", "actions"}) {
        const auto data = record.find(key);
        if (data) value += wide(key) + L"   " + wide(data->dump()) + L"\r\n\r\n";
    }
    return value;
}
using namespace task_controls;
}

void TaskView::open(HWND parent, Send send) {
    send_ = std::move(send);
    if (!window_) {
        WNDCLASSW wc{};
        wc.lpszClassName = className;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpfnWndProc = windowProc;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            throw Error("Studio", "cannot register task window");
        window_ = CreateWindowExW(WS_EX_CONTROLPARENT, className, L"任务队列与历史", WS_OVERLAPPEDWINDOW,
            CW_USEDEFAULT, CW_USEDEFAULT, 1050, 670, parent, nullptr, wc.hInstance, this);
        require(window_ != nullptr, "Studio", "cannot open task window");
    }
    ShowWindow(window_, SW_SHOW);
    SetForegroundWindow(window_);
    list("");
}

bool TaskView::dialog(MSG& messageValue) const {
    return window_ && IsWindowVisible(window_) && (messageValue.hwnd == window_ || IsChild(window_, messageValue.hwnd)) &&
           IsDialogMessageW(window_, &messageValue);
}

LRESULT CALLBACK TaskView::windowProc(HWND window, UINT id, WPARAM wp, LPARAM lp) {
    if (id == WM_NCCREATE) {
        auto view = static_cast<TaskView*>(reinterpret_cast<const CREATESTRUCTW*>(lp)->lpCreateParams);
        view->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(view));
    }
    if (const auto view = reinterpret_cast<TaskView*>(GetWindowLongPtrW(window, GWLP_USERDATA))) {
        try { return view->receive(id, wp, lp); }
        catch (const std::exception& error) {
            if (id == WM_CREATE) return -1;
            view->show(wide(error.what()));
            return 0;
        }
    }
    return DefWindowProcW(window, id, wp, lp);
}

LRESULT TaskView::receive(UINT id, WPARAM wp, LPARAM lp) {
    switch (id) {
    case WM_CREATE: {
        const auto add = [&](int item, const wchar_t* cls, const wchar_t* caption, DWORD style, DWORD ex = 0) {
            const auto control = CreateWindowExW(ex, cls, caption, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0,
                window_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(item)), GetModuleHandleW(nullptr), nullptr);
            require(control != nullptr, "Studio", "cannot create task view control");
        };
        add(refresh, L"BUTTON", L"刷新", BS_PUSHBUTTON | WS_TABSTOP);
        add(newer, L"BUTTON", L"首页", BS_PUSHBUTTON | WS_TABSTOP);
        add(older, L"BUTTON", L"下一页", BS_PUSHBUTTON | WS_TABSTOP);
        add(cancel, L"BUTTON", L"取消所选任务", BS_PUSHBUTTON | WS_TABSTOP);
        add(rows, L"LISTBOX", L"", LBS_NOTIFY | WS_VSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE);
        add(details, L"EDIT", L"", ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL | WS_TABSTOP,
            WS_EX_CLIENTEDGE);
        add(message, L"STATIC", L"", SS_LEFT);
        EnableWindow(GetDlgItem(window_, cancel), FALSE);
        SetTimer(window_, 1, 900, nullptr);
        layout();
        return 0;
    }
    case WM_TIMER:
        if (IsWindowVisible(window_)) {
            list(cursor_);
            query();
        }
        return 0;
    case WM_CLOSE: ShowWindow(window_, SW_HIDE); return 0;
    case WM_DESTROY:
        KillTimer(window_, 1);
        if (font_) DeleteObject(font_);
        return 0;
    case WM_SIZE: layout(); return 0;
    case 0x02E0: {
        const auto rect = reinterpret_cast<const RECT*>(lp);
        SetWindowPos(window_, nullptr, rect->left, rect->top, rect->right - rect->left, rect->bottom - rect->top,
            SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wp) == rows && HIWORD(wp) == LBN_SELCHANGE) {
            const auto index = SendMessageW(GetDlgItem(window_, rows), LB_GETCURSEL, 0, 0);
            if (index >= 0 && static_cast<size_t>(index) < rows_.size()) {
                selected_ = rows_.at(index).at("id").string();
                query();
            }
        } else if (HIWORD(wp) == BN_CLICKED) {
            switch (LOWORD(wp)) {
            case refresh: list(cursor_); break;
            case newer: list(""); break;
            case older: if (!next_.empty()) list(next_); break;
            case cancel: query(true); break;
            }
        }
        return 0;
    }
    return DefWindowProcW(window_, id, wp, lp);
}

void TaskView::layout() {
    if (!GetDlgItem(window_, message)) return;
    RECT bounds{};
    GetClientRect(window_, &bounds);
    const auto dpi = s0::windowDpi(window_);
    if (dpi != fontDpi_) {
        const auto font = CreateFontW(-MulDiv(14, dpi, 96), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
            L"Microsoft YaHei UI");
        if (font) {
            for (int control = refresh; control <= message; ++control)
                SendMessageW(GetDlgItem(window_, control), WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
            if (font_) DeleteObject(font_);
            font_ = font;
            fontDpi_ = dpi;
        }
    }
    const auto scaled = [dpi](int unit) { return MulDiv(unit, dpi, 96); };
    const auto width = static_cast<int>(bounds.right), height = static_cast<int>(bounds.bottom);
    const int left = width * 40 / 100, margin = scaled(12), top = scaled(53);
    for (int id = refresh; id <= cancel; ++id)
        MoveWindow(GetDlgItem(window_, id), margin + scaled((id - refresh) * 112), margin, scaled(106), scaled(29), TRUE);
    MoveWindow(GetDlgItem(window_, rows), margin, top, left, (std::max)(height - top - scaled(32), 1), TRUE);
    MoveWindow(GetDlgItem(window_, details), left + 2 * margin, top, (std::max)(width - left - 3 * margin, 1),
        (std::max)(height - top - scaled(32), 1), TRUE);
    MoveWindow(GetDlgItem(window_, message), margin, height - scaled(25), (std::max)(width - 2 * margin, 1), scaled(22), TRUE);
}

void TaskView::list(const std::string& cursor) {
    if (listing_) return;
    listing_ = true;
    send_(request("history", Json::object({{"cursor", cursor}, {"limit", 15}})), [this, cursor](Json data, std::string error) {
        listing_ = false;
        if (!error.empty()) { show(wide(error)); return; }
        cursor_ = cursor;
        next_ = data.at("next").string();
        auto page = data.at("live").items();
        for (const auto& row : data.at("items").items()) page.push_back(row);
        EnableWindow(GetDlgItem(window_, older), !next_.empty());
        show(L"当前页 " + std::to_wstring(page.size()) + L" 条");
        if (page == rows_) return;
        rows_ = std::move(page);
        const auto listBox = GetDlgItem(window_, rows);
        SendMessageW(listBox, LB_RESETCONTENT, 0, 0);
        int selectedIndex = -1;
        for (size_t index = 0; index < rows_.size(); ++index) {
            const auto& row = rows_[index];
            const auto& id = row.at("id").string();
            const auto label = wide(row.at("status").string() + "   " + id);
            SendMessageW(listBox, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
            if (selected_ == id) selectedIndex = static_cast<int>(index);
        }
        if (selectedIndex >= 0) SendMessageW(listBox, LB_SETCURSEL, selectedIndex, 0);
    });
}

void TaskView::query(bool cancelling) {
    if (selected_.empty() || (querying_ && !cancelling)) return;
    querying_ = true;
    const auto id = selected_;
    send_(request(cancelling ? "cancel" : "status", Json::object({{"id", id}})),
        [this, id, cancelling](Json data, std::string error) {
            querying_ = false;
            if (selected_ != id) return;
            if (!error.empty()) { show(wide(error)); return; }
            EnableWindow(GetDlgItem(window_, cancel), !terminal(data.at("status").string()));
            SetWindowTextW(GetDlgItem(window_, details), display(data).c_str());
            if (cancelling) list(cursor_);
        });
}

void TaskView::show(const std::wstring& status) { SetWindowTextW(GetDlgItem(window_, message), status.c_str()); }

} // namespace s1
