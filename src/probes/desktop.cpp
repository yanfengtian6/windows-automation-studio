#include "mock_contract.hpp"
#include "win.hpp"

#include <commctrl.h>
#include <oleacc.h>
#include <uiautomation.h>
#include <wrl/client.h>

#include <array>
#include <cstdlib>
#include <future>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using Microsoft::WRL::ComPtr;
using namespace s0;

struct WindowSearch {
    DWORD pid;
    HWND owner = nullptr;
    HWND found = nullptr;
};

BOOL CALLBACK findWindow(HWND window, LPARAM data) {
    auto& search = *reinterpret_cast<WindowSearch*>(data);
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (pid != search.pid || !IsWindowVisible(window)) return TRUE;
    wchar_t kind[100]{};
    GetClassNameW(window, kind, ARRAYSIZE(kind));
    if (search.owner) {
        if (GetWindow(window, GW_OWNER) != search.owner || std::wcscmp(kind, L"#32770") != 0)
            return TRUE;
    } else if (std::wcscmp(kind, mock::windowClass) != 0) {
        return TRUE;
    }
    search.found = window;
    return FALSE;
}

struct CloseDesktop {
    void operator()(HDESK desktop) const noexcept { ::CloseDesktop(desktop); }
};

class Fixture {
public:
    explicit Fixture(bool usesInput)
        : job_(interactiveJob(usesInput)), child_(targetPath(), L"") {
        win(AssignProcessToJobObject(job_.get(), child_.get()) != FALSE, "contain mock target");
        // This only delegates foreground permission for the test-owned fixture.
        if (usesInput) AllowSetForegroundWindow(child_.pid());
        child_.resume();
        WindowSearch search{child_.pid()};
        check(poll(5000, [&] {
            if (WaitForSingleObject(child_.get(), 0) == WAIT_OBJECT_0)
                throw std::runtime_error("mock exited: " + std::to_string(child_.exitCode(0)));
            EnumWindows(findWindow, reinterpret_cast<LPARAM>(&search));
            return search.found != nullptr;
        }), "mock main window not found on the current desktop");
        window = search.found;
    }

    void close() {
        win(PostMessageW(window, WM_CLOSE, 0, 0) != FALSE, "close fixture");
        check(child_.exitCode(5000) == 0, "mock exit code");
    }

    HWND window = nullptr;
    DWORD pid() const { return child_.pid(); }

private:
    static std::wstring targetPath() {
        const auto path = executable();
        return path.substr(0, path.find_last_of(L"\\/") + 1) + L"AutomationMockTarget.exe";
    }

    static Handle interactiveJob(bool usesInput) {
        if (usesInput) {
            std::unique_ptr<std::remove_pointer_t<HDESK>, CloseDesktop>
                desktop(OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS));
            if (!desktop) throw Skip("no accessible input desktop");
            wchar_t inputName[128]{};
            wchar_t threadName[128]{};
            const auto thread = GetThreadDesktop(GetCurrentThreadId());
            if (!GetUserObjectInformationW(desktop.get(), UOI_NAME, inputName, sizeof(inputName), nullptr)
                || !GetUserObjectInformationW(thread, UOI_NAME, threadName, sizeof(threadName), nullptr)
                || std::wcscmp(inputName, threadName) != 0) {
                throw Skip("probe is outside the active input desktop");
            }
        }
        return killJob();
    }

    Handle job_;
    Child child_;
};

HWND control(HWND root, int id) {
    const auto window = GetDlgItem(root, id);
    check(window != nullptr, "missing mock control");
    return window;
}

DWORD_PTR send(HWND window, UINT message, WPARAM wparam = 0, LPARAM lparam = 0) {
    DWORD_PTR output = 0;
    win(SendMessageTimeoutW(window, message, wparam, lparam,
                            SMTO_ABORTIFHUNG | SMTO_BLOCK | SMTO_ERRORONEXIT, 750, &output) != 0,
        "SendMessageTimeoutW");
    return output;
}

std::wstring text(HWND window) {
    wchar_t buffer[128]{};
    send(window, WM_GETTEXT, ARRAYSIZE(buffer), reinterpret_cast<LPARAM>(buffer));
    return buffer;
}

void expectText(HWND window, const wchar_t* expected, DWORD timeout = 3000) {
    if (!poll(timeout, [&] { return text(window) == expected; })) {
        std::fwprintf(stderr, L"Expected [%ls], read [%ls]\n", expected, text(window).c_str());
        throw std::runtime_error("mock state mismatch");
    }
}

