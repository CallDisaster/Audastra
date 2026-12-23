#include "War3MapCore/Collab/PacketHub.h"

#include "RoomKeys.h"
#include "War3MapCore/Collab/ItemBytes.h"

#include <sodium.h>

#include <algorithm>
#include <deque>
#include <map>
#include <utility>

namespace War3Map::Collab {
namespace {
using Time = PacketHub::Time;
using Token = PacketHub::Token;
using Route = PacketHub::Route;
using Key = RoomKeyExchange::Key;
using Role = SecureChannel::Role;

constexpr std::string_view kPurpose = "AUDROOM-UDP1";
constexpr std::uint8_t kVersion = 1;
constexpr std::uint8_t kHello = 0xA1, kAnswer = 0xA2; // 0xA3 是 PacketLink 的包
// 和中转服务器说的话，约定写在 tools/relay/audastra_relay.py 的开头。
constexpr std::uint8_t kRegister = 0xB0, kSeen = 0xB1, kKnock = 0xB2, kVisitor = 0xB3, kCarry = 0xB4;
constexpr std::size_t kNonce = crypto_aead_xchacha20poly1305_ietf_NPUBBYTES, kTag = crypto_aead_xchacha20poly1305_ietf_ABYTES;
constexpr std::size_t kGreeting = 256; // 招呼和回答的正文都补到这么长
constexpr std::size_t kPlaceBytes = 18, kMaximumPlaces = 10, kMaximumTries = 64;
constexpr std::size_t kMaximumLinks = 96, kMaximumStrangers = 64;
constexpr Time kMs = 1000, kSecond = 1000 * kMs, kNever = PacketLink::kNever;
constexpr Time kStranger = 10 * kSecond;                    // 回答过以后，这么久还没有下文就忘掉
constexpr Time kTryEvery = 200 * kMs, kKnockFor = 1000 * kMs;
constexpr Time kCompare = 3 * kSecond;                      // 接通以后再把别的路试这么久，挑最快的
constexpr Time kGoodbye = 2 * kSecond, kLinger = 300 * kMs; // 说完再见最多等多久；听到再见以后再确认多久
constexpr Time kRegisterEvery = 15 * kSecond;               // 路由器给 UDP 留的口子一般撑得过半分钟
constexpr Time kLonely = 2 * kSecond;

unsigned char* Bytes(std::string& text) { return reinterpret_cast<unsigned char*>(text.data()); }
const unsigned char* Bytes(std::string_view text) { return reinterpret_cast<const unsigned char*>(text.data()); }
template <std::size_t N> std::string_view View(const std::array<std::uint8_t, N>& bytes) { return {reinterpret_cast<const char*>(bytes.data()), N}; }
template <std::size_t N> std::array<std::uint8_t, N> Take(std::string_view bytes) {
    std::array<std::uint8_t, N> out{};
    std::copy_n(bytes.begin(), N, out.begin());
    return out;
}
std::uint64_t NewId() {
    std::uint64_t id = 0;
    while (id == 0) FillRandom(&id, sizeof id);
    return id;
}

std::string Seal(std::uint8_t type, const Key& key, std::string body) {
    body.resize(kGreeting, '\0');
    std::string packet(1 + kNonce + kGreeting + kTag, '\0');
    packet[0] = static_cast<char>(type);
    FillRandom(packet.data() + 1, kNonce);
    crypto_aead_xchacha20poly1305_ietf_encrypt(Bytes(packet) + 1 + kNonce, nullptr, Bytes(body), body.size(), Bytes(packet), 1, nullptr, Bytes(packet) + 1, key.data());
    return packet;
}
std::optional<std::string> Unseal(const Key& key, std::string_view packet) {
    if (packet.size() != 1 + kNonce + kGreeting + kTag) return std::nullopt;
    std::string body(kGreeting, '\0');
    if (crypto_aead_xchacha20poly1305_ietf_decrypt(Bytes(body), nullptr, nullptr, Bytes(packet) + 1 + kNonce, packet.size() - 1 - kNonce, Bytes(packet), 1, Bytes(packet) + 1, key.data()) != 0) return std::nullopt;
    return body;
}

void PutPlace(ItemWriter& out, const NetAddress& place) {
    out.Raw(View(place.ip));
    out.U8(static_cast<std::uint8_t>(place.port));
    out.U8(static_cast<std::uint8_t>(place.port >> 8));
}
NetAddress GetPlace(std::string_view bytes, std::uint8_t mask = 0) {
    NetAddress place;
    for (std::size_t i = 0; i < 16; ++i) place.ip[i] = static_cast<std::uint8_t>(bytes[i]) ^ mask;
    place.port = static_cast<std::uint16_t>((static_cast<std::uint8_t>(bytes[16]) ^ mask) | (static_cast<std::uint8_t>(bytes[17]) ^ mask) << 8);
    return place;
}

std::uint64_t GetNumber(std::string_view bytes) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < 8; ++i) value |= static_cast<std::uint64_t>(static_cast<unsigned char>(bytes[i])) << (8 * i);
    return value;
}

