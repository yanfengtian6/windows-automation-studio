#include <winsock2.h>
#include "automation_version.h"
#include "../src/s1/local.hpp"
#include "../src/s1/schema.hpp"
#include "../src/s1/studio_ids.hpp"
#include "../src/s1/window.hpp"
#include "../src/s1/workflow.hpp"
#include "../src/s1/project_view.hpp"
#include "../src/s1/task_view.hpp"
#include "../src/s1/journal.hpp"
#include "../src/s1/tcp.hpp"
#include "../src/probes/mock_contract.hpp"

#include <commctrl.h>
#include <sddl.h>
#include <deque>
#include <set>
#include <future>

namespace {

using namespace s0;
using namespace s1;
namespace ui = s1::studio_controls;
namespace projectUi = s1::project_controls;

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
    explicit Fixture(std::wstring directory, Json catalog = Json{}) : directory_(std::move(directory)) {
        ensureDirectory(directory_);
        elements_ = directory_ + L"\\elements.json";
        if (!catalog.null()) {
            catalog_ = directory_ + L"\\tcp-catalog.json";
            writeAtomic(catalog_, catalog.dump());
        }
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
        const auto args = L"--test-state " + platform::quoted(directory_) +
            (catalog_.empty() ? L"" : L" --tcp-port 0 --catalog " + platform::quoted(catalog_));
        agent = std::make_unique<platform::ManagedProcess>(platform::sibling(L"AutomationAgent.exe"),
            args);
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
    std::wstring directory_, elements_, catalog_;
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
    std::set<std::string> ids;
    std::string cursor;
    int pages = 0;
    do {
        const auto page = test.rpc("history", Json::object({{"cursor", cursor}, {"limit", 13}}));
        check(page.at("live").items().empty() && page.at("items").items().size() <= 13, "history page exceeds its limit");
        for (const auto& item : page.at("items").items())
            check(ids.insert(item.at("id").string()).second, "history page repeated an archived task");
        cursor = page.at("next").string();
        check(++pages < 25, "history cursor did not terminate");
    } while (!cursor.empty());
    check(ids.size() == 272 && ids.count("legacy-0") && ids.count("post-cap"), "paged history omitted archived tasks");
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
    const auto readProbe = [&](const std::string& target) {
        const auto result = test.rpc("inspect", Json::object({{"plan", Json::object({{"target", target},
            {"mode", "review"}, {"rule", locator(mock::applied)}, {"property", "Value"}})}}));
        test.await(result.at("id").string());
        return result;
    };
    const auto attempt = [&](const Json& id, bool confirmed) {
        return test.rpc("release-isolation", Json::object({{"reason", "fixture applied value confirmed independently"},
            {"inputConfirmed", true}, {"targetConfirmed", confirmed}, {"probe", id}}));
    };
    test.expectedError("ConfirmationRequired", [&] { attempt("made-up-review", true); });
    {
        platform::ManagedProcess other(platform::sibling(L"AutomationMockTarget.exe"), L"");
        waitWindow(other, mock::windowClass);
        std::string id;
        const auto listed = test.rpc("windows");
        for (const auto& row : listed.items()) {
            if (row.at("pid").number() == other.pid()) id = row.at("id").string();
        }
        check(!id.empty(), "second fixture was not enumerated");
        const auto wrong = readProbe(id);
        test.expectedError("ConfirmationRequired", [&] { attempt(wrong.at("id"), true); });
        check(other.clean(), "second fixture process did not exit");
    }
    auto probe = readProbe(test.target);
    test.expectedError("ConfirmationRequired", [&] { attempt(probe.at("id"), false); });
    Sleep(1400);
    test.expectedError("ConfirmationRequired", [&] { attempt(probe.at("id"), true); });
    probe = readProbe(test.target);
    const auto read = test.await(probe.at("id").string());
    check(read.at("data").at("value") == Json("55"), "review did not read effective target value");
    const auto review = attempt(probe.at("id"), true);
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

Json mockProject() {
    return Json::parse(fileRead(platform::sibling(L"..\\mock-project.json")));
}

Json workflowArgs(const std::string& id, Json project, int frequency) {
    return Json::object({{"id", id}, {"project", std::move(project)}, {"flow", "apply-frequency"},
        {"inputs", Json::object({{"frequency", frequency}})}});
}

Json& projectFlow(Json& project) { return project["flows"].items().at(0); }

void workflowGroups(Fixture& test) {
    auto source = mockProject();
    auto& flow = projectFlow(source);
    auto tail = flow.at("steps").items().back();
    auto condition = tail.at("condition").fields();
    condition.erase("comparison");
    tail["condition"] = condition;
    flow["steps"].items().back() = tail;
    compileWorkflow(source, "apply-frequency", Json::object());
    flow["outputs"] = Json::array();
    auto& steps = flow["steps"].items();
    steps.resize(5);
    steps.push_back(Json::object({{"id", "apply-again"}, {"action", "Click"}, {"element", "apply"}}));
    const auto same = flow.at("verify");
    test.expectedError("VerificationRequired", [&] { compileWorkflow(source, "apply-frequency", Json::object()); });
    source["elements"]["delay"] = locator(mock::check);
    steps.push_back(Json::object({{"id", "toggle"}, {"action", "Toggle"}, {"element", "delay"}}));
    flow["groups"] = Json::array({
        Json::object({{"id", "first-apply"}, {"first", "edit"}, {"last", "apply"}, {"verify", same}}),
        Json::object({{"id", "second-apply"}, {"first", "apply-again"}, {"last", "apply-again"}, {"verify", same}}),
        Json::object({{"id", "later"}, {"first", "toggle"}, {"last", "toggle"}, {"verify", Json::object({
            {"element", "delay"}, {"property", "ToggleState"}, {"expected", "On"}, {"waitMs", 300}})}})
    });
    test.rpc("submit-workflow", workflowArgs("group-failure", source, 15));
    const auto result = test.await("group-failure");
    const auto& proofs = result.at("groupEvidence");
    check(result.at("status") == Json("Failed") && result.at("business") == Json("Unknown") &&
          proofs.at("first-apply").at("proof").at("status") == Json("Passed") &&
          proofs.at("second-apply").at("proof").at("status") == Json("Unknown") &&
          !proofs.find("later") && result.at("intents").items().size() == 3 &&
          send(GetDlgItem(test.mockWindow, mock::check), BM_GETCHECK) == BST_UNCHECKED,
          "first action masked the critical failure or a later action was dispatched");
}

void workflowBranches(Fixture& test) {
    auto source = mockProject();
    source["v"] = 2;
    auto fields = projectFlow(source).fields();
    fields.erase("verify");
    auto& flow = projectFlow(source);
    flow = std::move(fields);
    flow["inputs"] = Json::object({{"limit", Json::object({{"type", "number"}, {"default", 5}})}});
    flow["outputs"] = Json::array({"yes", "no"});
    flow["steps"] = Json::parse(R"([
        {"id":"read","action":"GetValue","element":"effective","output":"prior"},
        {"id":"choice","action":"If","test":{"op":"All","conditions":[
            {"op":"Contains","left":{"output":"prior"},"right":"1"},
            {"op":"GreaterOrEqual","left":{"input":"limit"},"right":5.0},
            {"op":"Not","conditions":[{"op":"Equal","left":true,"right":false}]}]},
         "then":[{"id":"true-path","action":"FindElement","element":"frequency","output":"yes"}],
         "else":[{"id":"false-path","action":"FindElement","element":"apply","output":"no"}]}])");
    for (const auto& trial : {std::pair{"branch-true", 5}, std::pair{"branch-false", 2}}) {
        test.rpc("submit-workflow", Json::object({{"project", source}, {"flow", "apply-frequency"},
            {"id", trial.first}, {"inputs", Json::object({{"limit", trial.second}})}}));
        const auto record = test.await(trial.first);
        const auto& outputs = record.at("outputs");
        check(record.at("status") == Json("Succeeded") && record.at("actions").items().size() == 4 &&
            outputs.find(trial.second == 5 ? "yes" : "no") && !outputs.find(trial.second == 5 ? "no" : "yes"),
            "conditional workflow executed the wrong branch");
    }
    flow["steps"].items().at(1)["test"] = Json::parse(R"({"op":"LessThan","left":{"output":"prior"},"right":3})");
    test.rpc("submit-workflow", Json::object({{"project", source}, {"flow", "apply-frequency"}, {"id", "branch-unknown"},
        {"inputs", Json::object()}}));
    const auto refused = test.await("branch-unknown");
    check(refused.at("code") == Json("ConditionUnknown") && refused.at("actions").items().size() == 2 &&
          refused.at("intents").items().empty(), "type mismatch selected a branch");
}

void workflowLoops(Fixture& test) {
    auto source = mockProject();
    source["v"] = 2;
    source["elements"]["delay"] = locator(mock::check);
    auto fields = projectFlow(source).fields();
    fields.erase("verify");
    auto& flow = projectFlow(source);
    flow = std::move(fields);
    flow["locals"] = Json::parse(R"({"counter":{"type":"integer","initial":0}})");
    flow["outputs"] = Json::array({"index"});
    flow["steps"] = Json::parse(R"([
       {"id":"fixed","action":"Repeat","count":3,"steps":[
         {"id":"index","action":"SetLocal","name":"counter","value":{"index":true},"output":"index"},
         {"id":"toggle","action":"Toggle","element":"delay",
          "verify":{"element":"delay","property":"ToggleState","comparison":"Changed","waitMs":400}}
       ]}])");
    test.rpc("submit-workflow", workflowArgs("loop-fixed", source, 11));
    const auto repeated = test.await("loop-fixed");
    const auto& permits = repeated.at("intents").items();
    check(repeated.at("status") == Json("Succeeded") && repeated.at("outputs").at("index") == Json(2) &&
          permits.size() == 3 && permits[0].at("actionId") != permits[1].at("actionId") &&
          permits[1].at("permit") != permits[2].at("permit"), "fixed loop did not use fresh permits");

