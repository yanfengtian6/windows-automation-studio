#include "project_view.hpp"
#include "workflow.hpp"

#include <commctrl.h>
#include <commdlg.h>
#include <algorithm>

namespace s1 {
namespace {

using namespace project_controls;
constexpr wchar_t const* actions[]{L"FindWindow", L"WaitWindow", L"ActivateWindow", L"FindElement", L"WaitElement",
    L"Invoke", L"Click", L"DoubleClick", L"SetValue", L"GetValue", L"ReadProperty", L"SendKeys",
    L"Shortcut", L"Select", L"Toggle", L"WaitChange", L"Assert", L"If", L"Repeat", L"While", L"Group", L"SetLocal"};

std::string contents(HWND window) {
    const int count = GetWindowTextLengthW(window);
    require(count <= 48000, "Limit", "project editor text exceeded its limit");
    std::wstring value(count + 1, L'\0');
    value.resize(GetWindowTextW(window, value.data(), count + 1));
    return utf8(value);
}

std::string choice(HWND window) {
    const LRESULT index = SendMessageW(window, CB_GETCURSEL, 0, 0);
    if (index == CB_ERR) return {};
    const LRESULT count = SendMessageW(window, CB_GETLBTEXTLEN, index, 0);
    require(count >= 0 && count < 200, "InvalidProject", "invalid selection");
    std::wstring text(static_cast<size_t>(count) + 1, L'\0');
    SendMessageW(window, CB_GETLBTEXT, index, reinterpret_cast<LPARAM>(text.data()));
    text.resize(static_cast<size_t>(count));
    return utf8(text);
}

void select(HWND combo, const std::string& key) {
    const auto value = wide(key);
    const auto index = SendMessageW(combo, CB_FINDSTRINGEXACT, static_cast<WPARAM>(-1),
                                    reinterpret_cast<LPARAM>(value.c_str()));
    SendMessageW(combo, CB_SETCURSEL, index, 0);
}

std::wstring readable(const Json& document) {
    std::string result = "{";
    bool first = true;
    for (const auto& [key, value] : document.fields()) {
        if (!first) result += ",";
        result += "\r\n  " + Json(key).dump() + ": " + value.dump();
        first = false;
    }
    return wide(result + "\r\n}");
}

void placeJson(HWND destination, const Json& value) {
    SetWindowTextW(destination, readable(value).c_str());
}

Json without(const Json& json, const char* key) {
    auto object = json.fields();
    object.erase(key);
    return object;
}

Json newFlow(std::string id) {
    return Json::object({{"id", id}, {"name", id}, {"inputs", Json::object()},
        {"steps", Json::array({Json::object({{"id", "window"}, {"action", "FindWindow"}})})},
        {"outputs", Json::array()}, {"timeoutMs", 8000}, {"onError", "Stop"}});
}

} // namespace

void ProjectView::open(HWND owner, Submit submit, Json seed) {
    submit_ = std::move(submit);
    seed_ = std::move(seed);
    if (!window_) {
        WNDCLASSW window{};
        window.hInstance = GetModuleHandleW(nullptr);
        window.lpszClassName = viewClass;
        window.lpfnWndProc = dispatch;
        window.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        window.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
        if (!RegisterClassW(&window) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            throw Error("Studio", "cannot register the project editor");
        const auto dpi = s0::windowDpi(owner);
        window_ = CreateWindowExW(WS_EX_CONTROLPARENT, viewClass, L"项目与流程", WS_OVERLAPPEDWINDOW,
            CW_USEDEFAULT, CW_USEDEFAULT, MulDiv(870, dpi, 96), MulDiv(610, dpi, 96), owner, nullptr, window.hInstance, this);
        require(window_ != nullptr, "Studio", "cannot open project editor");
    }
    ShowWindow(window_, SW_SHOW);
    SetForegroundWindow(window_);
}

void ProjectView::update(const std::wstring& status) {
    status_ = status.substr(0, 256);
    if (window_) SetWindowTextW(control(state), status_.c_str());
}

bool ProjectView::dialog(MSG& message) const {
    return window_ && IsWindowVisible(window_) && (message.hwnd == window_ || IsChild(window_, message.hwnd)) &&
           IsDialogMessageW(window_, &message);
}

LRESULT CALLBACK ProjectView::dispatch(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_NCCREATE) {
        auto view = static_cast<ProjectView*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        view->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(view));
    }
    if (auto view = reinterpret_cast<ProjectView*>(GetWindowLongPtrW(window, GWLP_USERDATA))) {
        try { return view->handle(message, wp, lp); }
        catch (const std::exception& error) {
            if (message == WM_CREATE) return -1;
            MessageBoxW(window, wide(error.what()).c_str(), L"项目与流程", MB_OK | MB_ICONWARNING);
            return 0;
        }
    }
    return DefWindowProcW(window, message, wp, lp);
}