POINT center(HWND window) {
    RECT area{};
    win(GetClientRect(window, &area) != FALSE, "GetClientRect");
    return {(area.right - area.left) / 2, (area.bottom - area.top) / 2};
}

POINT screenPoint(HWND window, POINT point) {
    win(ClientToScreen(window, &point) != FALSE, "ClientToScreen");
    return point;
}

class Apartment {
public:
    explicit Apartment(DWORD model) { com(CoInitializeEx(nullptr, model), "CoInitializeEx"); }
    ~Apartment() { CoUninitialize(); }
    Apartment(const Apartment&) = delete;
    Apartment& operator=(const Apartment&) = delete;
};

class BString {
public:
    BString() = default;
    explicit BString(const wchar_t* text) : value_(SysAllocString(text)) {
        check(value_ != nullptr, "SysAllocString");
    }
    ~BString() { SysFreeString(value_); }
    BString(const BString&) = delete;
    BString& operator=(const BString&) = delete;
    BSTR* out() { return &value_; }
    BSTR get() const { return value_; }
    std::wstring str() const { return value_ ? std::wstring(value_, SysStringLen(value_)) : L""; }

private:
    BSTR value_ = nullptr;
};

using Element = ComPtr<IUIAutomationElement>;
using Condition = ComPtr<IUIAutomationCondition>;

Condition property(IUIAutomation& uia, PROPERTYID id, long value) {
    VARIANT argument{};
    argument.vt = VT_I4;
    argument.lVal = value;
    Condition result;
    com(uia.CreatePropertyCondition(id, argument, &result), "UIA integer condition");
    return result;
}

Condition property(IUIAutomation& uia, PROPERTYID id, const wchar_t* value) {
    BString string(value);
    VARIANT argument{};
    argument.vt = VT_BSTR;
    argument.bstrVal = string.get();
    Condition result;
    com(uia.CreatePropertyCondition(id, argument, &result), "UIA string condition");
    return result;
}

ComPtr<IUIAutomationElementArray> children(IUIAutomationElement& root, IUIAutomationCondition& condition) {
    ComPtr<IUIAutomationElementArray> items;
    com(root.FindAll(TreeScope_Children, &condition, &items), "UIA FindAll children");
    return items;
}

int count(IUIAutomationElementArray& items) {
    int length = 0;
    com(items.get_Length(&length), "UIA count");
    return length;
}

Element locate(IUIAutomation& uia, IUIAutomationElement& root, int id, CONTROLTYPEID type) {
    const auto byId = property(uia, UIA_AutomationIdPropertyId, std::to_wstring(id).c_str());
    const auto byType = property(uia, UIA_ControlTypePropertyId, type);
    Condition both;
    com(uia.CreateAndCondition(byId.Get(), byType.Get(), &both), "UIA compound condition");
    const auto items = children(root, *both.Get());
    check(count(*items.Get()) == 1, "UIA control locator requires exactly one match");
    Element item;
    com(items->GetElement(0, &item), "UIA GetElement");
    return item;
}

template<class Interface>
ComPtr<Interface> pattern(IUIAutomationElement& element, PATTERNID id) {
    ComPtr<Interface> result;
    com(element.GetCurrentPatternAs(id, IID_PPV_ARGS(&result)), "UIA pattern");
    if (!result) throw std::runtime_error("UIA provider did not expose pattern " + std::to_string(id));
    return result;
}

std::wstring value(IUIAutomationElement& element) {
    const auto reader = pattern<IUIAutomationValuePattern>(element, UIA_ValuePatternId);
    BString result;
    com(reader->get_CurrentValue(result.out()), "UIA CurrentValue");
    return result.str();
}

void invoke(IUIAutomationElement& element) {
    const auto action = pattern<IUIAutomationInvokePattern>(element, UIA_InvokePatternId);
    com(action->Invoke(), "UIA Invoke");
}

