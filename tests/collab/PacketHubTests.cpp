#include "War3MapCore/Collab/PacketHub.h"

#include <algorithm>
#include <cstdio>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

// PacketHub 在各种路由器后面怎么互相找到、怎么换路。网络、路由器和中转服务器都是模拟的，时间也是假的。
namespace {
using namespace War3Map::Collab;
using Time = PacketHub::Time;
using Kind = PacketHub::Event::Kind;
using Lane = PacketLink::Lane;
constexpr Time kMs = 1000, kSecond = 1'000'000;

void Require(bool value, const std::string& message) { if (!value) throw std::runtime_error(message); }

// 一台路由器。里面的电脑往外发时换成公网地址；外面来的，按规矩决定放不放进去。
struct Router {
    enum class Ports { Same, PerTarget } ports = Ports::Same;       // 往不同地方发时，用不用同一个公网端口
    enum class Doors { Any, Address, Port } doors = Doors::Port;     // 外面来的要不要求以前往那个地址（和端口）发过
    std::uint8_t number = 1; // 公网地址 1.0.0.number
    bool udp = true;
    std::uint16_t next = 20000;
    std::map<std::pair<NetAddress, NetAddress>, std::uint16_t> outward;
    std::map<std::uint16_t, std::pair<NetAddress, std::set<NetAddress>>> inward;

    [[nodiscard]] NetAddress Out(const NetAddress& from, const NetAddress& to) {
        const auto key = std::pair(from, ports == Ports::Same ? NetAddress{} : to);
        auto [found, fresh] = outward.try_emplace(key, next);
        if (fresh) { next += 7; inward[found->second].first = from; }
        inward[found->second].second.insert(to);
        return NetAddress::V4(1, 0, 0, number, found->second);
    }
    [[nodiscard]] std::optional<NetAddress> In(const NetAddress& from, std::uint16_t port) const {
        const auto found = inward.find(port);
        if (found == inward.end()) return std::nullopt;
        const auto& [inside, known] = found->second;
        const bool pass = doors == Doors::Any || (doors == Doors::Port ? known.contains(from) : std::ranges::any_of(known, [&](const auto& one) { return one.ip == from.ip; }));
        return pass ? std::optional(inside) : std::nullopt;
    }
    void Forget() { outward.clear(); inward.clear(); }
};

struct World {
    struct Computer {
        std::string name;
        std::unique_ptr<PacketHub> hub;
        std::vector<std::pair<PacketHub::Socket, Router*>> sockets;
        std::vector<std::pair<PacketHub::Peer, std::string>> heard;
        std::map<PacketHub::Peer, std::vector<Kind>> events;
        PacketHub::Peer peer = 0; // 最近接通的一条
    };
    struct Flight { NetAddress from, to; Router* router; std::string bytes; };
    std::mt19937_64 random{7};
    Time now = 0, delay = 20 * kMs;
    double loss = 0;
    std::multimap<Time, Flight> flying;
    std::vector<std::unique_ptr<Router>> routers;
    std::vector<std::unique_ptr<Computer>> computers;
    RoomId room{1, 2, 3};
    RoomSecret secret{9, 8, 7};
    // 中转服务器，照 tools/relay 的约定
    const NetAddress relay = NetAddress::V4(9, 9, 9, 9, 47900);
    std::optional<NetAddress> relayHost;
    std::map<std::string, NetAddress> relayPairs;
    std::uint64_t relayBytes = 0;
    bool relayUp = true;
    std::function<bool(const NetAddress&, const NetAddress&)> blocked; // 路上不通
    std::function<Time(const NetAddress&, const NetAddress&)> lag;     // 这条路格外慢多少
    std::uint64_t sent = 0;

