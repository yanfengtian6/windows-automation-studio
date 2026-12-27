#pragma once

#include "../probes/win.hpp"

#include <cstddef>
#include <vector>

namespace platform {

inline std::wstring quoted(const std::wstring& argument) {
    std::wstring result = L"\"";
    size_t slashes = 0;
    for (wchar_t ch : argument) {
        if (ch == L'\\') {
            ++slashes;
            continue;
        }
        result.append(ch == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        slashes = 0;
        result += ch;
    }
    result.append(slashes * 2, L'\\');
    return result + L'"';
}

inline std::wstring sibling(const wchar_t* name) {
    const auto path = s0::executable();
    return path.substr(0, path.find_last_of(L"\\/") + 1) + name;
}

inline s0::Handle inheritable(HANDLE source) {
    HANDLE copy = nullptr;
    s0::win(DuplicateHandle(GetCurrentProcess(), source, GetCurrentProcess(), &copy,
                            0, TRUE, DUPLICATE_SAME_ACCESS) != FALSE, "duplicate child handle");
    return s0::Handle(copy);
}

class Attributes {
public:
    explicit Attributes(std::vector<HANDLE>& handles) {
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        s0::check(size != 0, "attribute list size");
        bytes_.resize(size);
        auto list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(bytes_.data());
        s0::win(InitializeProcThreadAttributeList(list, 1, 0, &size) != FALSE, "initialize attribute list");
        attributes_.reset(list);
        s0::win(UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles.data(),
                                          handles.size() * sizeof(HANDLE), nullptr, nullptr) != FALSE,
                "restrict inherited handles");
    }
    LPPROC_THREAD_ATTRIBUTE_LIST get() const { return attributes_.get(); }

private:
    struct DeleteAttributes {
        void operator()(LPPROC_THREAD_ATTRIBUTE_LIST value) const noexcept { DeleteProcThreadAttributeList(value); }
    };
    std::vector<std::byte> bytes_;
    std::unique_ptr<std::remove_pointer_t<LPPROC_THREAD_ATTRIBUTE_LIST>, DeleteAttributes> attributes_;
};

struct Process {
    s0::Handle handle;
    s0::Handle thread;
    DWORD pid;
};

inline Process create(const std::wstring& image, const std::wstring& arguments, DWORD flags,
                      std::vector<HANDLE> inherited = {}, bool forwardOutput = false) {
    STARTUPINFOEXW info{};
    s0::Handle input, output, errors;
    if (forwardOutput) {
        input = inheritable(GetStdHandle(STD_INPUT_HANDLE));
        output = inheritable(GetStdHandle(STD_OUTPUT_HANDLE));
        errors = inheritable(GetStdHandle(STD_ERROR_HANDLE));
        info.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        info.StartupInfo.hStdInput = input.get();
        info.StartupInfo.hStdOutput = output.get();
        info.StartupInfo.hStdError = errors.get();
        inherited.insert(inherited.end(), {input.get(), output.get(), errors.get()});
    }
    std::unique_ptr<Attributes> attributes;
    if (!inherited.empty()) {
        attributes = std::make_unique<Attributes>(inherited);
        info.lpAttributeList = attributes->get();
        flags |= EXTENDED_STARTUPINFO_PRESENT;
    }
    info.StartupInfo.cb = attributes ? sizeof(info) : sizeof(info.StartupInfo);
    PROCESS_INFORMATION result{};
    auto command = quoted(image) + L" " + arguments;
    s0::win(CreateProcessW(image.c_str(), command.data(), nullptr, nullptr, !inherited.empty(),
                           flags, nullptr, nullptr, &info.StartupInfo, &result) != FALSE, "create process");
    return {s0::Handle(result.hProcess), s0::Handle(result.hThread), result.dwProcessId};
}

class ManagedProcess {
public:
    ManagedProcess(const std::wstring& image, const std::wstring& arguments,
                   std::vector<HANDLE> inherited = {}, bool forwardOutput = false, const wchar_t* jobName = nullptr)
        : job_(s0::killJob(jobName)), process_(create(image, arguments, CREATE_SUSPENDED,
                                               std::move(inherited), forwardOutput)) {
        if (!AssignProcessToJobObject(job_.get(), process_.handle.get())) {
            const DWORD error = GetLastError();
            TerminateProcess(process_.handle.get(), 98);
            s0::check(WaitForSingleObject(process_.handle.get(), 3000) == WAIT_OBJECT_0,
                      "unbound suspended process exit unconfirmed");
            SetLastError(error);
            s0::win(false, "assign suspended process to job");
        }
        s0::win(ResumeThread(process_.thread.get()) != DWORD(-1), "resume managed process");
        process_.thread.reset();
    }
    HANDLE process() const { return process_.handle.get(); }
    DWORD pid() const { return process_.pid; }

    DWORD active() const {
        JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info{};
        if (!QueryInformationJobObject(job_.get(), JobObjectBasicAccountingInformation,
                                       &info, sizeof(info), nullptr)) return DWORD(-1);
        return info.ActiveProcesses;
    }

    bool clean(DWORD budget = 3000) const {
        if (active() != 0 &&
            !TerminateJobObject(job_.get(), 98) && active() != 0) return false;
        return s0::poll(budget, [&] {
            return active() == 0 && WaitForSingleObject(process(), 0) == WAIT_OBJECT_0;
        });
    }

private:
    s0::Handle job_;
    Process process_;
};

} // namespace platform
