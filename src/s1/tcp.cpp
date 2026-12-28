#include <winsock2.h>
#include "tcp.hpp"

#include <bcrypt.h>
#include <array>
#include <atomic>
#include <map>
#include <mutex>
#include <thread>

namespace s1 {
namespace {

using namespace s0;
constexpr size_t limit = 65536;
constexpr int requestsPerConnection = 4;

void checkSocket(bool result, const char* operation) {
    if (!result) throw Error("Network", std::string(operation) + " Winsock=" + std::to_string(WSAGetLastError()));
}

class Winsock {
public:
    Winsock() {
        WSADATA data{};
        const auto result = WSAStartup(MAKEWORD(2, 2), &data);
        require(result == 0, "Network", "Winsock 2.2 initialization failed");
    }
    ~Winsock() { WSACleanup(); }
    Winsock(const Winsock&) = delete;
    Winsock& operator=(const Winsock&) = delete;
};

class Socket {
public:
    explicit Socket(SOCKET value) : value_(value) {
        checkSocket(value_ != INVALID_SOCKET, "open TCP socket");
        u_long nonblocking = 1;
        if (ioctlsocket(value_, FIONBIO, &nonblocking) != 0) {
            const auto error = WSAGetLastError();
            closesocket(value_);
            WSASetLastError(error);
            checkSocket(false, "enable bounded socket waits");
        }
    }
    ~Socket() { closesocket(value_); }
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    SOCKET get() const { return value_; }
    bool ready(bool writing, DWORD ms) const {
        fd_set sockets;
        FD_ZERO(&sockets);
        FD_SET(value_, &sockets);
        timeval wait{static_cast<long>(ms / 1000), static_cast<long>((ms % 1000) * 1000)};
        const auto rc = select(0, writing ? nullptr : &sockets, writing ? &sockets : nullptr, nullptr, &wait);
        checkSocket(rc >= 0, "wait for TCP socket");
        return rc != 0;
    }
    void requireReady(bool writing, ULONGLONG end) const {
        const auto now = GetTickCount64();
        require(now < end && ready(writing, static_cast<DWORD>(end - now)), "TimedOut", "TCP operation deadline elapsed");
    }
    void transfer(char* bytes, size_t size, bool writing, ULONGLONG end) const {
        while (size) {
            requireReady(writing, end);
            const auto received = writing ? ::send(value_, bytes, static_cast<int>(size), 0)
                                          : ::recv(value_, bytes, static_cast<int>(size), 0);
            if (received == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) continue;
            require(received > 0, "Disconnected", "TCP peer closed or transfer failed");
            size -= received;
            bytes += received;
        }
    }
    static std::string frame(const Json& data) {
        const auto bytes = data.dump();
        require(!bytes.empty() && bytes.size() <= limit, "Limit", "TCP frame exceeds its size budget");
        const auto n = bytes.size();
        char prefix[]{static_cast<char>(n >> 24), static_cast<char>(n >> 16),
                      static_cast<char>(n >> 8), static_cast<char>(n)};
        return std::string(prefix, sizeof(prefix)) + bytes;
    }
    void send(const Json& data, ULONGLONG end) const {
        auto bytes = frame(data);
        transfer(bytes.data(), bytes.size(), true, end);
    }
    Json receive(ULONGLONG end) const {
        char prefix[4]{};
        transfer(prefix, sizeof(prefix), false, end);
        uint32_t length = 0;
        for (auto byte : prefix) length = (length << 8) | static_cast<unsigned char>(byte);
        require(length && length <= limit, "Limit", "invalid TCP frame length");
        std::string bytes(length, '\0');
        transfer(bytes.data(), bytes.size(), false, end);
        auto value = Json::parse(bytes);
        version(value);
        return value;
    }
private:
    SOCKET value_;
};

sockaddr_in loopback(int port) {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(static_cast<u_short>(port));
    return address;
}

std::string hex(const unsigned char* data, size_t size) {
    static constexpr char alphabet[] = "0123456789abcdef";
    std::string result;
    result.reserve(size * 2);
    for (size_t index = 0; index < size; ++index) {
        result.push_back(alphabet[data[index] >> 4]);
        result.push_back(alphabet[data[index] & 15]);
    }
    return result;
}

std::string randomSecret() {
    std::array<unsigned char, 32> bytes{};
    require(BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()),
                            BCRYPT_USE_SYSTEM_PREFERRED_RNG) >= 0, "Network", "system random provider is unavailable");
    return hex(bytes.data(), bytes.size());
}

