#include "LoopbackPort.h"

#include <WinSock2.h>
#include <WS2tcpip.h>
#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace War3Map::Match {
namespace {
using Time = LoopbackPort::Time;
constexpr std::size_t kMaximumLinks = 32;
constexpr std::size_t kUnread = 4u * 1024 * 1024; // 对方不收，攒到这么多就断开
constexpr DWORD kPauseMs = 200;                   // 出了意外以后停一下再来，免得一直出意外时空转

Time Now() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

struct Handle {
    HANDLE value = nullptr;
    explicit Handle(HANDLE handle) : value(handle) {}
    ~Handle() { if (value) CloseHandle(value); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};
struct Winsock {
    Winsock() { WSADATA data{}; ok = WSAStartup(MAKEWORD(2, 2), &data) == 0; }
    ~Winsock() { if (ok) WSACleanup(); }
    Winsock(const Winsock&) = delete;
    Winsock& operator=(const Winsock&) = delete;
    bool ok = false;
};
struct Socket {
    SOCKET value = INVALID_SOCKET;
    Socket() = default;
    explicit Socket(SOCKET socket) : value(socket) {}
    Socket(Socket&& other) noexcept : value(std::exchange(other.value, INVALID_SOCKET)) {}
    Socket& operator=(Socket&& other) noexcept { std::swap(value, other.value); return *this; }
    ~Socket() { if (value != INVALID_SOCKET) closesocket(value); }
};
} // namespace

struct LoopbackPort::State {
    struct Peer {
        Socket socket;
        std::string out;
        bool closing = false;
    };
    Winsock winsock;
    Handler& handler;
    std::uint16_t port = 0;
    Handle wake{CreateEventW(nullptr, FALSE, FALSE, nullptr)}; // 有话要收发、有人连上来、别的线程有事
    Handle timer{CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS)};
    Socket listener;
    std::map<Link, Peer> peers;
    Link next = 1;
    std::mutex mutex;
    std::vector<std::function<void(Time)>> work;
    std::atomic_bool stop{false};
    std::thread thread;

