#include "journal.hpp"
#include "schema.hpp"
#include <algorithm>
#include <tlhelp32.h>

namespace s1 {
namespace {
using namespace s0;

struct Search {
    HANDLE handle;
    ~Search() { if (handle != INVALID_HANDLE_VALUE) FindClose(handle); }
};

template<class Visitor>
void visitFiles(const std::wstring& directory, const wchar_t* pattern, Visitor visit) {
    WIN32_FIND_DATAW item{};
    Search search{FindFirstFileW((directory + L"\\" + pattern).c_str(), &item)};
    if (search.handle == INVALID_HANDLE_VALUE) {
        const auto error = GetLastError();
        win(error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND, "enumerate live task snapshots");
        return;
    }
    do {
        require(!(item.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)),
                "Storage", "invalid live task snapshot entry");
        if (!visit(directory + L"\\" + item.cFileName)) return;
    } while (FindNextFileW(search.handle, &item));
    win(GetLastError() == ERROR_NO_MORE_FILES, "finish enumerating live task snapshots");
}

template<class Visitor>
void visitLive(const std::wstring& directory, Visitor visit) { visitFiles(directory, L"task-*.json", visit); }

std::string optionalFile(const std::wstring& file) {
    const auto info = GetFileAttributesW(file.c_str());
    if (info == INVALID_FILE_ATTRIBUTES && (GetLastError() == ERROR_PATH_NOT_FOUND ||
                                            GetLastError() == ERROR_FILE_NOT_FOUND)) return {};
    return fileRead(file);
}

bool processGone(const Json& hold) {
    const auto job = hold.find("job");
    if (job && !job->string().empty()) {
        Handle named(OpenJobObjectW(JOB_OBJECT_QUERY, FALSE, wide(job->string()).c_str()));
        if (named) {
            JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info{};
            if (!QueryInformationJobObject(named.get(), JobObjectBasicAccountingInformation, &info,
                                           sizeof(info), nullptr) || info.ActiveProcesses != 0) return false;
        } else if (GetLastError() != ERROR_FILE_NOT_FOUND) return false;
    }
    const auto pid = hold.find("workerPid");
    if (!pid) return job != nullptr || hold.at("cleanup").boolean();
    Handle worker(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, static_cast<DWORD>(pid->number())));
    if (!worker) return GetLastError() == ERROR_INVALID_PARAMETER;
    const auto stamp = hold.find("workerCreated");
    if (stamp && processCreation(worker.get()) != stamp->number()) return true;
    return WaitForSingleObject(worker.get(), 0) == WAIT_OBJECT_0;
}

void requireLegacyAgentsClosed() {
    const auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    win(snapshot != INVALID_HANDLE_VALUE, "list Agent processes before journal migration");
    Handle processes(snapshot);
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    win(Process32FirstW(processes.get(), &entry) != FALSE, "read process list");
    do {
        if (entry.th32ProcessID == GetCurrentProcessId() || _wcsicmp(entry.szExeFile, L"AutomationAgent.exe") != 0) continue;
        const Handle candidate(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, entry.th32ProcessID));
        if (!candidate && GetLastError() == ERROR_INVALID_PARAMETER) continue;
        require(candidate && (WaitForSingleObject(candidate.get(), 0) == WAIT_OBJECT_0 || !sameUser(candidate.get())),
                "Busy", "close other Agent instances before importing legacy journals");
    } while (Process32NextW(processes.get(), &entry));
    win(GetLastError() == ERROR_NO_MORE_FILES, "finish inspecting Agent processes");
}
} // namespace