// 招呼和回答的内容。招呼里 host 为 0，stamp 是来宾发出的时间；回答里 stamp 是把收到的那个时间还回去，
// 为 0 说明房主是自己先发过来的（打洞），还不能证明来宾发的他收得到。
struct Greeting {
    std::uint64_t guest = 0, host = 0;
    Key key{};
    std::uint64_t stamp = 0;
    std::vector<NetAddress> places; // 自己可能在的地方

    [[nodiscard]] std::string Pack() const {
        ItemWriter out;
        out.U8(kVersion);
        out.Id(guest);
        out.Id(host);
        out.Raw(View(key));
        out.Id(stamp);
        const auto count = (std::min)(places.size(), kMaximumPlaces);
        out.U8(static_cast<std::uint8_t>(count));
        for (std::size_t i = 0; i < count; ++i) PutPlace(out, places[i]);
        return out.Take();
    }
    [[nodiscard]] static std::optional<Greeting> Unpack(std::string_view body) {
        constexpr std::size_t kHead = 1 + 8 + 8 + 32 + 8 + 1;
        if (body.size() < kHead || static_cast<std::uint8_t>(body[0]) != kVersion) return std::nullopt;
        Greeting result;
        result.guest = GetNumber(body.substr(1));
        result.host = GetNumber(body.substr(9));
        result.key = Take<32>(body.substr(17));
        result.stamp = GetNumber(body.substr(49));
        const auto count = static_cast<std::size_t>(static_cast<std::uint8_t>(body[57]));
        if (result.guest == 0 || count > kMaximumPlaces || body.size() < kHead + count * kPlaceBytes) return std::nullopt;
        for (std::size_t i = 0; i < count; ++i) result.places.push_back(GetPlace(body.substr(kHead + i * kPlaceBytes)));
        return result;
    }
};

struct Link {
    std::uint64_t guest = 0; // 来宾给这次连接取的编号
    RoomKeyExchange exchange;
    Key other{};             // 对方的公钥
    PacketKeys keys;
    std::unique_ptr<PacketLink> link; // 来宾这边，收到回答才有
    Route route;
    Time trip = 0, since = 0;
    bool open = false; // 已经告诉上层
    bool lost = false; // 来宾：用着的路没有动静，正在重新找
    bool gone = false; // 对方走了，只留着确认他的最后几个包
    Time trustUntil = 0, compareUntil = 0; // 来宾：这条路刚确认过，到这时还没有动静再重新找；比较别的路到什么时候
    Time closeAt = kNever;
    std::vector<NetAddress> places; // 房主：来宾可能在的地方
    Time knockUntil = 0, knockAt = 0;
    std::optional<std::size_t> drain;
};
struct Try { Time nextAt = 0; int times = 0; };
struct Registration {
    Time nextAt = 0, sentAt = -kNever, seenAt = 0;
    int times = 0;
    std::uint64_t receipt = 0; // 服务器给的回执，带上它才算数
    std::optional<NetAddress> seen;
};
} // namespace

struct PacketHub::State {
    Setup setup;
    Key helloKey{}, answerKey{};
    Token tag{};
    std::vector<Socket> sockets;
    std::optional<NetAddress> relay;
    std::map<Peer, Link> links;
    Peer next = 1, turn = 0;
    std::deque<Datagram> ready;
    std::vector<Event> events;
    // 来宾
    Peer dialed = 0;
    std::vector<NetAddress> places;
    std::map<Route, Try> tries;
    std::map<std::uint32_t, Token> tokens;
    // 房主
    std::map<std::uint32_t, Registration> registrations;