void uiaScenario(HWND window, DWORD pid, POINT pick, bool pickOnly) {
    Apartment apartment(COINIT_MULTITHREADED);
    ComPtr<IUIAutomation> uia;
    com(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&uia)),
        "CoCreateInstance CUIAutomation");
    Element root;
    com(uia->ElementFromHandle(window, &root), "UIA ElementFromHandle");

    const auto hit = WindowFromPoint(pick);
    check(hit && GetAncestor(hit, GA_ROOT) == window, "UIA pick is outside the mock window");
    Element picked;
    com(uia->ElementFromPoint(pick, &picked), "UIA ElementFromPoint");
    int pickedPid = 0;
    BString pickedId;
    CONTROLTYPEID pickedType = 0;
    com(picked->get_CurrentProcessId(&pickedPid), "UIA picked PID");
    check(static_cast<DWORD>(pickedPid) == pid, "UIA pick belongs to a different process");
    com(picked->get_CurrentAutomationId(pickedId.out()), "UIA picked AutomationId");
    com(picked->get_CurrentControlType(&pickedType), "UIA picked ControlType");
    check(pickedId.str() == std::to_wstring(mock::edit)
          && pickedType == UIA_EditControlTypeId, "UIA point did not resolve to the fixture edit");
    if (pickOnly) return;

    Condition view;
    com(uia->get_ControlViewCondition(&view), "UIA control view");
    const auto tree = children(*root.Get(), *view.Get());
    check(count(*tree.Get()) >= 10, "UIA tree missing expected controls");
    for (const auto id : {mock::list, mock::tree}) {
        const auto item = locate(*uia.Get(), *root.Get(), id, id == mock::list ? UIA_ListControlTypeId : UIA_TreeControlTypeId);
        check(count(*children(*item.Get(), *view.Get()).Get()) >= 1, "UIA nested control tree is empty");
    }
    const auto duplicate = property(*uia.Get(), UIA_NamePropertyId, L"Duplicate");
    check(count(*children(*root.Get(), *duplicate.Get()).Get()) == 2, "ambiguous name must have two matches");

    const auto edit = locate(*uia.Get(), *root.Get(), mock::edit, UIA_EditControlTypeId);
    const auto applied = locate(*uia.Get(), *root.Get(), mock::applied, UIA_EditControlTypeId);
    const auto state = locate(*uia.Get(), *root.Get(), mock::state, UIA_EditControlTypeId);
    const auto apply = locate(*uia.Get(), *root.Get(), mock::apply, UIA_ButtonControlTypeId);
    const auto start = locate(*uia.Get(), *root.Get(), mock::start, UIA_ButtonControlTypeId);
    BString name;
    com(apply->get_CurrentName(name.out()), "UIA Name");
    check(name.str() == L"Apply", "UIA button Name");

    const auto list = locate(*uia.Get(), *root.Get(), mock::list, UIA_ListControlTypeId);
    Condition itemView = property(*uia.Get(), UIA_ControlTypePropertyId, UIA_ListItemControlTypeId);
    const auto rows = children(*list.Get(), *itemView.Get());
    check(count(*rows.Get()) == 1, "UIA list row count");
    Element row;
    com(rows->GetElement(0, &row), "UIA get list row");
    const auto selectRow = pattern<IUIAutomationSelectionItemPattern>(*row.Get(), UIA_SelectionItemPatternId);
    com(selectRow->Select(), "UIA select list row");
    const auto selection = pattern<IUIAutomationSelectionPattern>(*list.Get(), UIA_SelectionPatternId);
    ComPtr<IUIAutomationElementArray> selected;
    com(selection->GetCurrentSelection(&selected), "UIA list selection");
    check(count(*selected.Get()) == 1, "UIA selection count");
    Element selectedRow;
    BString mode;
    com(selected->GetElement(0, &selectedRow), "UIA selected element");
    com(selectedRow->get_CurrentName(mode.out()), "UIA selected name");
    check(mode.str() == L"Reference signal", "UIA selected item label");
    const auto combo = locate(*uia.Get(), *root.Get(), mock::mode, UIA_ComboBoxControlTypeId);
    ComPtr<IUIAutomationSelectionPattern> comboSelection;
    const HRESULT comboResult = combo->GetCurrentPatternAs(UIA_SelectionPatternId, IID_PPV_ARGS(&comboSelection));
    if (SUCCEEDED(comboResult) && comboSelection) std::puts("UIA combo exposes Selection");
    else std::puts("UIA combo Selection unavailable; Win32 combo coverage is separate");

    const auto delayed = locate(*uia.Get(), *root.Get(), mock::check, UIA_CheckBoxControlTypeId);
    const auto toggle = pattern<IUIAutomationTogglePattern>(*delayed.Get(), UIA_TogglePatternId);
    ToggleState toggleState = ToggleState_Off;
    com(toggle->get_CurrentToggleState(&toggleState), "UIA read initial toggle");
    check(toggleState == ToggleState_Off, "fixture starts with immediate apply");
    com(toggle->Toggle(), "UIA Toggle");
    check(poll(1500, [&] {
        com(toggle->get_CurrentToggleState(&toggleState), "UIA read toggle");
        return toggleState == ToggleState_On;
    }), "UIA toggle did not turn on");

    const auto setter = pattern<IUIAutomationValuePattern>(*edit.Get(), UIA_ValuePatternId);
    BString parameter(mock::testParameter);
    com(setter->SetValue(parameter.get()), "UIA SetValue");
    check(value(*edit.Get()) == mock::testParameter && value(*applied.Get()) == mock::initialParameter,
          "UIA edit echo must remain separate from applied value");
    invoke(*apply.Get());
    check(poll(3000, [&] { return value(*applied.Get()) == mock::testParameter
                                  && value(*state.Get()) == L"Applied"; }), "UIA delayed apply");
    invoke(*start.Get());
    check(poll(3000, [&] { return value(*state.Get()) == L"Completed:1"; }), "UIA test completion");
}

