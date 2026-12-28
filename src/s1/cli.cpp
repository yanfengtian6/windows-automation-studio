#include "local.hpp"
#include "schema.hpp"
#include "tcp.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <fcntl.h>
#include <io.h>
#include <thread>


namespace s1 {
namespace {

const auto helpText =
    "AutomationCLI [--tcp] version|status|query ID|cancel ID|history [CURSOR [LIMIT]]\n"
    "AutomationCLI validate PROJECT FLOW [INPUTS]\n"
    "AutomationCLI [--tcp] submit PROJECT FLOW INPUTS ID [--wait MS]\n"
    "AutomationCLI isolation\n"
    "PROJECT is a local JSON file or a registered project ID with --tcp. INPUTS may be a JSON file or - for stdin.\n"
    "Exit codes: 0 accepted/success, 1 transport, 2 usage, 3 rejected, 4 client wait elapsed, 5 task failed.";

Json readJson(const wchar_t* path) {
    auto text = std::string();
    if (std::wstring_view(path) == L"-") {
        _setmode(_fileno(stdin), _O_BINARY);
        std::array<char, 4096> buffer{};
        while (const auto count = std::fread(buffer.data(), 1, buffer.size(), stdin)) {
            require(text.size() + count <= maxDocument, "Usage", "stdin JSON exceeds size limit");
            text.append(buffer.data(), count);
        }
        require(!std::ferror(stdin), "Usage", "cannot read stdin JSON");
    } else text = fileRead(path);
    if (text.compare(0, 3, "\xEF\xBB\xBF") == 0) text.erase(0, 3);
    return Json::parse(text);
}

int parseNumber(const wchar_t* argument, int min, int max) {
    const auto text = utf8(argument);
    int value = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    require(parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() && value >= min && value <= max,
            "Usage", "numeric argument is outside its permitted range");
    return value;
}

void output(const Json& response) {
    const auto text = response.dump();
    std::fwrite(text.data(), 1, text.size(), stdout);
    std::fputc('\n', stdout);
}

Json invoke(const Scope& scope, bool tcp, const char* local, const char* remote,
            Json args = Json::object(), DWORD timeout = 3200) {
    if (tcp) {
        require(remote != nullptr, "Usage", "this command is only available through local IPC");
        return callLoopback(scope, request(remote, std::move(args)), timeout);
    }
    return call(scope, request(local, std::move(args)), timeout);
}

int run(int argc, wchar_t** argv, std::string& id) {
    bool tcp = false;
    if (argc && std::wstring_view(argv[0]) == L"--tcp") {
        tcp = true;
        ++argv;
        --argc;
    }
    const auto command = argc ? std::wstring_view(argv[0]) : L"--help";
    if (command == L"--help" || command == L"help") {
        output(success(Json::object({{"help", helpText}})));
        return 0;
    }
    const Scope scope;
    Json result;
    if (command == L"version" || command == L"status" || command == L"isolation") {
        require(argc == 1, "Usage", helpText);
        if (command == L"version") result = invoke(scope, tcp, "version", "GetVersion");
        else if (command == L"status") result = invoke(scope, tcp, "ping", "Ping");
        else result = invoke(scope, tcp, "isolation", nullptr);
    } else if (command == L"query" || command == L"cancel") {
        require(argc == 2 && validId(utf8(argv[1])), "Usage", "task identifier required");
        id = utf8(argv[1]);
        result = command == L"query" ? invoke(scope, tcp, "status", "QueryTask", Json::object({{"id", id}})) :
            invoke(scope, tcp, "cancel", "CancelTask", Json::object({{"id", id}}));
    } else if (command == L"history") {
        require(argc <= 3, "Usage", helpText);
        result = invoke(scope, tcp, "history", "ListTasks", Json::object({
            {"cursor", argc >= 2 ? utf8(argv[1]) : ""},
            {"limit", argc == 3 ? parseNumber(argv[2], 1, 20) : 10}}));
    } else if (command == L"validate") {
        require(!tcp && (argc == 3 || argc == 4), "Usage", helpText);
        result = invoke(scope, false, "validate-workflow", nullptr, Json::object({
            {"project", readJson(argv[1])}, {"flow", utf8(argv[2])},
            {"inputs", argc == 4 ? readJson(argv[3]) : Json::object()}}));
    } else if (command == L"submit") {
        require(argc == 5 || (argc == 7 && std::wstring_view(argv[5]) == L"--wait"), "Usage", helpText);
        id = utf8(argv[4]);
        require(validId(id), "Usage", "use a stable request identifier");
        const auto budget = argc == 7 ? parseNumber(argv[6], 1, 300000) : 0;
        result = invoke(scope, tcp, "submit-workflow", "SubmitTask", Json::object({
            {"id", id}, {"project", tcp ? Json(utf8(argv[1])) : readJson(argv[1])},
            {"flow", utf8(argv[2])}, {"inputs", readJson(argv[3])}}));
        if (budget) {
            using Clock = std::chrono::steady_clock;
            using Milliseconds = std::chrono::milliseconds;
            const auto end = Clock::now() + Milliseconds(budget);
            while (!terminal(result.at("status").string())) {
                const auto now = Clock::now();
                if (now >= end) {
                    auto reply = failure("ClientWaitTimedOut", "client wait elapsed; query the original task ID");
                    reply["id"] = id;
                    reply["lastStatus"] = result.at("status");
                    output(reply);
                    return 4;
                }
                std::this_thread::sleep_until((std::min)(end, now + Milliseconds(45)));
                const auto remaining = std::chrono::duration_cast<Milliseconds>(end - Clock::now());
                if (remaining.count() < 1) continue;
                const auto requestBudget = (std::min)(remaining, Milliseconds(3200));
                try {
                    result = invoke(scope, tcp, "status", "GetTaskResult", Json::object({{"id", id}}),
                                    static_cast<DWORD>(requestBudget.count()));
                } catch (const Error& error) {
                    if ((error.code != "TimedOut" && error.code != "AgentUnavailable") || requestBudget < remaining) throw;
                    std::this_thread::sleep_until(end);
                }
            }
            output(success(result));
            return result.at("status") == Json("Succeeded") ? 0 : 5;
        }
    } else throw Error("Usage", helpText);
    output(success(result));
    return 0;
}

} // namespace
} // namespace s1

int wmain(int argc, wchar_t** argv) {
    std::string id;
    try { return s1::run(argc - 1, argv + 1, id); }
    catch (const std::exception& error) {
        const auto typed = dynamic_cast<const s1::Error*>(&error);
        const auto code = typed ? typed->code : "ClientError";
        auto reply = s1::failure(code, error.what());
        if (!id.empty()) reply["id"] = id;
        s1::output(reply);
        if (dynamic_cast<const s1::Rejected*>(&error)) return 3;
        return code == "Usage" || code == "InvalidJson" ? 2 : 1;
    }
}
