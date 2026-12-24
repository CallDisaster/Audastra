#include "War3MapCore/Match/MatchServer.h"

#include "GamePacket.h"
#include "LoopbackPort.h"

#include <algorithm>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <utility>

namespace War3Map::Match {
namespace {
using Time = LoopbackPort::Time;
using Link = LoopbackPort::Link;
constexpr Link kMembers = 0x80000000u; // 房间里的人占编号的上一半，本机连过来的从 1 起
} // namespace

struct MatchServer::State final : LoopbackPort::Handler {
    Setup setup;
    GameHost host;
    std::set<Link> links; // 连着的，本机的和房间里的都在
    std::set<Link> done;  // 房间里已经断开的：他的话说完了就不会再接上，路上还有的不听，也不等他
    std::mutex mutex; // 管下面两个
    std::vector<GameHost::News> news;
    GameHost::Tally tally;
    std::unique_ptr<LoopbackPort> port; // 最后一个声明：先停线程，别的才能没

    explicit State(Setup given) : setup(std::move(given)), host(setup.game) {}

    void Cut(Link link, Time now) { // 这边要他断开
        if (!(link & kMembers)) port->Close(link);
        else if (setup.toMember) setup.toMember(link & ~kMembers, {});
        Leave(link, now);
    }
    void Leave(Link link, Time now) {
        links.erase(link);
        host.Close(link, now);
        if (!(link & kMembers)) return;
        done.insert(link);
        host.Skip(PlayerOf(link), now);
    }
    [[nodiscard]] std::size_t PlayerOf(Link link) const {
        const auto at = std::ranges::find(setup.members, link & ~kMembers);
        return at == setup.members.end() ? GameHost::kNobody : static_cast<std::size_t>(at - setup.members.begin());
    }
    void Opened(Link link, Time now) override {
        links.insert(link);
        host.Open(link, now);
    }
    bool Received(Link link, std::string_view bytes, Time now) override { return host.Receive(link, bytes, now); }
    void Closed(Link link, Time now) override { Leave(link, now); }
    Time Tick(Time now) override {
        host.Advance(now);
        for (const auto link : links) {
            auto bytes = host.Take(link);
            if (bytes.empty()) continue;
            if (!(link & kMembers)) port->Send(link, bytes);
            else if (setup.toMember) setup.toMember(link & ~kMembers, std::move(bytes));
        }
        for (const auto link : host.Unwanted(now)) Cut(link, now);
        auto fresh = host.TakeNews();
        {
            const std::lock_guard lock(mutex);
            tally = host.Count();
            news.insert(news.end(), std::make_move_iterator(fresh.begin()), std::make_move_iterator(fresh.end()));
        }
        if (!fresh.empty() && setup.changed) setup.changed();
        return host.Next();
    }
};

MatchServer::MatchServer(std::unique_ptr<State> state) : state_(std::move(state)) {}
MatchServer::~MatchServer() = default;

Result<std::unique_ptr<MatchServer>> MatchServer::Open(Setup setup) {
    auto state = std::make_unique<State>(std::move(setup));
    auto port = LoopbackPort::Open(*state);
    if (!port.Succeeded()) return {std::nullopt, std::move(port.diagnostics)};
    state->port = std::move(*port.value);
    state->port->Run();
    return Result<std::unique_ptr<MatchServer>>::Success(std::unique_ptr<MatchServer>(new MatchServer(std::move(state))));
}
std::uint16_t MatchServer::Port() const noexcept { return state_->port->Port(); }
std::string MatchServer::Announcement(std::size_t player) const { return state_->host.Announcement(player, Port()); }
void MatchServer::Start() { state_->port->Post([state = state_.get()](Time now) { state->host.Start(now); }); }
void MatchServer::GoOn() { state_->port->Post([state = state_.get()](Time now) { state->host.GoOn(now); }); }
void MatchServer::FromMember(Member member, std::string bytes) {
    state_->port->Post([state = state_.get(), link = kMembers | member, bytes = std::move(bytes)](Time now) {
        const auto player = state->PlayerOf(link);
        if (player == GameHost::kNobody || state->done.contains(link)) return;
        if (bytes.empty()) { state->Leave(link, now); return; }
        if (state->links.insert(link).second) state->host.Open(link, now, player);
        if (!state->Received(link, bytes, now)) state->Cut(link, now);
    });
}
std::vector<GameHost::News> MatchServer::TakeNews() {
    const std::lock_guard lock(state_->mutex);
    return std::exchange(state_->news, {});
}
GameHost::Tally MatchServer::Count() const {
    const std::lock_guard lock(state_->mutex);
    return state_->tally;
}

struct MatchDoor::State final : LoopbackPort::Handler {
    Setup setup;
    std::map<Link, std::string> in; // 连着的，和各自没收全的
    std::optional<Link> game;       // 对上暗号的那一条
    std::string back;               // 主机说的，没收全的
    std::unique_ptr<LoopbackPort> port;

