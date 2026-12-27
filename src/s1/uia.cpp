#include "uia.hpp"
#include "workflow.hpp"
#include "schema.hpp"

#include <oleacc.h>

#include <algorithm>
#include <array>
#include <deque>

namespace s1 {
namespace {

using Microsoft::WRL::ComPtr;
using Element = ComPtr<IUIAutomationElement>;
using namespace s0;

struct Variant {
    VARIANT value{};
    ~Variant() { VariantClear(&value); }
    Variant() = default;
    Variant(const Variant&) = delete;
    Variant& operator=(const Variant&) = delete;
};

struct FreeString { void operator()(wchar_t* value) const noexcept { SysFreeString(value); } };
using BString = std::unique_ptr<wchar_t, FreeString>;
struct FreeArray { void operator()(SAFEARRAY* value) const noexcept { SafeArrayDestroy(value); } };

Json observed(Json value) { return Json::object({{"status", "Available"}, {"value", std::move(value)}}); }
Json unavailable() { return Json::object({{"status", "Unavailable"}, {"value", Json{}}}); }
Json propertyError(HRESULT code) {
    return Json::object({{"status", "Error"}, {"value", Json{}}, {"hresult", static_cast<int64_t>(code)}});
}
const Json* available(const Json& observation) {
    return observation.at("status").string() == "Available" ? &observation.at("value") : nullptr;
}

constexpr std::array standardProperties{
    std::pair{"Name", UIA_NamePropertyId}, std::pair{"AutomationId", UIA_AutomationIdPropertyId},
    std::pair{"ControlType", UIA_ControlTypePropertyId}, std::pair{"ClassName", UIA_ClassNamePropertyId},
    std::pair{"ProcessId", UIA_ProcessIdPropertyId}, std::pair{"IsEnabled", UIA_IsEnabledPropertyId},
    std::pair{"IsOffscreen", UIA_IsOffscreenPropertyId}, std::pair{"Value", UIA_ValueValuePropertyId},
    std::pair{"ValueIsReadOnly", UIA_ValueIsReadOnlyPropertyId}, std::pair{"LocalizedControlType", UIA_LocalizedControlTypePropertyId}
};
constexpr std::array patterns{
    std::pair{"Invoke", UIA_InvokePatternId}, std::pair{"Value", UIA_ValuePatternId},
    std::pair{"Selection", UIA_SelectionPatternId}, std::pair{"SelectionItem", UIA_SelectionItemPatternId},
    std::pair{"Toggle", UIA_TogglePatternId}, std::pair{"ExpandCollapse", UIA_ExpandCollapsePatternId},
    std::pair{"Scroll", UIA_ScrollPatternId}, std::pair{"ScrollItem", UIA_ScrollItemPatternId},
    std::pair{"RangeValue", UIA_RangeValuePatternId}, std::pair{"Text", UIA_TextPatternId},
    std::pair{"LegacyIAccessible", UIA_LegacyIAccessiblePatternId}, std::pair{"Window", UIA_WindowPatternId},
    std::pair{"Grid", UIA_GridPatternId}, std::pair{"GridItem", UIA_GridItemPatternId},
    std::pair{"Table", UIA_TablePatternId}, std::pair{"TableItem", UIA_TableItemPatternId},
    std::pair{"Transform", UIA_TransformPatternId}, std::pair{"Dock", UIA_DockPatternId}
};

template<class Pattern>
ComPtr<Pattern> mode(const Element& element, PATTERNID identifier) {
    ComPtr<Pattern> result;
    const auto status = element->GetCurrentPatternAs(identifier, IID_PPV_ARGS(&result));
    if (status == UIA_E_NOTSUPPORTED || status == E_NOTIMPL) return nullptr;
    com(status, "read UIA pattern");
    return result;
}

std::string runtimeId(const Element& element) {
    SAFEARRAY* allocated = nullptr;
    com(element->GetRuntimeId(&allocated), "read UIA RuntimeId");
    std::unique_ptr<SAFEARRAY, FreeArray> values(allocated);
    require(values && SafeArrayGetDim(values.get()) == 1, "Unavailable", "UIA RuntimeId is unavailable");
    LONG first = 0, last = 0;
    com(SafeArrayGetLBound(values.get(), 1, &first), "RuntimeId lower bound");
    com(SafeArrayGetUBound(values.get(), 1, &last), "RuntimeId upper bound");
    require(last >= first && static_cast<int64_t>(last) - first < 32, "Limit", "RuntimeId length");
    std::string result;
    for (LONG index = first; index <= last; ++index) {
        LONG part = 0;
        com(SafeArrayGetElement(values.get(), &index, &part), "RuntimeId value");
        result += std::to_string(part) + "/";
    }
    return result;
}

RECT rectangle(const Element& element) {
    RECT bounds{};
    com(element->get_CurrentBoundingRectangle(&bounds), "UIA bounding rectangle");
    return bounds;
}

std::wstring klass(HWND window) {
    wchar_t className[128]{};
    if (window) GetClassNameW(window, className, ARRAYSIZE(className));
    return className;
}

DWORD_PTR message(HWND window, UINT type, WPARAM wparam = 0, LPARAM lparam = 0) {
    DWORD_PTR result = 0;
    win(SendMessageTimeoutW(window, type, wparam, lparam, SMTO_ABORTIFHUNG | SMTO_BLOCK | SMTO_ERRORONEXIT,
                            650, &result) != 0, "bounded Win32 control message");
    return result;
}

std::string readEdit(HWND edit) {
    const auto length = message(edit, WM_GETTEXTLENGTH);
    require(length <= 1024, "Limit", "Win32 edit value too large");
    std::wstring buffer(length + 1, L'\0');
    const auto received = message(edit, WM_GETTEXT, buffer.size(), reinterpret_cast<LPARAM>(buffer.data()));
    require(received < buffer.size(), "Unavailable", "invalid Win32 readback length");
    buffer.resize(received);
    return utf8(buffer);
}

INPUT mouse(DWORD flags, LONG x = 0, LONG y = 0) {
    INPUT item{};
    item.type = INPUT_MOUSE;
    item.mi.dwFlags = flags;
    item.mi.dx = x;
    item.mi.dy = y;
    return item;
}

INPUT key(wchar_t ch, bool released) {
    INPUT item{};
    item.type = INPUT_KEYBOARD;
    item.ki.wScan = ch;
    item.ki.dwFlags = KEYEVENTF_UNICODE | (released ? KEYEVENTF_KEYUP : 0);
    return item;
}

Json actionResult(const char* state, const char* driver, Json detail = Json{}, bool cleanup = true) {
    return Json::object({{"status", state}, {"driver", driver}, {"detail", std::move(detail)},
                         {"inputReleased", cleanup}});
}

} // namespace

Automation::Automation(Target target) : target_(std::move(target)) {
    checkTarget(target_, false);
    com(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&uia_)), "create UIA client");
    com(uia_->get_ControlViewWalker(&walker_), "UIA control view");
    com(uia_->ElementFromHandle(target_.hwnd, &root_), "UIA root");
    require(root_ != nullptr, "Unavailable", "target has no UIA root");
}