    explicit State(const Setup& given) : setup(given), tag(RelayTag(given.room)) {
        for (auto* key : {&helloKey, &answerKey}) {
            std::string text(kPurpose);
            text += key == &helloKey ? "hello" : "answer";
            text += View(setup.room);
            crypto_generichash(key->data(), key->size(), Bytes(text), text.size(), setup.secret.data(), setup.secret.size());
        }
    }
    ~State() { sodium_memzero(&setup.secret, sizeof setup.secret); }

    [[nodiscard]] bool Hosting() const { return setup.role == Role::Host; }
    [[nodiscard]] bool Has(std::uint32_t socket) const { return std::ranges::any_of(sockets, [&](const auto& one) { return one.id == socket; }); }
    [[nodiscard]] Link* Dialed() { const auto found = links.find(dialed); return found == links.end() ? nullptr : &found->second; }
    void Tell(Event::Kind kind, Peer peer, std::string message = {}) { events.push_back({kind, peer, std::move(message)}); }

    // ---- 地址和路 ----
    // 到一个地方可以怎么走：在同一个网段的网卡直接发，没有这样的网卡就从每块有网关的网卡发。
    [[nodiscard]] std::vector<Route> RoutesTo(const NetAddress& place) const {
        std::vector<Route> near, far;
        if (place.port == 0 || place.IsUseless()) return near;
        for (const auto& socket : sockets) {
            if (socket.address.IsV4() != place.IsV4()) continue;
            if (socket.address.SameNet(place, socket.prefix)) near.push_back({socket.id, place, {}});
            else if (socket.outside) far.push_back({socket.id, place, {}});
        }
        return near.empty() ? far : near;
    }
    [[nodiscard]] std::vector<NetAddress> OwnPlaces() const {
        std::vector<NetAddress> own;
        const auto add = [&](const NetAddress& place) { if (std::ranges::find(own, place) == own.end()) own.push_back(place); };
        for (const auto& [socket, one] : registrations) if (one.seen) add(*one.seen);
        for (const bool outside : {true, false}) for (const auto& socket : sockets) if (socket.outside == outside && !socket.address.IsUseless() && !socket.address.IsLoopback()) add(socket.address);
        return own;
    }
    void AddTry(const Route& route, Time at) { if (tries.size() < kMaximumTries) tries.try_emplace(route, Try{at, 0}); }
    void AddTries(Time now) {
        if (relay) for (const auto& socket : sockets) {
            if (!socket.outside || socket.address.IsV4() != relay->IsV4()) continue;
            auto [token, fresh] = tokens.try_emplace(socket.id);
            if (fresh) FillRandom(token->second.data(), token->second.size());
            AddTry({socket.id, *relay, token->second}, now);
        }
        for (const auto& place : places) for (const auto& route : RoutesTo(place)) AddTry(route, now);
    }
    void Learn(const std::vector<NetAddress>& more, Time now) {
        for (const auto& place : more) if (places.size() < 2 * kMaximumPlaces && std::ranges::find(places, place) == places.end()) places.push_back(place);
        AddTries(now);
    }
    void SetSockets(std::vector<Socket> now_, Time now) {
        sockets = std::move(now_);
        std::erase_if(tries, [&](const auto& one) { return !Has(one.first.socket); });
        std::erase_if(registrations, [&](const auto& one) { return !Has(one.first); });
        Refresh(now);
        if (auto* link = Dialed(); link && link->link && !Has(link->route.socket)) Search(*link, now);
    }
    void Refresh(Time now) {
        if (!Hosting()) { if (Dialed()) AddTries(now); return; }
        for (const auto& socket : sockets)
            if (relay && socket.outside && socket.address.IsV4() == relay->IsV4()) registrations.try_emplace(socket.id, Registration{now});
    }