    explicit State(Setup given) : setup(std::move(given)) {}

    [[nodiscard]] bool IsOurs(const Framed& packet) const { // 第一句必须是“我来加入”，暗号还要对
        if (packet.kind != Packet::Join || packet.body.size() < 8) return false;
        std::uint32_t key = 0;
        for (int i = 3; i >= 0; --i) key = key << 8 | static_cast<std::uint8_t>(packet.body[4 + static_cast<std::size_t>(i)]);
        return key == setup.key;
    }
    // 从 bytes 里取出完整的、允许的包，接起来放进 out；说的不是游戏的话时返回 false。
    template <class Allow> [[nodiscard]] static bool Sift(std::string& bytes, std::string& out, Allow allow) {
        bool broken = false;
        std::size_t at = 0;
        while (const auto packet = NextPacket(std::string_view(bytes).substr(at), broken)) {
            if (!allow(*packet)) return false;
            out += packet->whole;
            at += packet->whole.size();
        }
        bytes.erase(0, at);
        return !broken;
    }
    void Forget() {
        in.erase(*game);
        game.reset();
        back.clear();
    }
    void Opened(Link link, Time) override { in[link]; }
    bool Received(Link link, std::string_view bytes, Time) override {
        if (game && *game != link) return false; // 已经有一个了
        std::string out;
        const bool fine = Sift(in[link] += bytes, out, [&](const Framed& packet) {
            if (!game && !IsOurs(packet)) return false;
            game = link;
            return FromGame(packet.kind);
        });
        if (!out.empty()) setup.toHost(std::move(out));
        return fine;
    }
    void Closed(Link link, Time) override {
        if (game != link) { in.erase(link); return; }
        Forget();
        setup.toHost({});
    }
    Time Tick(Time) override { return LoopbackPort::kNever; }
};

MatchDoor::MatchDoor(std::unique_ptr<State> state) : state_(std::move(state)) {}
MatchDoor::~MatchDoor() = default;

Result<std::unique_ptr<MatchDoor>> MatchDoor::Open(Setup setup) {
    auto state = std::make_unique<State>(std::move(setup));
    auto port = LoopbackPort::Open(*state);
    if (!port.Succeeded()) return {std::nullopt, std::move(port.diagnostics)};
    state->port = std::move(*port.value);
    state->port->Run();
    return Result<std::unique_ptr<MatchDoor>>::Success(std::unique_ptr<MatchDoor>(new MatchDoor(std::move(state))));
}
std::uint16_t MatchDoor::Port() const noexcept { return state_->port->Port(); }
void MatchDoor::FromHost(std::string bytes) {
    state_->port->Post([state = state_.get(), bytes = std::move(bytes)](Time) {
        if (!state->game) return;
        std::string out;
        const bool fine = !bytes.empty() && State::Sift(state->back += bytes, out, [](const Framed& packet) { return War3Map::Match::FromHost(packet.kind); });
        state->port->Send(*state->game, out);
        if (fine) return;
        state->port->Close(*state->game);
        state->Forget();
    });
}

} // namespace War3Map::Match