bool Automation::equal(const Element& left, const Element& right) {
    BOOL same = FALSE;
    com(uia_->CompareElements(left.Get(), right.Get(), &same), "compare elements");
    return same != FALSE;
}

bool Automation::isWithin(const Element& element, const Element& ancestor) {
    Element next = element;
    for (int depth = 0; next && depth <= 14; ++depth) {
        if (equal(next, ancestor)) return true;
        Element parent;
        com(walker_->GetParentElement(next.Get(), &parent), "UIA element ancestry");
        next = std::move(parent);
    }
    return false;
}

Json Automation::property(const Element& element, std::string_view name) {
    if (name == "ToggleState" || name == "SelectionState") {
        try {
            if (name == "ToggleState") {
                const auto toggle = mode<IUIAutomationTogglePattern>(element, UIA_TogglePatternId);
                if (!toggle) return unavailable();
                ToggleState state{};
                const auto hr = toggle->get_CurrentToggleState(&state);
                if (FAILED(hr)) return propertyError(hr);
                return observed(state == ToggleState_On ? "On" : state == ToggleState_Off ? "Off" : "Indeterminate");
            }
            const auto selected = mode<IUIAutomationSelectionItemPattern>(element, UIA_SelectionItemPatternId);
            if (!selected) return unavailable();
            BOOL state = FALSE;
            const auto hr = selected->get_CurrentIsSelected(&state);
            return FAILED(hr) ? propertyError(hr) : observed(state != FALSE);
        } catch (const std::exception& error) {
            return Json::object({{"status", "Error"}, {"value", Json{}}, {"message", error.what()}});
        }
    }
    if (name == "BoundingRectangle") {
        RECT bounds{};
        const HRESULT hr = element->get_CurrentBoundingRectangle(&bounds);
        if (FAILED(hr)) return propertyError(hr);
        if (bounds.right <= bounds.left || bounds.bottom <= bounds.top) return unavailable();
        return observed(Json::array({static_cast<int>(bounds.left), static_cast<int>(bounds.top),
                                     static_cast<int>(bounds.right), static_cast<int>(bounds.bottom)}));
    }
    if (name == "Patterns") {
        Json::Array supported;
        HRESULT firstError = S_OK;
        for (const auto& [label, id] : patterns) {
            ComPtr<IUnknown> pattern;
            const auto hr = element->GetCurrentPattern(id, &pattern);
            if (FAILED(hr) && SUCCEEDED(firstError)) firstError = hr;
            if (SUCCEEDED(hr) && pattern) supported.emplace_back(label);
        }
        if (FAILED(firstError))
            return Json::object({{"status", "Error"}, {"value", std::move(supported)},
                                 {"hresult", static_cast<int64_t>(firstError)}});
        return observed(std::move(supported));
    }
    for (const auto& [label, id] : standardProperties) {
        if (label != name) continue;
        Variant value;
        const HRESULT hr = element->GetCurrentPropertyValueEx(id, TRUE, &value.value);
        if (FAILED(hr)) return propertyError(hr);
        switch (value.value.vt) {
        case VT_BSTR:
            if (!value.value.bstrVal) return observed("");
            if (SysStringLen(value.value.bstrVal) > 1024) return propertyError(E_BOUNDS);
            return observed(utf8(std::wstring_view(value.value.bstrVal, SysStringLen(value.value.bstrVal))));
        case VT_I4: return observed(static_cast<int64_t>(value.value.lVal));
        case VT_BOOL: return observed(value.value.boolVal == VARIANT_TRUE);
        default: return unavailable();
        }
    }
    throw Error("InvalidField", "unknown element property");
}

