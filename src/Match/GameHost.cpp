#include "War3MapCore/Match/GameHost.h"

#include "GamePacket.h"

#include <algorithm>
#include <map>
#include <utility>

namespace War3Map::Match {
namespace {
constexpr std::size_t kActionBytes = 1452;           // 一个操作包里最多装这么多，再多就分成几个
constexpr std::size_t kUnread = 4 * 1024 * 1024;     // 对方不收，攒到这么多就断开
constexpr std::size_t kWaitingActions = 1024 * 1024; // 一个人的操作攒到这么多还没轮到发就断开他：游戏一步只有几十个字节，等慢的人时一个都不发
constexpr std::size_t kLongestLine = 1024;           // 一句聊天最长多少字节
constexpr std::size_t kMostSplits = 32;              // 分组变来变去时最多说几次，以后只数步数
constexpr std::size_t kMostJoins = 100;              // 开局以前一个人最多进来几次
constexpr GameHost::Time kPingEvery = 5'000, kNameWithin = 10'000;
constexpr GameHost::Time kSettle = 1'000;           // 人齐以后停一下再开局：最后一个人的画面还在往房间里走
constexpr GameHost::Time kBehind = 3'000;            // 落后这么久就停下来等他
constexpr GameHost::Time kLineEvery = 250, kLines = 20 * kLineEvery; // 聊天：250 毫秒攒下一句，最多攒 20 句，再多的不转
constexpr std::uint32_t kFull = 9, kStarted = 10;    // 不让进的原因
constexpr std::uint32_t kLost = 1;                   // 走的原因：断线

struct Writer {
    std::string bytes;
    Writer& U8(std::uint32_t value) { bytes += static_cast<char>(value); return *this; }
    Writer& U16(std::uint32_t value) { return U8(value).U8(value >> 8); }
    Writer& U32(std::uint32_t value) { return U16(value).U16(value >> 16); }
    Writer& Raw(std::string_view value) { bytes += value; return *this; }
    Writer& Text(std::string_view value) { bytes += value; bytes += '\0'; return *this; }
    Writer& Address() { return U16(2).U16(0).U32(0).U32(0).U32(0); } // 空的网络地址：不让他们互相直连
};
struct Reader {
    std::string_view bytes;
    bool ok = true;
    std::uint32_t U8() {
        if (bytes.empty()) { ok = false; return 0; }
        const auto value = static_cast<std::uint8_t>(bytes.front());
        bytes.remove_prefix(1);
        return value;
    }
    std::uint32_t U16() { const auto low = U8(); return low | U8() << 8; }
    std::uint32_t U32() { const auto low = U16(); return low | U16() << 16; }
    std::string_view Take(std::size_t size) {
        if (bytes.size() < size) { ok = false; size = bytes.size(); }
        const auto part = bytes.substr(0, size);
        bytes.remove_prefix(size);
        return part;
    }
    std::string_view Text() {
        const auto end = bytes.find('\0');
        if (end == bytes.npos) { ok = false; return {}; }
        const auto part = bytes.substr(0, end);
        bytes.remove_prefix(end + 1);
        return part;
    }
};
std::string Pack(Packet kind, std::string_view body = {}) {
    Writer out;
    out.Raw({&kMark, 1}).U8(static_cast<std::uint8_t>(kind)).U16(static_cast<std::uint32_t>(body.size() + kHeader)).Raw(body);
    return std::move(out.bytes);
}
// 公告里的地图信息不能有 0：每 7 个字节前面加一个字节，记下哪些加过一。
// 1.23 起才核对 SHA-1，更早的版本没有这一段。
std::string_view Sha1Bytes(const GameHost::Setup& setup) {
    const auto& sha1 = setup.check.sha1;
    return {reinterpret_cast<const char*>(sha1.data()), setup.version < 23 ? 0 : sha1.size()};
}
std::string WithoutZeros(std::string_view bytes) {
    std::string out;
    for (std::size_t at = 0; at < bytes.size(); at += 7) {
        const auto group = bytes.substr(at, 7);
        std::uint8_t mask = 1;
        for (std::size_t i = 0; i < group.size(); ++i) if (group[i] & 1) mask |= static_cast<std::uint8_t>(2u << i);
        out += static_cast<char>(mask);
        for (const char byte : group) out += static_cast<char>(byte | 1);
    }
    return out;
}
std::uint32_t Crc32(std::string_view bytes) {
    std::uint32_t value = ~0u;
    for (const char byte : bytes) {
        value ^= static_cast<std::uint8_t>(byte);
        for (int bit = 0; bit < 8; ++bit) value = value & 1 ? 0xEDB88320u ^ value >> 1 : value >> 1;
    }
    return ~value;
}
} // namespace

struct GameHost::State {
    struct Player {
        std::optional<Link> link; // 正连着的那一条
        std::string name;
        bool right = false, wrong = false, loaded = false, gone = false; // 地图对得上；说过对不上了；读完图了；开局以后走了
        std::uint64_t steps = 0;                         // 走完了几步
        Time slowSince = kNever;
        bool drop = false;                               // 他说不等慢的人了
        std::uint8_t Id(std::size_t index) const { return static_cast<std::uint8_t>(index + 1); }
    };
    struct Dues { // 一个人用掉的份额，走了再来也接着算
        std::size_t joins = 0, waiting = 0;  // 进来过几次；还没轮到发的操作有多少字节
        Time talked = INT64_MIN / 2;         // 聊天的份额用到了哪个时刻
        bool absent = false;                 // 不会来了
    };
    struct Peer {
        std::string in, out;
        std::size_t player = kNobody;
        bool left = false;          // 他说过要走了，后面再说什么都不算
        Time since = 0;
        std::size_t only = kNobody; // 他只能是这一个；kNobody：看他说的暗号
    };