    flow["steps"] = Json::parse(R"([
        {"id":"bounded","action":"While","max":2,
         "test":{"op":"LessThan","left":{"local":"counter"},"right":99},
         "steps":[{"id":"index","action":"SetLocal","name":"counter","value":{"index":true},"output":"index"}]}
    ])");
    test.rpc("submit-workflow", workflowArgs("loop-limit", source, 11));
    const auto limited = test.await("loop-limit");
    check(limited.at("code") == Json("LoopLimit") && limited.at("outputs").at("index") == Json(1) &&
          limited.at("intents").items().empty(), "condition loop exceeded its limit");
    flow["steps"].items().front()["test"]["right"] = 0;
    test.rpc("submit-workflow", workflowArgs("loop-zero", source, 11));
    check(test.await("loop-zero").at("outputs").fields().empty(), "false while condition executed its body");

    source["elements"]["missing"] = locator(Json::object({{"name", "NeverCreated"}}));
    flow["steps"] = Json::parse(R"([
       {"id":"wait-loop","action":"Repeat","count":2,"steps":[
          {"id":"wait","action":"WaitElement","element":"missing","waitMs":4000}]}
    ])");
    flow["outputs"] = Json::array();
    test.rpc("submit-workflow", workflowArgs("loop-cancel", source, 11));
    check(poll(2500, [&] {
        const auto record = test.status("loop-cancel");
        const auto progress = record.find("progress");
        return progress && progress->find("loopIndex") && progress->at("loopIndex") == Json(0);
    }), "loop did not reach its first iteration");
    test.rpc("cancel", Json::object({{"id", "loop-cancel"}}));
    const auto cancelled = test.await("loop-cancel");
    check(cancelled.at("status") == Json("Cancelled") && cancelled.at("intents").items().empty(),
          "loop cancellation did not stop workflow");
}

void taskQueue(Fixture& test) {
    const auto slow = test.plan(Json::array({step("GetValue", locator(mock::applied))}), {}, 12000);
    test.submit("queue-head", slow, "block-before");
    check(poll(3000, [&] { return test.status("queue-head").find("workerPid") != nullptr; }), "queue head did not start");
    const auto a = workflowArgs("queue-a", mockProject(), 22);
    const auto b = workflowArgs("queue-b", mockProject(), 33);
    const auto first = test.rpc("submit-workflow", a);
    const auto second = test.rpc("submit-workflow", b);
    check(first.at("status") == Json("Queued") && second.at("status") == Json("Queued") &&
          test.rpc("submit-workflow", a) == first, "waiting submission was not idempotent");
    for (int i = 0; i < 14; ++i) test.submit("queue-fill-" + std::to_string(i), slow);
    test.expectedError("QueueFull", [&] { test.submit("queue-rejected", slow); });
    for (int i = 0; i < 14; ++i) {
        const auto id = "queue-fill-" + std::to_string(i);
        const auto cancelled = test.rpc("cancel", Json::object({{"id", id}}));
        check(cancelled.at("status") == Json("Cancelled") && cancelled.at("intents").items().empty(),
              "queued cancellation dispatched work");
    }
    test.rpc("cancel", Json::object({{"id", "queue-head"}}));
    check(test.await("queue-head").at("status") == Json("Cancelled"), "active cancellation did not release queue");
    const auto resultA = test.await("queue-a");
    const auto resultB = test.await("queue-b");
    check(resultA.at("status") == Json("Succeeded") && resultB.at("status") == Json("Succeeded") &&
          resultA.at("outputs").at("previous") == Json("1") && resultB.at("outputs").at("previous") == Json("22"),
          "FIFO queue dispatched in the wrong order");
    check(resultA.at("taskId") == Json("queue-a") && resultA.at("requestId") == resultA.at("id") &&
          resultA.at("executionId") == resultA.at("execution") && resultA.at("flowVersion") == Json("1.0") &&
          !resultA.at("started").string().empty() && !resultA.at("finished").string().empty(),
          "history record did not contain identifiers, versions and timing");
}

void taskStorageFailures(Fixture& test) {
    const auto plan = test.plan(Json::array({step("GetValue", locator(mock::applied))}), {}, 12000);
    test.submit("disk-active", plan, "block-before");
    check(poll(3000, [&] { return test.status("disk-active").at("status") == Json("Running"); }),
          "test did not reach its isolated disk write point");
    test.rpc("submit-workflow", workflowArgs("disk-queued", mockProject(), 12));
    const auto file = test.directory_ + L"\\" + encodedTaskName("disk-active");
    win(SetFileAttributesW(file.c_str(), FILE_ATTRIBUTE_READONLY) != FALSE, "deny writes to synthetic task snapshot");
    struct ResetAttributes {
        const std::wstring& file;
        ~ResetAttributes() { SetFileAttributesW(file.c_str(), FILE_ATTRIBUTE_NORMAL); }
    } reset{file};
    test.expectedError("Storage", [&] { test.rpc("cancel", Json::object({{"id", "disk-active"}})); });
    check(poll(4500, [&] { return !test.rpc("ping").at("busy").boolean(); }), "failed write left a live Worker");
    check(test.status("disk-active").at("code") == Json("Storage") &&
          test.status("disk-active").at("status") == Json("Failed") &&
          test.status("disk-queued").at("intents").items().empty(), "failed snapshot write left a live or dispatched task");
    test.expectedError("Quarantined", [&] { test.submit("disk-further", plan); });
    win(SetFileAttributesW(file.c_str(), FILE_ATTRIBUTE_NORMAL) != FALSE, "restore synthetic snapshot permissions");
    test.stopAgent();
    test.launchAgent();
    const auto recovered = test.status("disk-active"), waiting = test.status("disk-queued");
    check(recovered.at("status") == Json("Interrupted") && waiting.at("status") == Json("Interrupted") &&
          waiting.at("business") == Json("NotApplicable") && waiting.at("intents").items().empty() &&
          test.rpc("ping").at("quarantined").boolean(), "restart replayed a queued task or released isolation");
    const auto history = test.directory_ + L"\\history\\" + encodedTaskName("bad-json");
    writeAtomic(history, "{damaged fixture");
    test.expectedError("Storage", [&] { test.status("bad-json"); });
    check(text(GetDlgItem(test.mockWindow, mock::applied)) == mock::initialParameter, "disk failure altered the target");
}