Json Automation::describe(const Element& element) {
    auto properties = Json::object();
    for (const auto* field : {"Name", "AutomationId", "ControlType", "ClassName", "ProcessId", "IsEnabled",
                              "IsOffscreen", "Value", "BoundingRectangle", "Patterns", "ValueIsReadOnly", "LocalizedControlType",
                              "ToggleState", "SelectionState"})
        properties[field] = property(element, field);
    auto selector = Json::object();
    const auto id = available(properties.at("AutomationId"));
    if (id && !id->string().empty() && id->string().size() <= 256) selector["id"] = *id;
    else {
        for (const auto& [name, key] : {std::pair{"Name", "name"}, std::pair{"ClassName", "class"}}) {
            const auto value = available(properties.at(name));
            if (value && !value->string().empty() && value->string().size() <= 256)
                selector[key] = *value;
        }
    }
    if (const auto type = available(properties.at("ControlType"))) selector["type"] = *type;
    Element child;
    com(walker_->GetFirstChildElement(element.Get(), &child), "probe UIA child presence");
    const auto readOnly = available(properties.at("ValueIsReadOnly"));
    const auto native = nativeWindow(element);
    const bool writable = readOnly ? !readOnly->boolean() :
        klass(native) == L"Edit" && !(GetWindowLongPtrW(native, GWL_STYLE) & ES_READONLY);
    return Json::object({{"key", runtimeId(element)}, {"selector", std::move(selector)},
                         {"properties", std::move(properties)}, {"expandable", child != nullptr}, {"writable", writable}});
}

Json Automation::trail(const Element& element) {
    Json::Array nodes;
    Element cursor = element;
    while (cursor && !equal(cursor, root_)) {
        require(nodes.size() < 12, "Limit", "element ancestry exceeds twelve controls");
        nodes.push_back(describe(cursor));
        Element parent;
        com(walker_->GetParentElement(cursor.Get(), &parent), "UIA parent");
        cursor = std::move(parent);
    }
    require(cursor != nullptr, "WindowStale", "element is not in the selected window");
    std::reverse(nodes.begin(), nodes.end());
    return nodes;
}