std::string authenticator(const std::string& key, std::string_view role, const std::string& nonce,
                          int sequence, std::string_view document) {
    struct Algorithm {
        BCRYPT_ALG_HANDLE handle = nullptr;
        ~Algorithm() { if (handle) BCryptCloseAlgorithmProvider(handle, 0); }
    } provider;
    require(BCryptOpenAlgorithmProvider(&provider.handle, BCRYPT_SHA256_ALGORITHM, nullptr,
                                       BCRYPT_ALG_HANDLE_HMAC_FLAG) >= 0, "Network", "system HMAC provider is unavailable");
    DWORD size = 0, written = 0;
    require(BCryptGetProperty(provider.handle, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&size), sizeof(size),
                              &written, 0) >= 0 && size > 0 && size <= 65536, "Network", "invalid HMAC provider size");
    std::vector<unsigned char> object(size);
    struct Hash {
        BCRYPT_HASH_HANDLE handle = nullptr;
        ~Hash() { if (handle) BCryptDestroyHash(handle); }
    } hash;
    auto secret = std::vector<unsigned char>(key.begin(), key.end());
    const auto created = BCryptCreateHash(provider.handle, &hash.handle, object.data(), size, secret.data(),
                                          static_cast<ULONG>(secret.size()), 0);
    SecureZeroMemory(secret.data(), secret.size());
    require(created >= 0, "Network", "cannot initialize HMAC");
    std::string input = std::string(role) + "\n" + nonce + "\n" + std::to_string(sequence) + "\n";
    input.append(document);
    std::array<unsigned char, 32> digest{};
    require(BCryptHashData(hash.handle, reinterpret_cast<PUCHAR>(input.data()), static_cast<ULONG>(input.size()), 0) >= 0 &&
            BCryptFinishHash(hash.handle, digest.data(), static_cast<ULONG>(digest.size()), 0) >= 0,
            "Network", "cannot complete HMAC");
    return hex(digest.data(), digest.size());
}

bool matches(const std::string& expected, const std::string& received) {
    if (expected.size() != received.size()) return false;
    unsigned diff = 0;
    for (size_t i = 0; i < expected.size(); ++i) diff |= static_cast<unsigned>(expected[i] ^ received[i]);
    return diff == 0;
}

} // namespace

struct LoopbackServer::State {
    explicit State(int port, Dispatch fn) : receiver(std::move(fn)), listener(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)) {
        const BOOL exclusive = TRUE;
        checkSocket(setsockopt(listener.get(), SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                               reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)) == 0, "reserve loopback listener");
        auto address = loopback(port);
        checkSocket(bind(listener.get(), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0 &&
                    listen(listener.get(), 8) == 0, "listen on IPv4 loopback");
        int size = sizeof(address);
        checkSocket(getsockname(listener.get(), reinterpret_cast<sockaddr*>(&address), &size) == 0, "read loopback port");
        assignedPort = ntohs(address.sin_port);
        const auto test = randomSecret();
        authenticator(test, "self-test", test, 0, "");
        thread = std::thread([this] { serve(); });
    }
    ~State() { stop(); }

    void stop() {
        stopping = true;
        if (thread.joinable()) thread.join();
    }

    struct Ticket { std::string secret; ULONGLONG expiry; };
    Json issue() {
        std::lock_guard guard(mutex);
        for (auto i = tickets.begin(); i != tickets.end();) {
            if (GetTickCount64() >= i->second.expiry) i = tickets.erase(i);
            else ++i;
        }
        require(tickets.size() < 16, "Busy", "too many live loopback tickets");
        const auto id = utf8(uniqueName());
        const auto secret = randomSecret();
        tickets.emplace(id, Ticket{secret, deadline(8000)});
        return Json::object({{"id", id}, {"secret", secret}, {"port", assignedPort}});
    }
    std::string use(const std::string& id) {
        std::lock_guard guard(mutex);
        const auto saved = tickets.find(id);
        require(saved != tickets.end() && saved->second.expiry > GetTickCount64(), "AccessDenied", "invalid loopback ticket");
        auto secret = std::move(saved->second.secret);
        tickets.erase(saved);
        return secret;
    }
    void servePeer(const Socket& peer, ULONGLONG end) {
        const auto hello = peer.receive(end);
        require(hello.fields().size() == 2, "Protocol", "invalid loopback authentication envelope");
        const auto key = use(textField(hello, "ticket", 50));
        const auto nonce = randomSecret();
        peer.send(Json::object({{"v", 1}, {"nonce", nonce},
            {"proof", authenticator(key, "server", nonce, -1, "")}}), end);
        for (int sequence = 0; sequence < requestsPerConnection && !stopping; ++sequence) {
            const auto received = peer.receive(end);
            const auto& message = received.at("request");
            require(received.fields().size() == 4 && received.at("sequence").number() == sequence &&
                    matches(authenticator(key, "request", nonce, sequence, message.dump()), textField(received, "proof", 64)),
                    "AccessDenied", "invalid TCP request authentication");
            Json reply;
            try { reply = success(receiver(message)); }
            catch (const Error& error) { reply = failure(error.code, error.what()); }
            catch (const std::exception&) { reply = failure("Internal", "cannot complete TCP request"); }
            if (reply.dump().size() > limit - 256) reply = failure("Limit", "response exceeds TCP frame budget");
            peer.send(Json::object({{"v", 1}, {"sequence", sequence}, {"response", reply},
                {"proof", authenticator(key, "response", nonce, sequence, reply.dump())}}), end);
        }
    }
    void serve() noexcept {
        while (!stopping) {
            try {
                if (!listener.ready(false, 160)) continue;
                sockaddr_in remote{};
                int length = sizeof(remote);
                const Socket peer(accept(listener.get(), reinterpret_cast<sockaddr*>(&remote), &length));
                if (remote.sin_family != AF_INET || remote.sin_addr.s_addr != htonl(INADDR_LOOPBACK)) continue;
                const auto end = deadline(2300);
                try { servePeer(peer, end); }
                catch (...) {
                    try { peer.send(Json::object({{"v", 1}, {"error", "AccessDeniedOrDisconnected"}}), end); }
                    catch (...) {}
                }
            } catch (...) {}
            Sleep(45);
        }
    }

    Winsock winsock;
    Dispatch receiver;
    Socket listener;
    int assignedPort = 0;
    std::mutex mutex;
    std::map<std::string, Ticket> tickets;
    std::atomic_bool stopping{false};
    std::thread thread;
};