    Router& NewRouter(Router::Ports ports, Router::Doors doors) {
        auto& one = *routers.emplace_back(std::make_unique<Router>());
        one.ports = ports;
        one.doors = doors;
        one.number = static_cast<std::uint8_t>(routers.size());
        return one;
    }
    Computer& NewComputer(const std::string& name, SecureChannel::Role role, bool useRelay = true, std::optional<RoomSecret> other = {}) {
        auto& one = *computers.emplace_back(std::make_unique<Computer>());
        one.name = name;
        one.hub = std::make_unique<PacketHub>(PacketHub::Setup{role, room, other.value_or(secret), {4, 4, 4}});
        if (useRelay) one.hub->SetRelay(relay, now);
        return one;
    }
    // router 为空：直接在公网上，或者只有局域网。
    void Plug(Computer& computer, const NetAddress& address, Router* router, bool outside = true) {
        computer.sockets.push_back({{static_cast<std::uint32_t>(computer.sockets.size() + 1 + 100 * computers.size()), address, 24, outside}, router});
        Tell(computer);
    }
    void Unplug(Computer& computer) { computer.sockets.clear(); Tell(computer); }
    void Tell(Computer& computer) {
        std::vector<PacketHub::Socket> list;
        for (const auto& [socket, router] : computer.sockets) list.push_back(socket);
        computer.hub->SetSockets(list, now);
    }

    void Fly(const NetAddress& from, const NetAddress& to, Router* inside, std::string bytes, Time time) {
        ++sent;
        if (blocked && blocked(from, to)) return;
        if (lag) time += lag(from, to);
        if (loss > 0 && std::uniform_real_distribution<>(0, 1)(random) < loss) return;
        flying.emplace(now + time + static_cast<Time>(random() % 2000), Flight{from, to, inside, std::move(bytes)});
    }
    void Sent(Computer& computer, PacketHub::Datagram&& out) {
        for (auto& [socket, router] : computer.sockets) {
            if (socket.id != out.socket) continue;
            // 同一个局域网里的电脑直接收到
            for (const auto& other : computers) for (const auto& [theirs, theirRouter] : other->sockets)
                if (theirs.address == out.to && theirRouter == router && theirs.address.SameNet(socket.address, 24)) { Fly(socket.address, out.to, router, std::move(out.bytes), kMs); return; }
            if (!socket.outside || (router && !router->udp)) return;
            const auto from = router ? router->Out(socket.address, out.to) : socket.address;
            Fly(from, out.to, nullptr, std::move(out.bytes), delay);
            return;
        }
    }
    void Arrive(Flight flight) {
        auto to = flight.to;
        Router* inside = flight.router;
        if (!inside) {
            if (to == relay) { Relay(flight.from, flight.bytes); return; }
            for (const auto& router : routers) {
                if (NetAddress::V4(1, 0, 0, router->number, to.port) != to) continue;
                const auto in = router->udp ? router->In(flight.from, to.port) : std::nullopt;
                if (!in) return;
                to = *in;
                inside = router.get();
                break;
            }
        }
        for (const auto& computer : computers) for (const auto& [socket, router] : computer->sockets)
            if (router == inside && socket.address == to) { computer->hub->Receive(socket.id, flight.from, flight.bytes, now); return; }
    }
    static std::string Place(const NetAddress& place) {
        std::string text;
        for (const auto byte : place.ip) text.push_back(static_cast<char>(byte ^ 0xFF));
        text.push_back(static_cast<char>(place.port ^ 0xFF));
        text.push_back(static_cast<char>((place.port >> 8) ^ 0xFF));
        return text;
    }
    void Relay(const NetAddress& from, const std::string& bytes) {
        if (!relayUp) return;
        relayBytes += bytes.size();
        const auto kind = static_cast<std::uint8_t>(bytes[0]);
        const auto tag = PacketHub::RelayTag(room);
        const std::string ours(reinterpret_cast<const char*>(tag.data()), 16);
        if (kind == 0xB0 && bytes.size() == 41 && bytes.substr(1, 16) == ours) {
            const auto receipt = Place(from).substr(10, 8);
            const bool right = bytes.substr(33) == receipt;
            if (right) relayHost = from;
            Fly(relay, from, nullptr, "\xB1" + std::string(1, right ? '\1' : '\0') + receipt + Place(from), delay);
        } else if (kind == 0xB2 && bytes.size() > 33 && bytes.substr(1, 16) == ours && relayHost) {
            relayPairs[bytes.substr(17, 16)] = from;
            Fly(relay, *relayHost, nullptr, "\xB3" + bytes.substr(17, 16) + Place(from) + bytes.substr(33), delay);
        } else if (kind == 0xB4 && bytes.size() > 17) {
            const auto pair = relayPairs.find(bytes.substr(1, 16));
            if (pair == relayPairs.end() || !relayHost) return;
            if (from == pair->second) Fly(relay, *relayHost, nullptr, bytes, delay);
            else if (from == *relayHost) Fly(relay, pair->second, nullptr, bytes, delay);
        }
    }

