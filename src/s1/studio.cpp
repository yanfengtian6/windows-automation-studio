#include "local.hpp"
#include "schema.hpp"
#include "studio_ids.hpp"

#include <commctrl.h>

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

namespace s1 {
namespace {

using namespace s0;
using namespace studio_controls;

constexpr UINT completionMessage = WM_APP + 4;
constexpr UINT_PTR tickTimer = 1;
constexpr DWORD dpiChanged = 0x02E0;

using Completion = std::function<void(Json, std::string)>;

class Background {
public:
    void start(HWND window) {
        window_ = window;
        for (auto& thread : threads_) thread = std::thread([this] { loop(); });
    }
    ~Background() { stop(); }
    void stop() {
        {
            std::lock_guard guard(mutex_);
            stopped_ = true;
            queued_.clear();
        }
        ready_.notify_all();
        for (auto& thread : threads_) if (thread.joinable()) thread.join();
    }
    void post(std::function<Json()> job, Completion done) {
        {
            std::lock_guard guard(mutex_);
            require(!stopped_ && queued_.size() < 24, "Busy", "Studio request queue is full");
            queued_.push_back({std::move(job), std::move(done)});
        }
        ready_.notify_one();
    }
    void collect() {
        std::deque<std::function<void()>> completed;
        {
            std::lock_guard guard(mutex_);
            completed.swap(completed_);
        }
        for (auto& done : completed) done();
    }

private:
    void loop() {
        for (;;) {
            std::pair<std::function<Json()>, Completion> item;
            {
                std::unique_lock guard(mutex_);
                ready_.wait(guard, [&] { return stopped_ || !queued_.empty(); });
                if (stopped_) return;
                item = std::move(queued_.front());
                queued_.pop_front();
            }
            Json result;
            std::string error;
            try { result = item.first(); }
            catch (const std::exception& failure) { error = failure.what(); }
            {
                std::lock_guard guard(mutex_);
                if (stopped_) return;
                completed_.push_back([done = std::move(item.second), result = std::move(result),
                                      error = std::move(error)]() mutable {
                    done(std::move(result), std::move(error));
                });
                PostMessageW(window_, completionMessage, 0, 0);
            }
        }
    }