LRESULT ProjectView::handle(UINT message, WPARAM wp, LPARAM lp) {
    switch (message) {
    case WM_CREATE: create(); return 0;
    case WM_CLOSE: ShowWindow(window_, SW_HIDE); return 0;
    case WM_DESTROY:
        if (font_) DeleteObject(font_);
        font_ = nullptr;
        return 0;
    case WM_COMMAND: command(LOWORD(wp), HIWORD(wp)); return 0;
    case WM_SIZE: layout(); return 0;
    case WM_GETMINMAXINFO: {
        const auto info = reinterpret_cast<MINMAXINFO*>(lp);
        const auto dpi = s0::windowDpi(window_);
        info->ptMinTrackSize = {MulDiv(760, dpi, 96), MulDiv(545, dpi, 96)};
        return 0;
    }
    case 0x02E0: {
        const auto bounds = reinterpret_cast<const RECT*>(lp);
        SetWindowPos(window_, nullptr, bounds->left, bounds->top, bounds->right - bounds->left,
                     bounds->bottom - bounds->top, SWP_NOZORDER | SWP_NOACTIVATE);
        layout();
        return 0;
    }
    }
    return DefWindowProcW(window_, message, wp, lp);
}

HWND ProjectView::control(int id) const { return GetDlgItem(window_, id); }

void ProjectView::create() {
    const auto add = [&](int id, const wchar_t* type, const wchar_t* title, DWORD style, DWORD ex = 0) {
        s0::win(CreateWindowExW(ex, type, title, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, window_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr) != nullptr,
            "create project control");
    };
    const auto button = [&](int id, const wchar_t* title) { add(id, L"BUTTON", title, BS_PUSHBUTTON | WS_TABSTOP); };
    const auto label = [&](int id, const wchar_t* title) { add(id, L"STATIC", title, SS_LEFT); };
    const auto edit = [&](int id) {
        add(id, L"EDIT", L"", ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN | WS_VSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE);
        SendMessageW(control(id), EM_SETLIMITTEXT, 48000, 0);
    };
    const auto combo = [&](int id) { add(id, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL); };
    button(newProject, L"新建"); button(openProject, L"打开"); button(saveProject, L"保存");
    button(saveAs, L"另存"); button(importProject, L"导入"); button(exportProject, L"导出");
    label(metadataLabel, L"项目名称、版本、目标及元素资源"); edit(metadata); button(syncResources, L"同步元素");
    label(flowLabel, L"选择流程"); combo(flowChoice); button(addFlow, L"新增流程");
    label(flowConfigLabel, L"流程名称、输入定义、超时及最终验证"); edit(flowConfig);
    label(stepLabel, L"步骤顺序");
    add(stepList, L"LISTBOX", L"", LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE);
    button(addStep, L"新增步骤"); button(editStep, L"应用编辑"); button(deleteStep, L"删除");
    button(upStep, L"上移"); button(downStep, L"下移");
    label(actionLabel, L"动作"); combo(action); label(elementLabel, L"元素"); combo(element);
    for (const auto value : actions) SendMessageW(control(action), CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(value));
    label(stepOptionsLabel, L"步骤参数、验证、条件、循环或输出（JSON）"); edit(stepOptions);
    label(inputLabel, L"本次运行输入（JSON）"); edit(inputValues);
    button(checkStep, L"验证选中步骤"); button(runFlow, L"运行流程"); button(cancelFlow, L"取消任务");
    label(state, L""); update(status_);
    document_ = seed_;
    saved_ = document_.dump();
    placeJson(control(metadata), without(document_, "flows"));
    selectFlow(0);
    layout();
}

