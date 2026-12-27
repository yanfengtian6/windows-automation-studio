#include "mock_contract.hpp"
#include "win.hpp"

#include <commctrl.h>

#include <vector>

namespace {

constexpr UINT_PTR completeTimer = 1;
constexpr UINT_PTR applyTimer = 2;
constexpr int rebuildExit = 33;

struct LayoutItem {
    HWND window;
    RECT bounds;
};

struct Target {
    HWND window = nullptr;
    HFONT font = nullptr;
    std::vector<LayoutItem> layout;
    std::wstring pendingParameter;
    unsigned run = 0;
    unsigned clicks = 0;
    unsigned doubles = 0;
    bool running = false;
    bool delayedApply = false;
    bool rebuilding = false;
    bool holdRun = false;
    const char* initError = nullptr;

    ~Target() { if (font) DeleteObject(font); }

    HWND add(const wchar_t* kind, const wchar_t* text, DWORD style, int id,
             int x, int y, int width, int height, DWORD exStyle = 0) {
        HWND child = CreateWindowExW(exStyle, kind, text, WS_CHILD | WS_VISIBLE | style,
                                      x, y, width, height, window,
                                      reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                      GetModuleHandleW(nullptr), nullptr);
        s0::win(child != nullptr, "create mock control");
        layout.push_back({child, {x, y, width, height}});
        return child;
    }

    void arrange(UINT dpi) {
        HFONT next = CreateFontW(-MulDiv(12, dpi, 96), 0, 0, 0, FW_NORMAL,
                                  FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                  CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        for (const auto& item : layout) {
            const RECT& r = item.bounds;
            MoveWindow(item.window, MulDiv(r.left, dpi, 96), MulDiv(r.top, dpi, 96),
                       MulDiv(r.right, dpi, 96), MulDiv(r.bottom, dpi, 96), TRUE);
            if (next) SendMessageW(item.window, WM_SETFONT, reinterpret_cast<WPARAM>(next), TRUE);
        }
        if (next) {
            if (font) DeleteObject(font);
            font = next;
        }
    }

    void set(int id, const std::wstring& value) const {
        SetWindowTextW(GetDlgItem(window, id), value.c_str());
    }

    void create() {
        add(L"STATIC", L"Parameter", 0, 0, 12, 13, 98, 22);
        auto parameter = add(L"EDIT", mock::initialParameter, WS_TABSTOP | ES_AUTOHSCROLL,
                             mock::edit, 112, 10, 145, 24, WS_EX_CLIENTEDGE);
        SendMessageW(parameter, EM_SETLIMITTEXT, 24, 0);
        add(L"BUTTON", L"Apply", WS_TABSTOP, mock::apply, 264, 10, 84, 26);
        add(L"BUTTON", L"Start test", WS_TABSTOP, mock::start, 356, 10, 94, 26);
        add(L"BUTTON", L"Dialog", WS_TABSTOP, mock::dialog, 458, 10, 90, 26);

        add(L"STATIC", L"Applied value", 0, 0, 12, 46, 98, 22);
        add(L"EDIT", mock::initialParameter, ES_READONLY, mock::applied, 112, 42, 145, 24, WS_EX_CLIENTEDGE);
        add(L"STATIC", L"Status", 0, 0, 264, 46, 60, 22);
        add(L"EDIT", L"Idle:0", ES_READONLY, mock::state, 327, 42, 221, 24, WS_EX_CLIENTEDGE);

        add(L"STATIC", L"Mode", 0, 0, 12, 82, 98, 22);
        auto combo = add(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP,
                         mock::mode, 112, 78, 145, 128);
        SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Normal"));
        SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Fail"));
        SendMessageW(combo, CB_SETCURSEL, 0, 0);
        add(L"BUTTON", L"Delay apply", BS_AUTOCHECKBOX | WS_TABSTOP, mock::check, 264, 78, 100, 24);
        add(L"BUTTON", L"Channel A", BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP,
            mock::radioA, 367, 78, 88, 24);
        add(L"BUTTON", L"Channel B", BS_AUTORADIOBUTTON, mock::radioB, 458, 78, 90, 24);
        CheckRadioButton(window, mock::radioA, mock::radioB, mock::radioA);

        auto list = add(WC_LISTVIEWW, L"", WS_BORDER | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL,
                        mock::list, 12, 114, 266, 152);
        wchar_t measurement[] = L"Measurement";
        LVCOLUMNW column{};
        column.mask = LVCF_TEXT | LVCF_WIDTH;
        column.cx = 180;
        column.pszText = measurement;
        ListView_InsertColumn(list, 0, &column);
        wchar_t row[] = L"Reference signal";
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.pszText = row;
        ListView_InsertItem(list, &item);
        auto tree = add(WC_TREEVIEWW, L"", WS_BORDER | WS_TABSTOP | TVS_HASLINES | TVS_HASBUTTONS,
                        mock::tree, 290, 114, 258, 152);
        wchar_t root[] = L"Instrument";
        wchar_t channel[] = L"Channel A";
        TVINSERTSTRUCTW node{};
        node.hParent = TVI_ROOT;
        node.hInsertAfter = TVI_LAST;
        node.item.mask = TVIF_TEXT;
        node.item.pszText = root;
        node.hParent = TreeView_InsertItem(tree, &node);
        node.item.pszText = channel;
        TreeView_InsertItem(tree, &node);
        TreeView_Expand(tree, node.hParent, TVE_EXPAND);

        add(L"BUTTON", L"Duplicate", BS_PUSHBUTTON, mock::duplicate, 12, 277, 100, 27);
        add(L"BUTTON", L"Duplicate", BS_PUSHBUTTON, mock::duplicate2, 120, 277, 100, 27);
        add(L"BUTTON", L"Block for 4s", BS_PUSHBUTTON, mock::hang, 228, 277, 105, 27);
        add(L"BUTTON", L"Input pad", BS_PUSHBUTTON | BS_NOTIFY | WS_TABSTOP, mock::input, 341, 277, 94, 27);
        add(L"EDIT", L"0/0", ES_READONLY, mock::inputState, 443, 277, 105, 27, WS_EX_CLIENTEDGE);

        HMENU menu = CreateMenu();
        HMENU actions = CreatePopupMenu();
        if (!menu || !actions || !AppendMenuW(actions, MF_STRING, mock::apply, L"&Apply\tCtrl+R")
            || !AppendMenuW(actions, MF_STRING, mock::dialog, L"&Dialog")
            || !AppendMenuW(actions, MF_STRING, mock::quit, L"E&xit")
            || !AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(actions), L"&Actions")) {
            if (actions) DestroyMenu(actions);
            if (menu) DestroyMenu(menu);
            throw std::runtime_error("create mock menu");
        }
        if (!SetMenu(window, menu)) {
            DestroyMenu(menu);
            throw std::runtime_error("attach mock menu");
        }
        arrange(s0::windowDpi(window));
    }

