#include "schema.hpp"
#include "uia.hpp"
#include "workflow.hpp"
#include "flow_logic.hpp"

#include <thread>

namespace s1 {
namespace {

using namespace s0;

class Mta {
public:
    Mta() { com(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "initialize Worker MTA"); }
    ~Mta() { CoUninitialize(); }
    Mta(const Mta&) = delete;
    Mta& operator=(const Mta&) = delete;
};

class RunChannel {
public:
    explicit RunChannel(Pipe& channel) : channel_(channel), end_(deadline(16000)) {
        auto started = channel_.receive(end_);
        require(started.at("op").string() == "start", "Protocol", "Worker requires an Agent start handshake");
        start_ = started.at("args");
        end_ = deadline(static_cast<DWORD>(intField(start_, "budgetMs", 1, maxWorkflowMs)));
        execution_ = textField(start_, "execution", 50);
        {
            const auto name = wide(textField(start_, "job", 144));
            const Handle job(OpenJobObjectW(JOB_OBJECT_QUERY, FALSE, name.c_str()));
            BOOL member = FALSE;
            require(job && IsProcessInJob(GetCurrentProcess(), job.get(), &member) && member,
                    "AccessDenied", "Worker is outside the Agent job for this execution");
        }
        exchange("hello", Json::object({{"pid", static_cast<int64_t>(GetCurrentProcessId())}}));
    }

    const Json& settings() const { return start_; }
    ULONGLONG ends() const { return end_; }
    Json exchange(const char* operation, Json arguments) {
        arguments["execution"] = execution_;
        channel_.send(request(operation, std::move(arguments)), end_);
        auto reply = channel_.receive(end_);
        require(reply.at("ok").boolean(), "Denied", "Agent rejected the Worker event");
        return reply.at("data");
    }