Automation::Element Automation::reference(const Json& route) {
    require(route.items().size() <= 12, "Limit", "reference path length");
    auto current = root_;
    for (const auto& key : route.items()) {
        require(!key.string().empty() && key.string().size() <= 400, "InvalidField", "invalid UIA reference");
        Element child;
        com(walker_->GetFirstChildElement(current.Get(), &child), "first reference child");
        unsigned visited = 0;
        while (child && runtimeId(child) != key.string()) {
            require(++visited <= 512, "Limit", "reference sibling budget exceeded");
            Element next;
            com(walker_->GetNextSiblingElement(child.Get(), &next), "next reference sibling");
            child = std::move(next);
        }
        require(child != nullptr, "ElementStale", "element has been recreated or removed");
        current = std::move(child);
    }
    return current;
}

Json Automation::children(const Json& route, int offset) {
    const auto parent = reference(route);
    Element child;
    com(walker_->GetFirstChildElement(parent.Get(), &child), "first UIA child");
    Json::Array result;
    for (int index = 0; child && result.size() < 24; ++index) {
        if (index >= offset) result.push_back(describe(child));
        Element next;
        com(walker_->GetNextSiblingElement(child.Get(), &next), "next UIA child");
        child = std::move(next);
    }
    return Json::object({{"nodes", std::move(result)}, {"more", child != nullptr}});
}

Json Automation::find(const std::string& term) {
    const auto wanted = wide(term);
    std::deque<Element> pending{root_};
    Json::Array hits;
    size_t visited = 0;
    bool capped = false;
    while (!pending.empty() && visited < 160 && hits.size() < 12) {
        auto element = std::move(pending.front());
        pending.pop_front();
        ++visited;
        if (!equal(element, root_)) {
            const auto name = property(element, "Name");
            const auto id = property(element, "AutomationId");
            const auto contains = [&](const Json* value) { return value && wide(value->string()).find(wanted) != std::wstring::npos; };
            if (contains(available(name)) || contains(available(id))) hits.push_back(trail(element));
        }
        Element child;
        com(walker_->GetFirstChildElement(element.Get(), &child), "search first child");
        for (; child && pending.size() < 160;) {
            pending.push_back(child);
            Element next;
            com(walker_->GetNextSiblingElement(child.Get(), &next), "search next sibling");
            child = std::move(next);
        }
        capped |= child != nullptr;
    }
    return Json::object({{"matches", std::move(hits)}, {"truncated", capped || !pending.empty()}});
}

Json Automation::pick() {
    POINT cursor{};
    win(GetCursorPos(&cursor) != FALSE, "read cursor position");
    require(GetAncestor(WindowFromPoint(cursor), GA_ROOT) == target_.hwnd, "OutsideTarget", "cursor is outside target");
    Element hit;
    com(uia_->ElementFromPoint(cursor, &hit), "UIA point selection");
    require(hit != nullptr && isWithin(hit, root_), "OutsideTarget", "UIA point is outside target");
    require(!equal(hit, root_), "OutsideTarget", "cursor is over the root window");
    return Json::object({{"trail", trail(hit)}});
}

Automation::Element Automation::locate(const Json& rule) {
    validateRule(rule);
    constexpr std::array mapping{std::pair{"name", "Name"}, std::pair{"id", "AutomationId"},
                                  std::pair{"type", "ControlType"}, std::pair{"class", "ClassName"}};
    for (const auto& path : rule.at("candidates").items()) {
        std::vector<Element> parents{root_};
        unsigned examined = 0;
        for (const auto& selector : path.items()) {
            std::vector<Element> matches;
            for (const auto& parent : parents) {
                Element child;
                com(walker_->GetFirstChildElement(parent.Get(), &child), "locate first child");
                while (child) {
                    require(++examined <= 512, "Limit", "locator budget exceeded before uniqueness could be established");
                    bool match = true;
                    for (const auto& [key, name] : mapping) {
                        if (const auto expected = selector.find(key)) {
                            const auto observed = property(child, name);
                            const auto actual = available(observed);
                            if (!actual || *actual != *expected) { match = false; break; }
                        }
                    }
                    if (match) matches.push_back(child);
                    Element next;
                    com(walker_->GetNextSiblingElement(child.Get(), &next), "locate next sibling");
                    child = std::move(next);
                }
            }
            parents = std::move(matches);
            if (parents.empty()) break;
        }
        require(parents.size() <= 1, "Ambiguous", "more than one element matched the locator");
        if (!parents.empty()) return parents.front();
    }
    throw Error("NoMatch", "no element matched the locator");
}