    Setup setup;
    Stage stage = Stage::Gathering;
    std::vector<Player> players;
    std::vector<Dues> dues; // 与 players 同序
    std::map<Link, Peer> peers;
    std::vector<std::pair<std::uint8_t, std::string>> actions;                 // 还没发出去的操作
    std::map<std::uint64_t, std::map<std::size_t, std::uint32_t>> checks;      // 每一步各家的校验值，齐了就比
    std::vector<std::vector<std::size_t>> sides;                              // 上次说过的分组
    std::vector<News> news;
    std::size_t splits = 0;  // 说过几次不同步
    std::uint64_t steps = 0; // 发出了几步
    std::uint64_t compared = 0, apart = 0, last = 0; // 见 Tally
    Time next = kNever, begin = kNever, pinged = -kPingEvery;
    Time since = kNever; // 从什么时候起在等人进来；开局以后是等人读图

    [[nodiscard]] bool In(std::size_t index) const { return players[index].link && players[index].right; }
    [[nodiscard]] Time Played() const { return static_cast<Time>(steps) * setup.interval; }
    void Tell(News::Kind kind, std::size_t player = kNobody, std::uint32_t reason = 0) { news.push_back({kind, player, reason, Played(), {}}); }
    // 发给坐下了的每个人，except 除外。
    void ToAll(std::string_view packet, std::size_t except = kNobody) {
        for (auto& [link, peer] : peers) if (peer.player != kNobody && peer.player != except) peer.out += packet;
    }
    template <class Test> [[nodiscard]] bool EveryoneIn(Test test) const {
        bool any = false;
        for (std::size_t i = 0; i < players.size(); ++i) {
            if (!players[i].link) continue;
            if (!test(players[i])) return false;
            any = true;
        }
        return any;
    }

    [[nodiscard]] std::string SeatBytes() const {
        Writer out;
        out.U8(static_cast<std::uint32_t>(setup.table.seats.size()));
        for (std::size_t seat = 0; seat < setup.table.seats.size(); ++seat) {
            const auto& one = setup.table.seats[seat];
            const auto at = std::ranges::find(setup.seats, seat);
            const auto index = static_cast<std::size_t>(at - setup.seats.begin());
            const bool taken = at != setup.seats.end() && players[index].link;
            // 编号、地图到位没有（100 到位，255 不知道）、开着还是坐了人、是不是电脑、队伍、颜色、种族、电脑难度、生命百分比
            out.U8(taken ? players[index].Id(index) : 0).U8(taken && players[index].right ? 100 : 255).U8(taken || one.computer ? 2 : 0)
                .U8(one.computer).U8(one.team).U8(one.colour).U8(one.race).U8(one.skill).U8(100);
        }
        out.U32(setup.seed).U8(setup.table.layout).U8(static_cast<std::uint32_t>(setup.table.seats.size()));
        return std::move(out.bytes);
    }
    void SendSeats() {
        const auto seats = SeatBytes();
        ToAll(Pack(Packet::Seats, Writer{}.U16(static_cast<std::uint32_t>(seats.size())).Raw(seats).bytes));
    }
    [[nodiscard]] std::string About(std::size_t index) const {
        return Pack(Packet::Player, Writer{}.U32(2).U8(players[index].Id(index)).Text(players[index].name).U16(1).Address().Address().bytes);
    }

