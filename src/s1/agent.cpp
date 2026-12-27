#include "schema.hpp"
#include "window.hpp"

#include <algorithm>
#include <thread>

namespace s1 {
namespace {

using namespace s0;

std::string utc() {
    SYSTEMTIME now{};
    GetSystemTime(&now);
    char value[32]{};
    std::snprintf(value, sizeof(value), "%04u-%02u-%02uT%02u:%02u:%02uZ",
        now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
    return value;
}

std::string cause(const std::exception& error) {
    const auto typed = dynamic_cast<const Error*>(&error);
    return typed ? typed->code : "SystemError";
}

struct Run {
    Json record;
    Target target;
    Handle targetProcess;
    std::string fault;
    bool formal = false;
    bool outstanding = false;
    bool possibleEffect = false;
    bool actionUnknown = false;
    bool releaseFailed = false;
    bool finalizing = false;
    ULONGLONG end = 0;
    Handle cancellation{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
};

struct FindFiles {
    HANDLE value;
    ~FindFiles() { if (value != INVALID_HANDLE_VALUE) FindClose(value); }
};

class Agent {
public:
    explicit Agent(const wchar_t* testDirectory)
        : one_(CreateMutexW(nullptr, FALSE, scope_.mutex().c_str())) {
        const auto existing = GetLastError();
        win(one_ != nullptr, "create desktop ownership mutex");
        require(existing != ERROR_ALREADY_EXISTS, "AgentExists", "another Agent owns this desktop");
        testing_ = testDirectory != nullptr;
        directory_ = testing_ ? testDirectory : userDirectory() + L"\\tasks-" +
                     std::to_wstring(scope_.session) + L"-" + scope_.desktop;
        ensureDirectory(directory_);
        recover();
    }

    ~Agent() {
        {
            std::lock_guard guard(mutex_);
            if (active_) SetEvent(active_->cancellation.get());
        }
        if (execution_.joinable()) execution_.join();
    }

    void serve() {
        while (!stopping_) {
            auto pipe = Pipe::listen(scope_.pipe(), scope_);
            try {
                pipe.accept(deadline(500));
                ULONG session = 0, pid = 0;
                win(GetNamedPipeClientSessionId(pipe.get(), &session) &&
                    GetNamedPipeClientProcessId(pipe.get(), &pid), "pipe client identity");
                Handle client(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
                require(client && session == scope_.session && sameUserAtAllowedIntegrity(client.get()),
                        "AccessDenied", "pipe client is outside Agent's user, session or integrity level");
                const auto command = pipe.receive(deadline(800));
                Json reply;
                try { reply = success(handle(command, pid)); }
                catch (const std::exception& error) { reply = failure(cause(error), error.what()); }
                pipe.send(reply, deadline(800));
            } catch (const std::exception&) {
                // Timeout, malformed request or disconnect only closes this client connection.
            }
        }
    }

private:
    std::wstring recordPath(std::string_view id) const {
        // Preserve the protocol's case-sensitive IDs on case-insensitive Windows volumes.
        constexpr wchar_t hex[] = L"0123456789abcdef";
        auto path = directory_ + L"\\task-";
        for (const unsigned char ch : id) {
            path += hex[ch >> 4];
            path += hex[ch & 15];
        }
        return path + L".json";
    }

    void persist(const Run& run) {
        if (!run.formal) return;
        try { writeAtomic(recordPath(run.record.at("id").string()), run.record.dump()); }
        catch (...) { storageBlocked_ = quarantined_ = true; throw; }
    }

    void recover() {
        WIN32_FIND_DATAW item{};
        const auto match = directory_ + L"\\task-*.json";
        FindFiles search{FindFirstFileW(match.c_str(), &item)};
        if (search.value == INVALID_HANDLE_VALUE) {
            win(GetLastError() == ERROR_FILE_NOT_FOUND, "enumerate task snapshots");
            return;
        }
        do {
            require(!(item.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)),
                    "Storage", "unexpected task snapshot entry");
            auto itemRecord = Json::parse(fileRead(directory_ + L"\\" + item.cFileName));
            version(itemRecord);
            const auto id = textField(itemRecord, "id", 50);
            require(validId(id) && recordPath(id) == directory_ + L"\\" + item.cFileName,
                    "Storage", "invalid task snapshot identity");
            auto run = std::make_shared<Run>();
            run->record = std::move(itemRecord);
            run->formal = true;
            if (!terminal(run->record.at("status").string())) {
                run->record["status"] = "Interrupted";
                run->record["resource"] = "Quarantined";
                run->record["business"] = "Unknown";
                run->record["recovered"] = utc();
                run->record["reason"] = "Agent restarted before completion and resource verification";
                if (run->record.at("verification").at("status") == Json("Pending"))
                    run->record["verification"] = Json::object({{"status", "Unknown"}});
                persist(*run);
            }
            quarantined_ |= run->record.at("resource").string() == "Quarantined";
            require(formal_.size() < 256 && formal_.emplace(id, run).second,
                    "Storage", "too many or duplicate task snapshots");
        } while (FindNextFileW(search.value, &item));
        win(GetLastError() == ERROR_NO_MORE_FILES, "finish enumerating task snapshots");
    }

    void refreshLease() {
        if (!lease_.empty() && GetTickCount64() >= leaseUntil_) lease_.clear();
    }

    Json handle(const Json& message, DWORD caller) {
        require(message.fields().size() == 3, "Protocol", "unexpected request envelope fields");
        const auto op = textField(message, "op", 32);
        const auto& args = message.at("args");
        if (op == "windows") return windows_.list();
        std::lock_guard guard(mutex_);
        refreshLease();
        if (op == "ping")
            return Json::object({{"status", active_ ? active_->record.at("status") : Json("Idle")},
                {"busy", active_ != nullptr}, {"quarantined", quarantined_}, {"desktop", utf8(scope_.desktop)}});
        if (op == "status") return lookup(textField(args, "id", 50))->record;
        if (op == "cancel") {
            auto run = lookup(textField(args, "id", 50));
            if (run == active_ && !run->finalizing) {
                SetEvent(run->cancellation.get());
                run->record["status"] = "Cancelling";
                persist(*run);
            }
            return run->record;
        }
        if (op == "shutdown") {
            require(!active_, "Busy", "wait for active work or cancel it before shutting down Agent");
            stopping_ = true;
            return Json::object();
        }
        if (op == "begin-pick") {
            require(!active_ && lease_.empty(), "Busy", "desktop is reserved");
            require(!quarantined_ && !storageBlocked_, "Quarantined", "desktop requires resource review");
            leaseTarget_ = textField(args, "target", 48);
            windows_.resolve(leaseTarget_);
            lease_ = utf8(uniqueName());
            leaseOwner_ = caller;
            leaseUntil_ = deadline(3500);
            return Json::object({{"lease", lease_}});
        }
        if (op == "end-pick") {
            if (caller == leaseOwner_ && textField(args, "lease", 50) == lease_) lease_.clear();
            return Json::object();
        }
        if (op == "submit" || op == "inspect") return start(args, op == "submit", caller);
        throw Error("Unsupported", "unknown Agent request");
    }

    std::shared_ptr<Run> lookup(const std::string& id) {
        if (const auto it = formal_.find(id); it != formal_.end()) return it->second;
        if (const auto it = probes_.find(id); it != probes_.end()) return it->second;
        throw Error("NotFound", "unknown task or inspection");
    }

    Json start(const Json& args, bool formal, DWORD caller) {
        for (const auto& field : args.fields()) {
            require(field.first == "plan" || (formal ? field.first == "id" || field.first == "testFault"
                                                    : field.first == "lease"), "Protocol", "unexpected task request field");
        }
        const auto& snapshot = args.at("plan");
        const auto id = formal ? textField(args, "id", 50) : utf8(uniqueName());
        require(validId(id), "InvalidField", "invalid request identifier");
        if (formal) {
            if (const auto previous = formal_.find(id); previous != formal_.end()) {
                require(previous->second->record.at("request") == args, "Conflict", "request identifier reused with different content");
                return previous->second->record;
            }
            validateTask(snapshot);
            require(formal_.size() < 256, "Limit", "local task journal capacity reached");
        }
        require(!active_, "Busy", "desktop already has an execution or inspection");
        require(!storageBlocked_ && (!quarantined_ || !formal), "Quarantined", "desktop requires resource review");
        const auto targetId = textField(snapshot, "target", 48);
        const auto target = windows_.resolve(targetId);
        if (!formal && snapshot.at("mode").string() == "pick") {
            require(caller == leaseOwner_ && !lease_.empty() && targetId == leaseTarget_
                    && lease_ == textField(args, "lease", 50),
                    "AccessDenied", "pick session has expired or belongs to another client");
            leaseUntil_ = deadline(3500);
        } else {
            require(lease_.empty(), "Busy", "desktop reserved by a pick session");
        }
        auto run = std::make_shared<Run>();
        win(run->cancellation != nullptr, "create task cancellation event");
        run->target = target;
        run->targetProcess.reset(OpenProcess(SYNCHRONIZE, FALSE, target.pid));
        require(run->targetProcess && WaitForSingleObject(run->targetProcess.get(), 0) == WAIT_TIMEOUT,
                "WindowStale", "target exited before task acceptance");
        run->formal = formal;
        run->end = deadline(formal ? static_cast<DWORD>(intField(snapshot, "timeoutMs", 500, 15000)) : 3500);
        if (hasField(args, "testFault")) {
            require(testing_ && _wcsicmp(target.image.c_str(), platform::sibling(L"AutomationMockTarget.exe").c_str()) == 0,
                    "AccessDenied", "fault injection requires an isolated test Agent and the S0 fixture");
            run->fault = textField(args, "testFault", 32);
            require(run->fault == "block-before" || run->fault == "crash-after" || run->fault == "block-after"
                    || run->fault == "cleanup-failure", "InvalidField", "unknown fixture fault");
        }
        run->record = Json::object({{"v", 1}, {"id", id}, {"execution", utf8(uniqueName())},
            {"request", args}, {"targetSnapshot", target.toJson()}, {"received", utc()},
            {"status", "Queued"}, {"resource", "Occupied"},
            {"business", "NotApplicable"}, {"actions", Json::array()}, {"intents", Json::array()},
            {"verification", Json::object({{"status", hasField(snapshot, "verify") ? "Pending" : "NotRequired"}})}});
        persist(*run);
        if (formal) formal_.emplace(id, run);
        else {
            if (probes_.size() >= 100) probes_.clear();
            probes_.emplace(id, run);
        }
        if (execution_.joinable()) execution_.join();
        active_ = run;
        try { execution_ = std::thread([this, run] { supervise(*run); }); }
        catch (...) {
            run->record["status"] = "Failed";
            run->record["resource"] = "Available";
            active_.reset();
            persist(*run);
            throw;
        }
        return run->record;
    }

    void authorize(Run& run, Pipe& pipe, const Json& args) {
        const auto& steps = run.record.at("request").at("plan").at("steps").items();
        const auto index = static_cast<size_t>(intField(args, "index", 0, 7));
        require(run.formal && !run.outstanding && index == run.record.at("actions").items().size() && index < steps.size(),
                "Protocol", "unexpected action intent");
        const auto& action = steps.at(index).at("action").string();
        require(dispatches(action) && WaitForSingleObject(run.cancellation.get(), 0) == WAIT_TIMEOUT &&
                GetTickCount64() < run.end && !storageBlocked_, "Cancelled", "action permission unavailable");
        windows_.resolve(run.record.at("request").at("plan").at("target").string());
        run.outstanding = true;
        const auto permit = utf8(uniqueName());
        run.record["intents"].items().push_back(Json::object({{"index", static_cast<int>(index)},
            {"action", action}, {"permit", permit}, {"granted", utc()}}));
        persist(run);
        pipe.send(success(Json::object({{"permit", permit}})), run.end, run.cancellation.get());
    }

    void acceptStep(Run& run, Pipe& pipe, const Json& args) {
        const auto index = static_cast<size_t>(intField(args, "index", 0, 7));
        const auto& steps = run.record.at("request").at("plan").at("steps").items();
        require(run.formal && index == run.record.at("actions").items().size() && index < steps.size(),
                "Protocol", "unexpected step result");
        const auto& result = args.at("result");
        const auto& status = result.at("status").string();
        require(status == "Dispatched" || status == "Unknown" || status == "NotDispatched",
                "Protocol", "invalid action result");
        require(status == "NotDispatched" || run.outstanding, "Protocol", "action had no permission");
        const auto& permit = args.at("permit").string();
        require(run.outstanding ? permit == run.record.at("intents").items().back().at("permit").string()
                                : permit.empty(), "Protocol", "step permission mismatch");
        const auto& action = steps[index].at("action").string();
        run.possibleEffect |= mutates(action) && status != "NotDispatched";
        run.actionUnknown |= status == "Unknown";
        run.releaseFailed |= !result.at("inputReleased").boolean();
        run.outstanding = false;
        run.record["actions"].items().push_back(result);
        persist(run);
        pipe.send(success(), run.end, run.cancellation.get());
    }

    Json exchangeWorker(Run& run, Pipe& pipe, DWORD pid) {
        Json snapshot, identity;
        {
            std::lock_guard guard(mutex_);
            snapshot = run.record.at("request").at("plan");
            identity = run.record.at("execution");
        }
        pipe.send(request("start", Json::object({{"target", run.target.toJson()}, {"plan", snapshot},
            {"formal", run.formal}, {"execution", identity}, {"fault", run.fault}})), run.end, run.cancellation.get());
        auto hello = pipe.receive(run.end, run.cancellation.get(), run.targetProcess.get());
        require(hello.at("op").string() == "hello" && hello.at("args").at("execution") == identity &&
                hello.at("args").at("pid").number() == pid, "Protocol", "Worker handshake did not match its launch");
        {
            std::lock_guard guard(mutex_);
            require(WaitForSingleObject(run.cancellation.get(), 0) == WAIT_TIMEOUT, "Cancelled", "task was cancelled");
            run.record["status"] = "Running";
            run.record["workerPid"] = static_cast<int64_t>(pid);
            persist(run);
        }
        pipe.send(success(), run.end, run.cancellation.get());
        for (;;) {
            auto response = pipe.receive(run.end, run.cancellation.get(), run.targetProcess.get());
            const auto& op = response.at("op").string();
            const auto& args = response.at("args");
            std::lock_guard guard(mutex_);
            require(args.at("execution") == identity, "Protocol", "stale Worker execution identifier");
            if (op == "intent") authorize(run, pipe, args);
            else if (op == "step") acceptStep(run, pipe, args);
            else if (op == "final") {
                require(!run.outstanding, "Protocol", "Worker lost the result of a permitted action");
                if (run.formal && args.at("ok").boolean()) {
                    require(run.record.at("actions").items().size() == snapshot.at("steps").items().size() &&
                            (!hasField(snapshot, "verify") || args.at("verification").at("status").string() == "Passed"),
                            "Protocol", "task completion lacks required action or verification evidence");
                }
                require(WaitForSingleObject(run.cancellation.get(), 0) == WAIT_TIMEOUT, "Cancelled", "task was cancelled");
                run.finalizing = true;
                run.record["status"] = "Finalizing";
                return args;
            } else throw Error("Protocol", "unknown Worker event");
        }
    }

    void supervise(Run& run) noexcept {
        Json final;
        std::string error, errorCode;
        std::unique_ptr<platform::ManagedProcess> worker;
        try {
            bool grantForeground = false;
            {
                std::lock_guard guard(mutex_);
                require(WaitForSingleObject(run.cancellation.get(), 0) == WAIT_TIMEOUT, "Cancelled", "task was cancelled");
                run.record["status"] = "Preparing";
                if (run.formal) {
                    const auto& steps = run.record.at("request").at("plan").at("steps").items();
                    grantForeground = std::any_of(steps.begin(), steps.end(), [](const Json& step) {
                        return step.at("action").string() == "ActivateWindow";
                    });
                }
                persist(run);
            }
            const auto name = scope_.pipe() + L".worker." + uniqueName();
            auto server = Pipe::listen(name, scope_);
            auto client = Pipe::open(name, 300);
            server.accept(deadline(500));
            auto inherited = platform::inheritable(client.get());
            client.close();
            worker = std::make_unique<platform::ManagedProcess>(platform::sibling(L"AutomationWorker.exe"),
                L"--child " + std::to_wstring(reinterpret_cast<UINT_PTR>(inherited.get())),
                std::vector<HANDLE>{inherited.get()});
            inherited.reset();
            if (grantForeground) AllowSetForegroundWindow(worker->pid());
            final = exchangeWorker(run, server, worker->pid());
            server.close();
        } catch (const std::exception& problem) {
            error = problem.what();
            errorCode = cause(problem);
        }

        bool cleaned = true;
        if (worker) {
            if (!final.null()) {
                DWORD code = STILL_ACTIVE;
                if (WaitForSingleObject(worker->process(), 800) != WAIT_OBJECT_0 ||
                    !GetExitCodeProcess(worker->process(), &code) || code != 0) {
                    error = "Worker did not exit normally after reporting";
                    errorCode = "WorkerExit";
                }
            }
            cleaned = worker->clean();
        }
        if (run.fault == "cleanup-failure") cleaned = false;
        std::lock_guard guard(mutex_);
        try {
            const bool cancelled = !run.finalizing && WaitForSingleObject(run.cancellation.get(), 0) == WAIT_OBJECT_0;
            const bool timedOut = !run.finalizing && (errorCode == "TimedOut" || GetTickCount64() >= run.end);
            const bool completed = !final.null() && final.at("ok").boolean();
            if (!final.null()) {
                if (const auto verification = final.find("verification")) run.record["verification"] = *verification;
                if (const auto data = final.find("data")) run.record["data"] = *data;
                if (error.empty() && !completed) {
                    error = final.at("message").string();
                    errorCode = final.at("code").string();
                }
            }
            if (run.record.at("verification").at("status") == Json("Pending"))
                run.record["verification"] = Json::object({{"status", "Unknown"}});
            const auto& verification = run.record.at("verification").at("status").string();
            const bool unknown = run.outstanding || run.actionUnknown ||
                (run.possibleEffect && verification != "Passed" && verification != "Failed");
            if (run.outstanding) run.record["actions"].items().push_back(Json::object({
                {"status", "Unknown"}, {"driver", "Worker"}, {"detail", "permission issued; no result received"},
                {"inputReleased", false}}));
            if (!cleaned || run.releaseFailed || unknown || (run.possibleEffect && verification != "Passed"))
                quarantined_ = true;
            run.record["resource"] = quarantined_ ? "Quarantined" : "Available";
            run.record["business"] = verification == "Passed" ? "Verified" : verification == "Failed" ? "Rejected" :
                unknown ? "Unknown" : "NotApplicable";
            run.record["status"] = cancelled ? "Cancelled" : timedOut ? "TimedOut" :
                errorCode == "Disconnected" ? "Interrupted" :
                completed && error.empty() && cleaned && !unknown ? "Succeeded" : "Failed";
            run.record["reason"] = !cleaned ? "Worker resource cleanup could not be confirmed" : error;
            run.record["code"] = !cleaned ? "CleanupFailed" : errorCode;
            run.record["finished"] = utc();
            persist(run);
        } catch (const std::exception& problem) {
            storageBlocked_ = quarantined_ = true;
            run.record["status"] = "Failed";
            run.record["resource"] = "Quarantined";
            run.record["code"] = "Storage";
            run.record["reason"] = problem.what();
        }
        run.targetProcess.reset();
        active_.reset();
    }

    Scope scope_;
    Handle one_;
    WindowRegistry windows_;
    std::wstring directory_;
    bool testing_ = false;
    bool stopping_ = false;
    bool storageBlocked_ = false;
    bool quarantined_ = false;
    std::mutex mutex_;
    std::map<std::string, std::shared_ptr<Run>> formal_;
    std::map<std::string, std::shared_ptr<Run>> probes_;
    std::shared_ptr<Run> active_;
    std::thread execution_;
    std::string lease_;
    std::string leaseTarget_;
    DWORD leaseOwner_ = 0;
    ULONGLONG leaseUntil_ = 0;
};

} // namespace
} // namespace s1

int wmain(int argc, wchar_t** argv) {
    try {
        s1::require(argc == 1 || (argc == 3 && std::wstring_view(argv[1]) == L"--test-state"),
                    "InvalidArgument", "usage: AutomationAgent [--test-state isolated-directory]");
        s1::Agent agent(argc == 3 ? argv[2] : nullptr);
        agent.serve();
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Agent: %s\n", error.what());
        return 1;
    }
}