Json Automation::inspect(const Json& rule) { return Json::object({{"trail", trail(locate(rule))}}); }
Json Automation::inspectRef(const Json& route) { return Json::object({{"trail", trail(reference(route))}}); }

void Automation::requireOperable(const Element& element) {
    checkTarget(target_, true);
    require(isWithin(element, root_), "ElementStale", "element no longer belongs to target");
    int pid = 0;
    com(element->get_CurrentProcessId(&pid), "UIA element process");
    require(static_cast<DWORD>(pid) == target_.pid, "AccessDenied", "element belongs to a different process");
    BOOL enabled = FALSE;
    com(element->get_CurrentIsEnabled(&enabled), "UIA element enabled");
    require(enabled != FALSE, "Unavailable", "element is disabled");
}

HWND Automation::nativeWindow(const Element& element) {
    UIA_HWND value = nullptr;
    com(element->get_CurrentNativeWindowHandle(&value), "native handle property");
    const auto window = reinterpret_cast<HWND>(value);
    DWORD pid = 0;
    if (!window || !GetWindowThreadProcessId(window, &pid) || pid != target_.pid ||
        GetAncestor(window, GA_ROOT) != target_.hwnd) return nullptr;
    return window;
}

void Automation::guardInput(HWND expectedFocus) {
    checkTarget(target_, true);
    require(GetForegroundWindow() == target_.hwnd, "Focus", "activate the target window before sending input");
    GUITHREADINFO info{};
    info.cbSize = sizeof(info);
    win(GetGUIThreadInfo(GetWindowThreadProcessId(target_.hwnd, nullptr), &info) != FALSE, "target focus");
    require(info.hwndActive == target_.hwnd && info.hwndFocus &&
            GetAncestor(info.hwndFocus, GA_ROOT) == target_.hwnd &&
            (!expectedFocus || info.hwndFocus == expectedFocus) &&
            (!info.hwndCapture || GetAncestor(info.hwndCapture, GA_ROOT) == target_.hwnd) &&
            !(info.flags & static_cast<DWORD>(GUI_INMENUMODE | GUI_POPUPMENUMODE | GUI_INMOVESIZE)),
            "Focus", "target focus, capture, or menu state changed");
    for (auto keyCode : {VK_SHIFT, VK_CONTROL, VK_MENU, VK_LWIN, VK_RWIN, VK_LBUTTON, VK_RBUTTON})
        require(!(GetAsyncKeyState(keyCode) & 0x8000), "Focus", "release held modifiers and mouse buttons");
}

void Automation::input(INPUT* events, UINT count, bool& releasesConfirmed) {
    const UINT sent = SendInput(count, events, sizeof(INPUT));
    if (sent == count) return;
    if ((sent % 2) != 0 && sent < count) releasesConfirmed = SendInput(1, &events[sent], sizeof(INPUT)) == 1;
    throw Error("PartialInput", "SendInput accepted " + std::to_string(sent) + " of " + std::to_string(count) + " events");
}

POINT Automation::mousePoint(const Element& element) {
    const auto bounds = rectangle(element);
    require(bounds.right > bounds.left && bounds.bottom > bounds.top, "Unavailable", "element has no visible bounds");
    const POINT point{bounds.left + (bounds.right - bounds.left) / 2, bounds.top + (bounds.bottom - bounds.top) / 2};
    require(GetAncestor(WindowFromPoint(point), GA_ROOT) == target_.hwnd, "Focus", "target element is obscured");
    Element hit;
    com(uia_->ElementFromPoint(point, &hit), "verify physical mouse hit");
    require(hit && isWithin(hit, element), "Focus", "physical hit did not resolve to the selected element");
    return point;
}