void prepareWindowsRestart(Fixture& test) {
    const auto uncertain = test.plan(Json::array({step("SetValue", locator(mock::edit), "83")}), verify(mock::applied, "83"), 12000);
    test.submit("boot-unknown", uncertain, "block-after");
    Json original;
    check(poll(3500, [&] {
        original = test.status("boot-unknown");
        return original.at("intents").items().size() == 1 && original.at("actions").items().empty();
    }), "restart fixture did not persist an unconfirmed permission");
    const auto queued = test.rpc("submit-workflow", workflowArgs("boot-queued", mockProject(), 85));
    check(queued.at("status") == Json("Queued"), "restart fixture did not persist a queued task");
    writeAtomic(test.directory_ + L"\\restart-expected.json",
                Json::object({{"uncertain", original}, {"queued", queued}}).dump());
    test.terminate(*test.agent);
    test.agent.reset();
}

void verifyWindowsRestart(Fixture& test) {
    const auto expected = Json::parse(fileRead(test.directory_ + L"\\restart-expected.json"));
    const auto old = test.status("boot-unknown"), queued = test.status("boot-queued");
    check(old.at("status") == Json("Interrupted") && old.at("resource") == Json("Quarantined") &&
          old.at("business") == Json("Unknown") && old.at("execution") == expected.at("uncertain").at("execution") &&
          old.at("intents") == expected.at("uncertain").at("intents") &&
          queued.at("status") == Json("Interrupted") && queued.at("business") == Json("NotApplicable") &&
          queued.at("execution") == expected.at("queued").at("execution") && queued.at("intents").items().empty(),
          "restart recovery replayed a task or lost evidence");
    check(test.rpc("submit", expected.at("uncertain").at("request")) == old &&
          test.rpc("submit-workflow", expected.at("queued").at("request")) == queued &&
          test.rpc("isolation").at("holds").items().front().at("workerState") == Json("Exited") &&
          !test.rpc("ping").at("busy").boolean(), "restart did not preserve deduplication and isolation");
    writeAtomic(test.directory_ + L"\\restart-actual.json",
                Json::object({{"uncertain", old}, {"queued", queued}}).dump());
}

std::pair<DWORD, Json> cli(Fixture& test, const std::wstring& command) {
    const auto path = test.directory_ + L"\\cli-" + uniqueName() + L".json";
    const auto opened = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    win(opened != INVALID_HANDLE_VALUE, "open CLI capture");
    Handle capture(opened);
    const auto old = GetStdHandle(STD_OUTPUT_HANDLE);
    win(SetStdHandle(STD_OUTPUT_HANDLE, capture.get()) != FALSE, "redirect CLI fixture stdout");
    std::unique_ptr<platform::ManagedProcess> process;
    try {
        process = std::make_unique<platform::ManagedProcess>(platform::sibling(L"AutomationCLI.exe"), command,
                                                            std::vector<HANDLE>{}, true);
    } catch (...) {
        SetStdHandle(STD_OUTPUT_HANDLE, old);
        throw;
    }
    win(SetStdHandle(STD_OUTPUT_HANDLE, old) != FALSE, "restore fixture stdout");
    check(WaitForSingleObject(process->process(), 8000) == WAIT_OBJECT_0, "CLI did not finish");
    DWORD code = 0;
    win(GetExitCodeProcess(process->process(), &code) && process->clean(), "verify CLI exit");
    capture.reset();
    return {code, Json::parse(fileRead(path))};
}

void cliClient(Fixture& test) {
    test.expectedError("AccessDenied", [&] { test.rpc("tcp-ticket"); });
    const auto project = test.directory_ + L"\\project.json";
    const auto input = test.directory_ + L"\\inputs.json";
    writeAtomic(project, mockProject().dump());
    writeAtomic(input, R"({"frequency":156.75})");
    const auto files = platform::quoted(project) + L" apply-frequency " + platform::quoted(input);
    check(cli(test, L"version").second.at("data").at("version") == Json(AUTOMATION_VERSION), "CLI version response invalid");
    check(cli(test, L"validate " + files).second.at("data").at("valid").boolean(), "CLI validation failed");
    check(cli(test, L"query absent").first == 3, "CLI misclassified a rejected query");
    const auto slow = test.plan(Json::array({step("GetValue", locator(mock::applied))}), {}, 12000);
    test.submit("cli-head", slow, "block-before");
    check(poll(3000, [&] { return test.status("cli-head").at("status") == Json("Running"); }), "head task did not start");
    for (const auto* timeout : {L"1", L"15"}) {
        const auto timed = cli(test, L"submit " + files + L" cli-waiting --wait " + timeout);
        check(timed.first == 4 && timed.second.at("code") == Json("ClientWaitTimedOut") &&
              timed.second.at("id") == Json("cli-waiting") && test.status("cli-waiting").at("status") == Json("Queued"),
              ("unexpected CLI wait response: " + timed.second.dump()).c_str());
    }
    check(cli(test, L"cancel cli-head").first == 0, "CLI could not cancel active work");
    const auto result = test.await("cli-waiting");
    check(result.at("status") == Json("Succeeded") && result.at("outputs").at("actual") == Json("156.75"), "CLI task failed");
    const auto queried = cli(test, L"query cli-waiting");
    check(queried.first == 0 && queried.second.at("data") == result &&
          cli(test, L"history").second.at("data").at("items").items().size() >= 2 &&
          cli(test, L"isolation").second.at("data").at("holds").items().empty(), "CLI did not report authoritative state");
}

void rejectUnauthenticated(int port, uint32_t frameSize, const std::string& payload) {
    WSADATA info{};
    check(WSAStartup(MAKEWORD(2, 2), &info) == 0, "test Winsock startup");
    struct SocketOwner {
        SOCKET handle = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        ~SocketOwner() { if (handle != INVALID_SOCKET) closesocket(handle); WSACleanup(); }
    } client;
    check(client.handle != INVALID_SOCKET, "open unauthorized test connection");
    DWORD timeout = 1500;
    check(setsockopt(client.handle, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout)) == 0,
          "set test receive deadline");
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(static_cast<u_short>(port));
    check(connect(client.handle, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0, "connect on test loopback");
    const auto header = htonl(frameSize);
    check(::send(client.handle, reinterpret_cast<const char*>(&header), sizeof(header), 0) == sizeof(header) &&
          (payload.empty() || ::send(client.handle, payload.data(), static_cast<int>(payload.size()), 0) ==
                              static_cast<int>(payload.size())), "send unauthorized request");
    auto read = [&](char* bytes, int length) {
        while (length) {
            const auto received = recv(client.handle, bytes, length, 0);
            check(received > 0, "Agent did not return authentication refusal");
            length -= received;
            bytes += received;
        }
    };
    uint32_t size = 0;
    read(reinterpret_cast<char*>(&size), sizeof(size));
    size = ntohl(size);
    check(size > 0 && size < 300, "unauthorized connection was not refused");
    std::string response(size, '\0');
    read(response.data(), static_cast<int>(response.size()));
    check(Json::parse(response).at("error") == Json("AccessDeniedOrDisconnected"), "unauthenticated connection obtained service");
}

