#pragma once

#include "window.hpp"

#include <functional>
#include <oleacc.h>
#include <uiautomation.h>
#include <wrl/client.h>

namespace s1 {

class Automation {
    using Element = Microsoft::WRL::ComPtr<IUIAutomationElement>;
public:
    explicit Automation(Target target);
    Json children(const Json& route, int offset);
    Json find(const std::string& term);
    Json pick();
    Json inspect(const Json& rule);
    Json inspectRef(const Json& route);
    Json runStep(const Json& step, const std::function<void()>& authorize);
    Json observe(const Json& description);
    Json verify(const Json& description, const Json& before, bool needsChange);
    Json windowObservation();
    Json checkStep(const Json& step);
    void validateVerification(const Json& plan);
    void requireIndependent(const Json& verification, const Json& step);

private:
    Element locate(const Json& rule);
    Element reference(const Json& route);
    Json describe(const Element& element);
    Json trail(const Element& element);
    Json property(const Element& element, std::string_view name);
    bool isWithin(const Element& element, const Element& ancestor);
    bool equal(const Element& left, const Element& right);
    void requireOperable(const Element& element);
    HWND nativeWindow(const Element& element);
    void guardInput(HWND expectedFocus = nullptr);
    void input(INPUT* events, UINT count, bool& releasesConfirmed);
    POINT mousePoint(const Element& element);

    Target target_;
    Microsoft::WRL::ComPtr<IUIAutomation> uia_;
    Microsoft::WRL::ComPtr<IUIAutomationTreeWalker> walker_;
    Element root_;
};

} // namespace s1