    // ---- 握手 ----
    void Post(const Route& route, std::string bytes, bool hello = false) {
        if (route.token) {
            std::string head(1, static_cast<char>(hello ? kKnock : kCarry));
            if (hello) head += View(tag);
            head += View(*route.token);
            bytes.insert(0, head);
        }
        ready.push_back({route.socket, route.to, std::move(bytes)});
    }
    void SendHello(const Route& route, const Link& link, Time now) {
        Post(route, Seal(kHello, helloKey, Greeting{link.guest, 0, link.exchange.Public(), static_cast<std::uint64_t>(now), OwnPlaces()}.Pack()), true);
    }
    void SendAnswer(const Route& route, const Link& link, std::uint64_t stamp) {
        Post(route, Seal(kAnswer, answerKey, Greeting{link.guest, link.keys.own, link.exchange.Public(), stamp, OwnPlaces()}.Pack()));
    }
    [[nodiscard]] bool Agree(Link& link, const Key& other, std::uint64_t own, std::uint64_t theirs) {
        const auto keys = link.exchange.Agree(kPurpose, setup.role, setup.room, setup.secret, other);
        if (!keys) return false;
        link.other = other;
        link.keys.send = Hosting() ? keys->hostToGuest : keys->guestToHost;
        link.keys.receive = Hosting() ? keys->guestToHost : keys->hostToGuest;
        link.keys.own = own;
        link.keys.other = theirs;
        return true;
    }
    void OnHello(const Route& route, const std::optional<NetAddress>& seen, std::string_view bytes, Time now) {
        const auto body = Unseal(helloKey, bytes);
        const auto hello = body ? Greeting::Unpack(*body) : std::nullopt;
        if (!hello) return;
        auto found = std::ranges::find_if(links, [&](const auto& one) { return one.second.guest == hello->guest; });
        if (found == links.end()) {
            const auto strangers = std::ranges::count_if(links, [](const auto& one) { return !one.second.open; });
            if (links.size() >= kMaximumLinks || static_cast<std::size_t>(strangers) >= kMaximumStrangers) return;
            found = links.try_emplace(next++).first;
            auto& link = found->second;
            if (!Agree(link, hello->key, NewId(), hello->guest)) { links.erase(found); return; }
            link.guest = hello->guest;
            link.route = route;
            link.since = now;
            link.link = std::make_unique<PacketLink>(link.keys, now);
            link.link->Limit(SecureChannel::kMaximumFirstFrame); // 上层同意他进来以后再放宽
        }
        auto& link = found->second;
        if (link.gone || link.other != hello->key) return;
        link.places = hello->places;
        if (seen) link.places.insert(link.places.begin(), *seen);
        SendAnswer(route, link, hello->stamp);
        // 他是托中转带话来的，说明还没有直连：往他可能在的地方都发一份，把自己路由器的口子打开。
        if (route.Relayed()) { link.knockUntil = now + kKnockFor; link.knockAt = (std::max)(link.knockAt, now); }
    }
    void OnAnswer(const Route& route, std::string_view bytes, Time now) {
        auto* link = Dialed();
        const auto body = link && !link->gone ? Unseal(answerKey, bytes) : std::nullopt;
        const auto answer = body ? Greeting::Unpack(*body) : std::nullopt;
        if (!answer || answer->guest != link->guest || answer->host == 0) return;
        const bool same = !link->link || answer->host == link->keys.other;
        if (!same) { // 房主那边重新开过了，原来的连接接不上
            if (link->lost) Leave(dialed, *link, now);
            return;
        }
        if (!link->open || link->lost || link->route.Relayed() || now < link->compareUntil) {
            // 他的包到得了这里，说明这条路朝这边是通的，马上回一个招呼。
            if (answer->stamp == 0) { AddTry(route, now); tries[route].nextAt = (std::min)(tries[route].nextAt, now); }
            Learn(answer->places, now);
        }
        const auto trip = now - static_cast<Time>(answer->stamp);
        if (answer->stamp == 0 || trip < 0 || trip > kStranger) return;
        if (!link->link) {
            if (!Agree(*link, answer->key, link->guest, answer->host)) return;
            link->link = std::make_unique<PacketLink>(link->keys, now, (std::max<Time>)(trip, 1));
            link->route = route;
            link->trip = trip;
            link->open = true;
            link->compareUntil = now + kCompare;
            Tell(Event::Kind::Opened, dialed);
            return;
        }
        if (route == link->route) {
            link->trip = trip;
            if (link->lost) Tell(Event::Kind::Moved, dialed);
            Trust(*link, now);
            return;
        }
        const bool better = link->lost || (link->route.Relayed() && !route.Relayed())
            || (link->route.Relayed() == route.Relayed() && trip < link->trip * 3 / 5 - 3 * kMs);
        if (!better) return;
        link->route = route;
        link->trip = trip;
        Trust(*link, now);
        link->link->Moved(now);
        Tell(Event::Kind::Moved, dialed);
    }
    void OnSealed(const Route& route, std::string_view bytes, Time now) {
        const auto target = PacketLink::Target(bytes);
        const auto found = std::ranges::find_if(links, [&](const auto& one) { return one.second.link && one.second.keys.own == target; });
        if (!target || found == links.end()) return;
        auto& [peer, link] = *found;
        std::vector<std::string> messages;
        const auto got = link.link->Receive(bytes, now, messages);
        if (got == PacketLink::Got::Nothing) return;
        const bool first = !std::exchange(link.open, true);
        if (first) Tell(Event::Kind::Opened, peer);
        if (Hosting() && got == PacketLink::Got::Newest && route != link.route) { // 来宾换了路，跟着换
            link.route = route;
            if (!first) { link.link->Moved(now); Tell(Event::Kind::Moved, peer); }
        }
        if (link.gone) return;
        for (auto& message : messages) Tell(Event::Kind::Message, peer, std::move(message));
        if (link.link->Closed()) Leave(peer, link, now);
    }
    void Receive(std::uint32_t socket, const NetAddress& from, std::string_view bytes, Time now) {
        if (bytes.empty()) return;
        Route route{socket, from, {}};
        std::optional<NetAddress> seen;
        auto kind = static_cast<std::uint8_t>(bytes[0]);
        if (relay && from == *relay) {
            if (kind == kSeen && bytes.size() == 2 + 8 + kPlaceBytes) {
                const auto found = registrations.find(socket);
                if (found == registrations.end()) return;
                auto& one = found->second;
                const auto receipt = GetNumber(bytes.substr(2));
                if (bytes[1] == 1) { one.seen = GetPlace(bytes.substr(10), 0xFF); one.seenAt = now; }
                else if (bytes[1] == 0 && receipt != one.receipt) one.nextAt = now; // 回执不对：换上新的，马上再来一次
                else if (bytes[1] >= 2) one.seen.reset(); // 满了，或者已经有后接手的房主
                one.receipt = receipt;
                return;
            }
            const std::size_t head = kind == kVisitor ? 1 + 16 + kPlaceBytes : 1 + 16;
            if ((kind != kVisitor && kind != kCarry) || bytes.size() <= head) return;
            route.token = Take<16>(bytes.substr(1));
            if (kind == kVisitor) seen = GetPlace(bytes.substr(17), 0xFF);
            bytes.remove_prefix(head);
            kind = static_cast<std::uint8_t>(bytes[0]);
        }
        if (kind == kHello && Hosting()) OnHello(route, seen, bytes, now);
        else if (kind == kAnswer && !Hosting()) OnAnswer(route, bytes, now);
        else OnSealed(route, bytes, now);
    }