void tcpClient(Fixture& test) {
    const auto dispatch = [&](const char* name, const Json& args = Json::object()) {
        return callLoopback(test.scope_, request(name, args));
    };
    const auto head = test.plan(Json::array({step("GetValue", locator(mock::applied))}), {}, 15000);
    test.submit("tcp-head", head, "block-before");
    check(poll(3000, [&] { return test.status("tcp-head").at("status") == Json("Running"); }), "TCP test head did not start");
    const auto args = [](const char* project, const char* id, int value) {
        return Json::object({{"project", project}, {"flow", "apply-frequency"}, {"inputs", Json::object({{"frequency", value}})}, {"id", id}});
    };
    test.expectedError("AccessDenied", [&] { dispatch("SubmitTask", args("unregistered", "bad-project", 77)); });
    test.expectedError("AccessDenied", [&] { dispatch("GetTaskResult", Json::object({{"id", "tcp-head"}})); });
    test.expectedError("Unsupported", [&] { dispatch("ReleaseIsolation"); });
    const auto ticket = test.rpc("tcp-ticket");
    const auto spoof = request("SubmitTask", args("mock", "spoof", 77)).dump();
    rejectUnauthenticated(static_cast<int>(ticket.at("port").number()), static_cast<uint32_t>(spoof.size()), spoof);
    rejectUnauthenticated(static_cast<int>(ticket.at("port").number()), 65537, "");
    test.expectedError("NotFound", [&] { test.status("spoof"); });

    const auto first = dispatch("SubmitTask", args("mock", "tcp-first", 42));
    const auto project = test.directory_ + L"\\mock-submit.json";
    const auto input = test.directory_ + L"\\mock-inputs.json";
    writeAtomic(project, mockProject().dump());
    writeAtomic(input, R"({"frequency":55})");
    auto local = std::async(std::launch::async, [&] {
        return cli(test, L"submit " + platform::quoted(project) + L" apply-frequency " + platform::quoted(input) + L" both");
    });
    const auto same = dispatch("SubmitTask", args("mock", "both", 55));
    check(local.get().first == 0 && same.at("status") == Json("Queued") && first.at("status") == Json("Queued"),
          "CLI and TCP did not share one queue");
    const auto timed = cli(test, L"--tcp submit mock apply-frequency " + platform::quoted(input) + L" both --wait 1");
    check(timed.first == 4 && timed.second.at("code") == Json("ClientWaitTimedOut") &&
          timed.second.at("id") == Json("both"), "TCP CLI did not preserve its wait timeout and request ID");
    const auto batch = callLoopbackBatch(test.scope_, {request("Ping"), request("GetVersion"),
        request("QueryTask", Json::object({{"id", "both"}}))});
    check(batch.size() == 3 && batch[0].at("waiting") == Json(2) &&
          batch[1].at("version") == Json(AUTOMATION_VERSION) && batch[2].at("status") == Json("Queued"),
          "framed TCP stream failed or duplicate submission consumed a queue slot");
    test.rpc("cancel", Json::object({{"id", "tcp-head"}}));
    const auto result = test.await("both");
    check(result.at("outputs").at("actual") == Json("55") && result.at("outputs").at("previous") == Json("42"),
          "deduplicated local and TCP tasks did not execute FIFO");
    check(cli(test, L"--tcp query tcp-first").second.at("data").at("status") == Json("Succeeded") &&
          dispatch("GetTaskResult", Json::object({{"id", "both"}})).at("outputs").at("actual") == Json("55"),
          "new TCP connection could not query the prior task");
    const auto page = dispatch("ListTasks", Json::object({{"limit", 10}, {"cursor", ""}}));
    check(page.at("items").items().size() == 2 && page.at("live").items().empty(),
          "TCP history exposed an unregistered task");
}

void journalMigration(const std::wstring& root) {
    ensureDirectory(root);
    const auto legacy = root + L"\\tasks-42-Default";
    const auto active = root + L"\\stable";
    const auto old = Json::object({{"v", 1}, {"id", "legacy"}, {"execution", "old-execution"}, {"status", "Succeeded"},
        {"business", "Verified"}, {"resource", "Available"}, {"cleanupConfirmed", true}, {"request", Json::object()}});
    {
        Journal previous(legacy);
        previous.persist(old);
        previous.archive(old);
        previous.hold(old);
    }
    {
        Journal current(active);
        current.migrate(root, L"Default");
        check(current.find("legacy") == old && current.quarantined(), "legacy history or isolation was lost");
        bool refused = false;
        try { Journal another(active); } catch (const Error& error) { refused = error.code == "AgentExists"; }
        check(refused, "a second writer opened the same journal");
        current.release(Json::object({{"reason", "synthetic fixture"}}));
    }
    Journal restarted(active);
    restarted.migrate(root, L"Default");
    check(restarted.find("legacy") == old && !restarted.quarantined(), "migration was replayed after restart");
}

void workflowChain(Fixture& test) {
    auto source = mockProject();
    validateProject(source);
    const auto roundTrip = test.directory_ + L"\\project-round-trip.json";
    writeAtomic(roundTrip, source.dump());
    check(Json::parse(fileRead(roundTrip)) == source, "project JSON changed during round trip");
    auto bad = workflowArgs("bad-type", source, 1);
    bad["inputs"]["frequency"] = "1575.42";
    test.expectedError("InvalidProject", [&] { test.rpc("submit-workflow", bad); });
    auto invalid = source;
    projectFlow(invalid)["steps"].items().at(3)["value"] = Json::object({{"output", "future"}});
    test.expectedError("InvalidProject", [&] { validateProject(invalid); });
    invalid = source;
    projectFlow(invalid)["steps"].items().at(3)["retries"] = 2;
    test.expectedError("InvalidProject", [&] { validateProject(invalid); });
    invalid = source;
    invalid["target"]["pid"] = 5;
    test.expectedError("InvalidProject", [&] { validateProject(invalid); });
    invalid = source;
    projectFlow(invalid)["steps"].items().at(2)["element"] = "frequency";
    test.expectedError("InvalidProject", [&] { validateProject(invalid); });

    auto args = workflowArgs("workflow-first", source, 1575);
    args["inputs"]["frequency"] = 1575.42;
    send(GetDlgItem(test.mockWindow, mock::check), BM_CLICK);
    test.rpc("submit-workflow", args);
    projectFlow(source)["name"] = "edited after submission";
    writeAtomic(roundTrip, source.dump());
    const auto first = test.await("workflow-first");
    check(first.at("status") == Json("Succeeded") && first.at("business") == Json("Verified"),
          ("workflow did not verify: " + first.at("reason").string()).c_str());
    check(first.at("request") == args && first.at("workflowPlan").at("inputs").at("frequency") == Json(1575.42) &&
          first.at("outputs").at("actual") == Json("1575.42"), "workflow lost immutable inputs or output");
    const auto& results = first.at("actions").items();
    check(results.size() == 7 && results[5].at("durationMs").number() >= 100 &&
          results[5].at("detail").at("evidence").at("status") == Json("Passed") &&
          first.at("intents").items().size() == 2, "steps, timings or permits are incorrect");
    check(test.rpc("submit-workflow", args) == first, "completed request was submitted twice");
    auto edited = args;
    edited["project"] = source;
    test.expectedError("Conflict", [&] { test.rpc("submit-workflow", edited); });

    const auto oldInstance = first.at("targetSnapshot").at("created");
    test.terminate(*test.mockProcess);
    test.mockProcess.reset();
    test.rpc("submit-workflow", workflowArgs("workflow-restart", args.at("project"), 1234));
    check(poll(2200, [&] { return test.status("workflow-restart").at("status") == Json("WaitingForWindow"); }),
          "target absence did not enter bounded window wait");
    test.launchMock();
    const auto restarted = test.await("workflow-restart");
    check(restarted.at("status") == Json("Succeeded") && restarted.at("outputs").at("actual") == Json("1234") &&
          restarted.at("targetSnapshot").at("created") != oldInstance &&
          restarted.at("actions").items().front().at("durationMs").number() > 0,
          "same workflow did not resolve the restarted target");
    for (int repeat = 0; repeat < 3; ++repeat) {
        const auto id = "workflow-repeat-" + std::to_string(repeat);
        test.rpc("submit-workflow", workflowArgs(id, args.at("project"), 1450 + repeat));
        const auto record = test.await(id);
        check(record.at("status") == Json("Succeeded") && record.at("outputs").at("actual") == Json(std::to_string(1450 + repeat)),
              "repeated workflow did not use the new input");
    }
    std::puts("typed inputs, saved project, delayed transition, output references, snapshot and target restart verified");
}

struct DialogSearch { HWND owner; HWND found = nullptr; };

BOOL CALLBACK findDialog(HWND window, LPARAM parameter) {
    auto& target = *reinterpret_cast<DialogSearch*>(parameter);
    wchar_t name[30]{};
    if (GetWindow(window, GW_OWNER) == target.owner && IsWindowVisible(window) &&
        GetClassNameW(window, name, ARRAYSIZE(name)) && std::wstring_view(name) == L"#32770") {
        target.found = window;
        return FALSE;
    }
    return TRUE;
}

