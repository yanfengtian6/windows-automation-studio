#include "schema.hpp"
#include "workflow.hpp"
#include "window.hpp"
#include "journal.hpp"
#include "flow_logic.hpp"
#include "tcp.hpp"
#include "automation_version.h"

#include <algorithm>
#include <deque>
#include <set>
#include <thread>

namespace s1 {
namespace {

using namespace s0;

std::string cause(const std::exception& error) {
    const auto typed = dynamic_cast<const Error*>(&error);
    return typed ? typed->code : "SystemError";
}

struct Run {
    Json record;
    Json context;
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
    ULONGLONG admissionEnd = 0;
    Handle cancellation{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
};

void transition(Run& run, const char* next) {
    const auto current = run.record.at("status").string();
    const std::string_view target(next);
    const bool ending = terminal(target) && !terminal(current);
    require(ending ||
            ((current == "Queued" || current == "WaitingForWindow") && target == "Preparing") ||
            (current == "Queued" && target == "WaitingForWindow") ||
            ((current == "Queued" || current == "WaitingForWindow" || current == "Preparing" || current == "Running")
             && target == "Cancelling") ||
            (current == "Preparing" && target == "Running") ||
            (current == "Running" && target == "Finalizing"),
            "State", "invalid Agent task state transition");
    run.record["status"] = next;
}

class Agent {
public:
    explicit Agent(const wchar_t* testDirectory, int tcpPort, const wchar_t* catalogPath)
        : one_(CreateMutexW(nullptr, FALSE, scope_.mutex().c_str())) {
        const auto existing = GetLastError();
        win(one_ != nullptr, "create desktop ownership mutex");
        require(existing != ERROR_ALREADY_EXISTS, "AgentExists", "another Agent owns this desktop");
        testing_ = testDirectory != nullptr;
        const auto root = userDirectory();
        const auto production = root + L"\\tasks-user-" + scope_.sid + L"-" + scope_.desktop;
        auto stable = std::make_unique<Journal>(production);
        stable->migrate(root, scope_.desktop);
        if (testing_) {
            Journal::requireProductionIdle(production);
            productionGuard_ = std::move(stable);
            journal_ = std::make_unique<Journal>(testDirectory);
        } else journal_ = std::move(stable);
        journal_->recover();
        if (catalogPath) {
            const auto catalog = Json::parse(fileRead(catalogPath));
            version(catalog);
            require(catalog.fields().size() == 2, "InvalidProject", "unexpected catalog fields");
            catalog_ = catalog.at("projects");
            require(!catalog_.fields().empty() && catalog_.fields().size() <= 16, "InvalidProject", "invalid registered project count");
            for (const auto& [id, entry] : catalog_.fields()) {
                require(validId(id) && entry.fields().size() == 2, "InvalidProject", "invalid registered project");
                validateProject(entry.at("project"));
                const auto& enabled = entry.at("flows").items();
                std::set<std::string> approved;
                for (const auto& name : enabled) {
                    const auto& flows = entry.at("project").at("flows").items();
                    require(approved.insert(name.string()).second &&
                            std::any_of(flows.begin(), flows.end(), [&](const Json& flow) { return flow.at("id") == name; }),
                            "InvalidProject", "catalog authorizes an invalid or duplicate workflow");
                }
                require(!enabled.empty(), "InvalidProject", "registered project needs an authorized workflow");
            }
            tcp_ = std::make_unique<LoopbackServer>(tcpPort, [this](const Json& message) { return network(message); });
        }
    }

    ~Agent() {
        if (tcp_) tcp_->stop();
        {
            std::lock_guard guard(mutex_);
            if (active_) SetEvent(active_->cancellation.get());
        }
        if (execution_.joinable()) execution_.join();
    }

