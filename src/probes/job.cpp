#include "win.hpp"

#include <string_view>

namespace {

using namespace s0;
constexpr DWORD refused = 31;
constexpr DWORD killedAgent = 32;
constexpr DWORD killedWorker = 33;
constexpr DWORD failFast = 0xC0000602;

struct JobObservation {
    LONG ready;
    LONG finish;
    ULONG_PTR workerHandle;
    DWORD workerExit;
};

using ObservationView = std::unique_ptr<JobObservation, UnmapView>;

ObservationView view(HANDLE mapping) {
    ObservationView result(static_cast<JobObservation*>(
        MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, sizeof(JobObservation))));
    win(result != nullptr, "MapViewOfFile job observations");
    return result;
}

DWORD observedExit(HANDLE child) {
    check(WaitForSingleObject(child, 4000) == WAIT_OBJECT_0, "worker remained alive");
    DWORD code = 0;
    win(GetExitCodeProcess(child, &code) != FALSE, "get worker exit code");
    return code;
}

int agent(const wchar_t* mappingName, std::wstring_view mode, DWORD mockPid) {
    Handle mapping(OpenFileMappingW(FILE_MAP_WRITE, FALSE, mappingName));
    win(mapping != nullptr, "open job observations");
    auto observation = view(mapping.get());
    auto job = killJob();
    std::unique_ptr<Child> occupant;
    if (mode == L"job-bind-reject") {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags =
            JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
        limits.BasicLimitInformation.ActiveProcessLimit = 1;
        win(SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)) != FALSE,
            "set worker job capacity");
        occupant = std::make_unique<Child>(executable(), L"--worker block");
        win(AssignProcessToJobObject(job.get(), occupant->get()) != FALSE, "fill worker job");
    }
    Child worker(executable(), mode == L"job-crash" ? L"--worker crash" : L"--worker block");
    if (!AssignProcessToJobObject(job.get(), worker.get())) {
        const DWORD error = GetLastError();
        // A Job process-count violation can itself terminate the suspended process.
        if (WaitForSingleObject(worker.get(), 100) == WAIT_TIMEOUT
            && !TerminateProcess(worker.get(), refused)) {
            check(WaitForSingleObject(worker.get(), 100) == WAIT_OBJECT_0, "terminate unbound worker");
        }
        worker.exitCode();
        std::printf("worker refused before resume, AssignProcessToJobObject Win32=%lu\n", error);
        return refused;
    }
    BOOL member = FALSE;
    win(IsProcessInJob(worker.get(), job.get(), &member) != FALSE && member, "verify worker membership");
    if (mockPid) {
        Handle target(OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, mockPid));
        win(target != nullptr, "open test mock process");
        win(IsProcessInJob(target.get(), job.get(), &member) != FALSE, "query mock job membership");
        check(!member, "mock entered the worker job");
    }
    worker.resume();
    observation->workerHandle = reinterpret_cast<ULONG_PTR>(worker.get());
    InterlockedExchange(&observation->ready, 1);
    if (mode == L"job-timeout") {
        check(WaitForSingleObject(worker.get(), 1100) == WAIT_TIMEOUT, "worker should remain blocked");
        win(TerminateJobObject(job.get(), killedWorker) != FALSE, "terminate timed-out worker job");
        observation->workerExit = worker.exitCode();
    }
    if (mode == L"job-crash") observation->workerExit = worker.exitCode(4000);
    check(poll(8000, [&] { return InterlockedCompareExchange(&observation->finish, 0, 0) != 0; }),
          "agent acknowledgement deadline");
    job.reset();
    if (mode != L"job-crash" && mode != L"job-timeout") worker.exitCode();
    return 0;
}

} // namespace

