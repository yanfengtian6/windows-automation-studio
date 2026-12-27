#include "../src/s1/local.hpp"
#include "../src/s1/schema.hpp"
#include "../src/s1/studio_ids.hpp"
#include "../src/s1/window.hpp"
#include "../src/probes/mock_contract.hpp"

#include <commctrl.h>
#include <sddl.h>

namespace {

using namespace s0;
using namespace s1;
namespace ui = s1::studio_controls;

struct Search { DWORD pid; const wchar_t* kind; HWND found = nullptr; };
BOOL CALLBACK find(HWND window, LPARAM arg) {
    auto& search = *reinterpret_cast<Search*>(arg);
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    wchar_t label[128]{};
    if (pid != search.pid || GetClassNameW(window, label, ARRAYSIZE(label)) == 0
        || std::wcscmp(label, search.kind) != 0 || !IsWindowVisible(window)) return TRUE;
    search.found = window;
    return FALSE;
}

HWND lookup(DWORD pid, const wchar_t* kind) {
    Search search{pid, kind};
    EnumWindows(find, reinterpret_cast<LPARAM>(&search));
    return search.found;
}

HWND waitWindow(const platform::ManagedProcess& process, const wchar_t* kind) {
    HWND result = nullptr;
    check(poll(5000, [&] {
        if (WaitForSingleObject(process.process(), 0) == WAIT_OBJECT_0) {
            DWORD exit = 0;
            GetExitCodeProcess(process.process(), &exit);
            throw std::runtime_error("test fixture exited with " + std::to_string(exit));
        }
        result = lookup(process.pid(), kind);
        return result != nullptr;
    }), "test fixture window did not appear");
    return result;
}

DWORD_PTR send(HWND window, UINT message, WPARAM wparam = 0, LPARAM lparam = 0) {
    DWORD_PTR result = 0;
    require(window != nullptr, "TestFixture", "missing test window");
    win(SendMessageTimeoutW(window, message, wparam, lparam, SMTO_BLOCK | SMTO_ERRORONEXIT, 800, &result) != 0,
        "send to test fixture");
    return result;
}

std::wstring text(HWND window) {
    wchar_t value[16000]{};
    send(window, WM_GETTEXT, ARRAYSIZE(value), reinterpret_cast<LPARAM>(value));
    return value;
}

void set(HWND window, const std::wstring& value) {
    check(send(window, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(value.c_str())) != 0, "write test Studio control");
}

void command(HWND studio, int id, int notification = BN_CLICKED) {
    send(studio, WM_COMMAND, MAKEWPARAM(id, notification), reinterpret_cast<LPARAM>(GetDlgItem(studio, id)));
}

void focusStudio(HWND studio) {
    if (GetForegroundWindow() == studio) return;
    win(SetWindowPos(studio, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE) != FALSE,
        "show Studio test fixture");
    RECT client{};
    win(GetClientRect(studio, &client) != FALSE, "Studio client size");
    POINT point{client.right / 2, 5};
    win(ClientToScreen(studio, &point) && GetAncestor(WindowFromPoint(point), GA_ROOT) == studio,
        "Studio test fixture obscured");
    for (int key : {VK_LBUTTON, VK_RBUTTON, VK_CONTROL, VK_SHIFT, VK_MENU})
        check(!(GetAsyncKeyState(key) & 0x8000), "release keys before Studio focus test");
    win(SetCursorPos(point.x, point.y) != FALSE, "position cursor over Studio fixture");
    POINT actual{};
    win(GetCursorPos(&actual) && GetAncestor(WindowFromPoint(actual), GA_ROOT) == studio,
        "Studio test focus point changed");
    INPUT inputs[2]{};
    inputs[0].type = inputs[1].type = INPUT_MOUSE;
    inputs[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    inputs[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    const auto sent = SendInput(2, inputs, sizeof(INPUT));
    if (sent == 1) SendInput(1, &inputs[1], sizeof(INPUT));
    check(sent == 2 && poll(1600, [&] { return GetForegroundWindow() == studio; }),
          "Studio did not gain foreground for activation test");
    SetWindowPos(studio, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

void combo(HWND studio, int id, const wchar_t* label, bool notify = false) {
    const auto handle = GetDlgItem(studio, id);
    const auto index = send(handle, CB_FINDSTRINGEXACT, static_cast<WPARAM>(-1), reinterpret_cast<LPARAM>(label));
    check(index != static_cast<DWORD_PTR>(CB_ERR), "expected Studio choice is missing");
    send(handle, CB_SETCURSEL, index);
    if (notify) command(studio, id, CBN_SELCHANGE);
}

Json locator(Json selector) {
    return Json::object({{"v", 1}, {"candidates", Json::array({Json::array({std::move(selector)})})}});
}
Json locator(int id) { return locator(Json::object({{"id", std::to_string(id)}})); }
Json step(const char* action, Json rule, std::string value = {}) {
    auto result = Json::object({{"action", action}, {"rule", std::move(rule)}});
    if (!value.empty()) result["value"] = std::move(value);
    return result;
}
Json verify(int id, const char* value, int wait = 1000) {
    return Json::object({{"rule", locator(id)}, {"property", "Value"}, {"expected", value}, {"waitMs", wait}});
}

class Fixture {
public:
    explicit Fixture(std::wstring directory) : directory_(std::move(directory)) {
        ensureDirectory(directory_);
        elements_ = directory_ + L"\\elements.json";
        try {
            call(scope_, request("ping"), 180);
            throw Skip("another Agent is running on the current desktop");
        } catch (const Error& error) {
            if (error.code != "AgentUnavailable") throw;
        }
        launchAgent();
        launchMock();
    }

    Json rpc(const char* op, Json data = Json::object()) { return call(scope_, request(op, std::move(data))); }
    Json status(const std::string& id) { return rpc("status", Json::object({{"id", id}})); }
    Json await(const std::string& id, DWORD budget = 12000) {
        Json outcome;
        check(poll(budget, [&] { outcome = status(id); return terminal(outcome.at("status").string()); }),
              "task did not reach terminal state");
        std::printf("task %s %s %s\n", id.c_str(), outcome.at("status").string().c_str(),
                    outcome.at("code").string().c_str());
        return outcome;
    }
    Json plan(Json steps, Json verification = {}, int timeout = 6500) {
        auto result = Json::object({{"target", target}, {"steps", std::move(steps)}, {"timeoutMs", timeout}});
        if (!verification.null()) result["verify"] = std::move(verification);
        return result;
    }
    Json submit(const std::string& id, const Json& plan, const char* fault = "") {
        auto args = Json::object({{"id", id}, {"plan", plan}});
        if (*fault) args["testFault"] = fault;
        return rpc("submit", args);
    }
    template<class Action>
    void expectedError(const char* code, Action action) {
        try { action(); } catch (const Error& error) {
            if (error.code == code) return;
            throw std::runtime_error("expected " + std::string(code) + "; got " + error.code + " " + error.what());
        }
        throw std::runtime_error("expected Agent error " + std::string(code));
    }
    void launchStudio() {
        studioProcess = std::make_unique<platform::ManagedProcess>(platform::sibling(L"AutomationStudio.exe"),
            L"--test-profile " + elements_);
        studio = waitWindow(*studioProcess, ui::studioClass);
        check(poll(5000, [&] { return send(GetDlgItem(studio, ui::windows), LB_GETCOUNT) > 0; }),
              "Studio did not load the Agent window list");
    }
    void stopAgent() {
        rpc("shutdown");
        check(WaitForSingleObject(agent->process(), 3000) == WAIT_OBJECT_0 && agent->clean(), "Agent did not stop");
        agent.reset();
    }
    void launchMock() {
        mockProcess = std::make_unique<platform::ManagedProcess>(platform::sibling(L"AutomationMockTarget.exe"), L"");
        mockWindow = waitWindow(*mockProcess, mock::windowClass);
        check(poll(3000, [&] { return refreshTarget(); }), "Agent failed to enumerate mock target");
    }
    bool refreshTarget(const std::string& old = {}) {
        const auto listed = rpc("windows");
        for (const auto& row : listed.items()) {
            if (row.at("pid").number() != mockProcess->pid() || row.at("id") == Json(old)) continue;
            target = row.at("id").string();
            return true;
        }
        return false;
    }
    void launchAgent() {
        agent = std::make_unique<platform::ManagedProcess>(platform::sibling(L"AutomationAgent.exe"),
            L"--test-state " + platform::quoted(directory_));
        check(poll(4500, [&] {
            try { rpc("ping"); return true; } catch (const Error& error) {
                if (error.code != "AgentUnavailable") throw;
                return false;
            }
        }), "Agent test endpoint unavailable");
    }
    void chooseTarget() {
        const auto pid = L" · " + std::to_wstring(mockProcess->pid()) + L" · ";
        const auto list = GetDlgItem(studio, ui::windows);
        for (DWORD_PTR index = 0; index < send(list, LB_GETCOUNT); ++index) {
            wchar_t value[4096]{};
            send(list, LB_GETTEXT, index, reinterpret_cast<LPARAM>(value));
            if (std::wstring_view(value).find(pid) == std::wstring_view::npos) continue;
            send(list, LB_SETCURSEL, index);
            command(studio, ui::windows, LBN_SELCHANGE);
            check(poll(5000, [&] { return send(GetDlgItem(studio, ui::treeId), TVM_GETCOUNT) >= 10; }),
                  "Studio UI did not render target control tree");
            return;
        }
        throw std::runtime_error("Studio window list does not contain current mock PID");
    }
    Json resources() { return Json::parse(fileRead(elements_)).at("elements"); }
    void saveRule(int id, const wchar_t* name) {
        set(GetDlgItem(studio, ui::ruleBox), wide(locator(id).dump()));
        command(studio, ui::verifyRule);
        check(poll(5000, [&] {
            return text(GetDlgItem(studio, ui::details)).find(L"AutomationId  " + std::to_wstring(id)) != std::wstring::npos;
        }), "Studio rule verification did not locate expected control");
        set(GetDlgItem(studio, ui::resourceName), name);
        command(studio, ui::save);
        check(poll(1500, [&] { return hasField(resources(), utf8(name)); }), "Studio did not persist rule");
    }
    void studioApply(const wchar_t* parameter) {
        combo(studio, ui::resourceList, L"Frequency", true);
        combo(studio, ui::applyResource, L"Apply");
        combo(studio, ui::verifyResource, L"Applied");
        combo(studio, ui::actionId, L"SetValue", true);
        set(GetDlgItem(studio, ui::valueId), parameter);
        set(GetDlgItem(studio, ui::expectedValue), parameter);
        check(poll(5000, [&] { return IsWindowEnabled(GetDlgItem(studio, ui::run)) != FALSE; }),
              "Studio did not enable SetValue for the resolved writable control");
        command(studio, ui::run);
        check(poll(8000, [&] {
            const auto log = text(GetDlgItem(studio, ui::logBox));
            if (log.find(L"Failed") != std::wstring::npos || log.find(L"被拒绝") != std::wstring::npos)
                throw std::runtime_error("Studio failed: " + utf8(log));
            return log.find(L"Succeeded") != std::wstring::npos && log.find(L"Verified") != std::wstring::npos &&
                text(GetDlgItem(mockWindow, mock::applied)) == parameter;
        }), "Studio task did not independently verify applied parameter");
    }
    void terminate(platform::ManagedProcess& process) {
        win(TerminateProcess(process.process(), 77) != FALSE, "terminate owned test process");
        check(WaitForSingleObject(process.process(), 3000) == WAIT_OBJECT_0 && process.clean(), "test process did not exit");
    }
    std::wstring directory_, elements_;
    Scope scope_;
    std::string target;
    std::unique_ptr<platform::ManagedProcess> agent, mockProcess, studioProcess;
    HWND mockWindow = nullptr;
    HWND studio = nullptr;
};

void studioChain(Fixture& test) {
    test.launchStudio();
    test.chooseTarget();
    const HWND edit = GetDlgItem(test.mockWindow, mock::edit);
    command(test.studio, ui::pick);
    check(poll(3000, [&] {
        return text(GetDlgItem(test.studio, ui::pick)) == L"结束拾取";
    }), "Studio pick session did not start");
    ShowWindowAsync(test.studio, SW_MINIMIZE);
    SetWindowPos(test.mockWindow, HWND_TOPMOST, 20, 20, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
    SetForegroundWindow(test.mockWindow);
    RECT input{};
    win(GetWindowRect(edit, &input) != FALSE, "read mock edit bounds");
    const POINT center{(input.left + input.right) / 2, (input.top + input.bottom) / 2};
    check(poll(1500, [&] { return WindowFromPoint(center) == edit; }), "mock edit is obscured");
    win(SetCursorPos(center.x, center.y) != FALSE, "move cursor onto mock edit");
    HWND border = nullptr;
    check(poll(6000, [&] {
        border = lookup(test.studioProcess->pid(), ui::borderClass);
        RECT bounds{};
        return border && GetWindowRect(border, &bounds) && EqualRect(&input, &bounds)
            && WindowFromPoint(center) == edit;
    }), "Studio outline did not match mock bounds or pass through");
    const auto dpi = windowDpi(test.mockWindow);
    std::printf("outline bounds aligned at %dx%d, DPI %u\n", GetSystemMetrics(SM_CXSCREEN),
                GetSystemMetrics(SM_CYSCREEN), dpi);
    check(dpi == 144 && GetSystemMetrics(SM_CXSCREEN) == 1920 && GetSystemMetrics(SM_CYSCREEN) == 1080,
          "required 1920x1080 at 150 percent fixture was not active");
    send(test.studio, WM_HOTKEY, ui::confirmPick);
    check(poll(3000, [&] {
        return text(GetDlgItem(test.studio, ui::details)).find(L"AutomationId  100") != std::wstring::npos;
    }), "Studio did not select picked frequency edit");
    check(text(GetDlgItem(test.mockWindow, mock::applied)) == L"1"
          && text(GetDlgItem(test.mockWindow, mock::inputState)) == L"0/0", "pick unexpectedly mutated the mock");
    SetWindowPos(test.mockWindow, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    ShowWindowAsync(test.studio, SW_RESTORE);
    set(GetDlgItem(test.studio, ui::resourceName), L"Frequency");
    command(test.studio, ui::save);
    check(hasField(test.resources(), "Frequency"), "picked rule was not saved");
    test.saveRule(mock::apply, L"Apply");
    test.saveRule(mock::applied, L"Applied");
    test.studioApply(L"1575.42");
    const auto old = test.target;
    auto stalePlan = test.plan(Json::array({step("GetValue", locator(mock::edit))}));
    send(test.mockWindow, mock::rebuildWindow);
    check(poll(4000, [&] { return test.refreshTarget(old); }), "same-process rebuild did not issue a new window reference");
    test.mockWindow = waitWindow(*test.mockProcess, mock::windowClass);
    test.expectedError("WindowStale", [&] { test.submit("rebuilt-window-stale", stalePlan); });
    send(test.mockWindow, WM_CLOSE);
    check(WaitForSingleObject(test.mockProcess->process(), 3000) == WAIT_OBJECT_0, "mock did not close");
    test.mockProcess.reset();
    test.expectedError("WindowStale", [&] { test.submit("stale-window", test.plan(Json::array({step("GetValue", locator(mock::edit))}))); });
    send(test.studio, WM_CLOSE);
    check(WaitForSingleObject(test.studioProcess->process(), 6000) == WAIT_OBJECT_0, "Studio did not exit normally");
    test.studioProcess.reset();
    test.launchMock();
    check(test.target != old, "restarted target reused the old instance reference");
    test.launchStudio();
    test.chooseTarget();
    test.studioApply(L"1234.56");
    combo(test.studio, ui::actionId, L"ActivateWindow", true);
    combo(test.studio, ui::verifyResource, L"独立验证元素");
    focusStudio(test.studio);
    command(test.studio, ui::run);
    check(poll(4000, [&] { return GetForegroundWindow() == test.mockWindow; }),
          "the explicit Studio activation task did not activate the mock");
    check(poll(3500, [&] { return !test.rpc("ping").at("busy").boolean(); }), "activation task did not finish");
    std::puts("Studio tree, physical pick, independent readback, saved locator and restart verified");
}

void actions(Fixture& test) {
    const auto expect = [&](const char* id, Json steps, Json evidence = {}) {
        test.submit(id, test.plan(std::move(steps), std::move(evidence)));
        const auto result = test.await(id);
        if (result.at("status") != Json("Succeeded"))
            throw std::runtime_error(std::string(id) + " failed: " + result.at("reason").string());
        return result;
    };
    const auto row = Json::object({{"v", 1}, {"candidates", Json::array({Json::array({
        Json::object({{"id", std::to_string(mock::list)}}), Json::object({{"name", "Reference signal"}})})})}});
    expect("select", Json::array({step("Select", row)}), verify(mock::state, "Selected:Reference signal"));
    expect("toggle", Json::array({step("Toggle", locator(mock::check))}), verify(mock::state, "Delay:On"));
    const auto property = Json::object({{"action", "ReadProperty"}, {"rule", locator(mock::apply)}, {"property", "Name"}});
    const auto reading = expect("read-property", Json::array({property}));
    check(reading.at("actions").items().front().at("detail").at("value") == Json("Apply"), "ReadProperty returned wrong name");
    SetForegroundWindow(test.mockWindow);
    if (!poll(1600, [&] { return GetForegroundWindow() == test.mockWindow; }))
        throw Skip("Windows did not grant foreground to the synthetic fixture");
    expect("activate", Json::array({Json::object({{"action", "ActivateWindow"}})}));
    expect("double-click", Json::array({step("DoubleClick", locator(mock::input))}), verify(mock::state, "DoubleClick"));
    check(text(GetDlgItem(test.mockWindow, mock::inputState)).find(L"/1") != std::wstring::npos,
          "fixture did not receive a double-click message");
    set(GetDlgItem(test.mockWindow, mock::edit), L"");
    expect("send-keys", Json::array({step("Click", locator(mock::edit)), step("SendKeys", locator(mock::edit), "77"),
                                    step("Invoke", locator(mock::apply))}), verify(mock::applied, "77", 1800));
    auto alternative = locator(9999);
    alternative["candidates"].items().push_back(locator(mock::applied).at("candidates").items().front());
    const auto read = expect("get-value", Json::array({step("GetValue", alternative)}));
    check(read.at("actions").items().front().at("detail").at("value") == Json("77"), "GetValue readback was incorrect");
}

void refusal(Fixture& test) {
    test.expectedError("InvalidJson", [] { Json::parse("{\"v\":1,\"v\":2}"); });
    test.expectedError("InvalidUtf8", [] { Json::parse(std::string("\"\xc0\xaf\"")); });
    test.expectedError("InvalidRule", [] { validateRule(locator(Json::object({{"hwnd", 12}}))); });
    test.expectedError("VerificationRequired", [&] {
        test.submit("missing-verification", test.plan(Json::array({step("Invoke", locator(mock::apply))})));
    });
    const auto ambiguous = locator(Json::object({{"name", "Duplicate"}, {"type", 50000}}));
    test.submit("ambiguous", test.plan(Json::array({step("GetValue", ambiguous)})));
    const auto result = test.await("ambiguous");
    check(result.at("status").string() == "Failed" && result.at("code").string() == "Ambiguous",
          "ambiguous locator did not refuse dispatch");
    check(result.at("intents").items().empty() && text(GetDlgItem(test.mockWindow, mock::state)) == L"Idle:0",
          "ambiguous locator changed fixture state");
    const auto editOnly = Json::array({step("SetValue", locator(mock::edit), "44")});
    test.submit("same-echo", test.plan(editOnly, verify(mock::edit, "44")));
    const auto same = test.await("same-echo");
    check(same.at("code").string() == "VerificationRequired" && same.at("intents").items().empty(),
          "same-element readback was accepted as business verification");
    const auto fake = test.plan(editOnly, verify(mock::applied, "44", 250));
    test.submit("fake-echo", fake);
    const auto echo = test.await("fake-echo");
    check(echo.at("status").string() == "Failed" && echo.at("verification").at("status").string() == "Failed"
          && text(GetDlgItem(test.mockWindow, mock::edit)) == L"44"
          && text(GetDlgItem(test.mockWindow, mock::applied)) == L"1", "fake input echo was accepted");
    check(test.submit("fake-echo", fake).at("execution") == echo.at("execution"), "duplicate task was executed again");
    test.expectedError("Conflict", [&] { test.submit("fake-echo", test.plan(editOnly, verify(mock::applied, "45"))); });
    test.expectedError("Quarantined", [&] { test.submit("after-unsafe", fake); });
}

void lifecycle(Fixture& test) {
    test.launchStudio();
    const auto read = test.plan(Json::array({step("GetValue", locator(mock::edit))}), {}, 1500);
    test.submit("blocked", read, "block-before");
    send(test.studio, WM_NULL);
    const auto blocked = test.await("blocked");
    check(blocked.at("status") == Json("TimedOut") && blocked.at("resource") == Json("Available"),
          "read-only timeout did not clear Worker resources");
    const auto write = test.plan(Json::array({step("SetValue", locator(mock::edit), "66"),
        step("Invoke", locator(mock::apply))}), verify(mock::applied, "66"));
    test.submit("cancel", write, "block-before");
    test.rpc("cancel", Json::object({{"id", "cancel"}}));
    const auto cancelled = test.await("cancel");
    check(cancelled.at("status") == Json("Cancelled") && cancelled.at("intents").items().empty(),
          "cancelled work received an action permit");
    send(GetDlgItem(test.mockWindow, mock::check), BM_SETCHECK, BST_CHECKED);
    test.submit("studio-disconnect", write);
    test.terminate(*test.studioProcess);
    const auto detached = test.await("studio-disconnect");
    check(detached.at("status") == Json("Succeeded") && text(GetDlgItem(test.mockWindow, mock::applied)) == L"66",
          "Studio exit interrupted a formal task");
    test.studioProcess.reset();
    test.launchStudio();
    const auto normalExit = test.plan(Json::array({step("SetValue", locator(mock::edit), "68"),
        step("Invoke", locator(mock::apply))}), verify(mock::applied, "68"));
    test.submit("studio-close", normalExit);
    send(test.studio, WM_CLOSE);
    check(WaitForSingleObject(test.studioProcess->process(), 6000) == WAIT_OBJECT_0 &&
          test.await("studio-close").at("status") == Json("Succeeded"), "normal Studio close interrupted task");
    const auto select = test.rpc("begin-pick", Json::object({{"target", test.target}}));
    test.expectedError("Busy", [&] { test.submit("during-picker", read); });
    test.rpc("end-pick", Json::object({{"lease", select.at("lease")}}));
    const auto subsequent = test.plan(Json::array({step("GetValue", locator(mock::edit))}));
    test.submit("get-after", subsequent);
    check(test.await("get-after").at("actions").items().front().at("detail").at("value") == Json("68"),
          "GetValue did not return after lease release");
    const auto staleEdit = GetDlgItem(test.mockWindow, mock::edit);
    send(staleEdit, WM_CLOSE);
    test.submit("removed-control", subsequent);
    check(test.await("removed-control").at("code") == Json("NoMatch"), "removed control remained locatable");
    test.submit("target-exit-running", subsequent, "block-before");
    check(poll(3000, [&] { return test.status("target-exit-running").at("status") == Json("Running"); }),
          "target-exit fixture Worker did not begin");
    send(test.mockWindow, WM_CLOSE);
    const auto closed = test.await("target-exit-running");
    check(closed.at("code") == Json("WindowStale") && closed.at("resource") == Json("Available"),
          "exiting target did not promptly end the read-only Worker");
}

void recovery(Fixture& test, bool crashAgent) {
    Json lower;
    Json upper;
    if (crashAgent) {
        const auto read = test.plan(Json::array({step("GetValue", locator(mock::edit))}));
        test.submit("read-key", read);
        lower = test.await("read-key");
        test.submit("READ-KEY", read);
        upper = test.await("READ-KEY");
        check(lower.at("execution") != upper.at("execution"), "case-sensitive requests were merged");
    }
    const auto task = test.plan(Json::array({step("SetValue", locator(mock::edit), "43")}), verify(mock::applied, "43"));
    test.submit("uncertain", task, crashAgent ? "block-after" : "crash-after");
    Json original;
    if (crashAgent) {
        check(poll(4000, [&] {
            original = test.status("uncertain");
            return !original.at("intents").items().empty();
        }), "Agent failed to persist action permit");
        Handle worker(OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(original.at("workerPid").number())));
        check(worker != nullptr, "cannot observe managed Worker exit");
        test.terminate(*test.agent);
        check(WaitForSingleObject(worker.get(), 3000) == WAIT_OBJECT_0, "Worker survived Agent crash");
        test.agent.reset();
        test.launchAgent();
        check(test.status("read-key").at("execution") == lower.at("execution") &&
              test.status("READ-KEY").at("execution") == upper.at("execution"),
              "case-sensitive request records collided on disk");
    } else original = test.await("uncertain");
    const auto recovered = test.status("uncertain");
    check(recovered.at("status") == Json("Interrupted") && recovered.at("resource") == Json("Quarantined") &&
          recovered.at("business") == Json("Unknown"), "unknown side effect did not survive as quarantine");
    check(recovered.at("execution") == original.at("execution")
          && WaitForSingleObject(test.mockProcess->process(), 0) == WAIT_TIMEOUT,
          "Agent or Worker crash affected independent mock");
    test.expectedError("Quarantined", [&] { test.submit("next-conflict", task); });
}

void cleanupFailure(Fixture& test) {
    const auto task = test.plan(Json::array({step("SetValue", locator(mock::edit), "55"),
        step("Invoke", locator(mock::apply))}), verify(mock::applied, "55"));
    test.submit("cleanup-fault", task, "cleanup-failure");
    const auto result = test.await("cleanup-fault");
    check(result.at("status") == Json("Failed") && result.at("resource") == Json("Quarantined")
          && result.at("business") == Json("Verified") && result.at("code") == Json("CleanupFailed"),
          "cleanup failure lost verified business result or released desktop");
    test.expectedError("Quarantined", [&] { test.submit("cleanup-conflict", task); });
}

void verificationPolicy(Fixture& test) {
    auto existing = verify(mock::applied, "1");
    existing["allowSatisfied"] = true;
    test.submit("already-satisfied", test.plan(Json::array({step("SetValue", locator(mock::edit), "1")}), existing));
    const auto skipped = test.await("already-satisfied");
    check(skipped.at("status") == Json("Succeeded") && skipped.at("intents").items().empty() &&
          skipped.at("verification").at("outcome") == Json("AlreadySatisfied"), "idempotent skip was not recorded");
    auto toggle = Json::object({{"rule", locator(mock::check)}, {"property", "ToggleState"},
        {"mode", "Change"}, {"expected", "On"}, {"waitMs", 800}});
    test.submit("toggle-attribute", test.plan(Json::array({step("Toggle", locator(mock::check))}), toggle));
    const auto toggled = test.await("toggle-attribute").at("verification");
    check(toggled.at("status") == Json("Passed") && toggled.at("before").at("value") == Json("Off") &&
          toggled.at("after").at("value") == Json("On"), "toggle state change not verified");
    auto range = verify(mock::applied, "63");
    range["comparison"] = "Range";
    range["expected"] = Json::array({62.5, 63.5});
    test.submit("delay-range", test.plan(Json::array({step("SetValue", locator(mock::edit), "63"),
        step("Invoke", locator(mock::apply))}), range));
    const auto delayed = test.await("delay-range").at("verification");
    check(delayed.at("status") == Json("Passed") && delayed.at("after").at("value") == Json("63") &&
          delayed.at("before").at("value") == Json("1"), "delayed numeric range verification");
    auto running = verify(mock::state, "Completed", 1800);
    running["comparison"] = "Contains";
    running["mode"] = "Change";
    auto start = test.plan(Json::array({step("Invoke", locator(mock::start))}), running);
    test.submit("new-start", start);
    check(test.await("new-start").at("verification").at("after").at("value") == Json("Completed:1"),
          "fresh run did not verify a changed completion state");
    send(test.mockWindow, mock::holdCompletion, TRUE);
    send(GetDlgItem(test.mockWindow, mock::start), BM_CLICK);
    check(text(GetDlgItem(test.mockWindow, mock::state)) == L"Running:2", "repeat-start fixture not active");
    auto alreadyRunning = verify(mock::state, "Running", 250);
    alreadyRunning["comparison"] = "Contains";
    test.submit("repeat-start", test.plan(Json::array({step("Invoke", locator(mock::start))}), alreadyRunning));
    const auto repeated = test.await("repeat-start");
    const auto& evidence = repeated.at("verification");
    check(repeated.at("business") == Json("Unknown") && evidence.at("status") == Json("Unknown") &&
          evidence.at("before").at("value") == evidence.at("after").at("value"),
          "pre-existing Running was misattributed to the repeated command");
}

void reconnectSubmission(Fixture& test) {
    test.launchStudio();
    test.chooseTarget();
    test.saveRule(mock::edit, L"Frequency");
    test.saveRule(mock::apply, L"Apply");
    test.saveRule(mock::applied, L"Applied");
    combo(test.studio, ui::resourceList, L"Frequency", true);
    combo(test.studio, ui::applyResource, L"Apply");
    combo(test.studio, ui::verifyResource, L"Applied");
    set(GetDlgItem(test.studio, ui::valueId), L"123");
    set(GetDlgItem(test.studio, ui::expectedValue), L"123");
    send(GetDlgItem(test.mockWindow, mock::check), BM_SETCHECK, BST_CHECKED);
    check(poll(4000, [&] { return IsWindowEnabled(GetDlgItem(test.studio, ui::run)) != FALSE; }),
          "reconnect fixture action was not ready");
    test.rpc("test-drop-next-submit");
    command(test.studio, ui::run);
    check(poll(3500, [&] { return text(GetDlgItem(test.studio, ui::logBox)).find(L"提交结果未知") != std::wstring::npos; }),
          "Studio did not observe the missing response");
    const auto pendingPath = test.elements_ + L".pending.json";
    const auto sent = Json::parse(fileRead(pendingPath)).at("pending");
    const auto id = sent.at("args").at("id").string();
    test.terminate(*test.studioProcess);
    test.studioProcess.reset();
    const auto accepted = test.await(id);
    check(accepted.at("status") == Json("Succeeded"), "request failed to complete during Studio disconnect");
    test.stopAgent();
    test.studioProcess = std::make_unique<platform::ManagedProcess>(platform::sibling(L"AutomationStudio.exe"),
        L"--test-profile " + test.elements_);
    test.studio = waitWindow(*test.studioProcess, ui::studioClass);
    check(poll(3000, [&] { return text(GetDlgItem(test.studio, ui::logBox)).find(L"恢复待确认任务") != std::wstring::npos; }),
          "reopened Studio did not recover its request journal");
    check(Json::parse(fileRead(pendingPath)).at("pending") == sent, "offline status lookup discarded original request");
    test.launchAgent();
    check(poll(6000, [&] { return Json::parse(fileRead(pendingPath)).at("pending").null(); }),
          "Studio did not resolve its original task after reconnect");
    const auto deduplicated = call(test.scope_, sent);
    check(deduplicated.at("execution") == accepted.at("execution") && deduplicated.at("intents").items().size() == 2,
          "recovery duplicated an accepted request");
}

std::wstring encodedTaskName(std::string_view id) {
    std::wstring name = L"task-";
    for (unsigned char ch : id) {
        name += L"0123456789abcdef"[ch >> 4];
        name += L"0123456789abcdef"[ch & 15];
    }
    return name + L".json";
}

void historyRetention(Fixture& test) {
    const auto plan = test.plan(Json::array({step("GetValue", locator(mock::edit))}));
    test.submit("seed", plan);
    const auto seed = test.await("seed");
    test.stopAgent();
    // Simulate the pre-archive layout with 270 terminal records.
    for (int i = 0; i < 270; ++i) {
        const auto id = "legacy-" + std::to_string(i);
        auto old = seed;
        old["id"] = id;
        old["request"]["id"] = id;
        writeAtomic(test.directory_ + L"\\" + encodedTaskName(id), old.dump());
    }
    test.launchAgent();
    check(test.status("legacy-269").at("execution") == seed.at("execution"), "legacy archive was not queryable");
    check(GetFileAttributesW((test.directory_ + L"\\history\\" + encodedTaskName("legacy-269")).c_str()) !=
          INVALID_FILE_ATTRIBUTES, "legacy snapshot was not archived");
    check(test.submit("legacy-269", plan).at("execution") == seed.at("execution"), "archived deduplication failed");
    check(test.refreshTarget(), "target was not found after history migration");
    test.submit("post-cap", test.plan(Json::array({step("GetValue", locator(mock::edit))})));
    check(test.await("post-cap").at("status") == Json("Succeeded"), "new work blocked after 256 archived records");
    test.stopAgent();
    test.launchAgent();
    check(test.status("post-cap").at("status") == Json("Succeeded") &&
          test.status("legacy-0").at("status") == Json("Succeeded"), "archive lost after restart");
}

void isolationRecovery(Fixture& test) {
    cleanupFailure(test);
    const auto archive = test.directory_ + L"\\history\\" + encodedTaskName("cleanup-fault");
    test.stopAgent();
    win(DeleteFileW(archive.c_str()) != FALSE, "remove isolated synthetic history fixture");
    test.launchAgent();
    check(test.rpc("ping").at("quarantined").boolean() && !test.rpc("isolation").at("holds").items().empty(),
          "deleting a synthetic task record bypassed the separate isolation ledger");
    check(test.refreshTarget(), "target was not found for review");
    const auto future = test.plan(Json::array({step("GetValue", locator(mock::applied))}));
    test.expectedError("Quarantined", [&] { test.submit("still-held", future); });
    test.expectedError("ConfirmationRequired", [&] {
        test.rpc("release-isolation", Json::object({{"reason", "fixture reviewed"}, {"inputConfirmed", false}}));
    });
    const auto probe = test.rpc("inspect", Json::object({{"plan", Json::object({{"target", test.target},
        {"mode", "review"}, {"rule", locator(mock::applied)}, {"property", "Value"}})}}));
    const auto read = test.await(probe.at("id").string());
    check(read.at("data").at("value") == Json("55"), "review did not read effective target value");
    const auto review = test.rpc("release-isolation", Json::object({{"reason", "fixture applied value confirmed independently"},
        {"inputConfirmed", true}, {"probe", probe.at("id")}}));
    check(review.at("jobsEmpty").boolean() && review.at("inputClear").boolean() &&
          review.at("readback").at("value") == Json("55") && review.at("operatorSid").isString(),
          "review did not persist process, input, operator and readback evidence");
    test.submit("after-review", future);
    check(test.await("after-review").at("status") == Json("Succeeded"), "verified release did not admit work");
    test.stopAgent();
    test.launchAgent();
    check(!test.rpc("ping").at("quarantined").boolean() && hasField(test.rpc("isolation"), "lastReview"),
          "authorized release was not retained across restart");
}

void ipcBoundary(Fixture& test) {
    test.expectedError("Unsupported", [&] { test.rpc("intent", Json::object({{"index", 0}})); });
    test.expectedError("Disconnected", [&] {
        auto invalid = request("ping");
        invalid["v"] = 99;
        call(test.scope_, invalid);
    });
    HANDLE current = nullptr;
    win(OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY, &current) != FALSE, "test token");
    Handle own(current);
    HANDLE duplicate = nullptr;
    win(DuplicateTokenEx(own.get(), TOKEN_IMPERSONATE | TOKEN_QUERY | TOKEN_ADJUST_DEFAULT, nullptr,
        SecurityImpersonation, TokenImpersonation, &duplicate) != FALSE, "duplicate test token");
    Handle limited(duplicate);
    PSID sid = nullptr;
    win(ConvertStringSidToSidW(L"S-1-16-4096", &sid) != FALSE, "low test integrity SID");
    TOKEN_MANDATORY_LABEL label{};
    label.Label.Attributes = SE_GROUP_INTEGRITY;
    label.Label.Sid = sid;
    const BOOL changed = SetTokenInformation(limited.get(), TokenIntegrityLevel, &label,
                                              sizeof(label) + GetLengthSid(sid));
    LocalFree(sid);
    win(changed != FALSE, "set low integrity on disposable test token");
    win(SetThreadToken(nullptr, limited.get()) != FALSE, "use limited test token");
    bool denied = false;
    std::string unexpected;
    try { test.rpc("ping"); }
    catch (const Error& error) {
        denied = error.code == "AccessDenied" || error.code == "Disconnected";
        if (!denied) unexpected = error.what();
    } catch (const std::exception& error) { unexpected = error.what(); }
    win(RevertToSelf() != FALSE, "revert limited test token");
    check(denied, ("integrity-mismatched client not denied: " + unexpected).c_str());
    check(!test.rpc("ping").at("busy").boolean(), "invalid protocol affected authenticated service");
    test.stopAgent();
    auto wrongImage = Pipe::listen(test.scope_.pipe(), test.scope_);
    test.expectedError("AccessDenied", [&] { test.rpc("ping"); });
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        check(argc == 3, "usage: AutomationS1Tests <case> <isolated-state-dir>");
        if (!activeDesktop()) throw Skip("interactive input desktop unavailable");
        const std::wstring_view name(argv[1]);
        Fixture test(argv[2]);
        if (name == L"studio-chain") studioChain(test);
        else if (name == L"actions") actions(test);
        else if (name == L"refusal") refusal(test);
        else if (name == L"lifecycle") lifecycle(test);
        else if (name == L"worker-crash") recovery(test, false);
        else if (name == L"agent-restart") recovery(test, true);
        else if (name == L"cleanup-isolation") cleanupFailure(test);
        else if (name == L"verification-policy") verificationPolicy(test);
        else if (name == L"reconnect-submission") reconnectSubmission(test);
        else if (name == L"history-retention") historyRetention(test);
        else if (name == L"isolation-recovery") isolationRecovery(test);
        else if (name == L"ipc-boundary") ipcBoundary(test);
        else throw std::runtime_error("unknown S1 regression case");
        std::puts("PASS");
        return 0;
    } catch (const Skip& skip) {
        std::printf("NOT_RUN: %s\n", skip.what());
        return 77;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL: %s\n", error.what());
        return 1;
    }
}