void runUia(const Fixture& fixture, POINT pick, bool pickOnly) {
    std::packaged_task<void()> action([&] { uiaScenario(fixture.window, fixture.pid(), pick, pickOnly); });
    auto result = action.get_future();
    std::thread mta(std::move(action));
    mta.join(); // The runner bounds the whole probe process if an OS provider stalls.
    result.get();
}

struct ChildSearch { HWND edit; int count = 0; bool editFound = false; };

BOOL CALLBACK visitChild(HWND child, LPARAM parameter) {
    auto& search = *reinterpret_cast<ChildSearch*>(parameter);
    ++search.count;
    if (child == search.edit) search.editFound = true;
    return TRUE;
}

void win32Scenario(const Fixture& fixture) {
    const HWND window = fixture.window;
    const auto edit = control(window, mock::edit);
    const auto state = control(window, mock::state);
    const auto applied = control(window, mock::applied);
    ChildSearch search{edit};
    EnumChildWindows(window, visitChild, reinterpret_cast<LPARAM>(&search));
    check(search.editFound && search.count >= 15, "Win32 child enumeration");
    wchar_t kind[64]{};
    check(GetClassNameW(edit, kind, ARRAYSIZE(kind)) > 0 && std::wcscmp(kind, L"Edit") == 0
          && GetDlgCtrlID(edit) == mock::edit, "Win32 class and control ID");
    check(send(control(window, mock::list), LVM_GETITEMCOUNT) == 1, "Win32 ListView count");
    check(send(control(window, mock::tree), TVM_GETCOUNT) == 2, "Win32 TreeView count");
    const auto menu = GetSubMenu(GetMenu(window), 0);
    check(menu && GetMenuItemID(menu, 0) == mock::apply && GetMenuItemID(menu, 1) == mock::dialog,
          "Win32 menu command IDs");
    check(send(edit, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(mock::testParameter)) != FALSE, "Win32 edit write");
    check(text(edit) == mock::testParameter && text(applied) == mock::initialParameter, "Win32 edit echo");
    send(control(window, mock::apply), BM_CLICK);
    expectText(applied, mock::testParameter);
    check(send(edit, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(L"bad")) != FALSE, "Win32 invalid input write");
    send(control(window, mock::apply), BM_CLICK);
    expectText(state, L"Rejected");
    check(text(applied) == mock::testParameter, "invalid write changed applied value");
    check(send(control(window, mock::mode), CB_SETCURSEL, 1) == 1, "Win32 set combo");
    send(control(window, mock::radioB), BM_CLICK);
    check(send(control(window, mock::radioB), BM_GETCHECK) == BST_CHECKED
          && send(control(window, mock::radioA), BM_GETCHECK) == BST_UNCHECKED, "Win32 radio state");
    send(control(window, mock::start), BM_CLICK);
    expectText(state, L"Failed:1");
    win(PostMessageW(window, WM_COMMAND, mock::dialog, 0) != FALSE, "open mock dialog");
    WindowSearch dialog{fixture.pid(), window};
    check(poll(3000, [&] {
        EnumWindows(findWindow, reinterpret_cast<LPARAM>(&dialog));
        return dialog.found != nullptr;
    }), "mock dialog not found");
    send(dialog.found, WM_COMMAND, IDOK);
    expectText(state, L"Dialog:OK");
}