    // ---- 时间 ----
    void Leave(Peer peer, Link& link, Time now) {
        if (std::exchange(link.gone, true)) return;
        link.closeAt = (std::min)(link.closeAt, now + kLinger);
        Tell(Event::Kind::Gone, peer);
    }
    void Search(Link& link, Time now) {
        if (!std::exchange(link.lost, true)) Tell(Event::Kind::Lost, dialed);
        link.compareUntil = now + kCompare;
        for (auto& [route, one] : tries) one = {now, 0};
    }
    [[nodiscard]] static Time Patience(const Link& link) { return (std::max)(1500 * kMs, 5 * link.trip); }
    static void Trust(Link& link, Time now) { link.lost = false; link.trustUntil = now + Patience(link); }
    // 一条路隔多久试一次；不用试时为 kNever。
    [[nodiscard]] static Time Every(const Link& link, const Try& one, Time now) {
        if (link.gone) return kNever;
        if (link.link && !link.lost && !link.route.Relayed() && now >= link.compareUntil) return kNever; // 直连用得好好的
        return one.times < 12 ? kTryEvery : one.times < 25 || !link.link || link.lost ? kSecond : 10 * kSecond;
    }
    void Tick(Time now) {
        for (auto it = links.begin(); it != links.end();) {
            auto& [peer, link] = *it;
            const bool closing = link.closeAt != kNever;
            if (link.link && !link.gone && (link.link->Broken() || now - link.link->Heard() >= kSilence)) { link.closeAt = now; Tell(Event::Kind::Gone, peer); link.gone = true; }
            if (closing && !link.gone && (now >= link.closeAt || !link.link || link.link->Quiet())) { link.closeAt = now; Tell(Event::Kind::Gone, peer); link.gone = true; }
            if ((link.gone && now >= link.closeAt) || (Hosting() && !link.open && now - link.since >= kStranger)) { it = links.erase(it); continue; }
            if (link.drain && link.link->Waiting(PacketLink::Lane::Bulk) <= *link.drain) { link.drain.reset(); Tell(Event::Kind::Drained, peer); }
            if (link.knockUntil > now && link.knockAt <= now) {
                for (const auto& place : link.places) for (const auto& route : RoutesTo(place)) SendAnswer(route, link, 0);
                link.knockAt = now + kTryEvery;
            }
            ++it;
        }
        if (auto* link = Dialed()) {
            if (link->link && !link->lost && !link->gone && now >= link->trustUntil && link->link->Unanswered(now) >= Patience(*link)) Search(*link, now);
            for (auto& [route, one] : tries) {
                const auto every = Every(*link, one, now);
                if (every == kNever || one.nextAt > now) continue;
                SendHello(route, *link, now);
                one.nextAt = now + every;
                ++one.times;
            }
        }
        // 有人忽然没了回音，可能是自己的公网地址变了：早点重新登记，他才能经中转找过来。
        const bool alone = std::ranges::any_of(links, [&](const auto& one) { return one.second.open && !one.second.gone && one.second.link->Unanswered(now) > kLonely; });
        for (auto& [socket, one] : registrations) {
            if (alone) one.nextAt = (std::min)(one.nextAt, (std::max)(now, one.sentAt + kLonely));
            if (!relay || one.nextAt > now) continue;
            one.sentAt = now;
            std::string bytes(1, static_cast<char>(kRegister));
            bytes += View(tag);
            bytes += View(setup.owner);
            for (const auto number : {setup.rank, one.receipt}) for (int i = 0; i < 8; ++i) bytes.push_back(static_cast<char>(number >> (8 * i)));
            ready.push_back({socket, *relay, std::move(bytes)});
            const bool known = one.seen && now - one.seenAt < 3 * kRegisterEvery;
            if (!known) one.seen.reset();
            one.nextAt = now + (known ? kRegisterEvery : one.times < 5 ? 300 * kMs : 5 * kSecond);
            ++one.times;
        }
    }
    std::optional<Datagram> Next(Time now) {
        Tick(now);
        const auto pop = [&]() -> std::optional<Datagram> {
            if (ready.empty()) return std::nullopt;
            auto one = std::move(ready.front());
            ready.pop_front();
            return one;
        };
        if (!ready.empty()) return pop();
        // 每条连接轮着发，谁也不会被别人的大文件挡住。
        auto it = links.upper_bound(turn);
        for (std::size_t i = 0; i < links.size(); ++i, ++it) {
            if (it == links.end()) it = links.begin();
            if (!it->second.link) continue;
            if (auto packet = it->second.link->NextPacket(now)) {
                turn = it->first;
                Post(it->second.route, std::move(*packet));
                return pop();
            }
        }
        return std::nullopt;
    }
    [[nodiscard]] Time NextTime(Time now) const {
        if (!ready.empty()) return now;
        auto at = kNever;
        const auto by = [&](Time time) { at = (std::min)(at, time); };
        for (const auto& [peer, link] : links) {
            by(link.closeAt);
            if (Hosting() && !link.open) by(link.since + kStranger);
            if (link.knockUntil > now) by(link.knockAt);
            if (!link.link) continue;
            by(link.link->NextTime(now));
            if (!link.gone) by(link.link->Heard() + kSilence);
        }
        if (const auto found = links.find(dialed); found != links.end()) {
            const auto& link = found->second;
            if (link.link && !link.lost && !link.gone) if (const auto waited = link.link->Unanswered(now); waited > 0) by((std::max)(now + Patience(link) - waited, link.trustUntil));
            for (const auto& [route, one] : tries) if (Every(link, one, now) != kNever) by(one.nextAt);
        }
        if (relay) for (const auto& [socket, one] : registrations) by(one.nextAt);
        return (std::max)(at, now);
    }
};

