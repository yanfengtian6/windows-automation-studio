#include "win.hpp"

#include <string_view>

void desktopProbe(std::wstring_view test);
void jobProbe(std::wstring_view test);
void transportProbe(std::wstring_view test);
int jobChild(int argc, wchar_t** argv);
int transportChild(int argc, wchar_t** argv);

int wmain(int argc, wchar_t** argv) {
    try {
        s0::check(argc >= 2, "usage: AutomationS0Probe <test-name>");
        const std::wstring_view test(argv[1]);
        if (test == L"--agent" || test == L"--worker") return jobChild(argc, argv);
        if (test == L"--pipe-server") return transportChild(argc, argv);
        s0::check(argc == 2, "expected one test name");
        if (test.substr(0, 4) == L"job-") jobProbe(test);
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
