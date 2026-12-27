#include <winsock2.h>
#include <ws2tcpip.h>

#include "win.hpp"

#include <array>
#include <cstdint>
#include <string_view>
#include <vector>

namespace {

using namespace s0;
constexpr DWORD budget = 1500;
constexpr std::size_t maxFrame = 1024;
constexpr std::string_view request = u8R"({"version":1,"request":"测量"})";
constexpr std::string_view response = u8R"({"version":1,"result":"完成"})";

class PipeIo {
public:
    PipeIo() : event_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {
        win(event_ != nullptr, "create pipe event");
        operation.hEvent = event_.get();
    }
    OVERLAPPED operation{};
    DWORD transferred = 0;

    DWORD complete(HANDLE pipe, BOOL immediate, DWORD timeout) {
        const DWORD error = immediate ? ERROR_SUCCESS : GetLastError();
        if (error == ERROR_SUCCESS || error == ERROR_MORE_DATA)
            return GetOverlappedResult(pipe, &operation, &transferred, FALSE) ? ERROR_SUCCESS : GetLastError();
        if (error != ERROR_IO_PENDING) return error;
        const DWORD wait = WaitForSingleObject(event_.get(), timeout);
        if (wait == WAIT_OBJECT_0)
            return GetOverlappedResult(pipe, &operation, &transferred, FALSE) ? ERROR_SUCCESS : GetLastError();

        CancelIoEx(pipe, &operation);
        // The buffer and OVERLAPPED remain alive until the kernel ends the request.
        if (WaitForSingleObject(event_.get(), budget) != WAIT_OBJECT_0) {
            std::fputs("FAIL: pipe cancellation did not drain\n", stderr);
            std::fflush(stderr);
            TerminateProcess(GetCurrentProcess(), 1);
            std::abort();
        }
        if (GetOverlappedResult(pipe, &operation, &transferred, FALSE)) return ERROR_SUCCESS;
        const DWORD completion = GetLastError();
        if (wait == WAIT_TIMEOUT && completion == ERROR_OPERATION_ABORTED) return ERROR_TIMEOUT;
        return completion;
    }

private:
    Handle event_;
};

Handle serverPipe(const wchar_t* name) {
    const HANDLE pipe = CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED
        | FILE_FLAG_FIRST_PIPE_INSTANCE, PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT
        | PIPE_REJECT_REMOTE_CLIENTS, 1, 4096, 4096, budget, nullptr);
    win(pipe != INVALID_HANDLE_VALUE, "CreateNamedPipeW");
    return Handle(pipe);
}

Handle clientPipe(const wchar_t* name) {
    const HANDLE pipe = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                  FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION,
                                  nullptr);
    win(pipe != INVALID_HANDLE_VALUE, "open local pipe");
    Handle result(pipe);
    DWORD mode = PIPE_READMODE_MESSAGE;
    win(SetNamedPipeHandleState(result.get(), &mode, nullptr, nullptr) != FALSE, "pipe message read mode");
    return result;
}

void acceptPipe(HANDLE pipe) {
    PipeIo io;
    const auto result = io.complete(pipe, ConnectNamedPipe(pipe, &io.operation), budget);
    check(result == ERROR_SUCCESS || result == ERROR_PIPE_CONNECTED, "accept local pipe client");
}

void writePipe(HANDLE pipe, std::string_view data) {
    check(data.size() <= maxFrame, "pipe frame exceeds probe limit");
    PipeIo io;
    DWORD immediateBytes = 0;
    const BOOL immediate = WriteFile(pipe, data.data(), static_cast<DWORD>(data.size()),
                                     &immediateBytes, &io.operation);
    check(io.complete(pipe, immediate, budget) == ERROR_SUCCESS && io.transferred == data.size(),
          "pipe message write");
}

struct PipeRead { DWORD error; std::string data; };

PipeRead readPipe(HANDLE pipe, DWORD capacity = maxFrame, DWORD timeout = budget) {
    std::string data(capacity, '\0');
    PipeIo io;
    DWORD immediateBytes = 0;
    const BOOL immediate = ReadFile(pipe, data.data(), capacity, &immediateBytes, &io.operation);
    const auto result = io.complete(pipe, immediate, timeout);
    data.resize(io.transferred);
    return {result, std::move(data)};
}