int jobChild(int argc, wchar_t** argv) {
    if (std::wstring_view(argv[1]) == L"--worker") {
        check(argc == 3, "wrong worker arguments");
        if (std::wstring_view(argv[2]) == L"crash") {
            SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
            RaiseFailFastException(nullptr, nullptr, 0);
            return 1;
        }
        check(std::wstring_view(argv[2]) == L"block", "unknown worker mode");
        Sleep(20000);
        return 41;
    }
    check(argc == 5, "wrong agent arguments");
    return agent(argv[2], argv[3], static_cast<DWORD>(std::wcstoul(argv[4], nullptr, 10)));
}

void jobProbe(std::wstring_view test) {
    const bool external = test == L"job-external";
    const bool bindReject = test == L"job-bind-reject";
    check(external || test == L"job-normal" || test == L"job-abnormal" || test == L"job-timeout"
          || test == L"job-crash" || test == L"job-target-independent" || bindReject, "unknown job test");
    const auto name = L"Local\\AutomationS0.Job." + std::to_wstring(GetCurrentProcessId()) + L"."
                    + std::to_wstring(GetTickCount64());
    Handle mapping(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                      sizeof(JobObservation), name.c_str()));
    win(mapping != nullptr, "create job observations");
    check(GetLastError() != ERROR_ALREADY_EXISTS, "job observation name collision");
    auto observation = view(mapping.get());

    Handle mockJob;
    std::unique_ptr<Child> target;
    if (test == L"job-target-independent") {
        mockJob = killJob();
        const auto path = executable();
        target = std::make_unique<Child>(path.substr(0, path.find_last_of(L"\\/") + 1)
                                        + L"AutomationMockTarget.exe", L"");
        win(AssignProcessToJobObject(mockJob.get(), target->get()) != FALSE, "contain independent mock");
        target->resume();
        check(WaitForInputIdle(target->get(), 4000) == 0, "independent mock did not initialize");
    }
    Handle outer;
    Child supervisor(executable(), L"--agent " + name + L" " + std::wstring(test) + L" "
                                     + std::to_wstring(target ? target->pid() : 0));
    if (external) {
        outer = killJob();
        win(AssignProcessToJobObject(outer.get(), supervisor.get()) != FALSE, "bind agent to external job");
    }
    supervisor.resume();
    check(poll(5000, [&] {
        return InterlockedCompareExchange(&observation->ready, 0, 0) != 0
            || WaitForSingleObject(supervisor.get(), 0) == WAIT_OBJECT_0;
    }), "agent failed to publish worker handle");

    if (!InterlockedCompareExchange(&observation->ready, 0, 0)) {
        check((external || bindReject) && supervisor.exitCode() == refused, "agent quit before worker was supervised");
        std::puts("safe refusal and suspended worker exit verified");
        return;
    }
    InterlockedCompareExchange(&observation->ready, 0, 0);
    HANDLE copy = nullptr;
    win(DuplicateHandle(supervisor.get(), reinterpret_cast<HANDLE>(observation->workerHandle),
                        GetCurrentProcess(), &copy, SYNCHRONIZE | PROCESS_QUERY_INFORMATION,
                        FALSE, 0) != FALSE, "duplicate observed worker handle");
    Handle worker(copy);
    check(!bindReject, "worker job capacity did not prevent binding");
    if (test == L"job-abnormal") {
        supervisor.terminate(killedAgent);
        check(supervisor.exitCode() == killedAgent, "forced agent exit code");
    } else {
        InterlockedExchange(&observation->finish, 1);
        check(supervisor.exitCode(6500) == 0, "agent exit code");
    }
    const DWORD code = observedExit(worker.get());
    if (test == L"job-crash") {
        check(code == failFast && observation->workerExit == code, "worker crash exit code mismatch");
    } else if (test == L"job-timeout") {
        check(code == killedWorker && observation->workerExit == code, "worker timeout exit code mismatch");
    } else {
        check(code != 99 && code != 41, "worker relied on individual cleanup or natural exit");
    }
    if (target) check(WaitForSingleObject(target->get(), 0) == WAIT_TIMEOUT, "mock died with worker job");
    if (external) std::puts("external job: nested worker job verified");
}