void workflowFailures(Fixture& test) {
    auto source = mockProject();
    auto altered = source;
    altered["elements"]["frequency"] = locator(Json::object({{"name", "NeverCreated"}, {"type", 50004}}));
    projectFlow(altered)["steps"].items().at(1)["waitMs"] = 250;
    test.rpc("submit-workflow", workflowArgs("workflow-missing", altered, 15));
    const auto missing = test.await("workflow-missing");
    check(missing.at("status") == Json("Failed") && missing.at("code") == Json("WaitTimeout") &&
          missing.at("actions").items().size() == 2 && missing.at("intents").items().empty(),
          "missing element did not stop subsequent steps");
    projectFlow(altered)["steps"].items().at(1) = Json::object({{"id", "retry-read"}, {"action", "FindElement"},
        {"element", "frequency"}, {"retries", 2}});
    test.rpc("submit-workflow", workflowArgs("workflow-retry-read", altered, 15));
    const auto retried = test.await("workflow-retry-read");
    check(retried.at("code") == Json("NoMatch") && retried.at("actions").items().back().at("attempts") == Json(3) &&
          retried.at("intents").items().empty(), "read retry did not stop at the configured limit");
    altered = source;
    altered["elements"]["frequency"] = locator(Json::object({{"name", "Duplicate"}}));
    test.rpc("submit-workflow", workflowArgs("workflow-ambiguous", altered, 15));
    const auto ambiguous = test.await("workflow-ambiguous");
    check(ambiguous.at("code") == Json("Ambiguous") && ambiguous.at("intents").items().empty(),
          "ambiguous element received a permit");
    {
        platform::ManagedProcess second(platform::sibling(L"AutomationMockTarget.exe"), L"");
        waitWindow(second, mock::windowClass);
        test.expectedError("Ambiguous", [&] { test.rpc("submit-workflow", workflowArgs("ambiguous-window", source, 15)); });
        check(second.clean(), "second synthetic target did not exit");
    }
    win(PostMessageW(test.mockWindow, WM_COMMAND, MAKEWPARAM(mock::dialog, BN_CLICKED), 0) != FALSE,
        "show synthetic modal dialog");
    DialogSearch modal{test.mockWindow};
    check(poll(2200, [&] {
        EnumWindows(findDialog, reinterpret_cast<LPARAM>(&modal));
        return modal.found && !IsWindowEnabled(test.mockWindow);
    }), "synthetic modal dialog did not block its parent");
    test.rpc("submit-workflow", workflowArgs("workflow-modal", source, 15));
    const auto blocked = test.await("workflow-modal");
    check(blocked.at("status") == Json("Failed") && blocked.at("intents").items().empty() &&
          text(GetDlgItem(test.mockWindow, mock::applied)) == mock::initialParameter,
          "workflow dispatched an action behind a modal dialog");
    win(PostMessageW(modal.found, WM_COMMAND, IDCANCEL, 0) != FALSE, "close synthetic modal dialog");
    check(poll(2200, [&] { return !IsWindow(modal.found) && IsWindowEnabled(test.mockWindow); }), "modal did not close");

    test.launchStudio();
    focusStudio(test.studio);
    auto focusPlan = source;
    projectFlow(focusPlan)["steps"] = Json::array({Json::object({{"id", "save"}, {"action", "Shortcut"}, {"value", "Save"}})});
    projectFlow(focusPlan)["outputs"] = Json::array();
    test.rpc("submit-workflow", workflowArgs("workflow-focus", focusPlan, 15));
    const auto denied = test.await("workflow-focus");
    check(denied.at("code") == Json("Focus") && denied.at("intents").items().empty(),
          "workflow dispatched keyboard input to a different foreground window");
    test.terminate(*test.studioProcess);
    test.studioProcess.reset();

    projectFlow(source)["steps"].items().front()["waitMs"] = 650;
    test.terminate(*test.mockProcess);
    test.mockProcess.reset();
    test.rpc("submit-workflow", workflowArgs("workflow-timeout", source, 15));
    const auto timeout = test.await("workflow-timeout");
    check(timeout.at("status") == Json("TimedOut") && timeout.at("intents").items().empty(), "window wait did not time out");
    test.rpc("submit-workflow", workflowArgs("workflow-cancel", source, 15));
    test.rpc("cancel", Json::object({{"id", "workflow-cancel"}}));
    check(test.await("workflow-cancel").at("status") == Json("Cancelled"), "waiting workflow ignored cancellation");
    const auto queued = workflowArgs("workflow-agent-exit-before-worker", mockProject(), 16);
    test.rpc("submit-workflow", queued);
    check(poll(1500, [&] { return test.status("workflow-agent-exit-before-worker").at("status") ==
                                 Json("WaitingForWindow"); }), "workflow did not reach its initial window wait");
    test.terminate(*test.agent);
    test.agent.reset();
    test.launchAgent();
    const auto reconciled = test.status("workflow-agent-exit-before-worker");
    check(reconciled.at("status") == Json("Interrupted") && reconciled.at("resource") == Json("Available") &&
          reconciled.at("intents").items().empty() && !test.rpc("ping").at("quarantined").boolean() &&
          test.rpc("submit-workflow", queued) == reconciled, "Agent replayed work or isolated a desktop without a Worker");

    test.launchMock();
    auto interrupted = mockProject();
    interrupted["elements"]["missing"] = locator(Json::object({{"name", "NeverCreated"}}));
    auto& steps = projectFlow(interrupted)["steps"].items();
    steps.insert(steps.begin() + 4, Json::object({{"id", "long-wait"}, {"action", "WaitElement"},
        {"element", "missing"}, {"waitMs", 5000}}));
    test.rpc("submit-workflow", workflowArgs("workflow-target-exit", interrupted, 37));
    check(poll(5000, [&] {
        const auto record = test.status("workflow-target-exit");
        const auto progress = record.find("progress");
        return progress && progress->at("step") == Json("long-wait");
    }), "workflow did not reach its intermediate wait");
    test.terminate(*test.mockProcess);
    test.mockProcess.reset();
    const auto stopped = test.await("workflow-target-exit");
    check(stopped.at("status") != Json("Succeeded") && stopped.at("actions").items().size() >= 4 &&
          stopped.at("intents").items().size() == 1 && stopped.at("resource") == Json("Quarantined"),
          "target exit lost completed results or permitted further actions");
    test.stopAgent();
    test.launchAgent();
    check(test.status("workflow-target-exit") == stopped && test.rpc("ping").at("quarantined").boolean(),
          "workflow result or isolation changed after restart");
    const auto recovered = test.rpc("release-isolation", Json::object({{"inputConfirmed", true},
        {"targetConfirmed", true}, {"reason", "synthetic target exited and its external state was reviewed"}}));
    check(recovered.at("jobsEmpty").boolean() && recovered.at("inputClear").boolean() &&
          !test.rpc("ping").at("quarantined").boolean(), "workflow isolation was not released after confirmed safety");
    test.launchMock();
    test.rpc("submit-workflow", workflowArgs("workflow-recovered", mockProject(), 41));
    check(test.await("workflow-recovered").at("status") == Json("Succeeded"),
          "reviewed workflow resource did not become available");
    std::puts("missing and duplicate controls, retry, modal, focus, cancellation, timeout, restart and target loss verified");
}

BOOL CALLBACK findTextField(HWND window, LPARAM parameter) {
    wchar_t name[30]{};
    if (GetClassNameW(window, name, ARRAYSIZE(name)) && std::wstring_view(name) == L"Edit") {
        const auto comboBox = GetAncestor(window, GA_PARENT);
        wchar_t parentName[32]{};
        if (!GetClassNameW(comboBox, parentName, ARRAYSIZE(parentName)) ||
            std::wstring_view(parentName) != L"ComboBox") return TRUE;
        *reinterpret_cast<HWND*>(parameter) = window;
        return FALSE;
    }
    return TRUE;
}