void expectPipe(HANDLE pipe, std::string_view expected) {
    const auto actual = readPipe(pipe);
    check(actual.error == ERROR_SUCCESS && actual.data == expected, "pipe message content or boundary");
}

bool pipeDisconnected(DWORD code) {
    return code == ERROR_BROKEN_PIPE || code == ERROR_NO_DATA || code == ERROR_PIPE_NOT_CONNECTED;
}

void pipeScenario(std::wstring_view test) {
    const auto name = L"\\\\.\\pipe\\AutomationS0." + std::to_wstring(GetCurrentProcessId())
                    + L"." + std::to_wstring(GetTickCount64());
    if (test == L"pipe-server-exit") {
        const auto job = killJob();
        Child server(executable(), L"--pipe-server " + name);
        win(AssignProcessToJobObject(job.get(), server.get()) != FALSE, "contain pipe server");
        server.resume();
        check(poll(2500, [&] { return WaitNamedPipeW(name.c_str(), 50) != FALSE; }), "pipe server unavailable");
        const auto client = clientPipe(name.c_str());
        writePipe(client.get(), request);
        expectPipe(client.get(), response);
        server.terminate(42);
        check(server.exitCode() == 42, "forced server exit");
        check(pipeDisconnected(readPipe(client.get()).error), "abnormal pipe server exit not observed");
        return;
    }
    const auto server = serverPipe(name.c_str());
    auto client = clientPipe(name.c_str());
    acceptPipe(server.get());
    if (test == L"pipe-messages") {
        writePipe(client.get(), request);
        writePipe(client.get(), response);
        const auto prefix = readPipe(server.get(), 8);
        if (prefix.error != ERROR_MORE_DATA || prefix.data != request.substr(0, 8)) {
            throw std::runtime_error("pipe short read Win32=" + std::to_string(prefix.error)
                                     + " bytes=" + std::to_string(prefix.data.size()));
        }
        expectPipe(server.get(), request.substr(8));
        expectPipe(server.get(), response);
        writePipe(server.get(), response);
        expectPipe(client.get(), response);
    } else if (test == L"pipe-client-exit") {
        client.reset();
        check(pipeDisconnected(readPipe(server.get()).error), "pipe client disconnect not observed");
    } else if (test == L"pipe-timeout") {
        writePipe(client.get(), request);
        expectPipe(server.get(), request);
        check(readPipe(client.get(), maxFrame, 180).error == ERROR_TIMEOUT, "pipe request deadline");
        writePipe(server.get(), response);
        expectPipe(client.get(), response);
    } else {
        throw std::runtime_error("unknown pipe test");
    }
}

void ws(bool ok, const char* operation) {
    if (!ok) throw std::runtime_error(std::string(operation) + " Winsock=" + std::to_string(WSAGetLastError()));
}

class Winsock {
public:
    Winsock() {
        WSADATA data{};
        const int result = WSAStartup(MAKEWORD(2, 2), &data);
        check(result == 0, "WSAStartup");
        if (data.wVersion != MAKEWORD(2, 2)) {
            WSACleanup();
            throw std::runtime_error("Winsock 2.2 unavailable");
        }
    }
    ~Winsock() { WSACleanup(); }
    Winsock(const Winsock&) = delete;
    Winsock& operator=(const Winsock&) = delete;
};

class Socket {
public:
    explicit Socket(SOCKET socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)) : socket_(socket) {
        ws(socket_ != INVALID_SOCKET, "socket");
        u_long enabled = 1;
        if (ioctlsocket(socket_, FIONBIO, &enabled) != 0) {
            const int error = WSAGetLastError();
            closesocket(socket_);
            WSASetLastError(error);
            ws(false, "ioctlsocket");
        }
    }
    ~Socket() { closesocket(socket_); }
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    SOCKET get() const { return socket_; }

private:
    SOCKET socket_;
};