LoopbackServer::LoopbackServer(int port, Dispatch dispatch) : state_(std::make_unique<State>(port, std::move(dispatch))) {}
LoopbackServer::~LoopbackServer() = default;
void LoopbackServer::stop() { state_->stop(); }
Json LoopbackServer::ticket() { return state_->issue(); }
int LoopbackServer::port() const { return state_->assignedPort; }

std::vector<Json> callLoopbackBatch(const Scope& scope, const std::vector<Json>& messages, DWORD timeout) {
    require(!messages.empty() && messages.size() <= requestsPerConnection, "InvalidField", "invalid TCP batch size");
    const auto end = deadline(timeout);
    const auto ticket = call(scope, request("tcp-ticket"), timeout);
    const auto key = textField(ticket, "secret", 64);
    const auto address = loopback(intField(ticket, "port", 1, 65535));
    Winsock runtime;
    Socket peer(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    require(GetTickCount64() < end, "TimedOut", "TCP ticket exhausted the request deadline");
    if (connect(peer.get(), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
        checkSocket(WSAGetLastError() == WSAEWOULDBLOCK, "connect to Agent loopback");
        peer.requireReady(true, end);
        int error = 0, size = sizeof(error);
        checkSocket(getsockopt(peer.get(), SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &size) == 0 && error == 0,
                    "complete Agent loopback connection");
    }
    peer.send(Json::object({{"v", 1}, {"ticket", ticket.at("id")}}), end);
    const auto challenge = peer.receive(end);
    require(!challenge.find("error"), "AccessDenied", "TCP endpoint refused authentication");
    const auto nonce = textField(challenge, "nonce", 64);
    require(matches(authenticator(key, "server", nonce, -1, ""), textField(challenge, "proof", 64)),
            "AccessDenied", "TCP endpoint did not verify as Agent");
    std::string outbound;
    for (int i = 0; i < static_cast<int>(messages.size()); ++i) {
        const auto& message = messages.at(i);
        outbound += Socket::frame(Json::object({{"v", 1}, {"sequence", i}, {"request", message},
            {"proof", authenticator(key, "request", nonce, i, message.dump())}}));
    }
    // A partial length prefix followed by several frames exercises the same stream parser as a single request.
    peer.transfer(outbound.data(), 1, true, end);
    peer.transfer(outbound.data() + 1, outbound.size() - 1, true, end);
    std::vector<Json> result;
    for (int i = 0; i < static_cast<int>(messages.size()); ++i) {
        const auto reply = peer.receive(end);
        const auto& data = reply.at("response");
        require(reply.at("sequence") == Json(i) &&
                matches(authenticator(key, "response", nonce, i, data.dump()), textField(reply, "proof", 64)),
                "AccessDenied", "TCP result authentication failed");
        if (!data.at("ok").boolean()) throw Rejected(data.at("code").string(), data.at("message").string());
        result.push_back(data.at("data"));
    }
    return result;
}

Json callLoopback(const Scope& scope, const Json& message, DWORD timeout) {
    return callLoopbackBatch(scope, {message}, timeout).front();
}

} // namespace s1