void projectFile(HWND editor, int id, const std::wstring& path) {
    win(PostMessageW(editor, WM_COMMAND, MAKEWPARAM(id, BN_CLICKED), 0) != FALSE, "open project file dialog");
    DialogSearch popup{editor};
    check(poll(3500, [&] {
        EnumWindows(findDialog, reinterpret_cast<LPARAM>(&popup));
        return popup.found != nullptr;
    }), "native file dialog did not appear");
    HWND field = GetDlgItem(popup.found, 1152);
    if (!field) {
        if (const auto nameBox = GetDlgItem(popup.found, 1148))
            EnumChildWindows(nameBox, findTextField, reinterpret_cast<LPARAM>(&field));
    }
    if (!field) EnumChildWindows(popup.found, findTextField, reinterpret_cast<LPARAM>(&field));
    require(field != nullptr, "TestFixture", "native filename field not found");
    set(field, path);
    win(PostMessageW(popup.found, WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED),
                     reinterpret_cast<LPARAM>(GetDlgItem(popup.found, IDOK))) != FALSE, "accept project file dialog");
    check(poll(4000, [&] { return !IsWindow(popup.found); }), "native file dialog did not accept path");
}

void workflowStudio(Fixture& test) {
    const auto example = test.directory_ + L"\\original.json";
    const auto saved = test.directory_ + L"\\saved.json";
    const auto exported = test.directory_ + L"\\exported.json";
    const auto source = mockProject();
    writeAtomic(example, source.dump());
    test.launchStudio();
    command(test.studio, ui::project);
    const auto editor = waitWindow(*test.studioProcess, projectUi::viewClass);
    projectFile(editor, projectUi::openProject, example);
    const auto list = GetDlgItem(editor, projectUi::stepList);
    check(poll(2500, [&] { return send(list, LB_GETCOUNT) == 7; }), "project steps did not load in Studio");
    send(list, LB_SETCURSEL, 1);
    command(editor, projectUi::stepList, LBN_SELCHANGE);
    command(editor, projectUi::checkStep);
    const auto status = GetDlgItem(editor, projectUi::state);
    check(poll(5500, [&] { return text(status).find(L"预检通过") != std::wstring::npos; }), "step preflight did not complete");
    auto stepEdit = Json::parse(utf8(text(GetDlgItem(editor, projectUi::stepOptions))));
    stepEdit["waitMs"] = 1300;
    set(GetDlgItem(editor, projectUi::stepOptions), wide(stepEdit.dump()));
    command(editor, projectUi::editStep);
    command(editor, projectUi::downStep);
    command(editor, projectUi::upStep);
    command(editor, projectUi::addStep);
    check(send(list, LB_GETCOUNT) == 8, "step editor could not add a step");
    command(editor, projectUi::deleteStep);
    check(send(list, LB_GETCOUNT) == 7, "step editor could not delete a step");
    projectFile(editor, projectUi::saveAs, saved);
    auto expected = source;
    projectFlow(expected)["steps"].items().at(1)["waitMs"] = 1300;
    check(poll(2500, [&] { return GetFileAttributesW(saved.c_str()) != INVALID_FILE_ATTRIBUTES; }) &&
          Json::parse(fileRead(saved)) == expected, "save-as did not serialize the edited workflow");
    projectFile(editor, projectUi::exportProject, exported);
    check(poll(2500, [&] { return GetFileAttributesW(exported.c_str()) != INVALID_FILE_ATTRIBUTES; }) &&
          fileRead(exported) == fileRead(saved), "project export differs from its project");
    projectFile(editor, projectUi::importProject, exported);
    check(poll(2500, [&] { return text(status).find(L"已导入项目") != std::wstring::npos; }), "project import did not complete");
    set(GetDlgItem(editor, projectUi::inputValues), L"{\"frequency\": 156.75}");
    command(editor, projectUi::runFlow);
    check(poll(10500, [&] { return text(status).find(L"Succeeded") != std::wstring::npos; }) &&
          text(GetDlgItem(test.mockWindow, mock::applied)) == L"156.75", "Studio workflow did not verify applied mock state");
    std::puts("Studio native project open, edit, reorder, save, export, import, single-step preflight and run verified");
}

void missingSubmission(Fixture& test) {
    const auto id = utf8(uniqueName());
    const auto original = request("submit-workflow", Json::object({{"id", id}, {"project", mockProject()},
        {"flow", "apply-frequency"}, {"inputs", Json::object({{"frequency", 1200}})}}));
    const auto pendingPath = test.elements_ + L".pending.json";
    const auto archivePath = test.elements_ + L".dismissed-" + wide(id) + L".json";
    writeAtomic(pendingPath, Json::object({{"v", 1}, {"pending", original}}).dump());
    test.launchStudio();
    const auto dismiss = GetDlgItem(test.studio, ui::dismissOriginal);
    check(poll(3200, [&] { return IsWindowEnabled(dismiss) != FALSE; }),
          "Studio did not offer recovery for the missing task");
    check(Json::parse(fileRead(pendingPath)).at("pending") == original && fileRead(archivePath, true).empty(),
          "Studio discarded the original without confirmation");

    const auto answer = [&](WPARAM choice) {
        win(PostMessageW(test.studio, WM_COMMAND, MAKEWPARAM(ui::dismissOriginal, BN_CLICKED), 0) != FALSE,
            "open missing request confirmation");
        const auto dialog = waitWindow(*test.studioProcess, L"#32770");
        check(GetWindow(dialog, GW_OWNER) == test.studio && text(dialog) == L"放弃等待",
              "unexpected missing request confirmation");
        send(dialog, WM_COMMAND, choice, reinterpret_cast<LPARAM>(GetDlgItem(dialog, static_cast<int>(choice))));
        check(poll(1500, [&] { return !IsWindow(dialog); }), "missing request confirmation did not close");
    };
    answer(IDNO);
    check(Json::parse(fileRead(pendingPath)).at("pending") == original,
          "declining to stop waiting changed the original");
    answer(IDYES);
    check(poll(4400, [&] { return Json::parse(fileRead(pendingPath)).at("pending").null(); }),
          "confirmed recovery did not clear the pending slot");
    check(Json::parse(fileRead(archivePath)) == original, "recovery did not archive the original payload");
    test.expectedError("NotFound", [&] { test.status(id); });
    check(text(GetDlgItem(test.mockWindow, mock::applied)) == mock::initialParameter,
          "recovery replayed the abandoned request");

    command(test.studio, ui::project);
    const auto editor = waitWindow(*test.studioProcess, projectUi::viewClass);
    projectFile(editor, projectUi::openProject, platform::sibling(L"..\\platform-project.json"));
    const auto status = GetDlgItem(editor, projectUi::state);
    const auto input = GetDlgItem(editor, projectUi::inputValues);
    set(input, L"{\"frequency\":1575.42,\"applyChanges\":false}");
    command(editor, projectUi::runFlow);
    check(poll(10000, [&] {
        const auto result = text(status);
        return result.find(L"Succeeded") != std::wstring::npos && result.find(L"\"actual\":\"1\"") != std::wstring::npos;
    }), "Studio did not run the guide's read-only example after recovery");
    set(input, L"{\"frequency\":1575.42,\"applyChanges\":true}");
    command(editor, projectUi::runFlow);
    check(poll(10000, [&] {
        const auto result = text(status);
        return result.find(L"Succeeded") != std::wstring::npos && result.find(L"\"actual\":\"1575.42\"") != std::wstring::npos;
    }) && text(GetDlgItem(test.mockWindow, mock::applied)) == L"1575.42",
          "Studio did not verify the new value after recovery");
    std::puts("missing request confirmation, original archive, no replay and both guide runs verified");
}