    explicit State(Handler& given) : handler(given) {
        if (!timer.value) timer.value = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    }
    ~State() {
        stop = true;
        SetEvent(wake.value);
        if (thread.joinable()) thread.join();
    }
    [[nodiscard]] bool Listen() {
        if (!winsock.ok || !wake.value || !timer.value) return false;
        listener = Socket(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
        if (listener.value == INVALID_SOCKET) return false;
        const BOOL alone = TRUE;
        setsockopt(listener.value, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&alone), sizeof alone); // 别的程序不能来抢同一个端口
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        int size = sizeof address;
        if (bind(listener.value, reinterpret_cast<const sockaddr*>(&address), size) != 0 || listen(listener.value, SOMAXCONN) != 0
            || getsockname(listener.value, reinterpret_cast<sockaddr*>(&address), &size) != 0 || WSAEventSelect(listener.value, wake.value, FD_ACCEPT) != 0) return false;
        port = ntohs(address.sin_port);
        return true;
    }
    void Accept(Time now) {
        for (;;) {
            sockaddr_in from{};
            int size = sizeof from;
            Socket socket(accept(listener.value, reinterpret_cast<sockaddr*>(&from), &size));
            if (socket.value == INVALID_SOCKET) return;
            const BOOL quick = TRUE; // 操作包很小，攒着发会慢
            setsockopt(socket.value, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&quick), sizeof quick);
            if (peers.size() >= kMaximumLinks || WSAEventSelect(socket.value, wake.value, FD_READ | FD_WRITE | FD_CLOSE) != 0) continue;
            const auto link = next++;
            peers[link].socket = std::move(socket);
            handler.Opened(link, now);
        }
    }
    [[nodiscard]] bool Read(Link link, Peer& peer, Time now) { // false：断了
        char bytes[16 * 1024];
        for (;;) {
            const auto size = recv(peer.socket.value, bytes, sizeof bytes, 0);
            if (size == 0) return false;
            if (size < 0) return WSAGetLastError() == WSAEWOULDBLOCK;
            if (!peer.closing && !handler.Received(link, {bytes, static_cast<std::size_t>(size)}, now)) return false;
        }
    }
    [[nodiscard]] static bool Write(Peer& peer) {
        std::size_t at = 0;
        while (at < peer.out.size()) {
            const auto size = send(peer.socket.value, peer.out.data() + at, static_cast<int>((std::min)(peer.out.size() - at, std::size_t{64} * 1024)), 0);
            if (size < 0) {
                if (WSAGetLastError() != WSAEWOULDBLOCK) return false;
                break;
            }
            at += static_cast<std::size_t>(size);
        }
        peer.out.erase(0, at);
        return peer.out.size() <= kUnread;
    }
    void Drop(Link link, Time now) { // 对方断了，或者说的话不对
        const auto found = peers.find(link);
        if (found == peers.end()) return;
        const bool told = found->second.closing;
        peers.erase(found);
        if (!told) handler.Closed(link, now);
    }
    [[nodiscard]] std::vector<Link> Links() const {
        std::vector<Link> links;
        for (const auto& [link, peer] : peers) links.push_back(link);
        return links;
    }
    void Step() {
        auto now = Now();
        std::vector<std::function<void(Time)>> todo;
        { const std::lock_guard lock(mutex); todo.swap(work); }
        for (const auto& one : todo) one(now);
        Accept(now);
        for (const auto link : Links()) if (const auto found = peers.find(link); found != peers.end() && !Read(link, found->second, now)) Drop(link, now);
        const auto due = handler.Tick(now = Now());
        for (const auto link : Links()) {
            const auto found = peers.find(link);
            if (found == peers.end()) continue;
            if (!Write(found->second)) Drop(link, now);
            else if (found->second.closing && found->second.out.empty()) { shutdown(found->second.socket.value, SD_SEND); peers.erase(found); }
        }
        now = Now();
        if (due <= now) return;
        if (due != kNever) {
            LARGE_INTEGER wait{};
            wait.QuadPart = -(due - now) * 10'000; // 单位是 100 纳秒，负数表示从现在起
            SetWaitableTimer(timer.value, &wait, 0, nullptr, nullptr, FALSE);
        }
        const HANDLE all[] = {wake.value, timer.value};
        WaitForMultipleObjects(due == kNever ? 1 : 2, all, FALSE, INFINITE);
    }
    void Loop() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL); // 发得匀不匀，就看醒得准不准
        while (!stop) {
            // 这个线程里出了意外（多半是内存不够），编辑器不能跟着没。
            try { Step(); } catch (...) { Sleep(kPauseMs); }
        }
    }
};

LoopbackPort::LoopbackPort(std::unique_ptr<State> state) : state_(std::move(state)) {}
LoopbackPort::~LoopbackPort() = default;

Result<std::unique_ptr<LoopbackPort>> LoopbackPort::Open(Handler& handler) {
    auto state = std::make_unique<State>(handler);
    if (!state->Listen())
        return Result<std::unique_ptr<LoopbackPort>>::Failure("Map.Match", "MATCH_PORT_OPEN", "没能在本机开出测试用的端口（127.0.0.1）。");
    return Result<std::unique_ptr<LoopbackPort>>::Success(std::unique_ptr<LoopbackPort>(new LoopbackPort(std::move(state))));
}
void LoopbackPort::Run() { state_->thread = std::thread([state = state_.get()] { state->Loop(); }); }
std::uint16_t LoopbackPort::Port() const noexcept { return state_->port; }
void LoopbackPort::Post(std::function<void(Time)> work) {
    { const std::lock_guard lock(state_->mutex); state_->work.push_back(std::move(work)); }
    SetEvent(state_->wake.value);
}
void LoopbackPort::Send(Link link, std::string_view bytes) {
    if (const auto found = state_->peers.find(link); found != state_->peers.end() && !found->second.closing) found->second.out += bytes;
}
void LoopbackPort::Close(Link link) {
    if (const auto found = state_->peers.find(link); found != state_->peers.end()) found->second.closing = true;
}

} // namespace War3Map::Match