    void final(Json result) {
        result["execution"] = execution_;
        channel_.send(request("final", std::move(result)), end_);
    }

private:
    Pipe& channel_;
    ULONGLONG end_;
    Json start_;
    std::string execution_;
};

Json inspect(Automation& uia, const Json& plan) {
    const auto mode = textField(plan, "mode", 24);
    if (mode == "tree") return uia.children(plan.at("route"), intField(plan, "offset", 0, 512));
    if (mode == "search") return uia.find(textField(plan, "term", 128));
    if (mode == "pick") return uia.pick();
    if (mode == "locate") return uia.inspect(plan.at("rule"));
    if (mode == "ref") return uia.inspectRef(plan.at("route"));
    if (mode == "review") return uia.observe(plan);
    if (mode == "workflow-check") return uia.checkStep(plan.at("step"));
    throw Error("Unsupported", "unknown inspection mode");
}

Json readOnly(Json detail) {
    return Json::object({{"status", "NotDispatched"}, {"driver", "Observation"},
                         {"detail", std::move(detail)}, {"inputReleased", true}});
}

Json workflowObservation(Automation& uia, const Json& step, ULONGLONG ends) {
    const auto action = step.at("action").string();
    if (windowStep(action)) return readOnly(uia.windowObservation());
    if (action == "FindElement" || action == "WaitElement") {
        const auto until = action == "FindElement" ? GetTickCount64()
            : (std::min)(ends, deadline(static_cast<DWORD>(step.at("waitMs").number())));
        for (;;) {
            try {
                uia.inspect(step.at("rule"));
                return readOnly(Json::object({{"status", "Available"}, {"value", true}}));
            } catch (const Error& problem) {
                if (problem.code != "NoMatch" || action == "FindElement") throw;
                require(GetTickCount64() < until, "WaitTimeout", "workflow element did not appear");
                Sleep(50);
            }
        }
    }
    const auto& condition = step.at("condition");
    const bool changed = changeVerification(condition);
    const auto baseline = step.find("baseline");
    const auto before = changed ? (baseline ? *baseline : uia.observe(condition)) : Json{};
    if (changed) require(observationValue(before), "VerificationUnknown", "wait requires a trustworthy baseline");
    const auto proof = uia.verify(condition, before, changed);
    if (proof.at("status") != Json("Passed")) {
        return readOnly(Json::object({{"code", proof.at("status") == Json("Failed") ? "VerificationFailed" : "VerificationUnknown"},
            {"message", "workflow step did not verify the requested state"}, {"verification", proof}}));
    }
    auto result = proof.at("after");
    result["evidence"] = proof;
    return readOnly(std::move(result));
}

Json boundedResult(Json result) {
    auto detail = result.at("detail");
    const auto value = detail.null() ? nullptr : observationValue(detail);
    if (detail.dump().size() > 2500 || (value && value->dump().size() > 1024))
        result["detail"] = Json::object({{"status", "Error"}, {"code", "OutputLimit"},
                                       {"message", "observation exceeded the workflow result limit"}});
    return result;
}

void execute(RunChannel& channel, Automation& uia, const Json& plan, const std::string& fault) {
    const bool workflow = hasField(plan, "targetSpec");
    if (!workflow) {
        validateTask(plan);
        uia.validateVerification(plan);
    }
    const auto rule = plan.find("verify");
    Json before;
    const bool needsChange = rule && (requiresTransition(plan) || changeVerification(*rule));
    if (rule) {
        before = uia.observe(*rule);
        channel.exchange("baseline", Json::object({{"observation", before}}));
        if (skipSatisfied(*rule) && compareObservation(*rule, before) == Match::Yes) {
            channel.final(Json::object({{"ok", true},
                {"verification", verificationEvidence(*rule, before, before, false, true)}}));
            return;
        }
        if (needsChange && !observationValue(before)) {
            channel.final(Json::object({{"ok", false}, {"code", "VerificationUnknown"},
                {"message", "no trustworthy state before this action"},
                {"verification", verificationEvidence(*rule, before, Json{}, true)}}));
            return;
        }
    }
    int index = 0;
    auto context = initialWorkflowContext(plan);
    Json groupBefore;
    bool verifiedGroup = false;
    for (const auto& compiled : plan.at("steps").items()) {
        const auto started = GetTickCount64();
        if (workflow) channel.exchange("progress", Json::object({{"index", index}}));
        if (!workflowEnabled(compiled, context)) {
            auto skipped = readOnly(Json{});
            skipped["skipped"] = true;
            skipped["stepId"] = compiled.at("stepId");
            channel.exchange("step", Json::object({{"index", index}, {"result", skipped}, {"permit", ""}}));
            ++index;
            continue;
        }
        const auto group = actionGroup(plan, index);
        if (group && group->at("first").number() == index) {
            groupBefore = uia.observe(group->at("verify"));
            channel.exchange("group-before", Json::object({{"index", index}, {"observation", groupBefore}}));
            require(observationValue(groupBefore) || !group->at("change").boolean(),
                    "VerificationUnknown", "action group has no trustworthy baseline");
        }
        std::string permit;
        const auto authorize = [&] {
            const auto response = channel.exchange("intent", Json::object({{"index", index}}));
            permit = textField(response, "permit", 50);
            if (fault == "crash-after") {
                SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
                RaiseFailFastException(nullptr, nullptr, 0);
            }
            if (fault == "block-after") Sleep(INFINITE);
        };
        const auto action = compiled.at("action").string();
        Json result;
        int attempts = 0;
        const auto limit = compiled.find("retries");
        do {
            ++attempts;
            try {
                const auto step = workflow ? resolveWorkflowStep(compiled, context) : compiled;
                if (workflow && rule) uia.requireIndependent(*rule, step);
                if (group) uia.requireIndependent(group->at("verify"), step);
                if (logicStep(action)) result = readOnly(evaluateWorkflowStep(step, context));
                else result = workflow && (windowStep(action) || observationStep(action))
                    ? workflowObservation(uia, step, channel.ends()) : uia.runStep(step, authorize);
            } catch (const Error& problem) {
                require(permit.empty(), "Protocol", "step did not report its granted action");
                result = readOnly(Json::object({{"code", problem.code}, {"message", problem.what()}}));
            }
            if (!limit || attempts > limit->number() || permit.size() || GetTickCount64() >= channel.ends()) break;
            const auto& detail = result.at("detail");
            const auto code = detail.null() ? nullptr : detail.find("code");
            if ((code && *code != Json("NoMatch") && *code != Json("Unavailable")) ||
                (!code && (detail.null() || !hasField(detail, "status") || observationValue(detail)))) break;
            Sleep(50);
        } while (true);
        if (workflow) {
            result = boundedResult(std::move(result));
            result["stepId"] = compiled.at("stepId");
            if (const auto loop = compiled.find("loopIndex")) result["loopIndex"] = *loop;
            if (const auto authored = compiled.find("authoredStep")) result["authoredStep"] = *authored;
            const auto windowWait = action == "WaitWindow" ? plan.find("windowWaitElapsedMs") : nullptr;
            result["durationMs"] = static_cast<int64_t>(GetTickCount64() - started) +
                (windowWait ? windowWait->number() : 0);
            result["attempts"] = attempts;
            if (const auto key = compiled.find("output")) {
                auto detail = result.at("detail");
                if (observationValue(detail)) {
                    const auto saved = detail.find("sampleTick");
                    const auto tick = saved ? saved->number() : static_cast<int64_t>(GetTickCount64());
                    result["detail"]["sampleTick"] = tick;
                }
            }
            updateWorkflowContext(context, compiled, index, result.at("detail"));
        }
        channel.exchange("step", Json::object({{"index", index}, {"result", result}, {"permit", permit}}));
        const auto& detail = result.at("detail");
        if (const auto code = detail.null() ? nullptr : detail.find("code")) {
            channel.final(Json::object({{"ok", false}, {"code", *code}, {"message", detail.at("message")}}));
            return;
        }
        if (action == "GetValue" || action == "ReadProperty")
            require(detail.at("status").string() == "Available", "Unavailable", "requested property is unavailable");
        if (group && group->at("last").number() == index) {
            const auto proof = uia.verify(group->at("verify"), groupBefore, group->at("change").boolean());
            channel.exchange("group-after", Json::object({{"index", index}, {"proof", proof}}));
            require(proof.at("status") == Json("Passed"),
                    proof.at("status") == Json("Failed") ? "VerificationFailed" : "VerificationUnknown",
                    "critical action group did not verify");
            verifiedGroup = true;
        }
        ++index;
    }
    if (rule) {
        auto result = uia.verify(*rule, before, needsChange);
        const bool passed = result.at("status").string() == "Passed";
        const bool knownFailure = result.at("status") == Json("Failed");
        channel.final(Json::object({{"ok", passed}, {"code", passed ? "" : knownFailure ? "VerificationFailed" : "VerificationUnknown"},
            {"message", passed ? "" : "independent target readback did not verify the expected value"},
            {"verification", std::move(result)}}));
    } else {
        channel.final(Json::object({{"ok", true}, {"verification",
            Json::object({{"status", verifiedGroup ? "Passed" : "NotRequired"}})}}));
    }
}

int worker(Pipe& pipe) {
    RunChannel channel(pipe);
    try {
        Mta apartment;
        const auto& config = channel.settings();
        const auto& plan = config.at("plan");
        const auto fault = textField(config, "fault", 32, true);
        if (fault == "block-before") Sleep(INFINITE);
        Automation uia(Target::fromJson(config.at("target")));
        if (config.at("formal").boolean()) execute(channel, uia, plan, fault);
        else channel.final(Json::object({{"ok", true}, {"data", inspect(uia, plan)}}));
        return 0;
    } catch (const std::exception& error) {
        const auto typed = dynamic_cast<const Error*>(&error);
        channel.final(Json::object({{"ok", false}, {"code", typed ? typed->code : "WorkerError"},
                                    {"message", error.what()}}));
        return 0;
    }
}

} // namespace
} // namespace s1

int wmain(int argc, wchar_t** argv) {
    try {
        s1::require(argc == 3 && std::wstring_view(argv[1]) == L"--child", "AccessDenied",
                    "Worker must be started by Agent with an inherited private pipe");
        wchar_t* end = nullptr;
        const auto address = std::wcstoull(argv[2], &end, 10);
        s1::require(address != 0 && end != argv[2] && *end == 0 && address == static_cast<UINT_PTR>(address),
                    "InvalidArgument", "invalid inherited pipe handle");
        s1::Pipe channel(s0::Handle(reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(address))));
        s1::require(GetFileType(channel.get()) == FILE_TYPE_PIPE, "AccessDenied", "inherited handle is not a pipe");
        s1::verifyAgentServer(s1::Scope(), channel.get());
        int exit = 1;
        std::thread automation([&] {
            try { exit = s1::worker(channel); }
            catch (const std::exception& error) { std::fprintf(stderr, "Worker: %s\n", error.what()); }
        });
        automation.join();
        return exit;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Worker: %s\n", error.what());
        return 1;
    }
}