ComPtr<IAccessible> accessible(HWND window) {
    ComPtr<IAccessible> result;
    com(AccessibleObjectFromWindow(window, static_cast<DWORD>(OBJID_CLIENT), IID_PPV_ARGS(&result)), "MSAA object");
    return result;
}

void msaaScenario(HWND window) {
    Apartment apartment(COINIT_APARTMENTTHREADED);
    VARIANT self{};
    self.vt = VT_I4;
    self.lVal = CHILDID_SELF;
    const auto button = accessible(control(window, mock::apply));
    VARIANT role{};
    com(button->get_accRole(self, &role), "MSAA role");
    const bool isButton = role.vt == VT_I4 && role.lVal == static_cast<LONG>(ROLE_SYSTEM_PUSHBUTTON);
    VariantClear(&role);
    check(isButton, "MSAA pushbutton role");
    BString name;
    com(button->get_accName(self, name.out()), "MSAA name");
    check(name.str() == L"Apply", "MSAA button name");
    const auto edit = control(window, mock::edit);
    send(edit, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(mock::testParameter));
    BString parameter;
    com(accessible(edit)->get_accValue(self, parameter.out()), "MSAA edit value");
    check(parameter.str() == mock::testParameter, "MSAA edit read");
    com(button->accDoDefaultAction(self), "MSAA button default action");
    expectText(control(window, mock::applied), mock::testParameter);
}

void hangScenario(HWND window) {
    win(PostMessageW(control(window, mock::hang), BM_CLICK, 0, 0) != FALSE, "start mock block");
    DWORD_PTR result = 0;
    const auto start = GetTickCount64();
    bool timedOut = false;
    check(poll(1500, [&] {
        SetLastError(ERROR_SUCCESS);
        const bool ok = SendMessageTimeoutW(window, WM_NULL, 0, 0, SMTO_BLOCK, 180, &result) != 0;
        const DWORD error = GetLastError();
        if (!ok) timedOut = error == ERROR_TIMEOUT;
        return timedOut;
    }), "expected a bounded timeout while fixture GUI thread was blocked");
    check(GetTickCount64() - start < 2000, "unresponsive window exceeded probe budget");
    check(poll(5200, [&] {
        return SendMessageTimeoutW(window, WM_NULL, 0, 0, SMTO_BLOCK, 180, &result) != 0;
    }), "fixture did not recover after deliberate block");
    expectText(control(window, mock::state), L"Responsive");
}

bool inputReady(const Fixture& fixture, HWND focused = nullptr) {
    DWORD pid = 0;
    const DWORD thread = GetWindowThreadProcessId(fixture.window, &pid);
    if (pid != fixture.pid() || GetForegroundWindow() != fixture.window || !IsWindowEnabled(fixture.window))
        return false;
    GUITHREADINFO info{};
    info.cbSize = sizeof(info);
    return GetGUIThreadInfo(thread, &info) && info.hwndActive == fixture.window && info.hwndFocus
          && GetAncestor(info.hwndFocus, GA_ROOT) == fixture.window
          && (!focused || info.hwndFocus == focused)
          && (!info.hwndCapture || GetAncestor(info.hwndCapture, GA_ROOT) == fixture.window)
          && !(info.flags & static_cast<DWORD>(GUI_INMENUMODE | GUI_INMOVESIZE | GUI_POPUPMENUMODE));
}

void dispatch(const Fixture& fixture, INPUT* inputs, UINT length, HWND focused = nullptr) {
    check(inputReady(fixture, focused), "input blocked: fixture foreground, focus, capture or menu state changed");
    win(SendInput(length, inputs, sizeof(INPUT)) == length, "SendInput (incomplete dispatch)");
}

INPUT mouse(DWORD flags, LONG x = 0, LONG y = 0) {
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = flags;
    input.mi.dx = x;
    input.mi.dy = y;
    return input;
}

INPUT key(WORD virtualKey, DWORD flags = 0, WORD scan = 0) {
    INPUT input{};
    input.type = INPUT_KEYBOARD;
    input.ki.wVk = virtualKey;
    input.ki.wScan = scan;
    input.ki.dwFlags = flags;
    return input;
}