PacketHub::PacketHub(const Setup& setup) : state_(std::make_unique<State>(setup)) {}
PacketHub::~PacketHub() = default;

PacketHub::Token PacketHub::RelayTag(const RoomId& room) {
    std::string text = "audastra relay ";
    text += View(room);
    return DigestOf(text);
}

void PacketHub::SetSockets(std::vector<Socket> sockets, Time now) { state_->SetSockets(std::move(sockets), now); }
void PacketHub::SetRelay(std::optional<NetAddress> relay, Time now) {
    if (state_->relay == relay) return;
    state_->relay = relay;
    state_->registrations.clear();
    std::erase_if(state_->tries, [](const auto& one) { return one.first.Relayed(); });
    state_->Refresh(now);
}

void PacketHub::SetRank(std::uint64_t rank, Time now) {
    state_->setup.rank = rank;
    for (auto& [socket, one] : state_->registrations) one.nextAt = now;
}

PacketHub::Peer PacketHub::Dial(std::vector<NetAddress> places, Time now) {
    state_->links.clear();
    state_->tries.clear();
    state_->tokens.clear();
    state_->places = std::move(places);
    const auto peer = state_->dialed = state_->next++;
    auto& link = state_->links[peer];
    link.guest = NewId();
    link.since = now;
    state_->AddTries(now);
    return peer;
}