Json Automation::runStep(const Json& step, const std::function<void()>& authorize) {
    const auto& action = step.at("action").string();
    Element element;
    const char* driver = "UIA";
    bool sent = false;
    bool releasesConfirmed = true;
    try {
        if (action == "ActivateWindow") {
            driver = "Win32";
            checkTarget(target_, true);
            authorize();
            checkTarget(target_, true);
            sent = true;
            SetForegroundWindow(target_.hwnd);
            require(GetForegroundWindow() == target_.hwnd, "Focus", "Windows did not grant foreground");
        } else if (action == "Shortcut") {
            driver = "SendInput";
            require(step.at("value") == Json("Save"), "Unsupported", "unknown shortcut");
            guardInput();
            authorize();
            guardInput();
            INPUT keys[4]{};
            for (auto& event : keys) event.type = INPUT_KEYBOARD;
            keys[0].ki.wVk = keys[3].ki.wVk = VK_CONTROL;
            keys[1].ki.wVk = keys[2].ki.wVk = 'S';
            keys[2].ki.dwFlags = keys[3].ki.dwFlags = KEYEVENTF_KEYUP;
            const UINT count = SendInput(ARRAYSIZE(keys), keys, sizeof(INPUT));
            sent = count != 0;
            if (count != ARRAYSIZE(keys)) {
                if (count > 0) {
                    const UINT first = count == 2 ? 2 : 3;
                    releasesConfirmed = SendInput(4 - first, keys + first, sizeof(INPUT)) == 4 - first;
                }
                throw Error("PartialInput", "Save shortcut input was incomplete");
            }
        } else {
            element = locate(step.at("rule"));
            const HWND native = nativeWindow(element);
            if (action == "GetValue" || action == "ReadProperty") {
                auto result = property(element, action == "GetValue" ? "Value" : step.at("property").string());
                if (action == "GetValue" && !available(result) && klass(native) == L"Edit") {
                    driver = "Win32";
                    result = observed(readEdit(native));
                }
                return actionResult("NotDispatched", driver, std::move(result));
            }
            const auto begin = [&] {
                requireOperable(element);
                authorize();
                requireOperable(element);
            };
            if (action == "SetValue") {
                const auto value = wide(step.at("value").string());
                if (auto setter = mode<IUIAutomationValuePattern>(element, UIA_ValuePatternId)) {
                    BOOL readOnly = TRUE;
                    com(setter->get_CurrentIsReadOnly(&readOnly), "UIA Value read-only");
                    require(!readOnly, "Unsupported", "control value is read-only");
                    BString argument(SysAllocStringLen(value.data(), static_cast<UINT>(value.size())));
                    check(argument != nullptr, "allocate input value");
                    begin();
                    sent = true;
                    com(setter->SetValue(argument.get()), "set UIA Value");
                } else {
                    driver = "Win32";
                    require(klass(native) == L"Edit" && !(GetWindowLongPtrW(native, GWL_STYLE) & ES_READONLY),
                            "Unsupported", "no writable value provider");
                    begin();
                    sent = true;
                    require(message(native, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(value.c_str())) != 0,
                            "Unavailable", "edit did not accept value");
                }
            } else if (action == "Select" || action == "Toggle") {
                const auto selector = action == "Select" ? mode<IUIAutomationSelectionItemPattern>(element, UIA_SelectionItemPatternId) : nullptr;
                const auto toggle = action == "Toggle" ? mode<IUIAutomationTogglePattern>(element, UIA_TogglePatternId) : nullptr;
                require(selector || toggle, "Unsupported", "element lacks the requested selection or toggle mode");
                begin();
                sent = true;
                if (selector) com(selector->Select(), "UIA Select");
                else com(toggle->Toggle(), "UIA Toggle");
            } else if (action == "SendKeys") {
                driver = "SendInput";
                const auto targetValue = wide(step.at("value").string());
                std::vector<INPUT> sequence;
                for (const auto ch : targetValue) {
                    sequence.push_back(key(ch, false));
                    sequence.push_back(key(ch, true));
                }
                const auto requireFocus = [&] {
                    guardInput(native);
                    Element focused;
                    com(uia_->GetFocusedElement(&focused), "UIA current focus");
                    require(focused && equal(focused, element), "Focus", "selected element lacks keyboard focus");
                };
                guardInput();
                begin();
                guardInput();
                Element focused;
                com(uia_->GetFocusedElement(&focused), "read current keyboard focus");
                if (!focused || !equal(focused, element)) com(element->SetFocus(), "focus selected input control");
                requireFocus();
                sent = true;
                input(sequence.data(), static_cast<UINT>(sequence.size()), releasesConfirmed);
            } else {
                const auto invoke = action == "DoubleClick" ? nullptr : mode<IUIAutomationInvokePattern>(element, UIA_InvokePatternId);
                if (invoke) {
                    begin();
                    sent = true;
                    com(invoke->Invoke(), "UIA Invoke");
                } else if (action != "DoubleClick" && klass(native) == L"Button") {
                    driver = "Win32";
                    begin();
                    sent = true;
                    message(native, BM_CLICK);
                } else if (action == "Invoke") {
                    driver = "MSAA";
                    require(native != nullptr, "Unsupported", "element lacks a native MSAA object");
                    ComPtr<IAccessible> accessible;
                    com(AccessibleObjectFromWindow(native, static_cast<DWORD>(OBJID_CLIENT), IID_PPV_ARGS(&accessible)),
                        "read native MSAA object");
                    VARIANT self{};
                    self.vt = VT_I4;
                    self.lVal = CHILDID_SELF;
                    BSTR text = nullptr;
                    const HRESULT status = accessible->get_accDefaultAction(self, &text);
                    BString description(text);
                    require(SUCCEEDED(status) && description && *description, "Unsupported", "MSAA default action is unavailable");
                    begin();
                    sent = true;
                    com(accessible->accDoDefaultAction(self), "MSAA default action");
                } else {
                    driver = "SendInput";
                    guardInput();
                    mousePoint(element);
                    begin();
                    guardInput();
                    const auto point = mousePoint(element);
                    const LONG x = GetSystemMetrics(SM_XVIRTUALSCREEN);
                    const LONG y = GetSystemMetrics(SM_YVIRTUALSCREEN);
                    const LONG width = GetSystemMetrics(SM_CXVIRTUALSCREEN);
                    const LONG height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
                    require(width > 0 && height > 0 && point.x >= x && point.y >= y &&
                            point.x < x + width && point.y < y + height, "Focus", "element is outside virtual desktop");
                    const auto absolute = [](LONG offset, LONG span) {
                        return static_cast<LONG>((static_cast<int64_t>(offset) * 65536 + 32768) / span);
                    };
                    auto move = mouse(MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK,
                                      absolute(point.x - x, width), absolute(point.y - y, height));
                    win(SendInput(1, &move, sizeof(INPUT)) == 1, "move mouse to element");
                    guardInput();
                    POINT actual{};
                    win(GetCursorPos(&actual) != FALSE, "confirm mouse position");
                    require(std::abs(actual.x - point.x) <= 1 && std::abs(actual.y - point.y) <= 1 &&
                            GetAncestor(WindowFromPoint(actual), GA_ROOT) == target_.hwnd,
                            "Focus", "cursor moved before click");
                    INPUT clicks[]{mouse(MOUSEEVENTF_LEFTDOWN), mouse(MOUSEEVENTF_LEFTUP),
                                   mouse(MOUSEEVENTF_LEFTDOWN), mouse(MOUSEEVENTF_LEFTUP)};
                    sent = true;
                    input(clicks, action == "DoubleClick" ? 4 : 2, releasesConfirmed);
                }
            }
        }
        return actionResult("Dispatched", driver);
    } catch (const std::exception& error) {
        const auto typed = dynamic_cast<const Error*>(&error);
        return actionResult(sent ? "Unknown" : "NotDispatched", driver,
            Json::object({{"code", typed ? typed->code : "DriverError"}, {"message", error.what()}}), releasesConfirmed);
    }
}