POINT moveTo(const Fixture& fixture, HWND target) {
    const POINT client = center(target);
    const POINT screen = screenPoint(target, client);
    POINT roundTrip = screen;
    win(ScreenToClient(target, &roundTrip) != FALSE, "ScreenToClient");
    check(roundTrip.x == client.x && roundTrip.y == client.y, "client/screen round trip");
    check(WindowFromPoint(screen) == target, "input blocked: fixture control is occluded");
    const LONG left = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const LONG top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const LONG width = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const LONG height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    check(width > 0 && height > 0 && screen.x >= left && screen.x < left + width
          && screen.y >= top && screen.y < top + height, "input point outside virtual desktop");
    const auto toAbsolute = [](LONG offset, LONG span) {
        return static_cast<LONG>((static_cast<long long>(offset) * 65536 + 32768) / span);
    };
    auto move = mouse(MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK,
                      toAbsolute(screen.x - left, width), toAbsolute(screen.y - top, height));
    dispatch(fixture, &move, 1);
    POINT actual{};
    const bool reached = poll(500, [&] {
        return GetCursorPos(&actual) && std::abs(actual.x - screen.x) <= 1
            && std::abs(actual.y - screen.y) <= 1 && WindowFromPoint(actual) == target;
    });
    if (!reached) std::fprintf(stderr, "move target=%ld,%ld actual=%ld,%ld desktop=%ld,%ld %ldx%ld dpi=%u\n",
                               screen.x, screen.y, actual.x, actual.y, left, top, width, height, windowDpi(target));
    check(reached, "absolute mouse move did not hit fixture control");
    return actual;
}

void click(const Fixture& fixture, HWND target, bool twice = false) {
    POINT cursor{};
    check(GetCursorPos(&cursor) && WindowFromPoint(cursor) == target, "input blocked: cursor moved");
    INPUT clicks[] = {mouse(MOUSEEVENTF_LEFTDOWN), mouse(MOUSEEVENTF_LEFTUP),
                      mouse(MOUSEEVENTF_LEFTDOWN), mouse(MOUSEEVENTF_LEFTUP)};
    dispatch(fixture, clicks, twice ? 4 : 2);
}

struct Monitors {
    std::array<HMONITOR, 32> items{};
    std::size_t count = 0;
};

BOOL CALLBACK visitMonitor(HMONITOR monitor, HDC, LPRECT, LPARAM data) {
    auto& monitors = *reinterpret_cast<Monitors*>(data);
    if (monitors.count == monitors.items.size()) return FALSE;
    monitors.items[monitors.count++] = monitor;
    return TRUE;
}

Monitors monitors() {
    Monitors result;
    win(EnumDisplayMonitors(nullptr, nullptr, visitMonitor, reinterpret_cast<LPARAM>(&result)) != FALSE,
        "EnumDisplayMonitors");
    return result;
}

void place(HWND window, HMONITOR monitor) {
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    win(GetMonitorInfoW(monitor, &info) != FALSE, "GetMonitorInfoW");
    win(SetWindowPos(window, nullptr, info.rcWork.left + 20, info.rcWork.top + 20, 0, 0,
                     SWP_NOZORDER | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS) != FALSE,
        "position mock on monitor");
    check(poll(1500, [&] {
        RECT bounds{};
        return MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST) == monitor
            && GetWindowRect(window, &bounds)
            && bounds.left >= info.rcWork.left && bounds.top >= info.rcWork.top;
    }), "mock did not reach requested monitor");
    send(window, WM_NULL); // Ensure the fixture has finished processing the DPI/layout change.
}