bool socketReady(SOCKET socket, bool writing, ULONGLONG end) {
    const auto now = GetTickCount64();
    if (now >= end) return false;
    const auto left = end - now;
    timeval timeout{static_cast<long>(left / 1000), static_cast<long>((left % 1000) * 1000)};
    fd_set requested;
    fd_set exceptions;
    FD_ZERO(&requested);
    FD_ZERO(&exceptions);
    FD_SET(socket, &requested);
    if (writing) FD_SET(socket, &exceptions);
    const int result = select(0, writing ? nullptr : &requested, writing ? &requested : nullptr,
                              writing ? &exceptions : nullptr, &timeout);
    ws(result != SOCKET_ERROR, "select");
    return result > 0;
}

class Loopback {
public:
    Loopback() : accepted_(connect()) {}

    SOCKET client() const { return client_.get(); }
    SOCKET server() const { return accepted_.get(); }

private:
    SOCKET connect() {
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        ws(bind(listener_.get(), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0,
           "bind to loopback");
        ws(listen(listener_.get(), 1) == 0, "listen");
        int length = sizeof(address);
        ws(getsockname(listener_.get(), reinterpret_cast<sockaddr*>(&address), &length) == 0,
           "getsockname");
        check(address.sin_addr.s_addr == htonl(INADDR_LOOPBACK) && address.sin_port != 0, "loopback endpoint");
        const auto end = deadline(budget);
        const int status = ::connect(client_.get(), reinterpret_cast<const sockaddr*>(&address), length);
        if (status != 0) {
            ws(WSAGetLastError() == WSAEWOULDBLOCK, "connect");
            check(socketReady(client_.get(), true, end), "connect timeout");
            int error = 0;
            int size = sizeof(error);
            ws(getsockopt(client_.get(), SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &size) == 0,
               "getsockopt SO_ERROR");
            check(error == 0, "connect failed after readiness");
        }
        check(socketReady(listener_.get(), false, end), "accept timeout");
        return accept(listener_.get(), nullptr, nullptr);
    }

    Winsock winsock_;
    Socket listener_;
    Socket client_;
    Socket accepted_;
};

void sendBytes(SOCKET socket, std::string_view bytes) {
    const auto end = deadline(budget);
    while (!bytes.empty()) {
        check(socketReady(socket, true, end), "TCP write timeout");
        const int count = send(socket, bytes.data(), static_cast<int>(bytes.size()), 0);
        if (count == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) continue;
        ws(count > 0, "TCP send");
        bytes.remove_prefix(count);
    }
}

enum class ReadStatus { complete, timeout, eof };
struct Read { ReadStatus status; std::string bytes; };

Read receive(SOCKET socket, std::size_t length, DWORD timeout = budget) {
    const auto end = deadline(timeout);
    std::string result(length, '\0');
    std::size_t offset = 0;
    while (offset < length) {
        if (!socketReady(socket, false, end)) {
            result.resize(offset);
            return {ReadStatus::timeout, std::move(result)};
        }
        const int count = recv(socket, result.data() + offset, static_cast<int>(length - offset), 0);
        if (count == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) continue;
        ws(count >= 0, "TCP recv");
        if (count == 0) {
            result.resize(offset);
            return {ReadStatus::eof, std::move(result)};
        }
        offset += count;
    }
    return {ReadStatus::complete, std::move(result)};
}

std::string header(std::uint32_t length) {
    const auto network = htonl(length);
    return std::string(reinterpret_cast<const char*>(&network), sizeof(network));
}

std::string frame(std::string_view data) {
    check(!data.empty() && data.size() <= maxFrame, "invalid outbound TCP frame length");
    return header(static_cast<std::uint32_t>(data.size())) + std::string(data);
}

class Decoder {
public:
    bool feed(std::string_view bytes) {
        // Decode incrementally, retaining at most one bounded incomplete frame.
        for (const char byte : bytes) {
            if (remaining_ == 0) {
                header_[used_++] = byte;
                if (used_ != header_.size()) continue;
                std::uint32_t network = 0;
                std::memcpy(&network, header_.data(), header_.size());
                remaining_ = ntohl(network);
                used_ = 0;
                if (remaining_ == 0 || remaining_ > maxFrame) return false;
            } else {
                payload_.push_back(byte);
                if (--remaining_ == 0) messages.push_back(std::exchange(payload_, {}));
            }
        }
        return true;
    }