void platformStudio(Fixture& test) {
    namespace taskUi = s1::task_controls;
    test.launchStudio();
    const auto dpi = windowDpi(test.studio);
    if (GetSystemMetrics(SM_CXSCREEN) != 1920 || GetSystemMetrics(SM_CYSCREEN) != 1080 || dpi != 144)
        throw Skip("Studio requires the 1920x1080 interactive desktop at 150 percent");
    auto source = mockProject();
    source["v"] = 2;
    auto fields = projectFlow(source).fields();
    fields.erase("verify");
    auto& flow = projectFlow(source);
    flow = std::move(fields);
    flow["outputs"] = Json::array();
    flow["steps"] = Json::parse(R"([{"id":"repeat","action":"Repeat","count":3,
        "steps":[{"id":"locate","action":"FindElement","element":"frequency"}]}])");
    const auto project = test.directory_ + L"\\structured.json";
    const auto modified = test.directory_ + L"\\modified.json";
    writeAtomic(project, source.dump());
    command(test.studio, ui::project);
    const auto editor = waitWindow(*test.studioProcess, projectUi::viewClass);
    projectFile(editor, projectUi::openProject, project);
    const auto options = GetDlgItem(editor, projectUi::stepOptions);
    check(poll(2500, [&] { return text(options).find(L"\"count\": 3") != std::wstring::npos; }), "structured step did not load");
    auto edited = Json::parse(utf8(text(options)));
    edited["count"] = 2;
    set(options, wide(edited.dump()));
    command(editor, projectUi::editStep);
    command(editor, projectUi::checkStep);
    check(poll(3000, [&] { return text(GetDlgItem(editor, projectUi::state)).find(L"通过") != std::wstring::npos; }),
          "Studio did not validate the edited loop with Agent");
    projectFile(editor, projectUi::saveAs, modified);
    check(poll(2500, [&] { return GetFileAttributesW(modified.c_str()) != INVALID_FILE_ATTRIBUTES; }), "edited flow did not save");
    const auto stored = Json::parse(fileRead(modified));
    check(stored.at("flows").items().front().at("steps").items().front().at("count") == Json(2), "loop edit was lost");
    send(editor, WM_CLOSE);

    const auto slow = test.plan(Json::array({step("GetValue", locator(mock::applied))}), {}, 12000);
    test.submit("studio-head", slow, "block-before");
    check(poll(2200, [&] { return test.status("studio-head").at("status") == Json("Running"); }), "Studio queue head did not start");
    test.submit("studio-waiting", slow);
    command(test.studio, ui::taskBoard);
    const auto board = waitWindow(*test.studioProcess, taskUi::className);
    const auto list = GetDlgItem(board, taskUi::rows);
    check(poll(2800, [&] { return send(list, LB_GETCOUNT) == 2; }), "Studio task board did not display live queue");
    send(list, LB_SETCURSEL, 1);
    command(board, taskUi::rows, LBN_SELCHANGE);
    const auto detail = GetDlgItem(board, taskUi::details);
    check(poll(2600, [&] { return text(detail).find(L"Queued") != std::wstring::npos; }), "Studio did not fetch selected task detail");
    command(board, taskUi::cancel);
    check(test.await("studio-waiting").at("status") == Json("Cancelled"), "Studio cancellation was not recorded by Agent");
    test.rpc("cancel", Json::object({{"id", "studio-head"}}));
    test.await("studio-head");
    std::printf("Studio task board and structured editor at 1920x1080 DPI %u\n", dpi);
}

void platformExample(Fixture& test) {
    const auto project = Json::parse(fileRead(platform::sibling(L"..\\platform-project.json")));
    const auto run = [&](const char* id, bool write) {
        test.rpc("submit-workflow", Json::object({{"id", id}, {"project", project},
            {"flow", "conditional-frequency"}, {"inputs", Json::object({{"applyChanges", write}})}}));
        return test.await(id);
    };
    const auto read = run("example-read", false);
    check(read.at("status") == Json("Succeeded") && read.at("business") == Json("NotApplicable") &&
          read.at("outputs").at("actual") == Json("1") && read.at("intents").items().empty(),
          "S3 sample read-only branch altered the mock");
    const auto written = run("example-write", true);
    check(written.at("status") == Json("Succeeded") && written.at("outputs").at("actual") == Json("1575.42") &&
          written.at("business") == Json("Verified") && written.at("intents").items().size() == 2,
          "S3 sample did not apply and verify the real mock value");
}

class NotepadDocument {
public:
    NotepadDocument(Scope scope, std::wstring path, std::string marker)
        : scope_(std::move(scope)), path_(std::move(path)), marker_(std::move(marker)) {}
    ~NotepadDocument() {
        if (target_.hwnd) {
            try { close(); } catch (const std::exception& problem) { std::fprintf(stderr, "%s\n", problem.what()); }
        }
    }
    void open() {
        const auto windows = call(scope_, request("windows"));
        for (const auto& row : windows.items())
            if (_wcsicmp(wide(row.at("process").string()).c_str(), L"Notepad.exe") == 0)
                throw Skip("close existing Notepad windows before validating a disposable document");
        wchar_t directory[MAX_PATH]{};
        const UINT length = GetSystemDirectoryW(directory, ARRAYSIZE(directory));
        require(length > 0 && length < ARRAYSIZE(directory), "TestFixture", "cannot locate Windows system directory");
        auto launched = platform::create(std::wstring(directory, length) + L"\\notepad.exe", platform::quoted(path_), 0);
        check(poll(7500, [&] {
            const auto rows = call(scope_, request("windows"));
            for (const auto& row : rows.items()) {
                if (_wcsicmp(wide(row.at("process").string()).c_str(), L"Notepad.exe") != 0 ||
                    row.at("title").string().find(marker_) == std::string::npos) continue;
                require(!target_.hwnd, "TestFixture", "more than one window belongs to the synthetic document");
                target_ = Target::fromJson(row);
                reference_ = row.at("id").string();
            }
            return target_.hwnd != nullptr;
        }), "installed Notepad did not open the synthetic document");
        process_.reset(OpenProcess(SYNCHRONIZE, FALSE, target_.pid));
        require(process_ != nullptr, "TestFixture", "cannot observe the synthetic Notepad instance");
    }
    void close() {
        const auto own = readWindow(target_.hwnd);
        require(own.pid == target_.pid && own.created == target_.created &&
                own.title.find(wide(marker_)) != std::wstring::npos, "TestFixture", "Notepad no longer owns the synthetic document");
        win(PostMessageW(own.hwnd, WM_CLOSE, 0, 0) != FALSE, "close synthetic Notepad window");
        check(WaitForSingleObject(process_.get(), 4500) == WAIT_OBJECT_0, "Notepad process did not exit after closing its document");
        target_ = Target{};
        process_.reset();
    }
    const Target& identity() const { return target_; }
    Json inspect(Json plan) {
        plan["target"] = reference_;
        const auto reply = call(scope_, request("inspect", Json::object({{"plan", plan}})));
        const auto record = await(reply.at("id").string(), 5000);
        check(record.at("status") == Json("Succeeded"), record.at("reason").string().c_str());
        return record.at("data");
    }
    Json await(const std::string& id, DWORD budget) {
        Json record;
        check(poll(budget, [&] {
            record = call(scope_, request("status", Json::object({{"id", id}})));
            return terminal(record.at("status").string());
        }), "Notepad automation did not reach a terminal state");
        return record;
    }
private:
    Scope scope_;
    std::wstring path_;
    std::string marker_;
    std::string reference_;
    Target target_;
    Handle process_;
};

Json findNotepadEditor(NotepadDocument& document, bool& writable) {
    struct NodePath { Json route, selectors; };
    std::deque<NodePath> pending{{Json::array(), Json::array()}};
    while (!pending.empty()) {
        const auto path = pending.front();
        pending.pop_front();
        const auto tree = document.inspect(Json::object({{"mode", "tree"}, {"route", path.route}, {"offset", 0}}));
        Json candidate;
        for (const auto& node : tree.at("nodes").items()) {
            const auto& properties = node.at("properties");
            const auto type = observationValue(properties.at("ControlType"));
            auto selectors = path.selectors;
            selectors.items().push_back(node.at("selector"));
            const auto offscreen = observationValue(properties.at("IsOffscreen"));
            const bool visible = observationValue(properties.at("BoundingRectangle")) &&
                                 (!offscreen || !offscreen->boolean());
            if (type && (*type == Json(50004) || *type == Json(50030)) && visible) {
                const auto patterns = observationValue(properties.at("Patterns"));
                if (node.at("writable").boolean() || (patterns && std::find(patterns->items().begin(),
                    patterns->items().end(), Json("Text")) != patterns->items().end())) {
                    require(candidate.null(), "Ambiguous", "multiple visible editable Notepad controls");
                    writable = node.at("writable").boolean();
                    auto last = selectors.items().back().fields();
                    if (last.find("class") != last.end()) last.erase("name");
                    selectors.items().back() = std::move(last);
                    candidate = Json::object({{"v", 1}, {"candidates", Json::array({selectors})}});
                }
            }
            if (node.at("expandable").boolean() && path.route.items().size() < 3 && pending.size() < 12) {
                auto route = path.route;
                route.items().push_back(node.at("key"));
                pending.push_back({std::move(route), std::move(selectors)});
            }
        }
        if (!candidate.null()) return candidate;
    }
    throw Error("TestFixture", "no supported editable control in the synthetic Notepad document");
}

