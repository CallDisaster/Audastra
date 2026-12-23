#include "War3MapCore/Collab/PacketPort.h"

#include <WinSock2.h>
#include <WS2tcpip.h>
#include <iphlpapi.h>
#include <mstcpip.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <exception>
#include <map>
#include <mutex>
#include <thread>
#include <utility>

#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
#ifndef SIO_UDP_NETRESET
#define SIO_UDP_NETRESET _WSAIOW(IOC_VENDOR, 15)
#endif

namespace War3Map::Collab {
namespace {
using Time = PacketHub::Time;
using Peer = PacketHub::Peer;
constexpr Time kScanEvery = 5'000'000, kInfoEvery = 500'000;
constexpr int kBufferBytes = 4 * 1024 * 1024; // 电脑一时忙不过来，先由系统存着
constexpr int kReadAtOnce = 256;              // 一次最多收这么多包，中间要让出来发
constexpr Time kShortestWait = 500;           // 不为一个包醒一次，攒半毫秒的一起发
constexpr int kErrorsAtOnce = 8;              // 一个套接字一次读出这么多错误就先放过它
constexpr DWORD kPauseMs = 200;               // 出了意外以后停一下再来，免得一直出意外时空转
constexpr Peer kPeersPerStart = 1'000'000'000;
constexpr std::size_t kLongestBacklog = 64u * 1024 * 1024; // 上层来不及取走这么多时先不收，对方自然会慢下来

Time Now() { return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

struct Handle {
    HANDLE value = nullptr;
    Handle() = default;
    explicit Handle(HANDLE handle) : value(handle) {}
    ~Handle() { if (value) CloseHandle(value); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};
struct Winsock {
    Winsock() { WSADATA data{}; ok = WSAStartup(MAKEWORD(2, 2), &data) == 0; }
    ~Winsock() { if (ok) WSACleanup(); }
    bool ok = false;
};

int ToSystem(const NetAddress& address, sockaddr_storage& out) {
    out = {};
    if (address.IsV4()) {
        auto& v4 = reinterpret_cast<sockaddr_in&>(out);
        v4.sin_family = AF_INET;
        v4.sin_port = htons(address.port);
        std::memcpy(&v4.sin_addr, address.ip.data() + 12, 4);
        return sizeof v4;
    }
    auto& v6 = reinterpret_cast<sockaddr_in6&>(out);
    v6.sin6_family = AF_INET6;
    v6.sin6_port = htons(address.port);
    std::memcpy(&v6.sin6_addr, address.ip.data(), 16);
    return sizeof v6;
}
std::optional<NetAddress> FromSystem(const sockaddr* in) {
    if (!in) return std::nullopt;
    if (in->sa_family == AF_INET) {
        const auto& v4 = *reinterpret_cast<const sockaddr_in*>(in);
        const auto* ip = reinterpret_cast<const std::uint8_t*>(&v4.sin_addr);
        return NetAddress::V4(ip[0], ip[1], ip[2], ip[3], ntohs(v4.sin_port));
    }
    if (in->sa_family != AF_INET6) return std::nullopt;
    const auto& v6 = *reinterpret_cast<const sockaddr_in6*>(in);
    NetAddress address;
    std::memcpy(address.ip.data(), &v6.sin6_addr, 16);
    address.port = ntohs(v6.sin6_port);
    return address;
}

// 能用的本机地址。每块网卡每种地址最多取两个：IPv6 常常一块网卡有好几个。回环地址给同一台电脑上的两个编辑器用。
std::vector<PacketHub::Socket> LocalAddresses() {
    std::vector<PacketHub::Socket> found{{0, NetAddress::V4(127, 0, 0, 1, 0), 8, false}};
    std::vector<std::byte> bytes(32 * 1024);
    ULONG size = 0, result = ERROR_BUFFER_OVERFLOW;
    for (int i = 0; i < 4 && result == ERROR_BUFFER_OVERFLOW; ++i) {
        size = static_cast<ULONG>(bytes.size());
        result = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_SKIP_FRIENDLY_NAME,
            nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(bytes.data()), &size);
        if (result == ERROR_BUFFER_OVERFLOW) bytes.resize(size + 4096);
    }
    if (result != NO_ERROR) return found;
    for (const auto* card = reinterpret_cast<const IP_ADAPTER_ADDRESSES*>(bytes.data()); card; card = card->Next) {
        if (card->OperStatus != IfOperStatusUp || card->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        int taken[2]{};
        for (const auto* one = card->FirstUnicastAddress; one; one = one->Next) {
            const auto address = FromSystem(one->Address.lpSockaddr);
            if (!address || address->IsUseless() || address->IsLoopback() || one->DadState != IpDadStatePreferred || taken[address->IsV4()] >= 2) continue;
            if (!address->IsV4() && one->SuffixOrigin == IpSuffixOriginRandom) continue; // 过一阵就换的临时地址
            const auto family = address->IsV4() ? AF_INET : AF_INET6;
            bool outside = false;
            for (const auto* gate = card->FirstGatewayAddress; gate; gate = gate->Next) outside = outside || gate->Address.lpSockaddr->sa_family == family;
            found.push_back({0, *address, one->OnLinkPrefixLength, outside});
            ++taken[address->IsV4()];
        }
    }
    return found;
}
} // namespace

struct PacketPort::State {
    struct Socket { SOCKET handle = INVALID_SOCKET; PacketHub::Socket about; DWORD hops = 0; }; // hops：系统平时让包最多经过几台路由器

    Winsock winsock;
    Setup setup;
    std::unique_ptr<PacketHub> hub;
    Handle command{CreateEventW(nullptr, FALSE, FALSE, nullptr)}, readable{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    Handle timer{CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS)};
    std::vector<Socket> sockets; // 以下只在网络线程里用
    std::uint32_t nextSocket = 1;
    Time scanAt = 0, infoAt = 0;
    std::optional<NetAddress> relay;
    bool relayed = true;
    Peer dialed = 0;

    mutable std::mutex mutex; // 以下两边都用
    std::vector<std::function<void(PacketHub&, Time)>> commands;
    std::vector<PacketHub::Event> events;
    std::map<Peer, PacketHub::Info> infos;
    std::size_t backlog = 0; // events 里的消息一共多少字节
    PacketHub::Server server;
    bool told = false;
    std::atomic_bool stop{false}, cut{false};
    std::thread thread;
    // 查域名的线程可能比本对象活得久，经过它交回结果。
    struct Mailbox { std::mutex mutex; State* owner = nullptr; };
    std::shared_ptr<Mailbox> mailbox = std::make_shared<Mailbox>();

    explicit State(Setup given) : setup(std::move(given)), hub(std::make_unique<PacketHub>(setup.hub)) {
        if (!timer.value) timer.value = CreateWaitableTimerW(nullptr, FALSE, nullptr);
        if (setup.relay.empty()) return;
        if (relay = NetAddress::Parse(setup.relay, setup.relayPort); relay) { hub->SetRelay(relay, Now()); return; }
        mailbox->owner = this;
        std::thread(&State::Resolve, mailbox, setup.relay, setup.relayPort).detach();
    }
    ~State() {
        stop = true;
        SetEvent(command.value);
        if (thread.joinable()) thread.join();
        { const std::lock_guard lock(mailbox->mutex); mailbox->owner = nullptr; }
        for (const auto& socket : sockets) closesocket(socket.handle);
    }

    void Do(std::function<void(PacketHub&, Time)> what) {
        { const std::lock_guard lock(mutex); commands.push_back(std::move(what)); }
        SetEvent(command.value);
    }
    // 查域名可能要好几秒，单开一个线程。代理软件会给域名编一个假地址，那种连不上，不用。
    static void Resolve(std::shared_ptr<Mailbox> box, std::string name, std::uint16_t port) try {
        const Winsock network;
        addrinfo hint{}, *list = nullptr;
        hint.ai_family = AF_UNSPEC;
        hint.ai_socktype = SOCK_DGRAM;
        std::optional<NetAddress> best;
        if (getaddrinfo(name.c_str(), std::to_string(port).c_str(), &hint, &list) == 0) {
            for (const auto* one = list; one; one = one->ai_next)
                if (const auto address = FromSystem(one->ai_addr); address && !address->IsUseless() && (!best || (address->IsV4() && !best->IsV4()))) best = address;
            freeaddrinfo(list);
        }
        const std::lock_guard lock(box->mutex);
        if (best && box->owner) box->owner->Do([best, owner = box->owner](PacketHub& hub, Time now) { owner->relay = best; if (owner->relayed) hub.SetRelay(best, now); });
    } catch (...) {} // 查不出来，和没有这个名字一样

    // ---- 网络线程 ----
    void Scan(Time now) {
        scanAt = now + kScanEvery;
        auto wanted = setup.only.empty() ? LocalAddresses() : std::vector<PacketHub::Socket>{};
        for (const auto& address : setup.only) wanted.push_back({0, address, address.IsV4() ? 8 : 64, true});
        if (!avoidForTest.empty()) std::erase_if(wanted, [](const auto& one) { return one.address.Text().starts_with(avoidForTest); });
        const auto same = [](const NetAddress& left, const NetAddress& right) { return left.ip == right.ip; };
        bool changed = std::erase_if(sockets, [&](const Socket& one) {
            const auto still = std::ranges::find_if(wanted, [&](const auto& other) { return same(other.address, one.about.address); });
            if (still != wanted.end() && still->outside == one.about.outside && still->prefix == one.about.prefix) return false;
            closesocket(one.handle);
            return true;
        }) > 0;
        for (auto& about : wanted) {
            if (std::ranges::any_of(sockets, [&](const auto& one) { return same(one.about.address, about.address); })) continue;
            const auto handle = Open(about);
            if (handle == INVALID_SOCKET) continue;
            about.id = nextSocket++;
            sockets.push_back({handle, about, HopsOf(handle)});
            changed = true;
        }
        if (!changed) return;
        std::vector<PacketHub::Socket> list;
        for (const auto& one : sockets) list.push_back(one.about);
        hub->SetSockets(std::move(list), now);
    }
    [[nodiscard]] static DWORD HopsOf(SOCKET handle) {
        DWORD hops = 0;
        int size = sizeof hops;
        return getsockopt(handle, IPPROTO_IP, IP_TTL, reinterpret_cast<char*>(&hops), &size) == 0 && hops > 0 && hops < 256 ? hops : 128;
    }
    [[nodiscard]] SOCKET Open(PacketHub::Socket& about) const {
        const auto handle = socket(about.address.IsV4() ? AF_INET : AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
        if (handle == INVALID_SOCKET) return handle;
        const BOOL alone = TRUE;
        setsockopt(handle, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&alone), sizeof alone); // 别的程序不能来抢同一个端口
        about.address.port = setup.port;
        sockaddr_storage system{};
        auto size = ToSystem(about.address, system);
        if (bind(handle, reinterpret_cast<const sockaddr*>(&system), size) != 0) {
            about.address.port = 0;
            size = ToSystem(about.address, system);
            if (!setup.port || bind(handle, reinterpret_cast<const sockaddr*>(&system), size) != 0) { closesocket(handle); return INVALID_SOCKET; }
        }
        size = sizeof system;
        if (getsockname(handle, reinterpret_cast<sockaddr*>(&system), &size) == 0) if (const auto own = FromSystem(reinterpret_cast<const sockaddr*>(&system))) about.address.port = own->port;
        for (const int option : {SO_RCVBUF, SO_SNDBUF}) setsockopt(handle, SOL_SOCKET, option, reinterpret_cast<const char*>(&kBufferBytes), sizeof kBufferBytes);
        // 对方没开着、包走不到时，系统会把路由器的回话当成接收错误报上来，关掉。
        BOOL report = FALSE;
        DWORD bytes = 0;
        for (const DWORD kind : {static_cast<DWORD>(SIO_UDP_CONNRESET), static_cast<DWORD>(SIO_UDP_NETRESET)}) WSAIoctl(handle, kind, &report, sizeof report, nullptr, 0, &bytes, nullptr, nullptr);
        if (WSAEventSelect(handle, readable.value, FD_READ) != 0) { closesocket(handle); return INVALID_SOCKET; }
        return handle;
    }
    [[nodiscard]] bool Read() { // 返回是不是还有没收的
        bool more = false;
        char bytes[2048];
        for (const auto& one : sockets) {
            for (int i = 0, errors = 0;; ++i) {
                if (i == kReadAtOnce) { more = true; break; }
                sockaddr_storage from{};
                int length = sizeof from;
                const auto size = recvfrom(one.handle, bytes, sizeof bytes, 0, reinterpret_cast<sockaddr*>(&from), &length);
                if (size < 0) {
                    const auto error = WSAGetLastError();
                    if (error == WSAEWOULDBLOCK || (error != WSAEMSGSIZE && ++errors == kErrorsAtOnce)) break; // 太长的包已经取走了，不算出错
                    continue;
                }
                const auto address = size > 0 ? FromSystem(reinterpret_cast<const sockaddr*>(&from)) : std::nullopt;
                if (address && !cutForTest && !cut) hub->Receive(one.about.id, *address, {bytes, static_cast<std::size_t>(size)}, Now());
            }
        }
        return more;
    }
    void Write(const PacketHub::Datagram& out) {
        const auto one = std::ranges::find_if(sockets, [&](const auto& other) { return other.about.id == out.socket; });
        if (one == sockets.end() || cutForTest || cut) return;
        sockaddr_storage to{};
        const auto size = ToSystem(out.to, to);
        const auto reach = [&](DWORD hops) { setsockopt(one->handle, IPPROTO_IP, IP_TTL, reinterpret_cast<const char*>(&hops), sizeof hops); };
        const bool brief = out.hops > 0 && out.to.IsV4();
        if (brief) reach(static_cast<DWORD>(out.hops));
        (void)sendto(one->handle, out.bytes.data(), static_cast<int>(out.bytes.size()), 0, reinterpret_cast<const sockaddr*>(&to), size); // 发不出去就当丢了，会再补
        if (brief) reach(one->hops);
    }
    void Report(Time now) {
        auto fresh = hub->TakeEvents();
        const bool info = now >= infoAt || std::ranges::any_of(fresh, [](const auto& event) { return event.kind != PacketHub::Event::Kind::Message; });
        if (fresh.empty() && !info) return;
        bool wake = false, changed = false;
        {
            const std::lock_guard lock(mutex);
            for (auto& event : fresh) {
                if (event.kind == PacketHub::Event::Kind::Gone) infos.erase(event.peer);
                else if (event.kind == PacketHub::Event::Kind::Opened) if (const auto about = hub->GetInfo(event.peer)) infos.insert_or_assign(event.peer, *about);
                backlog += event.message.size();
                events.push_back(std::move(event));
            }
            if (info) {
                infoAt = now + kInfoEvery;
                for (auto& [peer, about] : infos) if (const auto latest = hub->GetInfo(peer)) about = *latest;
                const auto latest = hub->GetServer();
                changed = std::exchange(server, latest) != latest;
            }
            if (!events.empty() || changed) wake = !std::exchange(told, true);
        }
        if (wake && setup.wake) setup.wake();
    }
    void NewSockets(Time now) {
        for (const auto& one : sockets) closesocket(one.handle);
        sockets.clear();
        Scan(now);
    }
    void Step() {
        auto now = Now();
        if (now >= scanAt) Scan(now);
        std::vector<std::function<void(PacketHub&, Time)>> todo;
        bool full = false;
        { const std::lock_guard lock(mutex); todo.swap(commands); full = backlog > kLongestBacklog; }
        std::exception_ptr failed;
        for (const auto& one : todo) try { one(*hub, now); } catch (...) { failed = std::current_exception(); } // 后面的照样做：Dial 在等回话
        if (failed) std::rethrow_exception(failed);
        const bool more = !full && Read();
        now = Now();
        if (hub->WantsNewPorts(now)) NewSockets(now);
        while (const auto out = hub->Next(now)) Write(*out);
        Report(now);
        if (more) return;
        const auto next = (std::min)({hub->NextTime(now), scanAt, infoAt});
        if (next <= now) return;
        LARGE_INTEGER due{};
        due.QuadPart = -(std::max)(next - now, kShortestWait) * 10; // 单位是 100 纳秒，负数表示从现在起
        SetWaitableTimer(timer.value, &due, 0, nullptr, nullptr, FALSE);
        const HANDLE all[] = {command.value, readable.value, timer.value};
        WaitForMultipleObjects(3, all, FALSE, INFINITE);
    }
    void Restart(const char* why) {
        setup.hub.firstPeer += kPeersPerStart; // 上层手里还有以前的编号
        hub = std::make_unique<PacketHub>(setup.hub);
        if (relayed) hub->SetRelay(relay, Now());
        {
            const std::lock_guard lock(mutex);
            if (dialed) infos.try_emplace(dialed);
            for (const auto& [peer, about] : infos) events.push_back({PacketHub::Event::Kind::Gone, peer, {}});
            infos.clear();
            server = {};
            told = true;
        }
        dialed = 0;
        NewSockets(Now());
        if (setup.trouble) setup.trouble(why);
        if (setup.wake) setup.wake();
    }
    // 这个线程里出了意外（多半是内存不够），编辑器不能跟着没：当作全都断开，从头再来，作者还能存盘。
    void Run() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL); // 发得匀不匀，就看醒得准不准
        bool broken = false;
        char why[160]{};
        while (!stop) {
            try {
                if (broken) Restart(why);
                broken = false;
                Step();
                continue;
            } catch (const std::exception& error) {
                strncpy_s(why, error.what(), _TRUNCATE);
            } catch (...) {}
            broken = true;
            Sleep(kPauseMs);
        }
    }
};

PacketPort::PacketPort(Setup setup) : state_(std::make_unique<State>(std::move(setup))) {
    state_->thread = std::thread([state = state_.get()] { state->Run(); });
}
PacketPort::~PacketPort() = default;

PacketHub::Peer PacketPort::Dial(std::vector<NetAddress> places) {
    // 编号由 PacketHub 给，等它一下；网络线程从不等别的线程，很快。
    std::mutex mutex;
    std::condition_variable done;
    std::optional<Peer> peer;
    state_->Do([&, state = state_.get()](PacketHub& hub, Time now) {
        const auto tell = [&](Peer given) {
            const std::lock_guard lock(mutex);
            peer = given;
            done.notify_one();
        };
        try { state->dialed = hub.Dial(std::move(places), now); } catch (...) { tell(0); throw; }
        tell(state->dialed);
    });
    std::unique_lock lock(mutex);
    done.wait(lock, [&] { return peer.has_value(); });
    return *peer;
}
void PacketPort::AddPlaces(std::vector<NetAddress> places) { state_->Do([places = std::move(places)](PacketHub& hub, Time now) { hub.AddPlaces(places, now); }); }
void PacketPort::Send(Peer peer, PacketLink::Lane lane, const PackedMessage& message) { state_->Do([=](PacketHub& hub, Time) { hub.Send(peer, lane, message); }); }
void PacketPort::SendLatest(Peer peer, std::uint32_t slot, const PackedMessage& message) { state_->Do([=](PacketHub& hub, Time) { hub.SendLatest(peer, slot, message); }); }
void PacketPort::Limit(Peer peer, std::size_t bytes) { state_->Do([=](PacketHub& hub, Time) { hub.Limit(peer, bytes); }); }
void PacketPort::WhenDrained(Peer peer, std::size_t bytes) { state_->Do([=](PacketHub& hub, Time) { hub.WhenDrained(peer, bytes); }); }
void PacketPort::Close(Peer peer) { state_->Do([=](PacketHub& hub, Time now) { hub.Close(peer, now); }); }
void PacketPort::Drop(Peer peer) { state_->Do([=](PacketHub& hub, Time) { hub.Drop(peer); }); }
void PacketPort::SetRank(std::uint64_t rank) { state_->Do([state = state_.get(), rank](PacketHub& hub, Time now) { state->setup.hub.rank = rank; hub.SetRank(rank, now); }); }
void PacketPort::UseRelay(bool use) {
    state_->Do([state = state_.get(), use](PacketHub& hub, Time now) { state->relayed = use; hub.SetRelay(use ? state->relay : std::nullopt, now); });
}
void PacketPort::CutForTest(bool cut) { state_->cut = cut; }

std::vector<PacketHub::Event> PacketPort::Take() {
    const std::lock_guard lock(state_->mutex);
    state_->told = false;
    if (std::exchange(state_->backlog, 0) > kLongestBacklog) SetEvent(state_->command.value); // 又可以收了
    return std::exchange(state_->events, {});
}
std::optional<PacketHub::Info> PacketPort::GetInfo(Peer peer) const {
    const std::lock_guard lock(state_->mutex);
    const auto found = state_->infos.find(peer);
    return found == state_->infos.end() ? std::nullopt : std::optional(found->second);
}
PacketHub::Server PacketPort::GetServer() const {
    const std::lock_guard lock(state_->mutex);
    return state_->server;
}

} // namespace War3Map::Collab