void Automation::requireIndependent(const Json& verification, const Json& step) {
    const auto& action = step.at("action").string();
    if (usesArtifact(verification) || (action != "SetValue" && action != "SendKeys")) return;
    require(!equal(locate(verification.at("rule")), locate(step.at("rule"))), "VerificationRequired",
            "input echo cannot verify a side-effecting task");
}

void Automation::validateVerification(const Json& plan) {
    const auto verification = plan.find("verify");
    if (!verification || usesArtifact(*verification)) return;
    const auto verifyAt = locate(verification->at("rule"));
    for (const auto& step : plan.at("steps").items()) {
        const auto& action = step.at("action").string();
        if (action != "SetValue" && action != "SendKeys") continue;
        require(!equal(verifyAt, locate(step.at("rule"))), "VerificationRequired",
                "input echo cannot verify a side-effecting task");
    }
}

Json Automation::windowObservation() {
    checkTarget(target_, false);
    return observed(true);
}

Json Automation::checkStep(const Json& step) {
    if (const auto condition = step.find("condition")) return observe(*condition);
    const auto rule = step.find("rule");
    if (!rule) return windowObservation();
    const auto element = locate(*rule);
    const auto& action = step.at("action").string();
    if (action == "GetValue" || action == "ReadProperty") {
        const auto result = runStep(step, [] { throw Error("Protocol", "inspection must not request permission"); });
        const auto& detail = result.at("detail");
        if (const auto code = detail.find("code")) throw Error(code->string(), detail.at("message").string());
        return detail;
    }
    auto path = trail(element);
    const auto& node = path.items().back();
    if (dispatches(action)) requireOperable(element);
    const auto native = nativeWindow(element);
    if (action == "SetValue") require(node.at("writable").boolean(), "Unsupported", "control has no writable value");
    else if (action == "Select")
        require(mode<IUIAutomationSelectionItemPattern>(element, UIA_SelectionItemPatternId) != nullptr,
                "Unsupported", "control has no selection action");
    else if (action == "Toggle")
        require(mode<IUIAutomationTogglePattern>(element, UIA_TogglePatternId) != nullptr,
                "Unsupported", "control has no toggle action");
    else if (action == "Invoke")
        require(mode<IUIAutomationInvokePattern>(element, UIA_InvokePatternId) != nullptr || native,
                "Unsupported", "control has no accessible invocation route");
    else if (action == "DoubleClick" || (action == "Click" &&
             !mode<IUIAutomationInvokePattern>(element, UIA_InvokePatternId) && klass(native) != L"Button"))
        require(observationValue(node.at("properties").at("BoundingRectangle")) != nullptr,
                "Unavailable", "control has no usable hit rectangle");
    return Json::object({{"trail", std::move(path)}});
}