void ProjectView::layout() {
    if (!control(state)) return;
    const auto dpi = s0::windowDpi(window_);
    const auto newFont = CreateFontW(-MulDiv(14, dpi, 96), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    if (newFont) {
        for (int id = newProject; id <= syncResources; ++id)
            SendMessageW(control(id), WM_SETFONT, reinterpret_cast<WPARAM>(newFont), FALSE);
        if (font_) DeleteObject(font_);
        font_ = newFont;
    }
    RECT bounds{};
    GetClientRect(window_, &bounds);
    const int w = MulDiv(bounds.right, 96, dpi), h = MulDiv(bounds.bottom, 96, dpi);
    const int left = w / 2, rightX = left + 8, right = w - rightX - 12, col = left - 20;
    const int mid = h * 42 / 100, bottom = h - 67;
    const auto put = [&](int id, int x, int y, int width, int height) {
        MoveWindow(control(id), MulDiv(x, dpi, 96), MulDiv(y, dpi, 96),
                   MulDiv((std::max)(width, 1), dpi, 96), MulDiv((std::max)(height, 1), dpi, 96), TRUE);
    };
    for (int id = newProject; id <= exportProject; ++id) put(id, 12 + (id - newProject) * 71, 10, 65, 27);
    put(metadataLabel, 12, 46, col - 90, 22); put(syncResources, col - 65, 39, 77, 25);
    put(metadata, 12, 68, col, mid - 75);
    put(flowLabel, rightX, 44, 77, 26);
    put(flowChoice, rightX + 77, 40, right - 165, 180); put(addFlow, w - 94, 39, 82, 27);
    put(flowConfigLabel, rightX, 71, right, 22); put(flowConfig, rightX, 93, right, mid - 100);
    put(stepLabel, 12, mid, col, 23); put(stepList, 12, mid + 21, col, bottom - mid - 98);
    const int stepButton = col / 5;
    for (int id = addStep; id <= downStep; ++id)
        put(id, 12 + (id - addStep) * stepButton, bottom - 72, stepButton - 4, 26);
    put(inputLabel, 12, bottom - 43, col, 20); put(inputValues, 12, bottom - 22, col, 54);
    put(actionLabel, rightX, mid, 44, 25); put(action, rightX + 44, mid - 3, right / 2 - 52, 200);
    put(elementLabel, rightX + right / 2, mid, 43, 25);
    put(element, rightX + right / 2 + 43, mid - 3, right / 2 - 43, 180);
    put(stepOptionsLabel, rightX, mid + 33, right, 22);
    put(stepOptions, rightX, mid + 55, right, bottom - mid - 56);
    const int runButton = right / 3;
    for (int id = checkStep; id <= cancelFlow; ++id)
        put(id, rightX + (id - checkStep) * runButton, bottom + 5, runButton - 4, 27);
    put(state, 12, h - 27, w - 24, 22);
}

void ProjectView::capture() {
    auto project = Json::parse(contents(control(metadata)));
    auto info = Json::parse(contents(control(flowConfig)));
    info["steps"] = document_.at("flows").items().at(flow_).at("steps");
    project["flows"] = document_.at("flows");
    project["flows"].items().at(flow_) = std::move(info);
    document_ = std::move(project);
}

void ProjectView::selectFlow(size_t index) {
    flow_ = index;
    SendMessageW(control(flowChoice), CB_RESETCONTENT, 0, 0);
    for (const auto& flow : document_.at("flows").items()) {
        const auto title = wide(flow.at("id").string());
        SendMessageW(control(flowChoice), CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(title.c_str()));
    }
    SendMessageW(control(flowChoice), CB_SETCURSEL, index, 0);
    placeJson(control(flowConfig), without(document_.at("flows").items().at(index), "steps"));
    SetWindowTextW(control(inputValues), L"{}");
    refreshSteps(0);
}

void ProjectView::refreshSteps(int selected) {
    SendMessageW(control(element), CB_RESETCONTENT, 0, 0);
    SendMessageW(control(element), CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L""));
    for (const auto& entry : document_.at("elements").fields()) {
        const auto label = wide(entry.first);
        SendMessageW(control(element), CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
    }
    SendMessageW(control(stepList), LB_RESETCONTENT, 0, 0);
    for (const auto& step : document_.at("flows").items().at(flow_).at("steps").items()) {
        const auto label = wide(step.at("id").string() + "   " + step.at("action").string() +
            (step.find("element") ? "   " + step.at("element").string() : ""));
        SendMessageW(control(stepList), LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
    }
    const auto count = SendMessageW(control(stepList), LB_GETCOUNT, 0, 0);
    selected = count > 0 ? (std::min)(selected, static_cast<int>(count - 1)) : -1;
    SendMessageW(control(stepList), LB_SETCURSEL, selected, 0);
    showStep(selected);
}

void ProjectView::showStep(int selected) {
    if (selected < 0) {
        SendMessageW(control(action), CB_SETCURSEL, 0, 0);
        select(control(element), "");
        placeJson(control(stepOptions), Json::object());
        return;
    }
    const auto& value = document_.at("flows").items().at(flow_).at("steps").items().at(selected);
    select(control(action), value.at("action").string());
    select(control(element), value.find("element") ? value.at("element").string() : "");
    placeJson(control(stepOptions), without(without(value, "action"), "element"));
}

void ProjectView::changeStep(int id) {
    capture();
    auto flow = document_.at("flows").items().at(flow_);
    auto& steps = flow["steps"].items();
    int index = static_cast<int>(SendMessageW(control(stepList), LB_GETCURSEL, 0, 0));
    if (id == addStep || id == editStep) {
        auto step = Json::parse(contents(control(stepOptions)));
        step["action"] = choice(control(action));
        const auto reference = choice(control(element));
        if (!reference.empty()) step["element"] = reference;
        else step = without(step, "element");
        if (id == addStep) {
            require(steps.size() < maxWorkflowSteps, "Limit", "step limit reached");
            if (!step.find("id") || std::any_of(steps.begin(), steps.end(), [&](const Json& previous) {
                return previous.at("id") == step.at("id"); })) step["id"] = utf8(uniqueName());
            steps.push_back(std::move(step));
            index = static_cast<int>(steps.size() - 1);
        } else if (index >= 0) steps.at(index) = std::move(step);
    } else if (index >= 0) {
        if (id == deleteStep) steps.erase(steps.begin() + index);
        else {
            const int next = index + (id == upStep ? -1 : 1);
            if (next >= 0 && static_cast<size_t>(next) < steps.size()) {
                std::swap(steps.at(index), steps.at(next));
                index = next;
            }
        }
    }
    document_["flows"].items().at(flow_) = std::move(flow);
    refreshSteps(index);
}

std::wstring ProjectView::fileDialog(bool writing) {
    wchar_t name[4096]{};
    OPENFILENAMEW chooser{};
    chooser.lStructSize = sizeof(chooser);
    chooser.hwndOwner = window_;
    chooser.lpstrFilter = L"流程项目 (*.json)\0*.json\0所有文件\0*.*\0";
    chooser.lpstrFile = name;
    chooser.nMaxFile = ARRAYSIZE(name);
    chooser.lpstrDefExt = L"json";
    chooser.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST |
        (writing ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    const auto picked = writing ? GetSaveFileNameW(&chooser) : GetOpenFileNameW(&chooser);
    if (!picked && CommDlgExtendedError()) throw Error("Studio", "project file dialog failed");
    return picked ? name : L"";
}

void ProjectView::load(const std::wstring& path, bool import) {
    auto bytes = fileRead(path);
    if (bytes.compare(0, 3, "\xEF\xBB\xBF") == 0) bytes.erase(0, 3);
    auto candidate = Json::parse(bytes);
    validateProject(candidate);
    document_ = std::move(candidate);
    path_ = import ? L"" : path;
    saved_ = import ? "" : document_.dump();
    placeJson(control(metadata), without(document_, "flows"));
    selectFlow(0);
    update(import ? L"已导入项目" : L"已打开项目 " + path);
}

void ProjectView::save(bool copy, bool choosePath) {
    capture();
    validateProject(document_);
    const auto path = copy || choosePath || path_.empty() ? fileDialog(true) : path_;
    if (path.empty()) return;
    writeAtomic(path, document_.dump());
    if (!copy) {
        path_ = path;
        saved_ = document_.dump();
    }
    update(copy ? L"已导出项目 " + path : L"已保存项目 " + path);
}

bool ProjectView::confirmReplace() const {
    return document_.dump() == saved_ || MessageBoxW(window_, L"当前项目有未保存的更改。继续替换？",
        L"项目与流程", MB_OKCANCEL | MB_DEFBUTTON2 | MB_ICONQUESTION) == IDOK;
}

void ProjectView::command(int id, int notification) {
    if (id == syncResources && notification == BN_CLICKED) {
        capture();
        const auto selected = static_cast<int>(SendMessageW(control(stepList), LB_GETCURSEL, 0, 0));
        refreshSteps(selected);
    } else if (id == stepList && notification == LBN_SELCHANGE)
        showStep(static_cast<int>(SendMessageW(control(stepList), LB_GETCURSEL, 0, 0)));
    else if (id == flowChoice && notification == CBN_SELCHANGE) {
        const auto index = SendMessageW(control(flowChoice), CB_GETCURSEL, 0, 0);
        if (index >= 0) {
            capture();
            selectFlow(static_cast<size_t>(index));
        }
    } else if (notification == BN_CLICKED && id >= newProject && id <= cancelFlow) {
        if (id == saveProject || id == saveAs || id == exportProject) save(id == exportProject, id == saveAs);
        else if (id == newProject || id == openProject || id == importProject) {
            bool validEdit = true;
            try { capture(); } catch (const Error&) { validEdit = false; }
            if (validEdit ? !confirmReplace() : MessageBoxW(window_, L"项目编辑区有无效的 JSON。放弃这些更改？",
                L"项目与流程", MB_OKCANCEL | MB_DEFBUTTON2 | MB_ICONQUESTION) != IDOK) return;
            if (id == newProject) {
                document_ = seed_;
                path_.clear();
                saved_ = document_.dump();
                placeJson(control(metadata), without(document_, "flows"));
                selectFlow(0);
                update(L"已创建项目");
            } else {
                const auto path = fileDialog(false);
                if (!path.empty()) load(path, id == importProject);
            }
        } else if (id == addFlow) {
            capture();
            auto& flows = document_["flows"].items();
            require(flows.size() < 10, "Limit", "flow limit reached");
            flows.push_back(newFlow(utf8(uniqueName())));
            selectFlow(flows.size() - 1);
        } else if (id >= addStep && id <= downStep) changeStep(id);
        else if (id == cancelFlow) submit_(Json{}, false);
        else if (id == runFlow || id == checkStep) {
            capture();
            const auto flow = document_.at("flows").items().at(flow_).at("id").string();
            const auto inputs = Json::parse(contents(control(inputValues)));
            compileWorkflow(document_, flow, inputs);
            auto args = Json::object({{"project", document_}, {"flow", flow}, {"inputs", inputs}});
            if (id == checkStep) {
                const int step = static_cast<int>(SendMessageW(control(stepList), LB_GETCURSEL, 0, 0));
                require(step >= 0, "InvalidProject", "select a step to verify");
                const auto& selected = document_.at("flows").items().at(flow_).at("steps").items().at(step);
                const auto& kind = selected.at("action").string();
                if (kind != "If" && kind != "Repeat" && kind != "While" && kind != "Group" && kind != "SetLocal")
                    args["stepId"] = selected.at("id");
            }
            submit_(std::move(args), id == checkStep);
        }
    }
}

} // namespace s1