    void apply() {
        wchar_t text[25]{};
        GetDlgItemTextW(window, mock::edit, text, ARRAYSIZE(text));
        wchar_t* end = nullptr;
        const double value = std::wcstod(text, &end);
        if (end == text || *end != L'\0' || !(value >= 0 && value <= 10000)) {
            set(mock::state, L"Rejected");
            return;
        }
        if (IsDlgButtonChecked(window, mock::check) == BST_CHECKED) {
            pendingParameter = text;
            delayedApply = SetTimer(window, applyTimer, 500, nullptr) != 0;
            set(mock::state, delayedApply ? L"Applying" : L"Timer error");
        } else {
            set(mock::applied, text);
            set(mock::state, L"Applied");
        }
    }

    void start() {
        ++run;
        running = holdRun || SetTimer(window, completeTimer, 650, nullptr) != 0;
        set(mock::state, running ? L"Running:" + std::to_wstring(run) : L"Timer error");
    }

    void command(int id, int notification) {
        switch (id) {
        case mock::apply:
            if (!running && !delayedApply) apply();
            break;
        case mock::start:
            if (!running && !delayedApply) start();
            break;
        case mock::dialog:
            if (MessageBoxW(window, L"Synthetic dialog", L"Mock settings", MB_OKCANCEL) == IDOK)
                set(mock::state, L"Dialog:OK");
            break;
        case mock::hang:
            set(mock::state, L"Blocking");
            Sleep(4000);
            set(mock::state, L"Responsive");
            break;
        case mock::duplicate:
        case mock::duplicate2:
            set(mock::state, L"Duplicate clicked");
            break;
        case mock::input:
            if (notification == BN_DOUBLECLICKED) {
                ++doubles;
                set(mock::state, L"DoubleClick");
            }
            if (notification == BN_CLICKED) ++clicks;
            set(mock::inputState, std::to_wstring(clicks) + L"/" + std::to_wstring(doubles));
            break;
        case mock::check:
            if (notification == BN_CLICKED)
                set(mock::state, IsDlgButtonChecked(window, mock::check) == BST_CHECKED ? L"Delay:On" : L"Delay:Off");
            break;
        case mock::quit:
            DestroyWindow(window);
            break;
        }
    }