namespace {

std::string readArtifact(const Json& description) {
    wchar_t buffer[MAX_PATH]{};
    const DWORD length = GetTempPathW(ARRAYSIZE(buffer), buffer);
    require(length > 0 && length < ARRAYSIZE(buffer), "Artifact", "temporary directory is unavailable");
    const auto folder = std::wstring(buffer, length) + L"WindowsAutomationStudio-Workflow";
    const Handle root(CreateFileW(folder.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    const auto safeHandle = [](HANDLE handle, bool directory) {
        BY_HANDLE_FILE_INFORMATION info{};
        return GetFileInformationByHandle(handle, &info) &&
               !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
               ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) == directory &&
               (directory || (info.nNumberOfLinks == 1 && info.nFileSizeHigh == 0 && info.nFileSizeLow <= 4096));
    };
    require(root != nullptr && safeHandle(root.get(), true), "Artifact", "workflow artifact directory is unavailable");
    const auto path = folder + L"\\" + wide(description.at("artifact").string());
    const Handle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    require(file != nullptr && safeHandle(file.get(), false), "Artifact", "workflow artifact is inaccessible");
    char bytes[4097]{};
    DWORD count = 0;
    require(ReadFile(file.get(), bytes, sizeof(bytes), &count, nullptr) && count <= 4096,
            "Artifact", "workflow artifact could not be read within its limits");
    std::string text(bytes, count);
    if (text.compare(0, 3, "\xEF\xBB\xBF") == 0) text.erase(0, 3);
    require(text.find('\0') == std::string::npos, "Artifact", "workflow artifact is not UTF-8 text");
    wide(text);
    return text;
}

} // namespace

Json Automation::observe(const Json& description) {
    try {
        checkTarget(target_, false);
        auto result = usesArtifact(description) ? observed(readArtifact(description)) :
            property(locate(description.at("rule")), textField(description, "property", 32));
        result["sampleTick"] = static_cast<int64_t>(GetTickCount64());
        return result;
    } catch (const Error& error) {
        return Json::object({{"status", error.code == "NoMatch" ? "Unavailable" : "Error"},
            {"value", Json{}}, {"code", error.code}, {"message", error.what()},
            {"sampleTick", static_cast<int64_t>(GetTickCount64())}});
    }
}

Json Automation::verify(const Json& description, const Json& before, bool needsChange) {
    const auto end = deadline(static_cast<DWORD>(intField(description, "waitMs", 100, 5000)));
    Json evidence;
    do {
        evidence = verificationEvidence(description, before, observe(description), needsChange);
        if (evidence.at("status") == Json("Passed")) break;
        Sleep(60);
    } while (GetTickCount64() < end);
    return evidence;
}

} // namespace s1