void PacketHub::AddPlaces(const std::vector<NetAddress>& places, Time now) { if (state_->Dialed()) state_->Learn(places, now); }
void PacketHub::Receive(std::uint32_t socket, const NetAddress& from, std::string_view bytes, Time now) { state_->Receive(socket, from, bytes, now); }
std::optional<PacketHub::Datagram> PacketHub::Next(Time now) { return state_->Next(now); }
PacketHub::Time PacketHub::NextTime(Time now) const { return state_->NextTime(now); }
std::vector<PacketHub::Event> PacketHub::TakeEvents() { return std::exchange(state_->events, {}); }

void PacketHub::Send(Peer peer, PacketLink::Lane lane, const PackedMessage& message) {
    const auto found = state_->links.find(peer);
    if (found == state_->links.end() || !found->second.link || found->second.gone) return;
    auto& link = found->second;
    link.link->Send(lane, message);
    if (lane == PacketLink::Lane::Talk && link.link->Waiting(lane) > kLongestQueue) state_->Leave(peer, link, 0);
}
void PacketHub::SendLatest(Peer peer, std::uint32_t slot, const PackedMessage& message) {
    if (const auto found = state_->links.find(peer); found != state_->links.end() && found->second.link) found->second.link->SendLatest(slot, message);
}
void PacketHub::Limit(Peer peer, std::size_t bytes) {
    if (const auto found = state_->links.find(peer); found != state_->links.end() && found->second.link) found->second.link->Limit(bytes);
}
void PacketHub::WhenDrained(Peer peer, std::size_t bytes) {
    if (const auto found = state_->links.find(peer); found != state_->links.end() && found->second.link) found->second.drain = bytes;
}
void PacketHub::Close(Peer peer, Time now) {
    const auto found = state_->links.find(peer);
    if (found == state_->links.end() || found->second.closeAt != kNever) return;
    found->second.closeAt = now + kGoodbye;
    if (found->second.link) found->second.link->Close();
}
void PacketHub::Drop(Peer peer) { state_->links.erase(peer); }

std::size_t PacketHub::Waiting(Peer peer, PacketLink::Lane lane) const {
    const auto found = state_->links.find(peer);
    return found != state_->links.end() && found->second.link ? found->second.link->Waiting(lane) : 0;
}
std::optional<PacketHub::Info> PacketHub::GetInfo(Peer peer) const {
    const auto found = state_->links.find(peer);
    if (found == state_->links.end() || !found->second.link) return std::nullopt;
    return Info{found->second.route, found->second.link->GetHealth(), found->second.lost};
}
std::vector<NetAddress> PacketHub::Seen() const {
    std::vector<NetAddress> seen;
    for (const auto& [socket, one] : state_->registrations) if (one.seen) seen.push_back(*one.seen);
    return seen;
}

} // namespace War3Map::Collab
