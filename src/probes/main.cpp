#include "win.hpp"
#include "../platform/process.hpp"

#include <string_view>

void desktopProbe(std::wstring_view test);
void jobProbe(std::wstring_view test);
void transportProbe(std::wstring_view test);
int jobChild(int argc, wchar_t** argv);
int transportChild(int argc, wchar_t** argv);

namespace {

int supervise(std::wstring_view test) {
    platform::ManagedProcess process(s0::executable(), platform::quoted(std::wstring(test)), {}, true);
    const DWORD wait = WaitForSingleObject(process.process(), 21000);
    DWORD code = 1;
    if (wait == WAIT_OBJECT_0)
        s0::win(GetExitCodeProcess(process.process(), &code) != FALSE, "probe exit code");
    const bool cleanExit = wait == WAIT_OBJECT_0 && s0::poll(200, [&] { return process.active() == 0; });
    s0::check(process.clean(), "probe job cleanup could not be confirmed");
    s0::check(wait == WAIT_OBJECT_0, "probe exceeded deadline; process tree terminated");
    s0::check(cleanExit, "probe left descendants; process tree terminated");
    return static_cast<int>(code);
}

void testJobCleanup() {
    platform::ManagedProcess branch(s0::executable(), L"--cleanup-branch");
    s0::check(s0::poll(2500, [&] { return branch.active() == 2; }), "cleanup fixture has no descendant");
    s0::check(WaitForSingleObject(branch.process(), 150) == WAIT_TIMEOUT, "fixture did not time out");
    s0::check(branch.clean() && branch.active() == 0, "timeout left a process in the job");
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        s0::check(argc >= 2, "usage: AutomationS0Probe <test-name>");
        const std::wstring_view test(argv[1]);
        if (test == L"--supervise") {
            s0::check(argc == 3 && argv[2][0] != L'-', "expected a probe case");
            return supervise(argv[2]);
        }
        if (test == L"--cleanup-branch") {
            s0::Child descendant(s0::executable(), L"--worker block");
            descendant.resume();
            Sleep(20000);
            return 1;
        }
        if (test == L"--agent" || test == L"--worker") return jobChild(argc, argv);
        if (test == L"--pipe-server") return transportChild(argc, argv);
        s0::check(argc == 2, "expected one test name");
        if (test == L"probe-cleanup") testJobCleanup();
        else if (test.substr(0, 4) == L"job-") jobProbe(test);
        else if (test.substr(0, 5) == L"pipe-" || test.substr(0, 4) == L"tcp-") transportProbe(test);
        else desktopProbe(test);
        std::puts("PASS");
        return 0;
    } catch (const s0::Skip& error) {
        std::printf("NOT_RUN: %s\n", error.what());
        return 77;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL: %s\n", error.what());
        return 1;
    }
}