    HWND window_ = nullptr;
    std::mutex mutex_;
    std::condition_variable ready_;
    bool stopped_ = false;
    std::thread threads_[2];
    std::deque<std::pair<std::function<Json()>, Completion>> queued_;
    std::deque<std::function<void()>> completed_;
};

std::wstring controlText(HWND window) {
    const int length = GetWindowTextLengthW(window);
    require(length >= 0 && length <= 32768, "Limit", "Studio text field too long");
    std::wstring value(static_cast<size_t>(length) + 1, L'\0');
    value.resize(GetWindowTextW(window, value.data(), length + 1));
    return value;
}

std::wstring shown(const Json& value) {
    if (value.null()) return L"";
    try { return wide(value.string()); }
    catch (const Error&) { return wide(value.dump()); }
}

std::wstring field(const Json& node, const char* name) {
    const auto& value = node.at("properties").at(name);
    if (value.at("status").string() == "Available") return shown(value.at("value"));
    if (value.at("status").string() == "Error") return L"读取失败";
    return L"不可用";
}

std::wstring label(const Json& node) {
    auto name = field(node, "Name");
    if (name.empty() || name == L"不可用") name = field(node, "ClassName");
    const auto id = field(node, "AutomationId");
    if (!id.empty() && id != L"不可用") name += L" [" + id + L"]";
    return name;
}

LRESULT CALLBACK borderProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCHITTEST) return HTTRANSPARENT;
    if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (message == WM_ERASEBKGND) return 1;
    if (message == WM_PAINT) {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(window, &paint);
        const auto brush = CreateSolidBrush(RGB(235, 66, 55));
        if (brush) {
            FillRect(dc, &paint.rcPaint, brush);
            DeleteObject(brush);
        }
        EndPaint(window, &paint);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

class Border {
public:
    void show(const Json& node, HWND studio) {
        const auto& bounds = node.at("properties").at("BoundingRectangle");
        if (bounds.at("status").string() != "Available") { hide(); return; }
        const auto& xy = bounds.at("value").items();
        if (xy.size() != 4) { hide(); return; }
        const LONG x = static_cast<LONG>(xy[0].number()), y = static_cast<LONG>(xy[1].number());
        const LONG width = static_cast<LONG>(xy[2].number()) - x, height = static_cast<LONG>(xy[3].number()) - y;
        if (width < 4 || height < 4 || width > 32768 || height > 32768) { hide(); return; }
        if (!window_) {
            window_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                borderClass, L"", WS_POPUP, x, y, width, height, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
            win(window_ != nullptr, "create outline");
            SetLayeredWindowAttributes(window_, 0, 235, LWA_ALPHA);
        }
        const int size = std::min({MulDiv(3, windowDpi(studio), 96), static_cast<int>(width / 2),
                                    static_cast<int>(height / 2)});
        const auto outer = CreateRectRgn(0, 0, width, height);
        const auto inner = CreateRectRgn(size, size, width - size, height - size);
        if (!outer || !inner) {
            if (outer) DeleteObject(outer);
            if (inner) DeleteObject(inner);
            hide();
            return;
        }
        CombineRgn(outer, outer, inner, RGN_DIFF);
        DeleteObject(inner);
        if (!SetWindowRgn(window_, outer, TRUE)) DeleteObject(outer);
        SetWindowPos(window_, HWND_TOPMOST, x, y, width, height, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
    void hide() { if (window_) ShowWindow(window_, SW_HIDE); }
    ~Border() { if (window_) DestroyWindow(window_); }

private:
    HWND window_ = nullptr;
};

struct Node {
    Json route = Json::array();
    Json path = Json::array();
    int loaded = 0;
    bool loading = false;
    bool more = false;
};

class Studio {
public:
    Studio(Scope scope, std::wstring resources) : scope_(std::move(scope)), resourcesPath_(std::move(resources)) {}

    LRESULT handle(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        switch (message) {
        case WM_CREATE:
            window_ = window;
            create();
            return 0;
        case WM_SIZE: layout(); return 0;
        case WM_GETMINMAXINFO: {
            auto data = reinterpret_cast<MINMAXINFO*>(lparam);
            const auto dpi = windowDpi(window);
            data->ptMinTrackSize = {MulDiv(1020, dpi, 96), MulDiv(610, dpi, 96)};
            return 0;
        }
        case dpiChanged: {
            const auto rect = reinterpret_cast<const RECT*>(lparam);
            SetWindowPos(window, nullptr, rect->left, rect->top, rect->right - rect->left,
                         rect->bottom - rect->top, SWP_NOACTIVATE | SWP_NOZORDER);
            font();
            layout();
            return 0;
        }
        case WM_COMMAND: command(LOWORD(wparam), HIWORD(wparam)); return 0;
        case WM_NOTIFY: notify(*reinterpret_cast<const NMHDR*>(lparam)); return 0;
        case WM_HOTKEY:
            if (wparam == confirmPick) finishPick(true);
            else if (wparam == escapePick) finishPick(false);
            return 0;
        case WM_KEYDOWN:
            if (wparam == VK_ESCAPE && !lease_.empty()) { finishPick(false); return 0; }
            break;
        case WM_TIMER:
            if (wparam == tickTimer) tick();
            return 0;
        case completionMessage: background_.collect(); return 0;
        case WM_DESTROY:
            KillTimer(window_, tickTimer);
            UnregisterHotKey(window_, confirmPick);
            UnregisterHotKey(window_, escapePick);
            outline_.hide();
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(window, message, wparam, lparam);
    }

    ~Studio() {
        background_.stop();
        if (font_) DeleteObject(font_);
    }

private:
    HWND h(int id) const { return controls_.at(id); }
    void add(int id, const wchar_t* kind, const wchar_t* text, DWORD style, DWORD ex = 0) {
        auto control = CreateWindowExW(ex, kind, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, window_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
        win(control != nullptr, "create Studio control");
        controls_[id] = control;
    }
    void set(int id, const std::wstring& text) { SetWindowTextW(h(id), text.c_str()); }
    void log(const std::wstring& line) {
        log_.append(line).append(L"\r\n");
        if (log_.size() > 12000) log_.erase(0, log_.size() - 10000);
        set(logBox, log_);
        SendMessageW(h(logBox), EM_SETSEL, static_cast<WPARAM>(-1), static_cast<LPARAM>(-1));
        SendMessageW(h(logBox), EM_SCROLLCARET, 0, 0);
    }
    void button(int id, const wchar_t* text) { add(id, L"BUTTON", text, BS_PUSHBUTTON | WS_TABSTOP); }
    void combo(int id) { add(id, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP); }
    void edit(int id, const wchar_t* hint, DWORD style = ES_AUTOHSCROLL) {
        add(id, L"EDIT", L"", style | WS_TABSTOP, WS_EX_CLIENTEDGE);
        SendMessageW(h(id), EM_SETLIMITTEXT, style & ES_MULTILINE ? 32000 : 1024, 0);
        if (hint && !(style & ES_MULTILINE)) SendMessageW(h(id), EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(hint));
    }
    void comboAdd(int id, const std::wstring& text) {
        SendMessageW(h(id), CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
    }
    void setCombo(int id, int index) { SendMessageW(h(id), CB_SETCURSEL, index, 0); }
    std::wstring comboText(int id) {
        const auto index = SendMessageW(h(id), CB_GETCURSEL, 0, 0);
        if (index == CB_ERR) return {};
        const auto length = SendMessageW(h(id), CB_GETLBTEXTLEN, index, 0);
        if (length == CB_ERR) return {};
        std::wstring text(static_cast<size_t>(length) + 1, L'\0');
        SendMessageW(h(id), CB_GETLBTEXT, index, reinterpret_cast<LPARAM>(text.data()));
        text.resize(static_cast<size_t>(length));
        return text;
    }
    void create() {
        button(refresh, L"刷新窗口");
        button(pick, L"拾取控件");
        button(highlight, L"高亮控件");
        button(save, L"保存元素");
        button(stop, L"停止任务");
        add(header, L"STATIC", L"Agent 正在连接", SS_LEFT);
        edit(windowSearch, L"按进程、PID、标题或类名筛选");
        add(enabledOnly, L"BUTTON", L"仅启用", BS_AUTOCHECKBOX | WS_TABSTOP);
        add(windows, L"LISTBOX", L"", WS_VSCROLL | WS_HSCROLL | LBS_NOTIFY | WS_TABSTOP, WS_EX_CLIENTEDGE);
        SendMessageW(h(windows), LB_SETHORIZONTALEXTENT, 1400, 0);
        edit(searchText, L"搜索控件名称或 ID");
        button(searchTree, L"搜索");
        button(more, L"更多");
        add(treeId, WC_TREEVIEWW, L"", TVS_HASBUTTONS | TVS_LINESATROOT | TVS_HASLINES |
            TVS_SHOWSELALWAYS | WS_TABSTOP, WS_EX_CLIENTEDGE);
        edit(details, nullptr, ES_MULTILINE | ES_READONLY | WS_VSCROLL | ES_AUTOVSCROLL);
        button(refreshElement, L"刷新属性");
        edit(resourceName, L"元素名称");
        combo(resourceList);
        button(verifyRule, L"验证规则");
        button(removeResource, L"删除");
        edit(ruleBox, nullptr, ES_MULTILINE | ES_WANTRETURN | WS_VSCROLL | ES_AUTOVSCROLL);
        combo(actionId);
        for (const auto name : {L"SetValue", L"Invoke", L"Click", L"DoubleClick", L"GetValue", L"Select",
                                L"Toggle", L"SendKeys", L"ActivateWindow", L"ReadProperty"}) comboAdd(actionId, name);
        setCombo(actionId, 0);
        edit(valueId, L"参数 / 要读取的属性名");
        combo(applyResource);
        combo(verifyResource);
        edit(expectedValue, L"预期生效值 (Value)");
        add(activateFirst, L"BUTTON", L"先激活目标窗口", BS_AUTOCHECKBOX | WS_TABSTOP);
        button(run, L"提交任务");
        add(footer, L"STATIC", L"日志与执行结果", SS_LEFT);
        edit(logBox, nullptr, ES_MULTILINE | ES_READONLY | WS_VSCROLL | ES_AUTOVSCROLL);
        font();
        try {
            const auto data = fileRead(resourcesPath_, true);
            if (!data.empty()) {
                const auto loaded = Json::parse(data);
                version(loaded);
                require(loaded.at("elements").fields().size() <= 128, "Limit", "too many saved elements");
                for (const auto& [name, rule] : loaded.at("elements").fields()) {
                    validateRule(rule);
                    resources_.emplace(name, rule);
                }
            }
        } catch (const std::exception& error) { log(L"读取元素资源失败  " + wide(error.what())); }
        populateResources();
        updateActions();
        background_.start(window_);
        SetTimer(window_, tickTimer, 240, nullptr);
        const auto scope = scope_;
        background_.post([scope] {
            try { return call(scope, request("ping"), 250); }
            catch (const Error& error) { if (error.code != "AgentUnavailable") throw; }
            platform::create(platform::sibling(L"AutomationAgent.exe"), L"", CREATE_NO_WINDOW);
            return call(scope, request("ping"), 3200);
        }, [this](Json data, const std::string& error) {
            if (!error.empty()) { log(L"Agent 连接失败  " + wide(error)); return; }
            agentState(data);
            listWindows();
        });
    }
    void font() {
        const auto dpi = windowDpi(window_);
        const auto font = CreateFontW(-MulDiv(14, dpi, 96), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
            L"Microsoft YaHei UI");
        if (!font) return;
        for (const auto& [id, control] : controls_) SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        if (font_) DeleteObject(font_);
        font_ = font;
    }
    void layout() {
        if (controls_.size() < 26) return;
        RECT area{};
        GetClientRect(window_, &area);
        const auto dpi = windowDpi(window_);
        const int w = MulDiv(area.right, 96, dpi), height = MulDiv(area.bottom, 96, dpi);
        if (w < 200 || height < 200) return;
        const auto put = [&](int id, int x, int y, int width, int size) {
            MoveWindow(h(id), MulDiv(x, dpi, 96), MulDiv(y, dpi, 96), MulDiv(std::max(width, 1), dpi, 96),
                       MulDiv(std::max(size, 1), dpi, 96), TRUE);
        };
        const int left = w * 43 / 100, x = left + 20, right = w - x - 12;
        const int bottom = height - 138, detailHeight = std::max(95, bottom - 235);
        for (int i = 0; i < 5; ++i) put(refresh + i, 12 + i * 106, 10, 98, 29);
        put(header, 551, 14, w - 565, 24);
        put(windowSearch, 12, 48, left - 82, 25); put(enabledOnly, left - 62, 48, 73, 25);
        put(windows, 12, 80, left, 122);
        put(searchText, 12, 210, left - 129, 25); put(searchTree, left - 111, 210, 62, 25);
        put(more, left - 44, 210, 56, 25);
        put(treeId, 12, 244, left, bottom - 251);
        put(details, x, 48, right, detailHeight);
        const int row = 54 + detailHeight;
        put(refreshElement, x, row, 87, 25);
        put(resourceName, x + 92, row, right * 24 / 100, 25);
        put(resourceList, x + 98 + right * 24 / 100, row, right * 25 / 100, 185);
        put(verifyRule, x + right - 139, row, 82, 25); put(removeResource, x + right - 52, row, 52, 25);
        put(ruleBox, x, row + 31, right, 51);
        put(actionId, x, row + 87, 124, 225); put(valueId, x + 130, row + 87, right - 130, 25);
        const int third = (right - 12) / 3;
        put(applyResource, x, row + 117, third, 200); put(verifyResource, x + third + 6, row + 117, third, 200);
        put(expectedValue, x + third * 2 + 12, row + 117, third, 25); put(run, x + right - 98, row + 146, 98, 28);
        put(activateFirst, x, row + 146, 170, 28);
        put(footer, 12, bottom + 5, w - 24, 23);
        put(logBox, 12, bottom + 30, w - 24, height - bottom - 40);
    }
    void rpc(Json requestData, Completion done, bool delegateForeground = false) {
        const auto scope = scope_;
        background_.post([scope, requestData = std::move(requestData), delegateForeground] {
            return call(scope, requestData, 2000, delegateForeground);
        }, std::move(done));
    }
    void agentState(const Json& status) {
        set(header, L"Agent 已连接   ·   " + shown(status.at("status")) + (status.at("quarantined").boolean()
            ? L"   ·   桌面资源已隔离" : L""));
    }
    void listWindows() {
        rpc(request("windows"), [this](Json result, const std::string& error) {
            if (!error.empty()) { log(L"窗口刷新失败  " + wide(error)); return; }
            rows_ = std::move(result);
            filterWindows();
        });
    }
    void filterWindows() {
        SendMessageW(h(windows), LB_RESETCONTENT, 0, 0);
        windowIds_.clear();
        auto filter = controlText(h(windowSearch));
        if (!filter.empty()) CharLowerBuffW(filter.data(), static_cast<DWORD>(filter.size()));
        const bool enabled = SendMessageW(h(enabledOnly), BM_GETCHECK, 0, 0) == BST_CHECKED;
        for (const auto& entry : rows_.items()) {
            if (enabled && !entry.at("enabled").boolean()) continue;
            const auto row = shown(entry.at("process")) + L" · " + shown(entry.at("pid")) + L" · " +
                shown(entry.at("title")) + L" [" + shown(entry.at("class")) + L"] " +
                (entry.at("visible").boolean() ? L"可见 " : L"隐藏 ") +
                (entry.at("enabled").boolean() ? L"启用" : L"禁用");
            auto lower = row;
            CharLowerBuffW(lower.data(), static_cast<DWORD>(lower.size()));
            if (lower.find(filter) == std::wstring::npos) continue;
            const auto index = SendMessageW(h(windows), LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(row.c_str()));
            if (index < 0) continue;
            windowIds_.push_back(entry.at("id").string());
            if (windowIds_.back() == target_) SendMessageW(h(windows), LB_SETCURSEL, index, 0);
        }
    }
    void inspect(std::string mode, Json options, Completion done) {
        require(!target_.empty(), "NoTarget", "select a target window");
        options["target"] = target_;
        options["mode"] = std::move(mode);
        auto args = Json::object({{"plan", std::move(options)}});
        if (!lease_.empty()) args["lease"] = lease_;
        const auto scope = scope_;
        const auto revision = revision_;
        background_.post([scope, args = std::move(args)] {
            const auto start = call(scope, request("inspect", args));
            const auto id = start.at("id").string();
            Json record;
            require(poll(4300, [&] {
                record = call(scope, request("status", Json::object({{"id", id}})), 950);
                return terminal(record.at("status").string());
            }), "TimedOut", "inspection status deadline");
            require(record.at("status").string() == "Succeeded", "InspectionFailed", record.at("reason").string().c_str());
            return record.at("data");
        }, [this, revision, done = std::move(done)](Json data, std::string error) {
            if (revision == revision_) done(std::move(data), std::move(error));
        });
    }
    HTREEITEM insert(HTREEITEM parent, const std::wstring& text, Node data, bool expandable) {
        TVINSERTSTRUCTW item{};
        item.hParent = parent;
        item.hInsertAfter = TVI_LAST;
        item.item.mask = TVIF_TEXT | TVIF_CHILDREN;
        item.item.pszText = const_cast<wchar_t*>(text.c_str());
        item.item.cChildren = expandable ? 1 : 0;
        auto reference = TreeView_InsertItem(h(treeId), &item);
        if (reference) nodes_.emplace(reference, std::move(data));
        return reference;
    }
    void selectTarget() {
        const auto index = SendMessageW(h(windows), LB_GETCURSEL, 0, 0);
        if (index < 0 || static_cast<size_t>(index) >= windowIds_.size()) return;
        finishPick(false);
        stopOutline();
        target_ = windowIds_[index];
        ++revision_;
        picking_ = false;
        path_ = Json::array();
        updateActions();
        resetTree(L"目标控件");
        children(root_);
    }
    void resetTree(const wchar_t* text) {
        TreeView_DeleteAllItems(h(treeId));
        nodes_.clear();
        root_ = insert(TVI_ROOT, text, {}, true);
    }
    void children(HTREEITEM item) {
        auto found = nodes_.find(item);
        if (found == nodes_.end() || found->second.loading || (found->second.loaded && !found->second.more)) return;
        auto& node = found->second;
        node.loading = true;
        inspect("tree", Json::object({{"route", node.route}, {"offset", node.loaded}}),
            [this, item](Json data, const std::string& error) {
                const auto current = nodes_.find(item);
                if (current == nodes_.end()) return;
                auto& parentNode = current->second;
                parentNode.loading = false;
                if (!error.empty()) { log(L"读取控件树失败  " + wide(error)); return; }
                for (const auto& descriptor : data.at("nodes").items()) {
                    Node child{parentNode.route, parentNode.path};
                    child.route.items().push_back(descriptor.at("key"));
                    child.path.items().push_back(descriptor);
                    bool displayed = false;
                    for (auto existing = TreeView_GetChild(h(treeId), item); existing;
                         existing = TreeView_GetNextSibling(h(treeId), existing)) {
                        if (nodes_.at(existing).route == child.route) { displayed = true; break; }
                    }
                    if (!displayed) insert(item, label(descriptor), std::move(child), descriptor.at("expandable").boolean());
                    ++parentNode.loaded;
                }
                parentNode.more = data.at("more").boolean() && parentNode.loaded <= 512;
                if (parentNode.loaded) TreeView_Expand(h(treeId), item, TVE_EXPAND);
                else {
                    TVITEMW update{};
                    update.hItem = item;
                    update.mask = TVIF_CHILDREN;
                    TreeView_SetItem(h(treeId), &update);
                }
            });
    }
    Json defaultRule(const Json& path) const {
        Json::Array predicates;
        for (const auto& item : path.items()) predicates.push_back(item.at("selector"));
        return Json::object({{"v", 1}, {"candidates", Json::array({Json(std::move(predicates))})}});
    }
    void showPath(const Json& path, bool updateEditor = true) {
        if (path.items().empty()) return;
        path_ = path;
        route_ = Json::array();
        for (const auto& item : path.items()) route_.items().push_back(item.at("key"));
        const auto& item = path.items().back();
        std::wstring summary;
        for (const auto* name : {"Name", "AutomationId", "ControlType", "ClassName", "ProcessId",
                                 "BoundingRectangle", "IsEnabled", "IsOffscreen", "Value", "Patterns"}) {
            summary += wide(name) + L"  " + field(item, name);
            if (std::string_view(name) == "ControlType") summary += L"  " + field(item, "LocalizedControlType");
            summary += L"\r\n";
        }
        set(details, summary);
        if (updateEditor) {
            set(ruleBox, wide(defaultRule(path).dump()));
            set(resourceName, label(item));
        }
        updateActions();
    }
    void insertPath(const Json& path, bool select) {
        Node node;
        auto parent = root_;
        for (const auto& descriptor : path.items()) {
            node.route.items().push_back(descriptor.at("key"));
            node.path.items().push_back(descriptor);
            HTREEITEM found = nullptr;
            for (auto child = TreeView_GetChild(h(treeId), parent); child;
                 child = TreeView_GetNextSibling(h(treeId), child)) {
                if (nodes_.at(child).route == node.route) { found = child; break; }
            }
            if (!found) found = insert(parent, label(descriptor), node, descriptor.at("expandable").boolean());
            parent = found;
        }
        if (select && parent) {
            TreeView_SelectItem(h(treeId), parent);
            TreeView_EnsureVisible(h(treeId), parent);
            showPath(path);
        }
    }
    void notify(const NMHDR& message) {
        if (message.idFrom != treeId) return;
        if (message.code != TVN_ITEMEXPANDINGW && message.code != TVN_SELCHANGEDW) return;
        const auto& change = reinterpret_cast<const NMTREEVIEWW&>(message);
        if (message.code == TVN_ITEMEXPANDINGW && change.action == TVE_EXPAND) {
            const auto found = nodes_.find(change.itemNew.hItem);
            if (found != nodes_.end() && !found->second.loaded) children(change.itemNew.hItem);
        }
        if (message.code == TVN_SELCHANGEDW) {
            stopOutline();
            const auto found = nodes_.find(change.itemNew.hItem);
            if (found != nodes_.end()) showPath(found->second.path);
        }
    }
    void populateResources() {
        for (auto id : {resourceList, applyResource, verifyResource}) SendMessageW(h(id), CB_RESETCONTENT, 0, 0);
        comboAdd(resourceList, L"已保存元素");
        comboAdd(applyResource, L"可选 Apply 元素");
        comboAdd(verifyResource, L"独立验证元素");
        for (const auto& [name, rule] : resources_)
            for (auto id : {resourceList, applyResource, verifyResource}) comboAdd(id, wide(name));
        for (auto id : {resourceList, applyResource, verifyResource}) setCombo(id, 0);
    }
    void editResource(bool deleting) {
        auto updated = resources_;
        if (deleting) {
            require(SendMessageW(h(resourceList), CB_GETCURSEL, 0, 0) > 0, "NoResource", "choose an element to delete");
            updated.erase(utf8(comboText(resourceList)));
        } else {
            const auto name = utf8(controlText(h(resourceName)));
            require(!name.empty() && name.size() <= 256, "InvalidField", "enter an element name");
            auto rule = Json::parse(utf8(controlText(h(ruleBox))));
            validateRule(rule);
            updated[name] = std::move(rule);
            require(updated.size() <= 128, "Limit", "element library limit reached");
        }
        writeAtomic(resourcesPath_, Json::object({{"v", 1}, {"elements", Json(updated)}}).dump());
        resources_ = std::move(updated);
        populateResources();
        log(deleting ? L"已删除元素资源" : L"已保存元素定位规则");
    }
    void updateActions() {
        if (controls_.find(run) == controls_.end()) return;
        const auto action = utf8(comboText(actionId));
        bool supported = action == "ActivateWindow" && !target_.empty();
        if (!path_.items().empty()) {
            const auto& node = path_.items().back();
            const auto modes = node.at("properties").at("Patterns").at("value");
            const auto has = [&](const char* mode) {
                if (modes.null()) return false;
                return std::find(modes.items().begin(), modes.items().end(), Json(mode)) != modes.items().end();
            };
            const auto& enabled = node.at("properties").at("IsEnabled").at("value");
            const auto native = field(node, "ClassName");
            if (action == "GetValue") supported = has("Value") || native == L"Edit";
            if (action == "ReadProperty") supported = true;
            if (!enabled.null() && enabled.boolean()) {
                if (action == "SetValue") supported = node.at("writable").boolean();
                if (action == "Invoke") supported = has("Invoke") || has("LegacyIAccessible") || native == L"Button";
                if (action == "Click" || action == "DoubleClick") supported =
                    node.at("properties").at("BoundingRectangle").at("status").string() == "Available";
                if (action == "SendKeys") supported = has("Value") || has("Text") || native == L"Edit";
                if (action == "Select") supported = has("SelectionItem");
                if (action == "Toggle") supported = has("Toggle");
            }
        }
        EnableWindow(h(run), supported && activeTask_.empty() && lease_.empty() && !submitting_);
        EnableWindow(h(stop), !activeTask_.empty());
        EnableWindow(h(activateFirst), action == "Click" || action == "DoubleClick" || action == "SendKeys");
    }
    void submit() {
        require(!target_.empty() && activeTask_.empty() && !submitting_, "Busy", "select a target and wait for active task");
        stopOutline();
        const auto action = utf8(comboText(actionId));
        auto step = Json::object({{"action", action}});
        if (action != "ActivateWindow") {
            step["rule"] = Json::parse(utf8(controlText(h(ruleBox))));
            validateRule(step.at("rule"));
        }
        if (action == "ReadProperty") {
            auto property = utf8(controlText(h(valueId)));
            step["property"] = property.empty() ? "Value" : std::move(property);
        } else if (action == "SetValue" || action == "SendKeys") step["value"] = utf8(controlText(h(valueId)));
        auto steps = Json::array({step});
        const bool activate = (action == "Click" || action == "DoubleClick" || action == "SendKeys") &&
            SendMessageW(h(activateFirst), BM_GETCHECK, 0, 0) == BST_CHECKED;
        if (activate) steps.items().insert(steps.items().begin(), Json::object({{"action", "ActivateWindow"}}));
        if (action == "SetValue" && SendMessageW(h(applyResource), CB_GETCURSEL, 0, 0) > 0)
            steps.items().push_back(Json::object({{"action", "Invoke"}, {"rule", resources_.at(utf8(comboText(applyResource)))}}));
        auto plan = Json::object({{"target", target_}, {"steps", std::move(steps)}, {"timeoutMs", 8000}});
        if (SendMessageW(h(verifyResource), CB_GETCURSEL, 0, 0) > 0) {
            plan["verify"] = Json::object({{"rule", resources_.at(utf8(comboText(verifyResource)))}, {"property", "Value"},
                {"expected", utf8(controlText(h(expectedValue)))}, {"waitMs", 2000}});
        }
        validateTask(plan);
        const auto id = utf8(uniqueName());
        submitting_ = true;
        updateActions();
        rpc(request("submit", Json::object({{"id", id}, {"plan", std::move(plan)}})),
            [this, id](Json result, const std::string& error) {
                if (!error.empty()) {
                    log(L"提交响应缺失或被拒绝  " + wide(error) + L"  任务 " + wide(id));
                    // Query by the original identifier; never submit the action again.
                    rpc(request("status", Json::object({{"id", id}})), [this, id](Json status, const std::string& failure) {
                        submitting_ = false;
                        if (failure.empty()) { activeTask_ = id; taskState(status); }
                        updateActions();
                    });
                } else {
                    submitting_ = false;
                    activeTask_ = id;
                    taskState(result);
                }
                updateActions();
            }, activate || action == "ActivateWindow");
    }
    void taskState(const Json& record) {
        const auto state = record.at("status").string();
        const auto id = record.at("id").string();
        const auto label = state + " · " + id;
        if (label != lastState_) log(L"任务 " + wide(label));
        lastState_ = label;
        set(header, L"Agent 已连接   ·   Worker " +
            (record.find("workerPid") ? shown(record.at("workerPid")) : L"准备") + L"   ·   " + wide(state));
        if (terminal(state)) {
            log(L"业务 " + shown(record.at("business")) + L"   资源 " + shown(record.at("resource")));
            for (const auto& result : record.at("actions").items())
                log(L"动作 " + wide(result.dump()));
            if (const auto reason = record.find("reason"); reason && !reason->string().empty())
                log(L"结果 " + wide(reason->string()));
            log(L"验证 " + wide(record.at("verification").dump()));
            activeTask_.clear();
            updateActions();
        }
    }
    void startPick() {
        if (!lease_.empty()) { finishPick(true); return; }
        require(!target_.empty(), "NoTarget", "select a target window");
        stopOutline();
        const auto revision = revision_;
        rpc(request("begin-pick", Json::object({{"target", target_}})), [this, revision](Json data, const std::string& error) {
            if (!error.empty()) { log(L"无法进入拾取  " + wide(error)); return; }
            lease_ = data.at("lease").string();
            if (revision != revision_) { finishPick(false); return; }
            picked_ = Json::array();
            const bool hotkey = RegisterHotKey(window_, confirmPick, MOD_NOREPEAT, VK_F8) != FALSE;
            RegisterHotKey(window_, escapePick, MOD_NOREPEAT, VK_ESCAPE);
            set(pick, L"结束拾取");
            log(hotkey ? L"将光标移到目标控件，F8 确认，Esc 退出。" :
                         L"F8 不可用。使用顶部“结束拾取”确认当前预览。");
            updateActions();
        });
    }
    void finishPick(bool confirm) {
        if (lease_.empty()) return;
        const auto lease = std::exchange(lease_, {});
        UnregisterHotKey(window_, confirmPick);
        UnregisterHotKey(window_, escapePick);
        set(pick, L"拾取控件");
        outline_.hide();
        if (confirm && !picked_.items().empty()) insertPath(picked_, true);
        picked_ = Json::array();
        rpc(request("end-pick", Json::object({{"lease", lease}})), [](Json, std::string) {});
        updateActions();
    }
    void stopOutline() {
        showUntil_ = 0;
        highlighting_ = false;
        outline_.hide();
    }
    void tick() {
        if (!lease_.empty() && !picking_) {
            picking_ = true;
            const auto lease = lease_;
            inspect("pick", Json::object(), [this, lease](Json data, const std::string& error) {
                picking_ = false;
                if (lease_ != lease) return;
                if (!error.empty()) {
                    outline_.hide();
                    picked_ = Json::array();
                    if (error.find("expired") != std::string::npos || error.find("deadline") != std::string::npos ||
                        error.find("target process") != std::string::npos || error.find("target window") != std::string::npos)
                        finishPick(false);
                    return;
                }
                picked_ = data.at("trail");
                const auto& element = picked_.items().back();
                set(header, L"拾取预览   ·   " + label(element) + L"   ·   F8 确认");
                outline_.show(element, window_);
            });
        } else if (showUntil_) {
            if (GetTickCount64() >= showUntil_) stopOutline();
            else if (!highlighting_) {
                highlighting_ = true;
                const auto shownRoute = route_;
                inspect("ref", Json::object({{"route", route_}}),
                    [this, shownRoute](Json data, const std::string& error) {
                        highlighting_ = false;
                        if (!showUntil_ || shownRoute != route_) return;
                        if (!error.empty() || data.at("trail").items().empty()) stopOutline();
                        else outline_.show(data.at("trail").items().back(), window_);
                    });
            }
        }
        if (!activeTask_.empty() && !statusPending_) {
            statusPending_ = true;
            const auto id = activeTask_;
            rpc(request("status", Json::object({{"id", id}})), [this, id](Json data, const std::string& error) {
                statusPending_ = false;
                if (id != activeTask_) return;
                if (error.empty()) taskState(data);
                else set(header, L"Agent 状态不可用   ·   保留任务 ID");
            });
        }
    }
    void command(int id, int event) {
        if (controls_.find(footer) == controls_.end() || controls_.find(logBox) == controls_.end()) return;
        if (id == windows && event == LBN_SELCHANGE) selectTarget();
        else if ((id == windowSearch && event == EN_CHANGE) || id == enabledOnly) filterWindows();
        else if (id == actionId && event == CBN_SELCHANGE) updateActions();
        else if (id == resourceList && event == CBN_SELCHANGE && SendMessageW(h(resourceList), CB_GETCURSEL, 0, 0) > 0) {
            const auto name = comboText(resourceList);
            const auto rule = resources_.at(utf8(name));
            set(resourceName, name);
            set(ruleBox, wide(rule.dump()));
            path_ = Json::array();
            updateActions();
            if (!target_.empty()) {
                inspect("locate", Json::object({{"rule", rule}}), [this, name](Json data, const std::string& error) {
                    if (controlText(h(resourceName)) != name) return;
                    if (error.empty()) showPath(data.at("trail"), false);
                    else log(L"已保存规则无法定位  " + wide(error));
                });
            }
        } else if (event == BN_CLICKED) {
            switch (id) {
            case refresh: listWindows(); break;
            case pick: if (!lease_.empty()) finishPick(true); else startPick(); break;
            case highlight:
                if (showUntil_) stopOutline();
                else if (!path_.items().empty() && lease_.empty()) showUntil_ = deadline(3500);
                break;
            case save: editResource(false); break;
            case removeResource: editResource(true); break;
            case more: children(TreeView_GetSelection(h(treeId)) ? TreeView_GetSelection(h(treeId)) : root_); break;
            case refreshElement:
                if (!path_.items().empty())
                    inspect("ref", Json::object({{"route", route_}}), [this](Json data, const std::string& error) {
                        if (error.empty()) showPath(data.at("trail"), false);
                        else log(wide(error));
                    });
                break;
            case verifyRule: {
                auto rule = Json::parse(utf8(controlText(h(ruleBox))));
                validateRule(rule);
                inspect("locate", Json::object({{"rule", std::move(rule)}}), [this](Json data, const std::string& error) {
                    if (error.empty()) { insertPath(data.at("trail"), true); log(L"定位规则匹配到唯一控件"); }
                    else log(L"定位验证失败  " + wide(error));
                });
                break;
            }
            case searchTree:
                inspect("search", Json::object({{"term", utf8(controlText(h(searchText)))}}), [this](Json data, const std::string& error) {
                    if (!error.empty()) { log(L"搜索失败  " + wide(error)); return; }
                    const auto& hits = data.at("matches").items();
                    if (hits.empty()) { log(L"当前搜索范围无匹配"); return; }
                    for (const auto& hit : hits) insertPath(hit, false);
                    insertPath(hits.front(), true);
                    log(L"搜索匹配 " + std::to_wstring(hits.size()) + (data.at("truncated").boolean() ? L" 项，已达范围上限" : L" 项"));
                });
                break;
            case run: submit(); break;
            case stop:
                if (!activeTask_.empty()) {
                    const auto task = activeTask_;
                    rpc(request("cancel", Json::object({{"id", task}})),
                        [this, task](Json data, const std::string& error) {
                            if (task != activeTask_) return;
                            if (error.empty()) taskState(data);
                            else log(wide(error));
                        });
                }
                break;
            }
        }
    }

    Scope scope_;
    std::wstring resourcesPath_;
    HWND window_ = nullptr;
    HFONT font_ = nullptr;
    std::map<int, HWND> controls_;
    std::map<HTREEITEM, Node> nodes_;
    std::map<std::string, Json, std::less<>> resources_;
    HTREEITEM root_ = nullptr;
    Json rows_ = Json::array();
    Json path_ = Json::array(), route_ = Json::array(), picked_ = Json::array();
    std::vector<std::string> windowIds_;
    std::string target_, lease_, activeTask_, lastState_;
    std::wstring log_;
    unsigned revision_ = 0;
    bool picking_ = false, highlighting_ = false, statusPending_ = false, submitting_ = false;
    ULONGLONG showUntil_ = 0;
    Border outline_;
    Background background_;
};

LRESULT CALLBACK studioProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) {
        const auto data = reinterpret_cast<CREATESTRUCTW*>(lparam);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(data->lpCreateParams));
    }
    const auto studio = reinterpret_cast<Studio*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (studio) {
        try { return studio->handle(window, message, wparam, lparam); }
        catch (const std::exception& error) {
            if (message == WM_CREATE) return -1;
            if (message != WM_TIMER) MessageBoxW(window, wide(error.what()).c_str(), L"Automation Studio", MB_OK | MB_ICONWARNING);
            return 0;
        }
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

} // namespace
} // namespace s1

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR arguments, int show) {
    try {
        INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_TREEVIEW_CLASSES | ICC_STANDARD_CLASSES};
        s0::win(InitCommonControlsEx(&controls) != FALSE, "initialize Studio controls");
        WNDCLASSW studio{};
        studio.hInstance = instance;
        studio.lpszClassName = s1::studio_controls::studioClass;
        studio.lpfnWndProc = s1::studioProc;
        studio.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        studio.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
        s0::win(RegisterClassW(&studio) != 0, "register Studio");
        WNDCLASSW border{};
        border.hInstance = instance;
        border.lpszClassName = s1::studio_controls::borderClass;
        border.lpfnWndProc = s1::borderProc;
        s0::win(RegisterClassW(&border) != 0, "register outline");
        const std::wstring_view arg(arguments);
        std::wstring elements;
        if (arg.substr(0, 15) == L"--test-profile ") elements = std::wstring(arg.substr(15));
        else {
            s1::require(arg.empty(), "InvalidArgument", "unexpected Studio argument");
            elements = s1::userDirectory() + L"\\elements.json";
        }
        s1::Studio application(s1::Scope(), std::move(elements));
        const auto window = CreateWindowExW(0, studio.lpszClassName, L"Windows Automation Studio", WS_OVERLAPPEDWINDOW,
            CW_USEDEFAULT, CW_USEDEFAULT, 1500, 940, nullptr, nullptr, instance, &application);
        s0::win(window != nullptr, "create Studio window");
        ShowWindow(window, show);
        MSG message{};
        BOOL read;
        while ((read = GetMessageW(&message, nullptr, 0, 0)) > 0) {
            if (!IsDialogMessageW(window, &message)) {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
        }
        return read == 0 ? static_cast<int>(message.wParam) : 1;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Studio: %s\n", error.what());
        return 1;
    }
}