void workflowNotepad(const std::wstring& report) {
    const Scope scope;
    try {
        call(scope, request("ping"), 180);
        throw Skip("another Agent is running on the current desktop");
    } catch (const Error& error) {
        if (error.code != "AgentUnavailable") throw;
    }
    auto agent = platform::ManagedProcess(platform::sibling(L"AutomationAgent.exe"), L"");
    check(poll(4500, [&] {
        try {
            const auto status = call(scope, request("ping"), 180);
            require(!status.at("quarantined").boolean(), "Quarantined", "production Agent requires resource review");
            return true;
        } catch (const Error& error) { if (error.code != "AgentUnavailable") throw; return false; }
    }), "production Agent did not start for the real application");

    wchar_t temporary[MAX_PATH]{};
    const DWORD length = GetTempPathW(ARRAYSIZE(temporary), temporary);
    require(length > 0 && length < ARRAYSIZE(temporary), "TestFixture", "cannot locate temporary folder");
    const auto root = std::wstring(temporary, length) + L"WindowsAutomationStudio-Workflow";
    ensureDirectory(root);
    const auto base = "was-" + utf8(uniqueName()).substr(1, 36);
    const auto name = base + ".txt";
    const auto artifact = root + L"\\" + wide(name);
    writeAtomic(artifact, "synthetic initial content");
    struct RemoveFile {
        const std::wstring& path;
        ~RemoveFile() { DeleteFileW(path.c_str()); }
    } cleanup{artifact};
    ensureDirectory(report);

    NotepadDocument document(scope, artifact, base);
    document.open();
    bool writable = false;
    const auto locator = findNotepadEditor(document, writable);
    const auto& identity = document.identity();
    const auto firstCreation = identity.created;
    const auto readFile = Json::object({{"artifact", name}, {"property", "Value"}, {"mode", "Change"},
        {"comparison", "Contains"}, {"expected", Json::object({{"input", "marker"}})}, {"waitMs", 2800}});
    const auto project = Json::object({{"v", 1}, {"name", "Disposable Notepad test"}, {"version", "1.0"},
        {"target", Json::object({{"image", "Notepad.exe"}, {"class", utf8(identity.className)}, {"titleContains", base}})},
        {"elements", Json::object({{"document", locator}})}, {"flows", Json::array({Json::object({
            {"id", "save-document"}, {"name", "Save and verify text"}, {"onError", "Stop"}, {"timeoutMs", 9000},
            {"inputs", Json::object({{"marker", Json::object({{"type", "string"}})}})}, {"outputs", Json::array({"disk"})},
            {"steps", Json::array({
                Json::object({{"id", "window"}, {"action", "FindWindow"}}),
                Json::object({{"id", "activate"}, {"action", "ActivateWindow"}}),
                Json::object({{"id", "locate"}, {"action", "FindElement"}, {"element", "document"}}),
                Json::object({{"id", "write"}, {"action", writable ? "SetValue" : "SendKeys"}, {"element", "document"},
                    {"value", Json::object({{"input", "marker"}})}}),
                Json::object({{"id", "save"}, {"action", "Shortcut"}, {"value", "Save"}}),
                Json::object({{"id", "read-file"}, {"action", "Assert"}, {"output", "disk"}, {"condition",
                    Json::object({{"artifact", name}, {"property", "Value"}, {"comparison", "Contains"},
                        {"expected", Json::object({{"input", "marker"}})}, {"waitMs", 2600}})}})})},
            {"verify", readFile}})})}});
    const auto projectPath = report + L"\\notepad-project.json";
    writeAtomic(projectPath, project.dump());
    validateProject(project);
    std::printf("Notepad window class %s, UIA selector %s, text driver %s\n",
                utf8(identity.className).c_str(), locator.dump().c_str(), writable ? "SetValue" : "SendKeys");
    for (int index = 0; index < 2; ++index) {
        const auto marker = index == 0 ? "Workflow synthetic Alpha 731" : "Workflow synthetic Beta 942";
        const auto id = utf8(uniqueName());
        const auto opened = call(scope, request("submit-workflow", Json::object({{"id", id},
            {"project", Json::parse(fileRead(projectPath))}, {"flow", "save-document"},
            {"inputs", Json::object({{"marker", marker}})}})), 3000);
        const auto result = document.await(opened.at("id").string(), 12000);
        writeAtomic(report + L"\\notepad-run-" + std::to_wstring(index + 1) + L".json", result.dump());
        check(result.at("status") == Json("Succeeded") && result.at("business") == Json("Verified"),
              ("real app workflow failed: " + result.at("code").string() + " " + result.at("reason").string()).c_str());
        check(result.at("verification").at("source") == Json("Artifact") &&
              result.at("outputs").at("disk").string().find(marker) != std::string::npos &&
              fileRead(artifact).find(marker) != std::string::npos, "real Notepad save did not persist the marker");
        std::printf("Verified Notepad instance %lu and independent disk output on run %d\n", document.identity().pid, index + 1);
        document.close();
        if (index == 0) {
            document.open();
            check(document.identity().created != firstCreation, "Notepad did not restart in a new process");
        }
    }
    call(scope, request("shutdown"));
    check(WaitForSingleObject(agent.process(), 3500) == WAIT_OBJECT_0 && agent.clean(), "real application test Agent did not exit");
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        check(argc == 3, "usage: AutomationS1Tests <case> <isolated-state-dir>");
        if (!activeDesktop()) throw Skip("interactive input desktop unavailable");
        const std::wstring_view name(argv[1]);
        if (name == L"journal-migration") {
            journalMigration(argv[2]);
            std::puts("PASS");
            return 0;
        }
        if (name == L"workflow-notepad") {
            workflowNotepad(argv[2]);
            std::puts("PASS");
            return 0;
        }
        const auto catalog = name == L"tcp-client" ? Json::object({{"v", 1}, {"projects", Json::object({
            {"mock", Json::object({{"project", mockProject()}, {"flows", Json::array({"apply-frequency"})}})}})}}) : Json{};
        Fixture test(argv[2], catalog);
        if (name == L"studio-chain") studioChain(test);
        else if (name == L"actions") actions(test);
        else if (name == L"refusal") refusal(test);
        else if (name == L"lifecycle") lifecycle(test);
        else if (name == L"worker-crash") recovery(test, false);
        else if (name == L"agent-restart") recovery(test, true);
        else if (name == L"cleanup-isolation") cleanupFailure(test);
        else if (name == L"verification-policy") verificationPolicy(test);
        else if (name == L"reconnect-submission") reconnectSubmission(test);
        else if (name == L"missing-submission") missingSubmission(test);
        else if (name == L"history-retention") historyRetention(test);
        else if (name == L"isolation-recovery") isolationRecovery(test);
        else if (name == L"ipc-boundary") ipcBoundary(test);
        else if (name == L"workflow-chain") workflowChain(test);
        else if (name == L"workflow-failures") workflowFailures(test);
        else if (name == L"workflow-studio") workflowStudio(test);
        else if (name == L"workflow-groups") workflowGroups(test);
        else if (name == L"workflow-branches") workflowBranches(test);
        else if (name == L"workflow-loops") workflowLoops(test);
        else if (name == L"task-queue") taskQueue(test);
        else if (name == L"task-storage") taskStorageFailures(test);
        else if (name == L"cli-client") cliClient(test);
        else if (name == L"tcp-client") tcpClient(test);
        else if (name == L"platform-studio") platformStudio(test);
        else if (name == L"platform-example") platformExample(test);
        else if (name == L"restart-prepare") prepareWindowsRestart(test);
        else if (name == L"restart-verify") verifyWindowsRestart(test);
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