    void serve() {
        while (!stopping_) {
            {
                std::lock_guard guard(mutex_);
                refreshLease();
                schedule();
            }
            auto pipe = Pipe::listen(scope_.pipe(), scope_);
            try {
                pipe.accept(deadline(200));
                ULONG session = 0, pid = 0;
                win(GetNamedPipeClientSessionId(pipe.get(), &session) &&
                    GetNamedPipeClientProcessId(pipe.get(), &pid), "pipe client identity");
                Handle client(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
                require(client && session == scope_.session && sameUserAtAllowedIntegrity(client.get(), true),
                        "AccessDenied", "pipe client is outside Agent's user, session or integrity level");
                const auto command = pipe.receive(deadline(800));
                checkPipeClient(pipe.get());
                Json reply;
                try { reply = success(handle(command, pid)); }
                catch (const std::exception& error) { reply = failure(cause(error), error.what()); }
                if (dropSubmitReply_ && (command.at("op") == Json("submit") ||
                        command.at("op") == Json("submit-workflow")) && reply.at("ok").boolean()) {
                    dropSubmitReply_ = false;
                    continue;
                }
                pipe.send(reply, deadline(800));
            } catch (const std::exception&) {
                // Timeout, malformed request or disconnect only closes this client connection.
            }
        }
    }

private:
    void persist(const Run& run) {
        if (!run.formal) return;
        try { journal_->persist(run.record); }
        catch (...) {
            storageBlocked_ = true;
            throw Error("Storage", "task snapshot could not be written");
        }
    }

    bool quarantined() const { return storageBlocked_ || journal_->quarantined(); }

    Json durableTask(const std::string& id) {
        require(validId(id), "InvalidField", "invalid task identifier");
        try { return journal_->find(id); }
        catch (...) {
            storageBlocked_ = true;
            throw Error("Storage", "persisted task could not be read or validated");
        }
    }

    Json releaseIsolation(const Json& args) {
        require(!active_ && lease_.empty() && !storageBlocked_, "Busy", "desktop is occupied or storage needs review");
        require(args.at("inputConfirmed").boolean(), "ConfirmationRequired", "confirm that input is safe");
        require(args.find("targetConfirmed") && args.at("targetConfirmed").boolean(), "ConfirmationRequired",
                "operator must explicitly confirm external target safety");
        auto evidence = Json::object({{"operatorSid", utf8(scope_.sid)}, {"reason", textField(args, "reason", 512)},
            {"inputConfirmed", true}, {"externalTargetReviewed", true}});
        if (const auto proof = args.find("probe")) {
            const auto found = probes_.find(proof->string());
            require(found != probes_.end() && found->second->record.at("status") == Json("Succeeded") &&
                    found->second->record.at("request").at("plan").at("mode") == Json("review"),
                    "ConfirmationRequired", "no successful Agent readback was supplied");
            const auto& record = found->second->record;
            const auto& observation = record.at("data");
            require(observationValue(observation) && GetTickCount64() -
                    static_cast<ULONGLONG>(observation.at("sampleTick").number()) <= (testing_ ? 1300u : 60000u),
                    "ConfirmationRequired", "readback is unavailable or expired");
            const auto target = Target::fromJson(record.at("targetSnapshot"));
            checkTarget(target, false);
            for (const auto& hold : journal_->isolation().at("holds").items())
                require(hasField(hold, "targetSnapshot") && hold.at("targetSnapshot").at("pid").number() == target.pid &&
                        hold.at("targetSnapshot").at("created").number() == target.created &&
                        hold.at("targetSnapshot").at("hwnd") == record.at("targetSnapshot").at("hwnd"),
                        "ConfirmationRequired", "readback belongs to a different target instance");
            evidence["readback"] = observation;
            evidence["probe"] = *proof;
        }
        return journal_->release(evidence);
    }

    void refreshLease() {
        if (!lease_.empty() && GetTickCount64() >= leaseUntil_) lease_.clear();
    }

    bool authorized(const Json& record) const {
        const auto request = record.find("request");
        if (!request || !request->find("project") || !request->find("flow")) return false;
        for (const auto& [id, entry] : catalog_.fields()) {
            const auto& allowed = entry.at("flows").items();
            if (entry.at("project") == request->at("project") &&
                std::find(allowed.begin(), allowed.end(), request->at("flow")) != allowed.end()) return true;
        }
        return false;
    }

    Json network(const Json& message) {
        version(message);
        require(message.fields().size() == 3, "Protocol", "unexpected TCP request fields");
        const auto op = textField(message, "op", 24);
        const auto& args = message.at("args");
        if (op == "Ping" || op == "GetVersion") {
            require(args.fields().empty(), "Protocol", "unexpected TCP arguments");
            return handle(request(op == "Ping" ? "ping" : "version"), 0, true);
        }
        if (op == "ListTasks") {
            require(args.fields().size() == 2, "Protocol", "unexpected TCP history arguments");
            return handle(request("history", args), 0, true);
        }
        if (op == "SubmitTask") {
            require(args.fields().size() == 4, "Protocol", "unexpected TCP submit arguments");
            const auto name = textField(args, "project", 50);
            const auto flow = textField(args, "flow", 50);
            const auto entry = catalog_.find(name);
            require(entry && std::find(entry->at("flows").items().begin(), entry->at("flows").items().end(), Json(flow))
                             != entry->at("flows").items().end(), "AccessDenied", "project or workflow has no TCP authorization");
            return taskSummary(handle(request("submit-workflow", Json::object({
                {"id", args.at("id")}, {"project", entry->at("project")}, {"flow", flow},
                {"inputs", args.at("inputs")}})), 0, true));
        }
        if (op == "QueryTask" || op == "CancelTask" || op == "GetTaskResult") {
            require(args.fields().size() == 1, "Protocol", "unexpected TCP task arguments");
            const auto record = handle(request(op == "CancelTask" ? "cancel" : "status", args), 0, true);
            auto result = taskSummary(record);
            if (const auto progress = record.find("progress")) result["progress"] = *progress;
            if (op == "GetTaskResult") {
                for (const auto* key : {"verification", "outputs", "reason", "cleanupConfirmed", "inputReleased"})
                    if (const auto value = record.find(key)) result[key] = *value;
                if (const auto groups = record.find("groupEvidence"))
                    for (const auto& [name, group] : groups->fields())
                        if (const auto proof = group.find("proof")) result["groupStatus"][name] = proof->at("status");
            }
            return result;
        }
        throw Error("Unsupported", "TCP operation is not allowed");
    }

    Json handle(const Json& message, DWORD caller, bool remote = false) {
        require(message.fields().size() == 3, "Protocol", "unexpected request envelope fields");
        const auto op = textField(message, "op", 32);
        const auto& args = message.at("args");
        if (op == "windows") return windows_.list();
        std::lock_guard guard(mutex_);
        refreshLease();
        if (op == "tcp-ticket") {
            require(!remote && caller && tcp_ && args.fields().empty(), "AccessDenied", "loopback entrance is disabled");
            return tcp_->ticket();
        }
        if (op == "version") return Json::object({{"version", AUTOMATION_VERSION}, {"protocol", 1}, {"projectSchema", 2}});
        if (op == "validate-workflow") {
            require(args.fields().size() == 3, "InvalidProject", "unexpected validation fields");
            const auto plan = compileWorkflow(args.at("project"), textField(args, "flow", 50), args.at("inputs"));
            return Json::object({{"valid", true}, {"steps", static_cast<int>(plan.at("steps").items().size())},
                {"flowVersion", plan.at("flowVersion")}});
        }
        if (op == "ping")
            return Json::object({{"status", active_ ? active_->record.at("status") : Json("Idle")},
                {"busy", active_ != nullptr}, {"waiting", static_cast<int>(waiting_.size())},
                {"quarantined", quarantined()}, {"desktop", utf8(scope_.desktop)}, {"tcp", tcp_ != nullptr}});
        if (op == "isolation") return journal_->isolationStatus();
        if (op == "history") {
            if (remote) return history(args, [this](const Json& record) { return authorized(record); });
            return history(args);
        }
        if (op == "release-isolation") return releaseIsolation(args);
        if (op == "test-drop-next-submit") {
            require(testing_ && !active_ && !quarantined(), "AccessDenied", "test fault is unavailable");
            dropSubmitReply_ = true;
            return Json::object();
        }
        if (op == "status" || op == "cancel") {
            auto run = lookup(textField(args, "id", 50));
            require(!remote || authorized(run->record), "AccessDenied", "task has no TCP authorization");
            if (op == "status") return run->record;
            const auto queued = std::find(waiting_.begin(), waiting_.end(), run);
            if (queued != waiting_.end()) {
                finishWaiting(*run, "Cancelled", "Cancelled", "request cancelled before dispatch");
                waiting_.erase(queued);
            } else if (run == active_ && !run->finalizing && run->record.at("status") != Json("Cancelling")) {
                SetEvent(run->cancellation.get());
                transition(*run, "Cancelling");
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
            require(!active_ && waiting_.empty() && lease_.empty(), "Busy", "desktop is reserved");
            require(!quarantined(), "Quarantined", "desktop requires resource review");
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
        if (op == "submit-workflow" || op == "check-workflow") return workflow(args, op == "submit-workflow", caller);
        throw Error("Unsupported", "unknown Agent request");
    }

    std::shared_ptr<Run> lookup(const std::string& id) {
        if (active_ && active_->record.at("id") == Json(id)) return active_;
        if (uncommitted_ && uncommitted_->record.at("id") == Json(id)) return uncommitted_;
        for (const auto& queued : waiting_)
            if (queued->record.at("id") == Json(id)) return queued;
        if (const auto it = probes_.find(id); it != probes_.end()) return it->second;
        auto record = durableTask(id);
        if (!record.null()) {
            auto archived = std::make_shared<Run>();
            archived->record = std::move(record);
            return archived;
        }
        throw Error("NotFound", "unknown task or inspection");
    }

    Json history(const Json& args, const std::function<bool(const Json&)>& allow = {}) {
        const auto limit = intField(args, "limit", 1, 20);
        const auto cursor = textField(args, "cursor", 128, true);
        auto live = Json::array();
        if (active_ && active_->formal && (!allow || allow(active_->record))) live.items().push_back(taskSummary(active_->record));
        for (const auto& run : waiting_)
            if (!allow || allow(run->record)) live.items().push_back(taskSummary(run->record));
        Json page;
        try { page = journal_->history(cursor, limit, allow); }
        catch (const Error& error) {
            if (error.code == "InvalidField") throw;
            storageBlocked_ = true;
            throw Error("Storage", "persisted history could not be read or validated");
        } catch (...) {
            storageBlocked_ = true;
            throw Error("Storage", "persisted history could not be read");
        }
        page["live"] = std::move(live);
        return page;
    }

    std::string workflowTarget(const Json& definition) {
        const auto image = wide(definition.at("image").string());
        const auto klass = definition.at("class").string();
        const auto caption = definition.find("titleContains");
        std::string match;
        const auto rows = windows_.list();
        require(rows.items().size() < 100, "Ambiguous", "window search exceeded its safe enumeration limit");
        for (const auto& row : rows.items()) {
            if (_wcsicmp(wide(row.at("process").string()).c_str(), image.c_str()) != 0 ||
                row.at("class") != Json(klass) || (caption && row.at("title").string().find(caption->string()) == std::string::npos))
                continue;
            require(match.empty(), "Ambiguous", "multiple windows match the project target");
            match = row.at("id").string();
        }
        return match;
    }

    Json workflow(const Json& args, bool formal, DWORD caller) {
        for (const auto& field : args.fields())
            require(field.first == "project" || field.first == "flow" || field.first == "inputs" ||
                    (formal ? field.first == "id" : field.first == "step" || field.first == "stepId"),
                    "InvalidProject", "unexpected workflow request field");
        if (formal) {
            const auto id = textField(args, "id", 50);
            require(validId(id), "InvalidField", "invalid request identifier");
            auto previous = durableTask(id);
            if (!previous.null()) {
                require(previous.at("request") == args, "Conflict", "request identifier reused with different content");
                return previous;
            }
        }
        auto plan = compileWorkflow(args.at("project"), textField(args, "flow", 50), args.at("inputs"));
        require(lease_.empty() && (formal || (!active_ && waiting_.empty())), "Busy", "desktop is reserved");
        require(!storageBlocked_ && !quarantined(), "Quarantined", "desktop requires resource review");
        auto target = workflowTarget(plan.at("targetSpec"));
        if (!formal) {
            require(!target.empty(), "NoTarget", "project target is not open");
            const auto& steps = plan.at("steps").items();
            auto match = steps.end();
            if (const auto id = args.find("stepId")) {
                require(!args.find("step") && validId(id->string()), "InvalidProject", "invalid selected step identifier");
                match = std::find_if(steps.begin(), steps.end(), [&](const Json& step) { return step.at("stepId") == *id; });
            } else {
                const auto index = static_cast<size_t>(intField(args, "step", 0, maxWorkflowSteps - 1));
                if (index < steps.size()) match = steps.begin() + index;
            }
            require(match != steps.end(), "InvalidProject", "step does not exist");
            return start(Json::object({{"plan", Json::object({{"target", target}, {"mode", "workflow-check"},
                {"step", *match}})}}), false, caller);
        }
        require(!target.empty() || plan.at("waitWindowMs").number() > 0, "NoTarget", "project target is not open");
        plan["target"] = target;
        return start(Json::object({{"id", args.at("id")}, {"plan", plan}}), true, caller, &args);
    }

    void bindTarget(Run& run, const std::string& targetId) {
        run.target = windows_.resolve(targetId);
        if (testing_) require(_wcsicmp(run.target.image.c_str(), platform::sibling(L"AutomationMockTarget.exe").c_str()) == 0,
                              "AccessDenied", "isolated test Agent may only automate its mock target");
        run.targetProcess.reset(OpenProcess(SYNCHRONIZE, FALSE, run.target.pid));
        require(run.targetProcess && WaitForSingleObject(run.targetProcess.get(), 0) == WAIT_TIMEOUT,
                "WindowStale", "target exited before task acceptance");
    }

    const Json& planOf(const Run& run) const {
        const auto compiled = run.record.find("workflowPlan");
        return compiled ? *compiled : run.record.at("request").at("plan");
    }

    Json start(const Json& args, bool formal, DWORD caller, const Json* workflowRequest = nullptr) {
        for (const auto& field : args.fields()) {
            require(field.first == "plan" || (formal ? field.first == "id" || field.first == "testFault"
                                                    : field.first == "lease"), "Protocol", "unexpected task request field");
        }
        const auto& snapshot = args.at("plan");
        const auto id = formal ? textField(args, "id", 50) : utf8(uniqueName());
        require(validId(id), "InvalidField", "invalid request identifier");
        if (formal && !workflowRequest) {
            auto previous = durableTask(id);
            if (!previous.null()) {
                require(previous.at("request") == args, "Conflict", "request identifier reused with different content");
                return previous;
            }
            validateTask(snapshot);
        }
        if (formal) require(waiting_.size() < 16, "QueueFull", "desktop queue accepts at most 16 waiting tasks");
        else require(!active_ && (waiting_.empty() || quarantined()), "Busy", "desktop already has work");
        require(!storageBlocked_ && (!quarantined() || !formal), "Quarantined", "desktop requires resource review");
        const auto targetId = textField(snapshot, "target", 48, workflowRequest != nullptr);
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
        if (!targetId.empty()) bindTarget(*run, targetId);
        run->formal = formal;
        run->end = deadline(formal ? static_cast<DWORD>(intField(snapshot, "timeoutMs", 500,
            workflowRequest ? maxWorkflowMs : 15000)) : 3500);
        if (hasField(args, "testFault")) {
            require(testing_ && _wcsicmp(run->target.image.c_str(), platform::sibling(L"AutomationMockTarget.exe").c_str()) == 0,
                    "AccessDenied", "fault injection requires an isolated test Agent and the S0 fixture");
            run->fault = textField(args, "testFault", 32);
            require(run->fault == "block-before" || run->fault == "crash-after" || run->fault == "block-after"
                    || run->fault == "cleanup-failure", "InvalidField", "unknown fixture fault");
        }
        const auto executionId = utf8(uniqueName());
        run->record = Json::object({{"v", 1}, {"id", id}, {"execution", executionId},
            {"taskId", id}, {"requestId", id}, {"executionId", executionId},
            {"request", workflowRequest ? *workflowRequest : args},
            {"targetSnapshot", targetId.empty() ? Json{} : run->target.toJson()}, {"received", utc()},
            {"status", "Queued"}, {"resource", formal ? "Available" : "Occupied"},
            {"business", "NotApplicable"}, {"actions", Json::array()}, {"intents", Json::array()},
            {"verification", Json::object({{"status", hasField(snapshot, "verify") ? "Pending" : "NotRequired"}})}});
        if (workflowRequest) {
            run->context = initialWorkflowContext(snapshot);
            run->record["workflowPlan"] = snapshot;
            run->record["projectVersion"] = workflowRequest->at("project").at("version");
            run->record["projectSchemaVersion"] = workflowRequest->at("project").at("v");
            run->record["flowVersion"] = snapshot.at("flowVersion");
            run->record["flowId"] = workflowRequest->at("flow");
            run->record["outputs"] = Json::object();
            if (snapshot.find("groups")) run->record["groupEvidence"] = Json::object();
        }
        persist(*run);
        if (formal) {
            run->admissionEnd = deadline(60000);
            waiting_.push_back(run);
            return run->record;
        }
        if (probes_.size() >= 100) probes_.clear();
        probes_.emplace(id, run);
        try { launch(run); } catch (...) { probes_.erase(id); throw; }
        return run->record;
    }

    void finishWaiting(Run& run, const char* state, const std::string& code, const std::string& reason) {
        transition(run, state);
        run.record["resource"] = "Available";
        run.record["business"] = "NotApplicable";
        run.record["verification"] = Json::object({{"status", "NotRequired"}});
        run.record["cleanupConfirmed"] = true;
        run.record["inputReleased"] = true;
        run.record["finished"] = utc();
        run.record["code"] = code;
        run.record["reason"] = reason;
        try {
            persist(run);
            journal_->archive(run.record);
        } catch (...) {
            storageBlocked_ = true;
            throw;
        }
    }

    void schedule() {
        if (storageBlocked_) return;
        while (!waiting_.empty()) {
            const auto run = waiting_.front();
            if (GetTickCount64() >= run->admissionEnd) {
                try { finishWaiting(*run, "TimedOut", "QueueTimeout", "task exceeded its waiting deadline"); }
                catch (...) { return; }
                waiting_.pop_front();
                continue;
            }
            if (active_ || !lease_.empty() || quarantined()) return;
            waiting_.pop_front();
            try {
                const auto& plan = planOf(*run);
                const bool workflow = plan.find("targetSpec") != nullptr;
                run->end = deadline(static_cast<DWORD>(intField(plan, "timeoutMs", 500,
                    workflow ? maxWorkflowMs : 15000)));
                const auto targetId = workflow ? workflowTarget(plan.at("targetSpec")) : plan.at("target").string();
                if (!targetId.empty()) bindTarget(*run, targetId);
                else {
                    require(workflow && plan.at("waitWindowMs").number() > 0, "NoTarget", "target is unavailable at dispatch");
                    run->target = Target{};
                    run->targetProcess.reset();
                }
                if (workflow) run->record["workflowPlan"]["target"] = targetId;
                run->record["targetSnapshot"] = targetId.empty() ? Json{} : run->target.toJson();
                run->record["resource"] = "Occupied";
                run->record["started"] = utc();
                launch(run);
            } catch (const std::exception& error) {
                if (storageBlocked_) return;
                try { finishWaiting(*run, "Failed", cause(error), error.what()); }
                catch (...) { return; }
            }
        }
    }

    void launch(const std::shared_ptr<Run>& run) {
        if (execution_.joinable()) execution_.join();
        active_ = run;
        try { execution_ = std::thread([this, run] { supervise(*run); }); }
        catch (...) {
            active_.reset();
            throw;
        }
    }

    void authorize(Run& run, Pipe& pipe, const Json& args) {
        const auto& plan = planOf(run);
        const auto& steps = plan.at("steps").items();
        const auto index = static_cast<size_t>(intField(args, "index", 0, maxWorkflowSteps - 1));
        require(run.formal && !run.outstanding && index == run.record.at("actions").items().size() && index < steps.size(),
                "Protocol", "unexpected action intent");
        const auto& action = steps.at(index).at("action").string();
        require(workflowEnabled(steps.at(index), run.context), "Protocol", "authorization for a skipped branch");
        require(dispatches(action) && WaitForSingleObject(run.cancellation.get(), 0) == WAIT_TIMEOUT &&
                GetTickCount64() < run.end && !storageBlocked_, "Cancelled", "action permission unavailable");
        if (const auto verification = plan.find("verify")) {
            const auto baseline = run.record.at("verification").find("before");
            require(baseline && ((!requiresTransition(plan) && !changeVerification(*verification)) ||
                    observationValue(*baseline)), "VerificationUnknown", "action requires a trustworthy baseline");
        }
        if (const auto group = actionGroup(plan, static_cast<int>(index))) {
            const auto evidence = run.record.at("groupEvidence").find(group->at("id").string());
            require(evidence && (!group->at("change").boolean() || observationValue(evidence->at("before"))),
                    "VerificationUnknown", "workflow group requires its own prior observation");
        }
        if (const auto groups = plan.find("groups"))
            for (const auto& group : groups->items()) {
                if (group.at("last").number() >= static_cast<int64_t>(index)) break;
                if (!workflowEnabled(steps.at(static_cast<size_t>(group.at("first").number())), run.context)) continue;
                const auto evidence = run.record.at("groupEvidence").find(group.at("id").string());
                require(evidence && evidence->find("proof") && evidence->at("proof").at("status") == Json("Passed"),
                        "VerificationUnknown", "prior action group is not verified");
            }
        windows_.resolve(plan.at("target").string());
        run.outstanding = true;
        const auto permit = utf8(uniqueName());
        run.record["intents"].items().push_back(Json::object({{"index", static_cast<int>(index)},
            {"action", action}, {"permit", permit}, {"granted", utc()},
            {"actionId", run.record.at("execution").string() + "/" + std::to_string(index)}}));
        persist(run);
        pipe.send(success(Json::object({{"permit", permit}})), run.end, run.cancellation.get());
    }

    void acceptStep(Run& run, Pipe& pipe, const Json& args) {
        const auto index = static_cast<size_t>(intField(args, "index", 0, maxWorkflowSteps - 1));
        const auto& plan = planOf(run);
        const auto& steps = plan.at("steps").items();
        require(run.formal && index == run.record.at("actions").items().size() && index < steps.size(),
                "Protocol", "unexpected step result");
        const auto& result = args.at("result");
        const auto skipped = result.find("skipped");
        const auto& step = steps.at(index);
        require((skipped && skipped->boolean()) == !workflowEnabled(step, run.context),
                "Protocol", "Worker skipped the wrong branch");
        const auto& status = result.at("status").string();
        require(status == "Dispatched" || status == "Unknown" || status == "NotDispatched",
                "Protocol", "invalid action result");
        require(status == "NotDispatched" || run.outstanding, "Protocol", "action had no permission");
        const auto& permit = args.at("permit").string();
        require(run.outstanding ? permit == run.record.at("intents").items().back().at("permit").string()
                                : permit.empty(), "Protocol", "step permission mismatch");
        const auto& action = steps[index].at("action").string();
        if (plan.find("controlFlow") && !result.at("detail").null() && observationValue(result.at("detail")) &&
            logicStep(action))
            require(result.at("detail").at("value") == evaluateWorkflowStep(step, run.context).at("value"),
                    "Protocol", "Worker reported an unexpected branch decision");
        run.possibleEffect |= mutates(action) && status != "NotDispatched";
        run.actionUnknown |= status == "Unknown";
        run.releaseFailed |= !result.at("inputReleased").boolean();
        run.outstanding = false;
        run.record["actions"].items().push_back(result);
        if (plan.find("targetSpec"))
            run.record["actions"].items().back()["completion"] = status == "Dispatched" ? "DriverReturned" : status;
        if (plan.find("targetSpec")) updateWorkflowContext(run.context, step, static_cast<int>(index), result.at("detail"));
        if (const auto name = steps[index].find("output")) {
            for (const auto& selected : plan.at("outputs").items()) {
                if (selected != *name) continue;
                if (const auto value = observationValue(result.at("detail")))
                    run.record["outputs"][name->string()] = *value;
            }
        }
        persist(run);
        pipe.send(success(), run.end, run.cancellation.get());
    }

    void groupEvidence(Run& run, Pipe& pipe, const Json& args, bool before) {
        const int index = intField(args, "index", 0, maxWorkflowSteps - 1);
        const auto group = actionGroup(planOf(run), index);
        require(run.formal && group && !run.outstanding &&
                group->at(before ? "first" : "last").number() == index &&
                run.record.at("actions").items().size() == static_cast<size_t>(index + (before ? 0 : 1)),
                "Protocol", "unexpected verification group evidence");
        const auto name = group->at("id").string();
        auto& evidence = run.record["groupEvidence"];
        if (before) {
            require(!evidence.find(name), "Protocol", "duplicate verification group baseline");
            require(args.at("observation").dump().size() <= 900, "Limit", "verification baseline is too large");
            evidence[name] = Json::object({{"before", args.at("observation")}});
        } else {
            const auto& proof = args.at("proof");
            require(proof.dump().size() <= 2200, "Limit", "verification proof is too large");
            const auto& step = run.record.at("actions").items().back();
            require(!evidence.at(name).find("proof") && step.at("status") == Json("Dispatched") &&
                    proof == verificationEvidence(group->at("verify"), evidence.at(name).at("before"),
                        proof.at("after"), group->at("change").boolean()),
                    "Protocol", "invalid verification group proof");
            evidence[name]["proof"] = proof;
        }
        persist(run);
        pipe.send(success(), run.end, run.cancellation.get());
    }

    Json exchangeWorker(Run& run, Pipe& pipe, DWORD pid) {
        Json snapshot, identity;
        {
            std::lock_guard guard(mutex_);
            snapshot = planOf(run);
            identity = run.record.at("execution");
        }
        const auto now = GetTickCount64();
        require(now < run.end, "TimedOut", "execution deadline elapsed before Worker handshake");
        pipe.send(request("start", Json::object({{"target", run.target.toJson()}, {"plan", snapshot},
            {"formal", run.formal}, {"execution", identity}, {"fault", run.fault},
            {"budgetMs", static_cast<int64_t>(run.end - now)},
            {"job", run.record.at("job")}})), run.end, run.cancellation.get());
        auto hello = pipe.receive(run.end, run.cancellation.get(), run.targetProcess.get());
        require(hello.at("op").string() == "hello" && hello.at("args").at("execution") == identity &&
                hello.at("args").at("pid").number() == pid, "Protocol", "Worker handshake did not match its launch");
        {
            std::lock_guard guard(mutex_);
            require(WaitForSingleObject(run.cancellation.get(), 0) == WAIT_TIMEOUT, "Cancelled", "task was cancelled");
            transition(run, "Running");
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
            if (op == "baseline") {
                require(run.formal && hasField(snapshot, "verify") && run.record.at("intents").items().empty() &&
                        run.record.at("actions").items().empty() && !hasField(run.record.at("verification"), "before"),
                        "Protocol", "unexpected baseline event");
                run.record["verification"]["before"] = args.at("observation");
                persist(run);
                pipe.send(success(), run.end, run.cancellation.get());
            } else if (op == "progress") {
                const auto index = static_cast<size_t>(intField(args, "index", 0, maxWorkflowSteps - 1));
                const auto& steps = snapshot.at("steps").items();
                require(run.formal && snapshot.find("targetSpec") && index == run.record.at("actions").items().size()
                        && index < steps.size() && !run.outstanding, "Protocol", "unexpected workflow progress");
                run.record["progress"] = Json::object({{"index", static_cast<int>(index)},
                    {"total", static_cast<int>(steps.size())}, {"step", steps[index].at("stepId")}});
                if (const auto loop = steps[index].find("loopIndex")) run.record["progress"]["loopIndex"] = *loop;
                if (const auto authored = steps[index].find("authoredStep")) run.record["progress"]["authoredStep"] = *authored;
                persist(run);
                pipe.send(success(), run.end, run.cancellation.get());
            } else if (op == "group-before" || op == "group-after") groupEvidence(run, pipe, args, op == "group-before");
            else if (op == "intent") authorize(run, pipe, args);
            else if (op == "step") acceptStep(run, pipe, args);
            else if (op == "final") {
                require(!run.outstanding, "Protocol", "Worker lost the result of a permitted action");
                if (run.formal && args.at("ok").boolean()) {
                    if (const auto groups = snapshot.find("groups"))
                        for (const auto& group : groups->items())
                            require(!workflowEnabled(snapshot.at("steps").items().at(static_cast<size_t>(group.at("first").number())),
                                                     run.context) ||
                                    run.record.at("groupEvidence").at(group.at("id").string()).at("proof").at("status") ==
                                    Json("Passed"), "Protocol", "task completion lacks action group verification");
                    bool skipped = false;
                    if (const auto rule = snapshot.find("verify")) {
                        const auto& proof = args.at("verification");
                        const auto& baseline = run.record.at("verification").at("before");
                        skipped = proof.at("outcome") == Json("AlreadySatisfied");
                        require(!skipped || (skipSatisfied(*rule) && settingsOnly(snapshot) &&
                                run.record.at("intents").items().empty() && run.record.at("actions").items().empty() &&
                                proof.at("after") == baseline), "Protocol", "unapproved idempotent skip");
                        const auto assessed = verificationEvidence(*rule, baseline, proof.at("after"),
                            requiresTransition(snapshot) || changeVerification(*rule), skipped);
                        require(proof == assessed && assessed.at("status") == Json("Passed"),
                                "Protocol", "task completion lacks valid evidence");
                    }
                    require(skipped || run.record.at("actions").items().size() == snapshot.at("steps").items().size(),
                            "Protocol", "task completion lacks action results");
                }
                require(WaitForSingleObject(run.cancellation.get(), 0) == WAIT_TIMEOUT, "Cancelled", "task was cancelled");
                run.finalizing = true;
                transition(run, "Finalizing");
                return args;
            } else throw Error("Protocol", "unknown Worker event");
        }
    }

    void supervise(Run& run) noexcept {
        Json final;
        std::string error, errorCode;
        std::unique_ptr<platform::ManagedProcess> worker;
        try {
            if (!run.target.hwnd) {
                Json definition;
                ULONGLONG waitUntil;
                const auto waitingSince = GetTickCount64();
                {
                    std::lock_guard guard(mutex_);
                    const auto& plan = planOf(run);
                    definition = plan.at("targetSpec");
                    waitUntil = (std::min)(run.end, deadline(static_cast<DWORD>(plan.at("waitWindowMs").number())));
                    transition(run, "WaitingForWindow");
                    run.record["progress"] = Json::object({{"index", 0},
                        {"total", static_cast<int>(plan.at("steps").items().size())},
                        {"step", plan.at("steps").items().front().at("stepId")}});
                    persist(run);
                }
                for (;;) {
                    require(WaitForSingleObject(run.cancellation.get(), 0) == WAIT_TIMEOUT, "Cancelled", "window wait cancelled");
                    const auto targetId = workflowTarget(definition);
                    if (!targetId.empty()) {
                        std::lock_guard guard(mutex_);
                        bindTarget(run, targetId);
                        run.record["targetSnapshot"] = run.target.toJson();
                        run.record["workflowPlan"]["target"] = targetId;
                        run.record["workflowPlan"]["windowWaitElapsedMs"] = static_cast<int64_t>(GetTickCount64() - waitingSince);
                        persist(run);
                        break;
                    }
                    require(GetTickCount64() < waitUntil, "TimedOut", "project target did not appear before its deadline");
                    WaitForSingleObject(run.cancellation.get(), 60);
                }
            }
            bool grantForeground = false;
            {
                std::lock_guard guard(mutex_);
                require(WaitForSingleObject(run.cancellation.get(), 0) == WAIT_TIMEOUT, "Cancelled", "task was cancelled");
                transition(run, "Preparing");
                run.record["job"] = utf8(L"Global\\AutomationStudio.Worker." + uniqueName());
                if (run.formal) {
                    const auto& steps = planOf(run).at("steps").items();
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
                std::vector<HANDLE>{inherited.get()}, false, wide(run.record.at("job").string()).c_str());
            inherited.reset();
            if (grantForeground) AllowSetForegroundWindow(worker->pid());
            {
                std::lock_guard guard(mutex_);
                run.record["workerPid"] = static_cast<int64_t>(worker->pid());
                run.record["workerCreated"] = processCreation(worker->process());
                persist(run);
            }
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
                run.record["verification"]["status"] = "Unknown";
            if (!completed) {
                if (const auto groups = run.record.find("groupEvidence"))
                    for (const auto& [name, evidence] : groups->fields())
                        if (const auto proof = evidence.find("proof"); proof && proof->at("status") != Json("Passed"))
                            run.record["verification"] = *proof;
            }
            const auto& verification = run.record.at("verification").at("status").string();
            const bool unknown = run.outstanding || run.actionUnknown ||
                (run.possibleEffect && verification != "Passed" && verification != "Failed");
            if (run.outstanding) run.record["actions"].items().push_back(Json::object({
                {"status", "Unknown"}, {"driver", "Worker"}, {"detail", "permission issued; no result received"},
                {"inputReleased", false}}));
            const bool unsafe = !cleaned || run.releaseFailed || unknown || (run.possibleEffect && verification != "Passed");
            run.record["resource"] = unsafe || quarantined() ? "Quarantined" : "Available";
            run.record["business"] = verification == "Passed" ? "Verified" : verification == "Failed" ? "Rejected" :
                unknown || verification == "Unknown" ? "Unknown" : "NotApplicable";
            transition(run, cancelled ? "Cancelled" : timedOut ? "TimedOut" :
                errorCode == "Disconnected" ? "Interrupted" :
                completed && error.empty() && cleaned && !unknown ? "Succeeded" : "Failed");
            run.record["reason"] = !cleaned ? "Worker resource cleanup could not be confirmed" : error;
            run.record["code"] = !cleaned ? "CleanupFailed" : errorCode;
            run.record["cleanupConfirmed"] = cleaned;
            run.record["inputReleased"] = !run.releaseFailed && !run.outstanding;
            run.record["finished"] = utc();
            persist(run);
            if (unsafe) journal_->hold(run.record);
            if (run.formal) journal_->archive(run.record);
        } catch (const std::exception& problem) {
            storageBlocked_ = true;
            run.record["status"] = "Failed";
            run.record["resource"] = "Quarantined";
            run.record["code"] = "Storage";
            run.record["reason"] = problem.what();
            uncommitted_ = active_;
        }
        run.targetProcess.reset();
        active_.reset();
    }

    Scope scope_;
    Handle one_;
    WindowRegistry windows_;
    std::unique_ptr<Journal> journal_;
    std::unique_ptr<Journal> productionGuard_;
    bool testing_ = false;
    bool stopping_ = false;
    bool storageBlocked_ = false;
    bool dropSubmitReply_ = false;
    std::mutex mutex_;
    std::map<std::string, std::shared_ptr<Run>> probes_;
    std::shared_ptr<Run> active_;
    std::shared_ptr<Run> uncommitted_;
    std::deque<std::shared_ptr<Run>> waiting_;
    std::thread execution_;
    Json catalog_ = Json::object();
    std::unique_ptr<LoopbackServer> tcp_;
    std::string lease_;
    std::string leaseTarget_;
    DWORD leaseOwner_ = 0;
    ULONGLONG leaseUntil_ = 0;
};

} // namespace
} // namespace s1

int wmain(int argc, wchar_t** argv) {
    try {
        const wchar_t* testDirectory = nullptr;
        const wchar_t* catalog = nullptr;
        int port = -1;
        for (int i = 1; i < argc; i += 2) {
            s1::require(i + 1 < argc, "InvalidArgument", "Agent option requires a value");
            const std::wstring_view option(argv[i]);
            if (option == L"--test-state" && !testDirectory) testDirectory = argv[i + 1];
            else if (option == L"--catalog" && !catalog) catalog = argv[i + 1];
            else if (option == L"--tcp-port" && port < 0) {
                wchar_t* end = nullptr;
                const auto value = std::wcstol(argv[i + 1], &end, 10);
                s1::require(end != argv[i + 1] && !*end && value >= 0 && value <= 65535, "InvalidArgument", "invalid TCP port");
                port = static_cast<int>(value);
            } else throw s1::Error("InvalidArgument", "unknown or duplicate Agent option");
        }
        s1::require((catalog != nullptr) == (port >= 0), "InvalidArgument", "TCP requires a port and a local project catalog");
        s1::Agent agent(testDirectory, port, catalog);
        agent.serve();
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Agent: %s\n", error.what());
        return 1;
    }
}