    bool RunUntil(const std::function<bool()>& ready, Time limit) {
        const auto end = now + limit;
        int stuck = 0;
        while (true) {
            while (!flying.empty() && flying.begin()->first <= now) {
                auto flight = std::move(flying.begin()->second);
                flying.erase(flying.begin());
                Arrive(std::move(flight));
            }
            for (const auto& computer : computers) {
                while (auto out = computer->hub->Next(now)) Sent(*computer, std::move(*out));
                for (auto& event : computer->hub->TakeEvents()) {
                    if (event.kind == Kind::Opened) computer->peer = event.peer;
                    if (event.kind == Kind::Message) computer->heard.emplace_back(event.peer, std::move(event.message));
                    else computer->events[event.peer].push_back(event.kind);
                }
            }
            if (ready()) return true;
            if (now >= end) return false;
            auto next = flying.empty() ? end : (std::min)(end, flying.begin()->first);
            for (const auto& computer : computers) next = (std::min)(next, computer->hub->NextTime(now));
            stuck = next <= now ? stuck + 1 : 0;
            Require(stuck < 2000, "the clock does not move");
            now = (std::max)(now, next);
        }
    }
    void Run(Time time) { (void)RunUntil([] { return false; }, time); }
};

PackedMessage Text(const std::string& text) { return PackedMessage::Of(text); }
bool Direct(const World::Computer& one) { const auto info = one.hub->GetInfo(one.peer); return info && !info->route.Relayed(); }
bool Relayed(const World::Computer& one) { const auto info = one.hub->GetInfo(one.peer); return info && info->route.Relayed(); }

// 两边各说几句，都要按顺序听到。
void Talk(World& world, World::Computer& host, World::Computer& guest, const std::string& when, Time limit = 5 * kSecond) {
    const auto before = std::pair(host.heard.size(), guest.heard.size());
    for (int i = 0; i < 20; ++i) {
        guest.hub->Send(guest.peer, Lane::Talk, Text("g" + std::to_string(i)));
        host.hub->Send(host.peer, Lane::Talk, Text("h" + std::to_string(i)));
        world.Run(20 * kMs);
    }
    Require(world.RunUntil([&] { return host.heard.size() == before.first + 20 && guest.heard.size() == before.second + 20; }, limit), when + ": messages missing");
    for (int i = 0; i < 20; ++i) Require(host.heard[before.first + static_cast<std::size_t>(i)].second == "g" + std::to_string(i) && guest.heard[before.second + static_cast<std::size_t>(i)].second == "h" + std::to_string(i), when + ": wrong order");
}

const auto kHostLan = NetAddress::V4(192, 168, 1, 5, 47800), kGuestLan = NetAddress::V4(192, 168, 7, 9, 50001);
using Ports = Router::Ports;
using Doors = Router::Doors;

struct Pair { World::Computer *host, *guest; Router *hostRouter, *guestRouter; };
Pair TwoHomes(World& world, Ports hostPorts, Doors hostDoors, Ports guestPorts, Doors guestDoors, bool relay = true) {
    Pair pair{};
    pair.hostRouter = &world.NewRouter(hostPorts, hostDoors);
    pair.guestRouter = &world.NewRouter(guestPorts, guestDoors);
    pair.host = &world.NewComputer("host", SecureChannel::Role::Host, relay);
    world.Plug(*pair.host, kHostLan, pair.hostRouter);
    pair.guest = &world.NewComputer("guest", SecureChannel::Role::Guest, relay);
    world.Plug(*pair.guest, kGuestLan, pair.guestRouter);
    world.Run(kSecond); // 房主先登记好
    pair.guest->peer = pair.guest->hub->Dial({kHostLan}, world.now);
    return pair;
}
bool Opened(const Pair& pair) { return pair.host->peer && pair.guest->events[pair.guest->peer].size() > 0; }

void TestSameLan() {
    World world;
    auto& router = world.NewRouter(Ports::Same, Doors::Port);
    auto& host = world.NewComputer("host", SecureChannel::Role::Host, false);
    world.Plug(host, kHostLan, &router);
    auto& guest = world.NewComputer("guest", SecureChannel::Role::Guest, false);
    world.Plug(guest, NetAddress::V4(192, 168, 1, 77, 50001), &router);
    guest.peer = guest.hub->Dial({NetAddress::V4(10, 5, 5, 5, 47800), kHostLan}, world.now);
    Require(world.RunUntil([&] { return Direct(guest); }, kSecond), "same network: not connected");
    const auto took = world.now;
    guest.hub->Send(guest.peer, Lane::Talk, Text("hi"));
    world.Run(50 * kMs);
    Talk(world, host, guest, "same network");
    std::cout << "same network: " << took / kMs << " ms\n";
}

void TestRouters() {
    struct Case { const char* name; Ports hostPorts; Doors hostDoors; Ports guestPorts; Doors guestDoors; bool direct; };
    const Case cases[] = {
        {"both ordinary", Ports::Same, Doors::Port, Ports::Same, Doors::Port, true},
        {"both open", Ports::Same, Doors::Any, Ports::Same, Doors::Any, true},
        {"guest picks new ports, host checks addresses", Ports::Same, Doors::Address, Ports::PerTarget, Doors::Port, true},
        {"host picks new ports, guest checks addresses", Ports::PerTarget, Doors::Port, Ports::Same, Doors::Address, true},
        {"guest picks new ports, host checks ports", Ports::Same, Doors::Port, Ports::PerTarget, Doors::Port, false},
        {"both pick new ports", Ports::PerTarget, Doors::Port, Ports::PerTarget, Doors::Port, false},
    };
    for (const auto& one : cases) for (const double loss : {0.0, 0.25}) {
        World world;
        world.loss = loss;
        auto pair = TwoHomes(world, one.hostPorts, one.hostDoors, one.guestPorts, one.guestDoors);
        const auto start = world.now;
        const std::string name = std::string(one.name) + (loss > 0 ? ", losing a quarter" : "");
        Require(world.RunUntil([&] { return Opened(pair) || pair.guest->events[pair.guest->peer].size(); }, 5 * kSecond), name + ": not connected");
        const auto first = world.now - start;
        pair.guest->hub->Send(pair.guest->peer, Lane::Talk, Text("hi"));
        Require(world.RunUntil([&] { return pair.host->heard.size() == 1; }, 5 * kSecond), name + ": the first message is missing");
        pair.host->heard.clear();
        (void)world.RunUntil([&] { return Direct(*pair.guest) && Direct(*pair.host); }, one.direct ? 8 * kSecond : 4 * kSecond);
        Require(Direct(*pair.guest) == one.direct && Direct(*pair.host) == one.direct, name + (one.direct ? ": still relayed" : ": direct, which cannot be"));
        const auto direct = world.now - start;
        Talk(world, *pair.host, *pair.guest, name, 10 * kSecond);
        std::printf("%-64s connected %4lld ms, %s\n", name.c_str(), static_cast<long long>(first / kMs), one.direct ? ("direct " + std::to_string(direct / kMs) + " ms").c_str() : "stays relayed");
    }
}

void TestNoWay() {
    World world;
    auto pair = TwoHomes(world, Ports::Same, Doors::Port, Ports::Same, Doors::Port);
    pair.guestRouter->udp = false;
    world.Run(10 * kSecond);
    Require(!pair.host->peer && pair.guest->events[pair.guest->peer].empty(), "connected although UDP is blocked");
    World quiet;
    auto wrong = TwoHomes(quiet, Ports::Same, Doors::Any, Ports::Same, Doors::Any);
    quiet.Run(kSecond);
    Require(wrong.host->peer != 0, "strangers: the invited guest is not connected");
    auto& stranger = quiet.NewComputer("stranger", SecureChannel::Role::Guest, true, RoomSecret{1});
    quiet.Plug(stranger, NetAddress::V4(192, 168, 9, 9, 50001), &quiet.NewRouter(Ports::Same, Doors::Any));
    const auto peers = wrong.host->events.size();
    stranger.peer = stranger.hub->Dial({kHostLan}, quiet.now);
    quiet.Run(5 * kSecond);
    Require(wrong.host->events.size() == peers && stranger.events[stranger.peer].empty(), "a stranger without the secret got in");
    std::cout << "blocked networks and strangers ok\n";
}

// 直连忽然断了：经中转接着用，一条消息不丢；直连好了再换回去。
void TestFallBack() {
    World world;
    auto pair = TwoHomes(world, Ports::Same, Doors::Port, Ports::Same, Doors::Port);
    Require(world.RunUntil([&] { return Direct(*pair.guest) && Direct(*pair.host); }, 5 * kSecond), "fall back: never direct");
    Talk(world, *pair.host, *pair.guest, "before the cut");
    world.blocked = [&](const NetAddress& from, const NetAddress& to) { return from != world.relay && to != world.relay; };
    const auto cut = world.now;
    pair.host->hub->Send(pair.host->peer, Lane::Talk, Text("still there?"));
    pair.guest->hub->Send(pair.guest->peer, Lane::Talk, Text("yes"));
    const auto heard = pair.host->heard.size();
    Require(world.RunUntil([&] { return Relayed(*pair.guest) && Relayed(*pair.host) && pair.host->heard.size() > heard; }, 6 * kSecond), "fall back: no relay");
    const auto took = world.now - cut;
    world.Run(500 * kMs);
    pair.host->heard.clear();
    pair.guest->heard.clear();
    Talk(world, *pair.host, *pair.guest, "over the relay");
    world.blocked = nullptr;
    const auto back = world.now;
    Require(world.RunUntil([&] { return Direct(*pair.guest) && Direct(*pair.host); }, 15 * kSecond), "fall back: not direct again");
    Talk(world, *pair.host, *pair.guest, "direct again");
    for (const auto* one : {pair.host, pair.guest}) for (const auto& [peer, kinds] : one->events) Require(std::ranges::find(kinds, Kind::Gone) == kinds.end(), "fall back: the connection ended");
    std::cout << "cut: relayed after " << took / kMs << " ms, direct again " << (world.now - back) / kMs << " ms after it came back\n";
}

// 先通的是绕远的那条，真正直连的后通：换到快的那条，之后不再乱试。
void TestFastest() {
    World world;
    auto& hostRouter = world.NewRouter(Ports::Same, Doors::Any);
    auto& host = world.NewComputer("host", SecureChannel::Role::Host, false);
    world.Plug(host, kHostLan, &hostRouter);
    world.Plug(host, NetAddress::V4(26, 0, 0, 1, 47800), nullptr);
    auto& guest = world.NewComputer("guest", SecureChannel::Role::Guest, false);
    world.Plug(guest, NetAddress::V4(26, 0, 0, 2, 50001), nullptr);
    world.lag = [](const NetAddress& from, const NetAddress& to) { return from.ip[12] == 26 && to.ip[12] == 26 ? 60 * kMs : 0; };
    guest.peer = guest.hub->Dial({NetAddress::V4(26, 0, 0, 1, 47800)}, world.now);
    Require(world.RunUntil([&] { return Direct(guest); }, kSecond), "fastest: not connected");
    world.Plug(guest, NetAddress::V4(192, 168, 1, 77, 50001), &hostRouter); // 同一个局域网
    guest.hub->Send(guest.peer, Lane::Talk, Text("hi"));
    Require(world.RunUntil([&] { return guest.hub->GetInfo(guest.peer)->route.to == kHostLan && host.heard.size() == 1; }, 2 * kSecond), "fastest: stays on the slow way");
    host.heard.clear();
    Talk(world, host, guest, "fastest");
    world.Run(3 * kSecond);
    const auto before = world.sent;
    world.Run(20 * kSecond);
    Require(world.sent - before < 60, "fastest: still trying other ways, " + std::to_string(world.sent - before) + " packets");
    std::cout << "the fastest way ok\n";
}

// 路由器换了端口、电脑换了网络、房主换了公网地址，连接都还在。
void TestMoving() {
    World world;
    auto pair = TwoHomes(world, Ports::Same, Doors::Port, Ports::Same, Doors::Port);
    Require(world.RunUntil([&] { return Direct(*pair.guest) && Direct(*pair.host); }, 5 * kSecond), "moving: never direct");
    Talk(world, *pair.host, *pair.guest, "before moving");
    pair.guestRouter->Forget();
    Talk(world, *pair.host, *pair.guest, "new ports", 12 * kSecond);
    world.Unplug(*pair.guest);
    world.Run(700 * kMs);
    pair.guest->sockets.push_back({{900, NetAddress::V4(172, 20, 10, 2, 61000), 28, true}, &world.NewRouter(Ports::PerTarget, Doors::Port)});
    world.Tell(*pair.guest);
    Talk(world, *pair.host, *pair.guest, "another network", 12 * kSecond);
    pair.hostRouter->Forget();
    pair.hostRouter->number = 200;
    const auto start = world.now;
    Talk(world, *pair.host, *pair.guest, "the host has a new address", 15 * kSecond);
    std::cout << "moving ok, " << (world.now - start) / kMs << " ms to find a host that moved\n";
}

// 旁人抄走一个包，原样从别处发过来：不能把连接引过去。
void TestReplay() {
    World world;
    auto pair = TwoHomes(world, Ports::Same, Doors::Any, Ports::Same, Doors::Any);
    Require(world.RunUntil([&] { return Direct(*pair.guest) && Direct(*pair.host); }, 5 * kSecond), "replay: never direct");
    Talk(world, *pair.host, *pair.guest, "before the copies");
    std::vector<World::Flight> copies;
    for (int i = 0; i < 50; ++i) {
        pair.guest->hub->Send(pair.guest->peer, Lane::Talk, Text("secret"));
        while (auto out = pair.guest->hub->Next(world.now)) { copies.push_back({{}, out->to, nullptr, out->bytes}); world.Sent(*pair.guest, std::move(*out)); }
        world.Run(10 * kMs);
    }
    world.Run(kSecond);
    const auto route = pair.host->hub->GetInfo(pair.host->peer)->route;
    const auto heard = pair.host->heard.size();
    for (const auto& copy : copies) world.computers.front()->hub->Receive(world.computers.front()->sockets.front().first.id, NetAddress::V4(6, 6, 6, 6, 666), copy.bytes, world.now);
    world.Run(kSecond);
    Require(pair.host->hub->GetInfo(pair.host->peer)->route == route && pair.host->heard.size() == heard, "a copied packet changed the connection");
    std::cout << "copied packets ok\n";
}

// 二十个人同时下载：都收完，快慢差不多，期间聊天不受影响。再逐个告别。
void TestCrowd() {
    World world;
    auto& hostRouter = world.NewRouter(Ports::Same, Doors::Any);
    auto& host = world.NewComputer("host", SecureChannel::Role::Host);
    world.Plug(host, kHostLan, &hostRouter);
    world.Run(kSecond);
    std::vector<World::Computer*> guests;
    for (std::uint8_t i = 0; i < 20; ++i) {
        auto& guest = world.NewComputer("guest", SecureChannel::Role::Guest);
        world.Plug(guest, NetAddress::V4(192, 168, static_cast<std::uint8_t>(20 + i), 9, 50001), &world.NewRouter(Ports::Same, Doors::Port));
        guest.peer = guest.hub->Dial({kHostLan}, world.now);
        guests.push_back(&guest);
    }
    Require(world.RunUntil([&] { return std::ranges::all_of(guests, [](const auto* one) { return Direct(*one); }); }, 5 * kSecond), "crowd: not everyone is direct");
    for (auto* guest : guests) guest->hub->Send(guest->peer, Lane::Talk, Text("hello"));
    Require(world.RunUntil([&] { return host.heard.size() == 20; }, 2 * kSecond), "crowd: the host did not hear everyone");
    const std::string block(60'000, 'm');
    std::map<PacketHub::Peer, int> left;
    for (const auto& [peer, text] : host.heard) { left[peer] = 20; host.hub->WhenDrained(peer, 100'000); }
    const auto done = [&] {
        for (auto& [peer, count] : left) for (; count && host.hub->Waiting(peer, Lane::Bulk) < 100'000; --count) host.hub->Send(peer, Lane::Bulk, PackedMessage::Of(block, false));
        return std::ranges::all_of(guests, [](const auto* one) { return one->heard.size() == 20; });
    };
    Require(world.RunUntil(done, 30 * kSecond), "crowd: downloads never finished");
    Require(std::ranges::all_of(left, [&](const auto& one) { return std::ranges::find(host.events[one.first], Kind::Drained) != host.events[one.first].end(); }), "crowd: nobody was told that there is room again");
    for (const auto& [peer, count] : left) { host.hub->Send(peer, Lane::Talk, Text("bye")); host.hub->Close(peer, world.now); }
    Require(world.RunUntil([&] { return std::ranges::all_of(guests, [](const auto* one) { const auto& kinds = one->events.at(one->peer); return one->heard.back().second == "bye" && kinds.back() == Kind::Gone; }); }, 3 * kSecond), "crowd: not everyone heard the goodbye");
    Require(world.RunUntil([&] { return std::ranges::all_of(left, [&](const auto& one) { return host.events[one.first].back() == Kind::Gone; }); }, 3 * kSecond), "crowd: the host keeps closed connections");
    // 一声不吭消失的，过一阵也算断开。
    auto& lone = *guests.front();
    host.heard.clear();
    lone.peer = lone.hub->Dial({kHostLan}, world.now);
    Require(world.RunUntil([&] { return Direct(lone); }, 5 * kSecond), "crowd: cannot come back");
    lone.hub->Send(lone.peer, Lane::Talk, Text("again"));
    Require(world.RunUntil([&] { return host.heard.size() == 1; }, 2 * kSecond), "crowd: not heard after coming back");
    const auto peer = host.heard.front().first;
    world.Unplug(lone);
    Require(!world.RunUntil([&] { return host.events[peer].back() == Kind::Gone; }, 15 * kSecond), "crowd: given up too early");
    Require(world.RunUntil([&] { return host.events[peer].back() == Kind::Gone; }, 12 * kSecond), "crowd: a vanished guest stays forever");
    std::cout << "crowd ok\n";
}
} // namespace

int main() {
    try {
        TestSameLan();
        TestRouters();
        TestNoWay();
        TestFallBack();
        TestFastest();
        TestMoving();
        TestReplay();
        TestCrowd();
        std::cout << "packet hub ok\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
}