void inputScenario(const Fixture& fixture, std::wstring_view test) {
    const HWND window = fixture.window;
    if (test == L"input-multimonitor" || test == L"input-150dpi") {
        const auto displays = monitors();
        if (test == L"input-multimonitor" && displays.count < 2)
            throw Skip("only one monitor available");
        const auto initial = MonitorFromWindow(window, MONITOR_DEFAULTTOPRIMARY);
        bool placed = false;
        for (std::size_t i = 0; i < displays.count; ++i) {
            const auto monitor = displays.items[i];
            if (test == L"input-multimonitor" && monitor == initial) continue;
            if (monitor != initial) place(window, monitor);
            if (test == L"input-multimonitor" || windowDpi(window) == 144) {
                placed = true;
                break;
            }
        }
        if (!placed) throw Skip("no monitor at 150% scaling (144 DPI)");
    }
    SetForegroundWindow(window);
    // Win32 can expose the foreground HWND before the owning GUI thread receives focus.
    if (!poll(1500, [&] { return inputReady(fixture); }))
        throw Skip("mock target did not obtain foreground and focus before input");
    for (auto pressed : {VK_CONTROL, VK_SHIFT, VK_MENU, VK_LWIN, VK_RWIN, VK_LBUTTON, VK_RBUTTON}) {
        if (GetAsyncKeyState(pressed) & 0x8000) throw Skip("mouse button or modifier already held");
    }
    const HWND edit = control(window, mock::edit);
    if (test == L"uia-cursor") {
        moveTo(fixture, edit);
        POINT cursor{};
        check(GetCursorPos(&cursor) && WindowFromPoint(cursor) == edit, "cursor not over mock edit");
        runUia(fixture, cursor, true);
        return;
    }

    const HWND pad = control(window, mock::input);
    moveTo(fixture, pad);
    click(fixture, pad);
    const HWND clicks = control(window, mock::inputState);
    expectText(clicks, L"1/0");
    if (test == L"input-multimonitor") {
        std::printf("fixture DPI=%u, monitors=%zu\n", windowDpi(window), monitors().count);
        return;
    }
    Sleep(GetDoubleClickTime() + 30);
    click(fixture, pad, true);
    check(poll(1000, [&] {
        const auto observed = text(clicks);
        return observed == L"2/1" || observed == L"3/1";
    }), "fixture did not observe a double click");

    moveTo(fixture, edit);
    click(fixture, edit);
    check(poll(750, [&] {
        GUITHREADINFO info{};
        info.cbSize = sizeof(info);
        return GetGUIThreadInfo(GetWindowThreadProcessId(window, nullptr), &info) && info.hwndFocus == edit;
    }), "input edit never obtained focus");
    INPUT clearInitial[] = {key(VK_END), key(VK_END, KEYEVENTF_KEYUP),
                             key(VK_BACK), key(VK_BACK, KEYEVENTF_KEYUP)};
    dispatch(fixture, clearInitial, ARRAYSIZE(clearInitial), edit);
    expectText(edit, L"");
    std::vector<INPUT> typing;
    for (const wchar_t ch : std::wstring_view(mock::testParameter)) {
        typing.push_back(key(0, KEYEVENTF_UNICODE, ch));
        typing.push_back(key(0, KEYEVENTF_UNICODE | KEYEVENTF_KEYUP, ch));
    }
    dispatch(fixture, typing.data(), static_cast<UINT>(typing.size()), edit);
    expectText(edit, mock::testParameter);
    check(text(control(window, mock::applied)) == mock::initialParameter, "input echo changed applied value");
    INPUT shortcut[] = {key(VK_CONTROL), key('R'), key('R', KEYEVENTF_KEYUP), key(VK_CONTROL, KEYEVENTF_KEYUP)};
    dispatch(fixture, shortcut, ARRAYSIZE(shortcut), edit);
    expectText(control(window, mock::applied), mock::testParameter);
    std::printf("fixture DPI=%u, monitors=%zu\n", windowDpi(window), monitors().count);
}

} // namespace

void desktopProbe(std::wstring_view test) {
    const bool usesInput = test == L"input" || test == L"input-150dpi"
        || test == L"input-multimonitor" || test == L"uia-cursor";
    check(usesInput || test == L"mock-launch" || test == L"uia" || test == L"win32"
          || test == L"msaa" || test == L"win32-hang", "unknown test");
    Fixture fixture(usesInput);
    if (usesInput) inputScenario(fixture, test);
    else if (test == L"uia") runUia(fixture, screenPoint(control(fixture.window, mock::edit),
                                                        center(control(fixture.window, mock::edit))), false);
    else if (test == L"win32") win32Scenario(fixture);
    else if (test == L"msaa") msaaScenario(fixture.window);
    else if (test == L"mock-launch") {
        check(text(control(fixture.window, mock::edit)) == mock::initialParameter
              && text(control(fixture.window, mock::applied)) == mock::initialParameter
              && text(control(fixture.window, mock::state)) == L"Idle:0", "mock startup state");
    }
    else hangScenario(fixture.window);
    fixture.close();
}
