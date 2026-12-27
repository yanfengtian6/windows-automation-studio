#include "window.hpp"

namespace s1 {
namespace {

using namespace s0;

bool same(const Target& left, const Target& right) {
    return left.hwnd == right.hwnd && left.pid == right.pid && left.created == right.created
        && left.className == right.className && left.image == right.image;
}

} // namespace

Json Target::toJson() const {
    return Json::object({{"hwnd", static_cast<int64_t>(reinterpret_cast<INT_PTR>(hwnd))},
        {"pid", static_cast<int64_t>(pid)}, {"created", created}, {"image", utf8(image)},
        {"class", utf8(className)}, {"title", utf8(title)}, {"visible", visible}, {"enabled", enabled}});
}

Target Target::fromJson(const Json& value) {
    Target result;
    const auto handle = value.at("hwnd").number();
    require(handle == static_cast<INT_PTR>(handle), "WindowStale", "invalid native window handle");
    result.hwnd = reinterpret_cast<HWND>(static_cast<INT_PTR>(handle));
    const auto pid = value.at("pid").number();
    require(pid > 0 && pid <= MAXDWORD, "InvalidField", "invalid target PID");
    result.pid = static_cast<DWORD>(pid);
    result.created = value.at("created").number();
    result.image = wide(textField(value, "image", 4096));
    result.className = wide(textField(value, "class", 1024));
    result.title = wide(textField(value, "title", 4096, true));
    result.visible = value.at("visible").boolean();
    result.enabled = value.at("enabled").boolean();
    return result;
}

Target readWindow(HWND window) {
    require(window && GetAncestor(window, GA_ROOT) == window && IsWindow(window), "WindowStale", "target window is gone");
    Target result;
    result.hwnd = window;
    GetWindowThreadProcessId(window, &result.pid);
    Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, result.pid));
    require(process != nullptr && WaitForSingleObject(process.get(), 0) == WAIT_TIMEOUT,
            "WindowStale", "target process is unavailable");
    DWORD targetSession = 0, session = 0;
    win(ProcessIdToSessionId(GetCurrentProcessId(), &session) != FALSE &&
        ProcessIdToSessionId(result.pid, &targetSession) != FALSE, "query target session");
    require(session == targetSession && sameUserAtAllowedIntegrity(process.get()),
            "AccessDenied", "target is outside the current user, session or integrity level");
    FILETIME creation{}, exit{}, kernel{}, user{};
    win(GetProcessTimes(process.get(), &creation, &exit, &kernel, &user) != FALSE, "target creation time");
    result.created = (static_cast<int64_t>(creation.dwHighDateTime) << 32) | creation.dwLowDateTime;
    wchar_t image[1024]{};
    DWORD length = ARRAYSIZE(image);
    win(QueryFullProcessImageNameW(process.get(), 0, image, &length) != FALSE, "target process image");
    result.image.assign(image, length);
    wchar_t buffer[512]{};
    check(GetClassNameW(window, buffer, ARRAYSIZE(buffer)) > 0, "target window class");
    result.className = buffer;
    buffer[0] = 0;
    GetWindowTextW(window, buffer, ARRAYSIZE(buffer));
    result.title = buffer;
    result.visible = IsWindowVisible(window) != FALSE;
    result.enabled = IsWindowEnabled(window) != FALSE;
    DWORD current = 0;
    GetWindowThreadProcessId(window, &current);
    require(current == result.pid, "WindowStale", "window was replaced while reading");
    return result;
}

void checkTarget(const Target& expected, bool action) {
    require(activeDesktop(), "Desktop", "interactive input desktop is unavailable");
    const auto current = readWindow(expected.hwnd);
    require(same(expected, current), "WindowStale", "target instance changed; refresh and reselect");
    if (action)
        require(current.visible && current.enabled, "Unavailable", "target window is hidden or disabled");
}

thread_local WindowRegistry* WindowRegistry::registry_ = nullptr;

WindowRegistry::WindowRegistry() : started_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {
    win(started_ != nullptr, "window event startup");
    thread_.reset(CreateThread(nullptr, 0, [](LPVOID pointer) -> DWORD {
        static_cast<WindowRegistry*>(pointer)->listen();
        return 0;
    }, this, 0, &threadId_));
    win(thread_ != nullptr, "start window event listener");
    if (WaitForSingleObject(started_.get(), 3000) != WAIT_OBJECT_0 || !ready_) {
        PostThreadMessageW(threadId_, WM_QUIT, 0, 0);
        if (WaitForSingleObject(thread_.get(), 3000) != WAIT_OBJECT_0)
            TerminateProcess(GetCurrentProcess(), 98);
        throw Error("Desktop", "window instance tracking could not start");
    }
}

WindowRegistry::~WindowRegistry() {
    PostThreadMessageW(threadId_, WM_QUIT, 0, 0);
    if (WaitForSingleObject(thread_.get(), 3000) != WAIT_OBJECT_0)
        TerminateProcess(GetCurrentProcess(), 98);
}

void WindowRegistry::listen() {
    MSG message{};
    PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE);
    registry_ = this;
    const auto hook = SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_DESTROY, nullptr,
                                      onWindow, 0, 0, WINEVENT_OUTOFCONTEXT);
    ready_ = hook != nullptr;
    SetEvent(started_.get());
    if (!hook) return;
    while (GetMessageW(&message, nullptr, 0, 0) > 0) DispatchMessageW(&message);
    UnhookWinEvent(hook);
}

void CALLBACK WindowRegistry::onWindow(HWINEVENTHOOK, DWORD, HWND window, LONG object, LONG child, DWORD, DWORD) {
    if (!registry_ || object != OBJID_WINDOW || child != 0 || !window) return;
    std::lock_guard guard(registry_->mutex_);
    registry_->entries_.erase(window);
}

struct WindowListContext { WindowRegistry* registry; Json::Array* rows; };

BOOL CALLBACK WindowRegistry::collect(HWND window, LPARAM parameter) {
    const auto context = reinterpret_cast<WindowListContext*>(parameter);
    try { context->registry->append(window, *context->rows); } catch (const std::exception&) {}
    return context->rows->size() < 100;
}

void WindowRegistry::append(HWND window, Json::Array& rows) {
    if (GetWindow(window, GW_OWNER) || !IsWindowVisible(window) ||
        (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOOLWINDOW)) return;
    std::lock_guard guard(mutex_);
    auto identity = readWindow(window);
    if (identity.title.empty()) return;
    const auto found = entries_.find(window);
    if (found == entries_.end() || !same(found->second.identity, identity)) {
        if (entries_.size() >= 512) entries_.clear();
        entries_[window] = {utf8(uniqueName()), identity};
    }
    auto info = identity.toJson();
    info["id"] = entries_.at(window).id;
    const auto name = identity.image.find_last_of(L"\\/");
    info["process"] = utf8(identity.image.substr(name == std::wstring::npos ? 0 : name + 1));
    rows.push_back(std::move(info));
}

Json WindowRegistry::list() {
    require(activeDesktop(), "Desktop", "interactive input desktop is unavailable");
    Json::Array rows;
    WindowListContext context{this, &rows};
    EnumWindows(collect, reinterpret_cast<LPARAM>(&context));
    return rows;
}

Target WindowRegistry::resolve(const std::string& id) {
    std::lock_guard guard(mutex_);
    for (const auto& [window, entry] : entries_) {
        if (entry.id != id) continue;
        checkTarget(entry.identity, false);
        return entry.identity;
    }
    throw Error("WindowStale", "window reference expired; refresh and reselect");
}

} // namespace s1