    bool atBoundary() const { return used_ == 0 && remaining_ == 0; }
    std::vector<std::string> messages;

private:
    std::array<char, 4> header_{};
    std::size_t used_ = 0;
    std::size_t remaining_ = 0;
    std::string payload_;
};

bool transfer(Decoder& decoder, SOCKET sender, SOCKET receiver, std::string_view chunk) {
    sendBytes(sender, chunk);
    const auto incoming = receive(receiver, chunk.size());
    check(incoming.status == ReadStatus::complete, "TCP read before expected chunk completed");
    return decoder.feed(incoming.bytes);
}

void tcpScenario(std::wstring_view test) {
    Loopback link;
    const auto outgoing = frame(request);
    Decoder decoder;
    if (test == L"tcp-stream") {
        const std::string_view bytes(outgoing);
        check(transfer(decoder, link.client(), link.server(), bytes.substr(0, 2))
              && decoder.messages.empty() && !decoder.atBoundary(), "TCP split header");
        check(transfer(decoder, link.client(), link.server(), bytes.substr(2, 5))
              && decoder.messages.empty() && !decoder.atBoundary(), "TCP split body");
        const auto joined = std::string(bytes.substr(7)) + frame(response);
        check(transfer(decoder, link.client(), link.server(), joined) && decoder.atBoundary()
              && decoder.messages == std::vector<std::string>{std::string(request), std::string(response)},
              "TCP combined frames and UTF-8 JSON");
        Decoder client;
        check(transfer(client, link.server(), link.client(), frame(response))
              && client.messages == std::vector<std::string>{std::string(response)}, "TCP bidirectional response");
    } else if (test == L"tcp-length") {
        const std::string largest = "\"" + std::string(maxFrame - 2, 'a') + "\"";
        check(transfer(decoder, link.client(), link.server(), frame(largest))
              && decoder.messages == std::vector<std::string>{largest}, "TCP max length rejected");
        for (const auto size : {0u, static_cast<unsigned>(maxFrame + 1), UINT32_MAX}) {
            Decoder invalid;
            check(!transfer(invalid, link.client(), link.server(), header(size))
                  && invalid.messages.empty(), "invalid TCP frame length accepted");
        }
    } else if (test == L"tcp-timeout") {
        sendBytes(link.client(), std::string_view(outgoing).substr(0, 6));
        const auto partial = receive(link.server(), outgoing.size(), 200);
        check(partial.status == ReadStatus::timeout && partial.bytes.size() == 6
              && decoder.feed(partial.bytes) && !decoder.atBoundary() && decoder.messages.empty(),
              "TCP partial request deadline");
    } else if (test == L"tcp-disconnect") {
        sendBytes(link.client(), std::string_view(outgoing).substr(0, 6));
        ws(shutdown(link.client(), SD_SEND) == 0, "TCP shutdown");
        const auto partial = receive(link.server(), outgoing.size());
        check(partial.status == ReadStatus::eof && partial.bytes.size() == 6
              && decoder.feed(partial.bytes) && !decoder.atBoundary() && decoder.messages.empty(),
              "TCP peer closed during frame");
    } else {
        throw std::runtime_error("unknown TCP test");
    }
}

} // namespace

int transportChild(int argc, wchar_t** argv) {
    check(argc == 3, "wrong pipe server arguments");
    constexpr std::wstring_view prefix = L"\\\\.\\pipe\\AutomationS0.";
    check(std::wstring_view(argv[2]).substr(0, prefix.size()) == prefix,
          "invalid probe pipe name");
    const auto server = serverPipe(argv[2]);
    acceptPipe(server.get());
    expectPipe(server.get(), request);
    writePipe(server.get(), response);
    Sleep(10000);
    return 43;
}

void transportProbe(std::wstring_view test) {
    if (test.substr(0, 5) == L"pipe-") pipeScenario(test);
    else tcpScenario(test);
}