    [[nodiscard]] bool Join(Link link, Peer& peer, Reader in) {
        in.U32(); // 这一局在他那边的编号
        const auto index = static_cast<std::size_t>(in.U32() - setup.key);
        in.U8();
        in.U16();
        in.U32();
        const auto name = in.Text();
        if (!in.ok || peer.player != kNobody || index >= players.size() || (peer.only != kNobody && peer.only != index) || name.empty() || name.size() > kMaximumName
            || std::ranges::any_of(name, [](char one) { return static_cast<unsigned char>(one) < 0x20; }) || ++dues[index].joins > kMostJoins) return false;
        auto& player = players[index];
        if (stage != Stage::Gathering || player.link) {
            peer.out += Pack(Packet::Refused, Writer{}.U32(player.link ? kFull : kStarted).bytes);
            return true;
        }
        player = Player{link, setup.names.empty() ? std::string(name) : setup.names.at(index)};
        peer.player = index;
        const auto seats = SeatBytes();
        peer.out += Pack(Packet::Seated, Writer{}.U16(static_cast<std::uint32_t>(seats.size())).Raw(seats).U8(player.Id(index)).Address().bytes);
        for (std::size_t other = 0; other < players.size(); ++other) if (other != index && players[other].link) peer.out += About(other);
        const auto& check = setup.check;
        peer.out += Pack(Packet::CheckMap, Writer{}.U32(1).Text(setup.PathOf(index)).U32(check.size).U32(check.crc).U32(check.hash).Raw(Sha1Bytes(setup)).bytes);
        ToAll(About(index), index);
        SendSeats();
        return true;
    }
    [[nodiscard]] bool OwnMap(std::size_t index, Reader in) {
        in.U32();
        const auto state = in.U8();
        const auto size = in.U32();
        auto& player = players[index];
        if (!in.ok || stage != Stage::Gathering || player.right) return in.ok;
        if (state != 1 || size != setup.check.size) {
            if (!std::exchange(player.wrong, true)) Tell(News::Kind::WrongMap, index);
            return true;
        }
        player.right = true;
        Tell(News::Kind::Arrived, index);
        SendSeats();
        return true;
    }
    void Begin(Time now) {
        if (stage != Stage::Gathering) return;
        // 地图不对的进不了这一局。
        for (auto& [link, peer] : peers) if (peer.player != kNobody && !players[peer.player].right) {
            peer.out += Pack(Packet::Refused, Writer{}.U32(kStarted).bytes);
            ToAll(Pack(Packet::Left, Writer{}.U8(players[peer.player].Id(peer.player)).U32(kLost).bytes), peer.player);
            players[peer.player].link.reset();
            peer.player = kNobody;
        }
        if (!EveryoneIn([](const auto&) { return true; })) return;
        SendSeats();
        ToAll(Pack(Packet::CountdownStart) + Pack(Packet::CountdownEnd));
        stage = Stage::Loading;
        since = now;
        Tell(News::Kind::Started);
    }
    void Ready(Time now) {
        if (stage != Stage::Loading || !EveryoneIn([](const auto& player) { return player.loaded; })) return;
        stage = Stage::Playing;
        next = now + setup.interval;
        Tell(News::Kind::Playing);
    }
    void Chat(std::size_t index, Reader in, Time now) {
        const auto count = in.U8();
        const auto to = in.Take(count);
        in.U8(); // 他自己的编号，以连接为准
        const auto kind = in.U8();
        if (kind != 0x10 && kind != 0x20) return; // 换队伍、颜色、种族：座位是定好的
        const auto scope = kind == 0x20 ? in.Take(4) : std::string_view{};
        const auto text = in.Text();
        if (!in.ok || text.size() > kLongestLine) return;
        auto& talked = dues[index].talked;
        talked = (std::max)(talked, now - kLines) + kLineEvery;
        if (talked > now) { talked -= kLineEvery; return; }
        for (auto& [link, peer] : peers) {
            if (peer.player == kNobody || peer.player == index || to.find(static_cast<char>(players[peer.player].Id(peer.player))) == to.npos) continue;
            peer.out += Pack(Packet::Chat, Writer{}.U8(count).Raw(to).U8(players[index].Id(index)).U8(kind).Raw(scope).Text(text).bytes);
        }
    }
    void Compare() { // 走到同一步的人齐了就比
        while (!checks.empty()) {
            auto& [step, row] = *checks.begin();
            for (std::size_t i = 0; i < players.size(); ++i) if (players[i].link && !row.contains(i)) return;
            std::map<std::uint32_t, std::vector<std::size_t>> groups;
            for (const auto& [index, value] : row) if (players[index].link) groups[value].push_back(index);
            std::vector<std::vector<std::size_t>> now;
            for (auto& [value, group] : groups) now.push_back(std::move(group));
            if (row.size() > 1) { ++compared; last = step; }
            apart += now.size() > 1;
            std::ranges::sort(now);
            if (now.size() > 1 && now != sides) {
                sides = now;
                if (++splits <= kMostSplits) news.push_back({News::Kind::OutOfStep, kNobody, 0, static_cast<Time>(step) * setup.interval, std::move(now)});
            }
            checks.erase(checks.begin());
        }
    }
    void Depart(std::size_t index, std::uint32_t reason, Time now) {
        auto& player = players[index];
        const bool slow = player.slowSince != kNever;
        player.link.reset();
        player.gone = stage != Stage::Gathering;
        if (slow) ToAll(Pack(Packet::LagStop, Writer{}.U8(player.Id(index)).U32(static_cast<std::uint32_t>(now - player.slowSince)).bytes), index);
        player.slowSince = kNever;
        std::erase_if(actions, [id = player.Id(index)](const auto& one) { return one.first == id; }); // 已经走了的人不再有操作
        ToAll(Pack(Packet::Left, Writer{}.U8(player.Id(index)).U32(reason).bytes), index);
        if (stage == Stage::Gathering) { player = Player{}; SendSeats(); }
        Tell(News::Kind::Left, index, reason);
        for (auto& [step, row] : checks) row.erase(index);
        Compare();
        Ready(now);
        CloseIfEmpty();
    }
    void CloseIfEmpty(bool late = false) { // 没有人在里面，也不会再有人来。late：等的时间到了
        for (std::size_t i = 0; i < players.size(); ++i) if (players[i].link || (stage == Stage::Gathering && !late && !dues[i].absent)) return;
        if (std::exchange(stage, Stage::Over) == Stage::Over) return;
        next = kNever;
        Tell(News::Kind::Over);
    }
    void Dismiss(std::size_t index, Time now) { // 不要他了；他的连接由外面断开，见 Unwanted
        if (const auto peer = peers.find(*players[index].link); peer != peers.end()) peer->second.player = kNobody;
        Depart(index, kLost, now);
    }
    void DismissUnloaded(Time now) {
        for (std::size_t i = 0; i < players.size(); ++i) if (players[i].link && !players[i].loaded) Dismiss(i, now);
    }
    [[nodiscard]] bool Hear(Link link, Peer& peer, Packet kind, Reader in, Time now) {
        if (peer.left) return true;
        if (kind == Packet::Join) return Join(link, peer, in);
        if (peer.player == kNobody) return false;
        const auto index = peer.player;
        auto& player = players[index];
        switch (kind) {
        case Packet::HaveMap: return OwnMap(index, in);
        case Packet::Leave: {
            const auto reason = in.U32();
            peer.out += Pack(Packet::LeaveSeen);
            peer.left = true;
            peer.player = kNobody;
            Depart(index, reason ? reason : kLost, now);
            return true;
        }
        case Packet::SelfLoaded:
            if (stage != Stage::Loading || player.loaded) return true;
            player.loaded = true;
            ToAll(Pack(Packet::Loaded, Writer{}.U8(player.Id(index)).bytes));
            Tell(News::Kind::Loaded, index);
            Ready(now);
            return true;
        case Packet::Action:
            in.U32(); // 他算的校验和
            if (!in.ok || stage != Stage::Playing || in.bytes.empty() || in.bytes.size() > kActionBytes - 3) return in.ok;
            if ((dues[index].waiting += in.bytes.size()) > kWaitingActions) return false;
            actions.emplace_back(player.Id(index), in.bytes);
            return true;
        case Packet::Step: {
            in.U8();
            const auto value = in.U32();
            if (!in.ok || stage != Stage::Playing) return in.ok;
            if (player.steps >= steps) return false; // 没发过的步子
            checks[++player.steps][index] = value;
            Compare();
            return true;
        }
        case Packet::Say: Chat(index, in, now); return true;
        case Packet::DropSlow: player.drop = true; return true;
        default: return true; // 量延迟的回音、互相直连的结果之类
        }
    }
    void SendStep() {
        std::string body;
        const auto flush = [&](Packet kind, Time interval) {
            Writer out;
            out.U16(static_cast<std::uint32_t>(interval));
            if (!body.empty()) out.U16(Crc32(body)).Raw(body);
            ToAll(Pack(kind, out.bytes));
            body.clear();
        };
        for (const auto& [id, bytes] : actions) {
            if (body.size() + bytes.size() + 3 > kActionBytes) flush(Packet::MoreActions, 0);
            body += Writer{}.U8(id).U16(static_cast<std::uint32_t>(bytes.size())).Raw(bytes).bytes;
        }
        actions.clear();
        for (auto& one : dues) one.waiting = 0;
        flush(Packet::Actions, setup.interval);
        ++steps;
    }
    void Watch(Time now) { // 谁跟不上了，谁又跟上了
        const auto limit = static_cast<std::uint64_t>((std::max)(kBehind / setup.interval, Time{2}));
        Writer late;
        std::uint32_t count = 0;
        for (std::size_t i = 0; i < players.size(); ++i) {
            auto& player = players[i];
            if (!player.link) continue;
            const auto behind = steps - player.steps;
            if (player.slowSince == kNever && behind > limit) {
                player.slowSince = now;
                late.U8(player.Id(i)).U32(0);
                ++count;
                Tell(News::Kind::Slow, i);
            } else if (player.slowSince != kNever && behind < limit / 2) {
                ToAll(Pack(Packet::LagStop, Writer{}.U8(player.Id(i)).U32(static_cast<std::uint32_t>(now - player.slowSince)).bytes));
                player.slowSince = kNever;
                Tell(News::Kind::CaughtUp, i);
            }
        }
        if (count) {
            for (auto& player : players) player.drop = false;
            ToAll(Pack(Packet::LagStart, Writer{}.U8(count).Raw(late.bytes).bytes));
        }
    }
    [[nodiscard]] bool Waiting() const { return std::ranges::any_of(players, [](const auto& player) { return player.link && player.slowSince != kNever; }); }
};

GameHost::GameHost(Setup setup) : state_(std::make_unique<State>()) {
    state_->players.resize(setup.seats.size());
    state_->dues.resize(setup.seats.size());
    state_->setup = std::move(setup);
}
GameHost::~GameHost() = default;

std::string GameHost::Announcement(std::size_t player, std::uint16_t port) const { return Match::Announcement(state_->setup, player, port); }
std::string Announcement(const GameHost::Setup& setup, std::size_t player, std::uint16_t port) {
    // 速度快、默认视野、同队的人挨着、队伍固定
    constexpr std::uint32_t options = 0x2 | 0x800 | 0x4000 | 0x60000;
    const auto map = Writer{}.U32(options).U8(0).U16(setup.table.width).U16(setup.table.height).U32(setup.check.hash).Text(setup.PathOf(player)).Text("Audastra").U8(0)
        .Raw(Sha1Bytes(setup)).bytes;
    const auto seats = static_cast<std::uint32_t>(kMaximumSeats);
    // 冰封王座、版本、这一局的编号、暗号、名字、空口令、地图、总共几格、普通的一局、空着几格、开了多久、端口
    return Pack(Packet::Announce, Writer{}.Raw("PX3W").U32(setup.version).U32(1).U32(setup.key + static_cast<std::uint32_t>(player)).Text("Audastra").Text({})
        .Text(WithoutZeros(map)).U32(seats).U32(1).U32(1).U32(seats).U32(1).U16(port).bytes);
}

void GameHost::Open(Link link, Time now, std::size_t player) {
    auto& peer = state_->peers[link];
    peer.since = now;
    peer.only = player;
}
bool GameHost::Receive(Link link, std::string_view bytes, Time now) {
    const auto found = state_->peers.find(link);
    if (found == state_->peers.end()) return false;
    auto& peer = found->second;
    peer.in += bytes;
    std::size_t at = 0;
    bool broken = false;
    while (const auto packet = NextPacket(std::string_view(peer.in).substr(at), broken)) {
        if (!state_->Hear(link, peer, packet->kind, Reader{packet->body}, now)) return false;
        at += packet->whole.size();
    }
    if (broken) return false;
    peer.in.erase(0, at);
    return peer.out.size() <= kUnread;
}
void GameHost::Close(Link link, Time now) {
    const auto found = state_->peers.find(link);
    if (found == state_->peers.end()) return;
    const auto player = found->second.player;
    state_->peers.erase(found);
    if (player != kNobody) state_->Depart(player, kLost, now);
}
std::string GameHost::Take(Link link) {
    const auto found = state_->peers.find(link);
    return found == state_->peers.end() ? std::string{} : std::exchange(found->second.out, {});
}
std::vector<GameHost::Link> GameHost::Unwanted(Time now) {
    std::vector<Link> links;
    for (const auto& [link, peer] : state_->peers) if (peer.player == kNobody && now - peer.since > kNameWithin) links.push_back(link);
    return links;
}
void GameHost::Skip(std::size_t player, Time now) {
    if (player >= state_->players.size()) return;
    state_->dues[player].absent = true;
    // 地图不对、停在门口的，等下去也进不来。
    if (state_->stage == Stage::Gathering && state_->players[player].link && !state_->players[player].right) state_->Dismiss(player, now);
    else state_->CloseIfEmpty();
}
void GameHost::Start(Time now) { state_->Begin(now); }
void GameHost::GoOn(Time now) {
    if (state_->stage == Stage::Loading && std::ranges::any_of(state_->players, [](const auto& player) { return player.link && player.loaded; })) state_->DismissUnloaded(now);
}
void GameHost::Advance(Time now) {
    auto& state = *state_;
    if (state.since == kNever) state.since = now;
    if ((state.stage == Stage::Gathering || state.stage == Stage::Loading) && now - state.pinged >= kPingEvery) {
        state.pinged = now;
        state.ToAll(Pack(Packet::Ping, Writer{}.U32(static_cast<std::uint32_t>(now)).bytes));
    }
    if (state.stage == Stage::Gathering && !state.players.empty()) {
        bool everyone = Present() > 0;
        for (std::size_t i = 0; i < state.players.size(); ++i) everyone = everyone && (state.In(i) || state.dues[i].absent);
        if (!everyone) state.begin = kNever;
        else if (state.begin == kNever) state.begin = now + kSettle;
        const bool late = now - state.since >= state.setup.gather;
        if (now >= state.begin || (late && Present())) state.Begin(now);
        else if (late) {
            state.DismissUnloaded(now); // 地图不对、一直停在门口的
            state.CloseIfEmpty(true);
        }
    }
    if (state.stage == Stage::Loading && now - state.since >= state.setup.load) state.DismissUnloaded(now);
    if (state.stage != Stage::Playing || now < state.next) return;
    state.Watch(now);
    if (state.Waiting()) {
        // 等得太久，或者别人都说不等了：让他走。
        std::size_t here = 0, votes = 0;
        for (const auto& player : state.players) if (player.link && player.slowSince == kNever) { ++here; votes += player.drop; }
        for (std::size_t i = 0; i < state.players.size(); ++i) {
            const auto& player = state.players[i];
            if (player.link && player.slowSince != kNever && (now - player.slowSince >= state.setup.patience || (here && votes * 2 > here))) state.Dismiss(i, now);
        }
    }
    if (state.stage != Stage::Playing) return;
    if (!state.Waiting()) state.SendStep();
    state.next += state.setup.interval;
    if (state.next <= now) state.next = now + state.setup.interval; // 自己被耽误了也不补发一串
}
GameHost::Time GameHost::Next() const {
    const auto& state = *state_;
    if (state.stage == Stage::Playing) return state.next;
    if (state.stage == Stage::Over) return kNever;
    const bool gathering = state.stage == Stage::Gathering;
    const auto limit = gathering ? state.setup.gather : state.setup.load;
    return (std::min)({state.pinged + kPingEvery, gathering ? state.begin : kNever, limit == kNever || state.since == kNever ? kNever : state.since + limit});
}
GameHost::Stage GameHost::CurrentStage() const noexcept { return state_->stage; }
std::size_t GameHost::Present() const noexcept {
    std::size_t count = 0;
    for (std::size_t i = 0; i < state_->players.size(); ++i) count += state_->In(i);
    return count;
}
bool GameHost::Here(std::size_t player) const noexcept { return player < state_->players.size() && state_->In(player); }
GameHost::Tally GameHost::Count() const noexcept { return {state_->steps, state_->compared, state_->apart, state_->last}; }
std::vector<GameHost::News> GameHost::TakeNews() { return std::exchange(state_->news, {}); }

} // namespace War3Map::Match
