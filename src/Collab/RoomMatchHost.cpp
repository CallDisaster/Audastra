#include "War3MapCore/Collab/RoomMatchHost.h"

#include "War3MapCore/Collab/SecureChannel.h"
#include "War3MapCore/Match/MatchPlan.h"

#include <algorithm>

namespace War3Map::Collab {
namespace {
using State = MatchPlayer::State;
using Stage = RoomMatch::Stage;
using Ending = RoomMatch::Ending;
constexpr MessageWay kGame{MessageWay::Kind::Game, 0}, kBulk{MessageWay::Kind::Bulk, 0};
constexpr Match::GameHost::Time kGatherMs = 5 * 60'000, kLoadMs = 10 * 60'000; // 见 GameHost::Setup::gather：魔兽从打开到进来，慢的电脑要一两分钟；几百 MB 的图要读好几分钟

template <class T> [[nodiscard]] T Random() {
    T value{};
    FillRandom(&value, sizeof value);
    return value;
}
[[nodiscard]] bool Agreed(State state) { return state == State::Fetching || state == State::Ready || state == State::Unable; }
} // namespace

const RoomMatchHost::Person* RoomMatchHost::Find(Member member) const {
    const auto found = std::ranges::find(people_, member, &Person::id);
    return found == people_.end() ? nullptr : &*found;
}
MatchPlayer* RoomMatchHost::Player(Member member) { return const_cast<MatchPlayer*>(match_.Find(member)); }
bool RoomMatchHost::Hears(Member member) const { // 在打的人；房主不打也要：发起的人不在时靠他决定还等不等
    const auto* person = Find(member);
    return goes_.contains(member) || (person && person->host);
}

// ---- 房间 ----
void RoomMatchHost::Meet(std::vector<Person> people) {
    if (people == people_) return;
    people_ = std::move(people);
    Publish();
    Consider();
}

void RoomMatchHost::Publish() {
    // 自己这一关都过不了的不发出去：大家会当成不合规则断开，没了的就是整个房间，不只是这一局。
    if (match_.id && !match_.Reasonable()) { Forget(); match_ = {}; }
    for (const auto& person : people_) TellState(person.id);
}
void RoomMatchHost::TellState(Member member) {
    MatchMessage message{match_, {}};
    for (const auto& person : people_) if (person.here) message.able.push_back(person.id);
    Tell(member, message);
}

void RoomMatchHost::Arrived(Member member) {
    if (!Here(member)) return;
    if (auto* player = Player(member); absent_.erase(member) && player && match_.stage == Stage::Asking && player->state == State::Unable) {
        *player = {player->member, player->seat};
        Publish();
    } else TellState(member); // 他由此知道房主会这个，所以没有在测试的时候也要说
    feeds_.erase(member); // 旧连接上要的不算了，他会重新要
    if (member == match_.starter && signature_ && file_.empty()) fetch_ = signature_;
    if (port_ && goes_.contains(member)) TellGo(member);
    if (match_.id && Hears(member)) SendNews(member, 0);
    if (const auto flow = flows_.find(member); flow != flows_.end()) {
        flow->second.words.Again();
        Flush(member);
    }
    Consider();
}

void RoomMatchHost::Gone(Member member) {
    auto* player = Player(member);
    if (!match_.Going() || !player) return;
    if (member == match_.starter && match_.stage == Stage::Asking) { End(Ending::Failed, member, "发起的人离开了房间"); return; }
    constexpr const char* why = "离开了房间";
    feeds_.erase(member);
    waiting_.erase(member);
    if (Playing()) {
        NotComing(*player, why);
        flows_.erase(member);
    } else {
        player->state = State::Unable;
        player->note = why;
        absent_.insert(member);
    }
    Publish();
    Consider();
}

void RoomMatchHost::Beat(std::int64_t nowMs) {
    if (!match_.Going()) return;
    if (std::exchange(fed_, false)) moved_ = nowMs;
    for (const auto& player : match_.players) if (Here(player.member)) away_.erase(player.member); else away_.try_emplace(player.member, nowMs);
    const auto lost = [&](Member member) { const auto since = away_.find(member); return since != away_.end() && nowMs - since->second >= kAwayMs; };
    if (match_.stage == Stage::Asking && lost(match_.starter)) { End(Ending::Failed, match_.starter, "发起的人断线了"); return; }
    if (match_.stage == Stage::Asking && nowMs - moved_ >= kQuietMs) { End(Ending::Failed, 0, "很久没有动静，这一次就算了"); return; }
    const auto before = match_.players;
    for (auto& player : match_.players) {
        if (!lost(player.member)) continue;
        constexpr const char* why = "断线了";
        if (Playing()) NotComing(player, why);
        else if (player.state == State::Fetching || player.state == State::Ready) { player.state = State::Unable; player.note = why; } // 接上以后他会再说一遍
    }
    SayLeft(false);
    if (match_.players != before) Publish();
}

bool RoomMatchHost::Playing(Member member) const {
    const auto flow = flows_.find(member);
    return Playing() && flow != flows_.end() && !flow->second.gone;
}

void RoomMatchHost::NotComing(MatchPlayer& player, std::string_view why) {
    if (player.state != State::Playing) return;
    if (flows_.contains(player.member)) Cut(player.member);
    else if (const auto* person = Find(player.member); person && person->host) words_.push_back({0, {}});
    if (begun_) return; // 打过了，只是先走：名单上还是参加过的
    player.state = State::Unable;
    player.note = MatchNote(why);
}

// 被他关掉的、自己出错退出的，他的编辑器马上会说得更清楚：看到第二次还没有人说，才照看到的写。
void RoomMatchHost::SayLeft(bool now) {
    std::erase_if(left_, [&](auto& one) {
        if (!now && !std::exchange(one.second, true)) return false;
        NotComing(match_.players[in_[one.first]], "他的魔兽进了大厅，还没开局就断开了");
        return true;
    });
}

bool RoomMatchHost::Mine(RoomMessage type) noexcept { return type >= RoomMessage::OfferMatch && type <= RoomMessage::GiveMatchBlock; }

bool RoomMatchHost::Allowance::Take(std::uint64_t amount, std::int64_t nowMs) {
    left_ = (std::min)(atOnce_, left_ + static_cast<std::uint64_t>((std::clamp<std::int64_t>)(nowMs - since_, 0, 60'000)) * perSecond_);
    since_ = nowMs;
    if (left_ < amount * 1000) return false;
    left_ -= amount * 1000;
    return true;
}

bool RoomMatchHost::Received(Member member, std::string_view bytes, std::int64_t nowMs) {
    const auto type = *MessageType(bytes);
    const bool ask = type != RoomMessage::MatchPlay && type != RoomMessage::GiveMatchBlock;
    if (ask && !asks_.try_emplace(member, kAsksPerSecond, kAsksAtOnce).first->second.Take(type == RoomMessage::OfferMatch ? kAsksToOffer : 1, nowMs)) return false;
    if (type == RoomMessage::OfferMatch || Player(member)) moved_ = nowMs;
    switch (type) {
    case RoomMessage::OfferMatch: {
        auto message = UnpackMessage<OfferMatchMessage>(bytes);
        return message && OnOffer(member, std::move(*message));
    }
    case RoomMessage::AnswerMatch: {
        const auto message = UnpackMessage<AnswerMatchMessage>(bytes);
        if (message) OnAnswer(member, *message);
        return message.has_value();
    }
    case RoomMessage::ReportMatch: {
        auto message = UnpackMessage<ReportMatchMessage>(bytes);
        return message && OnReport(member, std::move(*message));
    }
    case RoomMessage::ActMatch: {
        const auto message = UnpackMessage<ActMatchMessage>(bytes);
        if (message) OnAct(member, *message);
        return message.has_value();
    }
    case RoomMessage::MatchPlay: {
        const auto message = UnpackMessage<MatchPlayMessage>(bytes);
        if (message) OnWords(member, *message, nowMs);
        return message.has_value();
    }
    case RoomMessage::WantMatchFile: {
        if (!UnpackMessage<WantMatchFileMessage>(bytes)) return false;
        if (match_.stage != Stage::Asking || !Player(member)) return true;
        if (!feeds_.contains(member)) waiting_.insert(member); // 地图有哪些块一次就有 1 MB，给过就不再给；断线重来、重新答应的除外
        GiveFiles();
        return true;
    }
    case RoomMessage::WantMatchBlocks: {
        const auto message = UnpackMessage<WantMatchBlocksMessage>(bytes);
        const auto* player = Player(member);
        if (!message) return false;
        if (match_.stage != Stage::Asking || !player || !Agreed(player->state) || file_.empty() || message->sha256 != signature_->sha256) return true;
        auto& feed = feeds_[member];
        if (!feed) feed = std::make_shared<BlockFeed>(signature_, file_); // 收到一半换了连接：有哪些块他早就知道，接着给
        return feed->Want(message->ranges);
    }
    case RoomMessage::GiveMatchBlock: {
        auto message = UnpackMessage<GiveMatchBlockMessage>(bytes);
        if (!message) return false;
        if (member == match_.starter && signature_ && file_.empty() && message->sha256 == signature_->sha256) blocks_.push_back(std::move(*message));
        return true;
    }
    default: return false;
    }
}

// ---- 发起、答应、开始 ----
bool RoomMatchHost::OnOffer(Member member, OfferMatchMessage message) {
    auto& terms = message.terms;
    if (!message.Reasonable() || !terms.Find(member)) return false;
    auto blocks = FileSignature::DecodeBlocks(message.signature, terms.map.size, message.blockSize);
    if (match_.Going()) { TellState(member); return true; } // 别人先发起了一局：他会看到是谁的
    Forget();
    match_ = {};
    static_cast<MatchTerms&>(match_) = std::move(terms);
    while (!(match_.id = Random<std::uint64_t>())) {}
    match_.stage = Stage::Asking;
    match_.starter = member;
    for (auto& player : match_.players) {
        player = {player.member, player.seat};
        if (player.member == member) player.state = State::Fetching; // 发起就是答应；他也要先把地图放到游戏里
        else if (!Here(player.member)) { player.state = State::Unable; player.note = "不在房间里"; absent_.insert(player.member); }
    }
    signature_ = std::make_shared<const FileSignature>(FileSignature{match_.map.size, message.blockSize, match_.map.sha256, std::move(*blocks)});
    if (!Find(member)->host) fetch_ = signature_;
    Publish();
    return true;
}

void RoomMatchHost::OnAnswer(Member member, const AnswerMatchMessage& message) {
    auto* player = Player(member);
    // 答应的是哪一份就是哪一份；已经开打、已经换了一局的不算。
    if (message.id != match_.id || message.sha256 != match_.map.sha256 || !match_.Going() || !player || member == match_.starter) return;
    if (Playing()) { // 他说不来的时候，这边正好开打了
        if (!message.agree) { NotComing(*player, "临时不参加了"); Publish(); }
        return;
    }
    if (message.agree ? Agreed(player->state) && player->state != State::Unable : player->state == State::Declined) return;
    *player = {player->member, player->seat, message.agree ? State::Fetching : State::Declined};
    feeds_.erase(member);
    if (!message.agree) waiting_.erase(member);
    Publish();
    GiveFiles();
    Consider();
}

bool RoomMatchHost::OnReport(Member member, ReportMatchMessage message) {
    if (!Agreed(message.state) || message.percent > 100) return false;
    message.note = MatchNote(message.note);
    auto* player = Player(member);
    if (message.id != match_.id || !player || !match_.Going()) return true;
    if (Playing()) {
        if (message.state != State::Unable || player->state != State::Playing) return true;
        NotComing(*player, message.note);
        Publish();
        return true;
    }
    if (!Agreed(player->state)) return true;
    if (member == match_.starter && message.state == State::Unable) { End(Ending::Failed, member, std::move(message.note)); return true; }
    const MatchPlayer now{player->member, player->seat, message.state, message.percent, std::move(message.note)};
    if (*player == now) return true;
    *player = now;
    Publish();
    Consider();
    return true;
}

void RoomMatchHost::OnAct(Member member, const ActMatchMessage& message) {
    using Action = ActMatchMessage::Action;
    const auto* person = Find(member);
    if (message.id != match_.id || !match_.MayAct(member, person && person->host, Here(match_.starter))) return;
    switch (message.action) {
    case Action::Stop: End(Ending::Stopped, member); break;
    case Action::Begin: go_ = true; Consider(); break;
    case Action::Start: start_ = Playing(); break;
    case Action::GoOn: goOn_ = Playing(); break;
    }
}

void RoomMatchHost::Consider() {
    if (match_.stage != Stage::Asking || file_.empty()) return;
    std::vector<std::size_t> in;
    bool starter = false;
    for (std::size_t i = 0; i < match_.players.size(); ++i) {
        const auto& player = match_.players[i];
        if (player.state != State::Ready || !Here(player.member)) continue;
        in.push_back(i);
        starter = starter || player.member == match_.starter;
    }
    if (starter && (go_ || in.size() == match_.players.size())) Open(in);
}

void RoomMatchHost::Open(const std::vector<std::size_t>& in) {
    in_ = in;
    match_.stage = Stage::Playing;
    std::vector<std::string> names;
    for (const auto index : in_) names.push_back(Find(match_.players[index].member)->name);
    names = Match::MemberNames(names);
    opening_ = Opening{match_.id, {}, {}};
    auto& game = opening_->game;
    game.version = Match::LanVersion(match_.game.version);
    game.check = match_.check;
    game.table = match_.table;
    game.key = Random<std::uint32_t>();
    game.seed = Random<std::uint32_t>();
    game.names = names;
    game.gather = kGatherMs;
    game.load = kLoadMs;
    for (std::size_t i = 0; i < match_.players.size(); ++i) match_.players[i].state = std::ranges::find(in_, i) == in_.end() ? State::Missed : State::Playing;
    for (std::size_t i = 0; i < in_.size(); ++i) {
        const auto& player = match_.players[in_[i]];
        const bool own = Find(player.member)->host;
        game.seats.push_back(player.seat);
        game.ownPaths.push_back(MatchGamePath(match_, player.member));
        opening_->members.push_back(own ? 0 : player.member);
        goes_[player.member] = {match_.id, game.key + static_cast<std::uint32_t>(i), names[i], 0};
        if (!own) flows_[player.member];
    }
    start_ = goOn_ = false;
    feeds_.clear();
    waiting_.clear();
    Publish();
}

void RoomMatchHost::Opened(std::uint64_t id, std::uint16_t port) {
    if (id != match_.id || !Playing()) return;
    port_ = port;
    for (const auto& [member, go] : goes_) TellGo(member);
}
void RoomMatchHost::TellGo(Member member) {
    auto go = goes_.at(member);
    const auto* person = Find(member);
    if (person && person->host) go.port = port_;
    else if (!Playing(member)) return; // 已经不等他了
    Tell(member, go);
}
void RoomMatchHost::Failed(std::uint64_t id, const std::string& reason) { if (id == match_.id && Playing()) End(Ending::Failed, 0, reason); }

void RoomMatchHost::Forget() {
    go_ = start_ = goOn_ = begun_ = false;
    away_.clear();
    signature_.reset(); fetch_.reset(); file_.clear();
    blocks_.clear(); feeds_.clear(); waiting_.clear(); absent_.clear();
    opening_.reset(); in_.clear(); left_.clear(); goes_.clear(); port_ = 0;
    news_.clear(); tally_ = {};
    flows_.clear(); words_.clear();
}
void RoomMatchHost::End(Ending ending, Member by, std::string note) {
    // 发生过的事留着，下一局发起时才清掉：这时候正好断开的人回来还能看到。
    auto goes = std::move(goes_);
    auto news = std::move(news_);
    const auto tally = tally_;
    Forget();
    goes_ = std::move(goes);
    news_ = std::move(news);
    tally_ = tally;
    match_.stage = Stage::Over;
    match_.ending = ending;
    match_.endedBy = by;
    match_.note = MatchNote(note);
    Publish();
}

// ---- 测试地图 ----
void RoomMatchHost::Ask(std::vector<BlockRange> ranges) {
    if (signature_ && file_.empty()) Tell(match_.starter, AskMatchBlocksMessage{signature_->sha256, std::move(ranges)});
}
void RoomMatchHost::HaveFile(const std::string& sha256, std::filesystem::path file) {
    if (!signature_ || signature_->sha256 != sha256 || match_.stage != Stage::Asking) return;
    file_ = std::move(file);
    fetch_.reset();
    blocks_.clear();
    GiveFiles();
    Consider();
}
void RoomMatchHost::NoFile(const std::string& sha256, const std::string& reason) {
    if (signature_ && signature_->sha256 == sha256 && match_.stage == Stage::Asking) End(Ending::Failed, 0, reason);
}
void RoomMatchHost::GiveFiles() {
    if (file_.empty()) return;
    std::erase_if(waiting_, [this](Member member) {
        if (!Agreed(Player(member)->state)) return false;
        feeds_[member] = std::make_shared<BlockFeed>(signature_, file_);
        Tell(member, MatchFileMessage{match_.map, signature_->blockSize, signature_->EncodeBlocks()}, kBulk);
        return true;
    });
}
std::optional<RoomMatchHost::Outgoing> RoomMatchHost::NextBlock(Member member) {
    const auto feed = feeds_.find(member);
    if (feed == feeds_.end() || !feed->second->Waiting()) return std::nullopt;
    fed_ = true;
    auto block = feed->second->Next();
    if (!block) { End(Ending::Failed, 0, "房主那边读不出测试地图了"); return std::nullopt; }
    return Outgoing{member, PackMessage(MatchBlockMessage{signature_->sha256, block->index, std::move(block->bytes)}), kBulk};
}

// ---- 游戏和主机 ----
void RoomMatchHost::OnWords(Member member, const MatchPlayMessage& message, std::int64_t nowMs) {
    const auto found = flows_.find(member);
    if (message.id != match_.id || !Playing() || found == flows_.end()) return;
    auto& flow = found->second;
    auto words = flow.words.Read(message.part);
    if (flow.gone) return;
    if (!words || !flow.allowed.Take(words->size(), nowMs)) { Cut(member); return; }
    if (!words->empty()) words_.push_back({member, std::move(*words)});
    if (flow.words.Finished()) { flow.gone = true; words_.push_back({member, {}}); return; }
    Flush(member);
}
void RoomMatchHost::Said(std::uint64_t id, Member member, std::string_view bytes) {
    const auto found = flows_.find(member);
    if (id != match_.id || found == flows_.end() || found->second.gone) return;
    auto& flow = found->second;
    if (bytes.empty()) { flow.gone = true; flow.words.End(); }
    else if (!flow.words.Write(bytes)) { Cut(member); return; }
    Flush(member);
}
void RoomMatchHost::Cut(Member member) {
    auto& flow = flows_.at(member);
    if (std::exchange(flow.gone, true)) return;
    flow.words.End();
    words_.push_back({member, {}});
    Flush(member);
}
void RoomMatchHost::Flush(Member member) {
    if (!Here(member)) return;
    for (auto& part : flows_.at(member).words.Take()) Tell(member, MatchDataMessage{match_.id, std::move(part)}, kGame);
}

void RoomMatchHost::Told(std::uint64_t id, const std::vector<News>& news, const Tally& tally) {
    if (id != match_.id || !Playing()) return;
    const auto first = news_.size();
    const auto before = match_.players;
    bool over = false;
    const auto real = [this](std::size_t player) { return player < in_.size() ? in_[player] : Match::GameHost::kNobody; };
    for (const auto& one : news) {
        over = over || one.kind == News::Kind::Over;
        if (over || one.kind == News::Kind::Started) SayLeft(true);
        begun_ = begun_ || one.kind == News::Kind::Started;
        if (one.kind == News::Kind::WrongMap && one.player < in_.size()) NotComing(match_.players[in_[one.player]], "他的魔兽说这张图和别人的不是同一份");
        if (one.kind == News::Kind::Left && !begun_ && one.player < in_.size()) left_.try_emplace(one.player, false);
        if (one.kind == News::Kind::Arrived) left_.erase(one.player); // 又进来了
        if (news_.size() >= MatchNewsMessage::kMaximumRows) continue;
        auto& row = news_.emplace_back(MatchNewsRow{one});
        row.player = real(one.player);
        for (auto& side : row.sides) for (auto& player : side) player = real(player);
    }
    if (match_.players != before) Publish();
    if (news_.size() != first || tally_.steps != tally.steps) {
        tally_ = tally;
        for (const auto& person : people_) if (Hears(person.id)) SendNews(person.id, first);
    }
    if (over) tally.steps ? End(Ending::Played) : End(Ending::Failed, 0, begun_ ? "图还没读完，大家的游戏就都断开了" : "没有一个人的魔兽进得来");
}
void RoomMatchHost::SendNews(Member member, std::size_t first) {
    Tell(member, MatchNewsMessage{match_.id, static_cast<std::uint32_t>(first), {news_.begin() + static_cast<std::ptrdiff_t>(first), news_.end()}, tally_});
}

} // namespace War3Map::Collab
