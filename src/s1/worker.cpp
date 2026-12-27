#include "schema.hpp"
#include "uia.hpp"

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
    throw Error("Unsupported", "unknown inspection mode");
}

void execute(RunChannel& channel, Automation& uia, const Json& plan, const std::string& fault) {
    validateTask(plan);
    uia.validateVerification(plan);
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
    for (const auto& step : plan.at("steps").items()) {
        std::string permit;
        auto result = uia.runStep(step, [&] {
            const auto response = channel.exchange("intent", Json::object({{"index", index}}));
            permit = textField(response, "permit", 50);
            if (fault == "crash-after") {
                SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
                RaiseFailFastException(nullptr, nullptr, 0);
            }
            if (fault == "block-after") Sleep(INFINITE);
        });
        channel.exchange("step", Json::object({{"index", index}, {"result", result}, {"permit", permit}}));
        const auto& detail = result.at("detail");
        if (const auto code = detail.null() ? nullptr : detail.find("code")) {
            channel.final(Json::object({{"ok", false}, {"code", *code}, {"message", detail.at("message")}}));
            return;
        }
        if (step.at("action").string() == "GetValue" || step.at("action").string() == "ReadProperty")
            require(detail.at("status").string() == "Available", "Unavailable", "requested property is unavailable");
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
        channel.final(Json::object({{"ok", true}, {"verification", Json::object({{"status", "NotRequired"}})}}));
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