    void timer(WPARAM id) {
        KillTimer(window, id);
        if (id == applyTimer) {
            delayedApply = false;
            set(mock::applied, pendingParameter);
            set(mock::state, L"Applied");
        } else if (id == completeTimer) {
            running = false;
            const bool fail = SendDlgItemMessageW(window, mock::mode, CB_GETCURSEL, 0, 0) == 1;
            set(mock::state, (fail ? L"Failed:" : L"Completed:") + std::to_wstring(run));
        }
    }
};

LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) {
        const auto create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        const auto target = static_cast<Target*>(create->lpCreateParams);
        target->window = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(target));
    }
    const auto target = reinterpret_cast<Target*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!target) return DefWindowProcW(window, message, wparam, lparam);
    try {
        switch (message) {
        case WM_CREATE:
            target->create();
            return 0;
        case WM_COMMAND:
            target->command(LOWORD(wparam), HIWORD(wparam));
            return 0;
        case WM_NOTIFY: {
            const auto header = reinterpret_cast<const NMHDR*>(lparam);
            if (header->idFrom == mock::list && header->code == LVN_ITEMCHANGED) {
                const auto changed = reinterpret_cast<const NMLISTVIEW*>(lparam);
                if (!(changed->uOldState & LVIS_SELECTED) && (changed->uNewState & LVIS_SELECTED))
                    target->set(mock::state, L"Selected:Reference signal");
            }
            return 0;
        }
        case WM_TIMER:
            target->timer(wparam);
            return 0;
        case 0x02E0: { // WM_DPICHANGED, sent by newer Windows only
            const auto rect = reinterpret_cast<const RECT*>(lparam);
            SetWindowPos(window, nullptr, rect->left, rect->top, rect->right - rect->left,
                         rect->bottom - rect->top, SWP_NOZORDER | SWP_NOACTIVATE);
            target->arrange(LOWORD(wparam));
            return 0;
        }
        case WM_DESTROY:
            PostQuitMessage(target->rebuilding ? rebuildExit : 0);
            return 0;
        case mock::rebuildWindow:
            target->rebuilding = true;
            DestroyWindow(window);
            return 0;
        case mock::holdCompletion:
            target->holdRun = wparam != 0;
            return 0;
        }
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Mock window: %s\n", error.what());
        if (message == WM_CREATE) {
            target->initError = "initialize mock controls";
            return -1;
        }
        PostQuitMessage(1);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

struct DestroyAccelerator {
    void operator()(HACCEL table) const noexcept { DestroyAcceleratorTable(table); }
};

int runWindow(HINSTANCE instance, int show) {
    Target target;
    constexpr DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    const HWND window = CreateWindowExW(0, mock::windowClass, L"Automation Mock Target", style,
                                         CW_USEDEFAULT, CW_USEDEFAULT, 590, 390,
                                         nullptr, nullptr, instance, &target);
    s0::win(window != nullptr, target.initError ? target.initError : "create mock window");
    const UINT dpi = s0::windowDpi(window);
    RECT rect{0, 0, MulDiv(562, dpi, 96), MulDiv(320, dpi, 96)};
    AdjustWindowRectEx(&rect, style, TRUE, 0);
    SetWindowPos(window, nullptr, 0, 0, rect.right - rect.left, rect.bottom - rect.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    ShowWindow(window, show);
    UpdateWindow(window);

    ACCEL apply{FVIRTKEY | FCONTROL, 'R', mock::apply};
    std::unique_ptr<std::remove_pointer_t<HACCEL>, DestroyAccelerator>
        shortcuts(CreateAcceleratorTableW(&apply, 1));
    s0::win(shortcuts != nullptr, "CreateAcceleratorTableW");
    MSG message{};
    BOOL result;
    while ((result = GetMessageW(&message, nullptr, 0, 0)) > 0) {
        if (!TranslateAcceleratorW(window, shortcuts.get(), &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    s0::win(result == 0, "GetMessageW");
    return static_cast<int>(message.wParam);
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    try {
        INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_LISTVIEW_CLASSES | ICC_TREEVIEW_CLASSES};
        s0::win(InitCommonControlsEx(&controls) != FALSE, "InitCommonControlsEx");
        WNDCLASSW type{};
        type.hInstance = instance;
        type.lpszClassName = mock::windowClass;
        type.lpfnWndProc = windowProc;
        type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        type.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
        s0::win(RegisterClassW(&type) != 0, "RegisterClassW");

        int result;
        do { result = runWindow(instance, show); } while (result == rebuildExit);
        return result;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL: %s\n", error.what());
        return 1;
    }
}