std::string utc() {
    SYSTEMTIME now{};
    GetSystemTime(&now);
    char value[32]{};
    std::snprintf(value, sizeof(value), "%04u-%02u-%02uT%02u:%02u:%02uZ",
        now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
    return value;
}

int64_t processCreation(HANDLE process) {
    FILETIME creation{}, end{}, kernel{}, user{};
    win(GetProcessTimes(process, &creation, &end, &kernel, &user) != FALSE, "read process creation time");
    return (static_cast<int64_t>(creation.dwHighDateTime) << 32) | creation.dwLowDateTime;
}

Journal::Journal(std::wstring directory) : directory_(std::move(directory)) {
    ensureDirectory(directory_);
    const auto lock = CreateFileW((directory_ + L"\\writer.lock").c_str(), GENERIC_READ | GENERIC_WRITE,
                                 0, nullptr, OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    require(lock != INVALID_HANDLE_VALUE, "AgentExists", "another Agent owns this task journal or it cannot be locked");
    writer_.reset(lock);
    BY_HANDLE_FILE_INFORMATION identity{};
    require(GetFileInformationByHandle(writer_.get(), &identity) &&
            !(identity.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) &&
            identity.nNumberOfLinks == 1, "Storage", "invalid journal lock file");
    ensureDirectory(directory_ + L"\\history");
    ensureDirectory(directory_ + L"\\reviews");
    const auto marker = optionalFile(directory_ + L"\\journal.json");
    const auto guard = optionalFile(directory_ + L"\\isolation.json");
    require(marker.empty() || !guard.empty(), "Storage", "isolation ledger is missing");
    if (!marker.empty()) version(Json::parse(marker));
    isolation_ = guard.empty() ? Json::object({{"v", 1}, {"holds", Json::array()}}) : Json::parse(guard);
    version(isolation_);
    isolation_.at("holds").items();
    if (guard.empty()) storeIsolation(isolation_);
    if (marker.empty()) writeAtomic(directory_ + L"\\journal.json", Json::object({{"v", 1}}).dump());
}

void Journal::migrate(const std::wstring& root, const std::wstring& desktop) {
    WIN32_FIND_DATAW item{};
    Search search{FindFirstFileW((root + L"\\tasks-*-" + desktop).c_str(), &item)};
    if (search.handle == INVALID_HANDLE_VALUE) {
        win(GetLastError() == ERROR_FILE_NOT_FOUND, "enumerate prior session journals");
        return;
    }
    const auto suffix = L"-" + desktop;
    do {
        const std::wstring name = item.cFileName;
        if (name.size() <= 6 + suffix.size() || name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0) continue;
        const auto formerSession = name.substr(6, name.size() - 6 - suffix.size());
        if (formerSession.find_first_not_of(L"0123456789") != std::wstring::npos) continue;
        require((item.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                !(item.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT), "Storage", "invalid legacy journal directory");
        const auto marker = directory_ + L"\\migrated-" + formerSession + L".json";
        if (!optionalFile(marker).empty()) continue;
        requireLegacyAgentsClosed();
        const auto legacy = root + L"\\" + name;
        auto next = isolation_;
        const auto archivedHolds = optionalFile(legacy + L"\\isolation.json");
        require(optionalFile(legacy + L"\\journal.json").empty() || !archivedHolds.empty(),
                "Storage", "legacy isolation evidence is missing");
        if (!archivedHolds.empty()) {
            const auto old = Json::parse(archivedHolds);
            version(old);
            auto& holds = next["holds"].items();
            for (const auto& hold : old.at("holds").items()) {
                const auto it = std::find_if(holds.begin(), holds.end(), [&](const Json& current) {
                    return current.at("execution") == hold.at("execution");
                });
                require(it == holds.end() || *it == hold, "Storage", "conflicting legacy isolation evidence");
                if (it == holds.end()) holds.push_back(hold);
            }
            require(holds.size() <= 32, "Storage", "too many legacy isolation records for safe migration");
        }
        const auto migrateTasks = [&](bool archived) {
            const auto source = legacy + (archived ? L"\\history" : L"");
            visitLive(source, [&](const std::wstring& path) {
                const auto bytes = fileRead(path);
                const auto record = Json::parse(bytes);
                version(record);
                const auto id = textField(record, "id", 50);
                const auto target = taskPath(id, archived);
                require(path.substr(path.find_last_of(L'\\')) == target.substr(target.find_last_of(L'\\')),
                        "Storage", "legacy task name does not match its identity");
                require(!archived || terminal(record.at("status").string()), "Storage", "nonterminal legacy archive");
                const auto current = find(id);
                require(current.null() || current == record, "Conflict", "duplicate legacy request has different evidence");
                if (current.null()) writeAtomic(target, bytes);
                return true;
            });
        };
        migrateTasks(true);
        migrateTasks(false);
        visitFiles(legacy + L"\\reviews", L"*.json", [&](const std::wstring& path) {
            const auto bytes = fileRead(path);
            const auto audit = Json::parse(bytes);
            const auto id = textField(audit, "id", 50);
            require(validId(id), "Storage", "invalid legacy review identifier");
            const auto target = directory_ + L"\\reviews\\" + wide(id) + L".json";
            const auto existing = optionalFile(target);
            require(existing.empty() || Json::parse(existing) == audit, "Storage", "conflicting legacy review");
            if (existing.empty()) writeAtomic(target, bytes);
            return true;
        });
        storeIsolation(next);
        writeAtomic(marker, Json::object({{"v", 1}, {"source", utf8(name)}, {"at", utc()}}).dump());
    } while (FindNextFileW(search.handle, &item));
    win(GetLastError() == ERROR_NO_MORE_FILES, "finish enumerating legacy journals");
}

void Journal::requireProductionIdle(const std::wstring& directory) {
    const auto marker = optionalFile(directory + L"\\journal.json");
    const auto stored = optionalFile(directory + L"\\isolation.json");
    require(marker.empty() || !stored.empty(), "Quarantined", "production isolation evidence is missing");
    if (!stored.empty()) {
        const auto gate = Json::parse(stored);
        version(gate);
        require(gate.at("holds").items().empty(), "Quarantined", "production desktop is isolated");
    }
    visitLive(directory, [](const std::wstring& path) {
        const auto record = Json::parse(fileRead(path));
        require(terminal(record.at("status").string()) && record.at("resource") != Json("Quarantined"),
                "Quarantined", "production desktop has an unreconciled task");
        return true;
    });
}

std::wstring Journal::taskPath(const std::string& id, bool archived) const {
    require(validId(id), "InvalidField", "invalid task identifier");
    constexpr wchar_t hex[] = L"0123456789abcdef";
    auto path = directory_ + (archived ? L"\\history\\task-" : L"\\task-");
    for (const unsigned char ch : id) {
        path += hex[ch >> 4];
        path += hex[ch & 15];
    }
    return path + L".json";
}

void Journal::persist(const Json& record) { writeAtomic(taskPath(record.at("id").string(), false), record.dump()); }

void Journal::archive(const Json& record) {
    const auto& id = record.at("id").string();
    require(terminal(record.at("status").string()), "Storage", "cannot archive a nonterminal task");
    win(MoveFileExW(taskPath(id, false).c_str(), taskPath(id, true).c_str(), MOVEFILE_WRITE_THROUGH) != FALSE,
        "archive terminal task");
}

Json Journal::find(const std::string& id) const {
    auto bytes = optionalFile(taskPath(id, false));
    if (bytes.empty()) bytes = optionalFile(taskPath(id, true));
    if (bytes.empty()) return {};
    auto record = Json::parse(bytes);
    version(record);
    require(record.at("id").string() == id, "Storage", "task file has a different identifier");
    return record;
}

Json taskSummary(const Json& record) {
    auto row = Json::object();
    for (const auto* key : {"id", "taskId", "requestId", "executionId", "status", "business", "resource",
                            "received", "started", "finished", "code", "projectVersion", "flowVersion", "flowId"}) {
        if (const auto value = record.find(key)) row[key] = *value;
    }
    return row;
}

Json Journal::history(const std::string& cursor, int limit, const std::function<bool(const Json&)>& allow) const {
    require(limit >= 1 && limit <= 20 && cursor.size() <= 128 &&
            cursor.find_first_not_of("0123456789abcdef.jstkon-") == std::string::npos,
            "InvalidField", "invalid history page");
    std::map<std::string, std::wstring, std::greater<>> page;
    const auto folder = directory_ + L"\\history\\";
    WIN32_FIND_DATAW item{};
    Search search{FindFirstFileW((folder + L"task-*.json").c_str(), &item)};
    if (search.handle == INVALID_HANDLE_VALUE) {
        win(GetLastError() == ERROR_FILE_NOT_FOUND, "enumerate archived tasks");
    } else {
        do {
            require(!(item.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)),
                    "Storage", "invalid history entry");
            char tick[17]{};
            const auto time = (static_cast<unsigned long long>(item.ftLastWriteTime.dwHighDateTime) << 32) |
                               item.ftLastWriteTime.dwLowDateTime;
            std::snprintf(tick, sizeof(tick), "%016llx", time);
            const auto key = std::string(tick) + "." + utf8(item.cFileName);
            if (!cursor.empty() && key >= cursor) continue;
            page.emplace(key, folder + item.cFileName);
            if (page.size() > static_cast<size_t>(limit + 1)) page.erase(std::prev(page.end()));
        } while (FindNextFileW(search.handle, &item));
        win(GetLastError() == ERROR_NO_MORE_FILES, "finish enumerating task history");
    }
    const bool more = page.size() > static_cast<size_t>(limit);
    if (more) page.erase(std::prev(page.end()));
    auto items = Json::array();
    for (const auto& entry : page) {
        const auto record = Json::parse(fileRead(entry.second));
        version(record);
        require(terminal(record.at("status").string()) &&
                taskPath(record.at("id").string(), true) == entry.second, "Storage", "invalid archived task identity");
        if (!allow || allow(record)) items.items().push_back(taskSummary(record));
    }
    return Json::object({{"items", std::move(items)}, {"next", more ? page.rbegin()->first : ""}});
}

void Journal::recover() {
    for (;;) {
        std::vector<std::wstring> batch;
        visitLive(directory_, [&](const std::wstring& path) {
            batch.push_back(path);
            return batch.size() < 32;
        });
        if (batch.empty()) return;
        for (const auto& path : batch) {
            auto record = Json::parse(fileRead(path));
            version(record);
            require(taskPath(record.at("id").string(), false) == path, "Storage", "invalid task snapshot identity");
            if (!terminal(record.at("status").string())) {
                const auto state = record.at("status").string();
                const bool neverStarted = (state == "Queued" || state == "WaitingForWindow" || state == "Cancelling") &&
                    !record.find("job") && !record.find("workerPid") && record.at("intents").items().empty() &&
                    record.at("actions").items().empty();
                record["status"] = "Interrupted";
                record["resource"] = neverStarted ? "Available" : "Quarantined";
                record["business"] = neverStarted ? "NotApplicable" : "Unknown";
                record["recovered"] = utc();
                record["code"] = "AgentRestarted";
                record["reason"] = neverStarted ? "Agent restarted before Worker creation" :
                    "Agent restarted before completion and resource verification";
                record["cleanupConfirmed"] = neverStarted;
                record["inputReleased"] = neverStarted;
                if (record.at("verification").at("status") == Json("Pending"))
                    record["verification"]["status"] = neverStarted ? "NotRequired" : "Unknown";
                persist(record);
            }
            if (record.at("resource") == Json("Quarantined")) hold(record);
            archive(record);
        }
    }
}

bool Journal::quarantined() const { return !isolation_.at("holds").items().empty(); }

Json Journal::isolationStatus() const {
    auto snapshot = isolation_;
    for (auto& hold : snapshot["holds"].items()) {
        try { hold["workerState"] = processGone(hold) ? "Exited" : "Unconfirmed"; }
        catch (const std::exception&) { hold["workerState"] = "Unconfirmed"; }
    }
    return snapshot;
}

void Journal::storeIsolation(const Json& next) {
    writeAtomic(directory_ + L"\\isolation.json", next.dump());
    isolation_ = next;
}

void Journal::hold(const Json& record) {
    auto next = isolation_;
    auto& holds = next["holds"].items();
    for (const auto& hold : holds)
        if (hold.at("execution") == record.at("execution")) return;
    require(holds.size() < 32, "Storage", "isolation evidence limit reached");
    auto hold = Json::object({{"id", record.at("id")}, {"execution", record.at("execution")},
        {"reason", record.find("reason") ? record.at("reason") : Json("Unconfirmed resource state")},
        {"business", record.at("business")}, {"at", utc()},
        {"cleanup", record.find("cleanupConfirmed") ? record.at("cleanupConfirmed") : Json(false)},
        {"inputReleased", record.find("inputReleased") ? record.at("inputReleased") : Json(false)}});
    for (const auto* key : {"job", "workerPid", "workerCreated", "targetSnapshot"})
        if (const auto value = record.find(key)) hold[key] = *value;
    holds.push_back(std::move(hold));
    storeIsolation(next);
}

Json Journal::release(const Json& evidence) {
    require(quarantined(), "NotFound", "desktop has no active isolation");
    require(activeDesktop(), "Desktop", "interactive desktop is unavailable");
    for (const auto& hold : isolation_.at("holds").items())
        require(processGone(hold), "StillOccupied", "old process or Job exit could not be confirmed");
    for (int key : {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2, VK_CONTROL,
                    VK_SHIFT, VK_MENU, VK_LWIN, VK_RWIN, VK_PACKET})
        require(!(GetAsyncKeyState(key) & 0x8000), "InputHeld", "input is still active");
    auto reviewed = evidence;
    reviewed["at"] = utc();
    reviewed["holds"] = isolation_.at("holds");
    reviewed["jobsEmpty"] = true;
    reviewed["inputClear"] = true;
    reviewed["id"] = utf8(uniqueName());
    // Persist the review before releasing the gate. A crash before the second write keeps isolation active.
    writeAtomic(directory_ + L"\\reviews\\" + wide(reviewed.at("id").string()) + L".json", reviewed.dump());
    storeIsolation(Json::object({{"v", 1}, {"holds", Json::array()}, {"lastReview", reviewed.at("id")}}));
    return reviewed;
}

} // namespace s1
