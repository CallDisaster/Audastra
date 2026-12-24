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

// ---- 房间 ----
void RoomMatchHost::Meet(std::vector<Person> people) {
    if (people == people_) return;
    people_ = std::move(people);
    Publish();
    Consider();
}

void RoomMatchHost::Publish() {
    for (const auto& person : people_) TellState(person.id);
}
void RoomMatchHost::TellState(Member member) {
    MatchMessage message{match_, {}};
    for (const auto& person : people_) if (person.here) message.able.push_back(person.id);
    Tell(member, message);
}

void RoomMatchHost::Arrived(Member member) {
    if (!Here(member)) return;
    TellState(member); // 他由此知道房主会这个，所以没有在测试的时候也要说
    feeds_.erase(member); // 旧连接上要的不算了，他会重新要
    if (member == match_.starter && signature_ && file_.empty()) fetch_ = signature_;
    if (goes_.contains(member)) {
        if (port_) TellGo(member);
        SendNews(member, 0);
    }
    if (const auto flow = flows_.find(member); flow != flows_.end()) {
        flow->second.words.Again();
        Flush(member);
    }
    Consider();
}

void RoomMatchHost::Gone(Member member) {
    if (!match_.Going()) return;
    if (member == match_.starter && match_.stage == Stage::Asking) { End(Ending::Failed, member, "发起的人离开了房间"); return; }
    if (const auto flow = flows_.find(member); flow != flows_.end()) {
        if (!flow->second.gone) words_.push_back({member, {}});
        flows_.erase(flow);
    }
    auto* player = Player(member);
    if (!player || match_.stage != Stage::Asking) return;
    feeds_.erase(member);
    waiting_.erase(member);
    player->state = State::Unable;
    player->note = "离开了房间";
    Publish();
    Consider();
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
    if (ask && !asks_.try_emplace(member, kAsksPerSecond, kAsksAtOnce).first->second.Take(1, nowMs)) return false;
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
        const auto feed = feeds_.find(member);
        if (!message) return false;
        return feed == feeds_.end() || message->sha256 != feed->second->Signature().sha256 || feed->second->Want(message->ranges);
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
    if (!terms.Reasonable() || !terms.Find(member)) return false;
    auto blocks = FileSignature::DecodeBlocks(message.signature, terms.map.size, message.blockSize);
    if (!blocks || message.blockSize > kFileBlockBytes) return false;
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
        else if (!Here(player.member)) { player.state = State::Unable; player.note = "不在房间里"; }
    }
    signature_ = std::make_shared<const FileSignature>(FileSignature{match_.map.size, message.blockSize, match_.map.sha256, std::move(*blocks)});
    if (!Find(member)->host) fetch_ = signature_;
    Publish();
    return true;
}

void RoomMatchHost::OnAnswer(Member member, const AnswerMatchMessage& message) {
    auto* player = Player(member);
    // 答应的是哪一份就是哪一份；已经开打、已经换了一局的不算。
    if (message.id != match_.id || message.sha256 != match_.map.sha256 || match_.stage != Stage::Asking || !player || member == match_.starter) return;
    if (message.agree ? Agreed(player->state) && player->state != State::Unable : player->state == State::Declined) return;
    *player = {player->member, player->seat, message.agree ? State::Fetching : State::Declined};
    feeds_.erase(member);
    if (!message.agree) waiting_.erase(member);
    Publish();
    GiveFiles();
    Consider();
}

bool RoomMatchHost::OnReport(Member member, ReportMatchMessage message) {
    if (!Agreed(message.state) || message.percent > 100 || message.note.size() > MatchPlayer::kMaximumNote) return false;
    auto* player = Player(member);
    if (message.id != match_.id || !player) return true;
    if (Playing() ? player->state != State::Playing || message.state != State::Unable : match_.stage != Stage::Asking || !Agreed(player->state)) return true;
    if (member == match_.starter && message.state == State::Unable && !Playing()) { End(Ending::Failed, member, std::move(message.note)); return true; }
    const MatchPlayer now{player->member, player->seat, message.state, message.percent, message.differs, std::move(message.note)};
    if (*player == now) return true;
    *player = now;
    Publish();
    Consider();
    return true;
}

void RoomMatchHost::OnAct(Member member, const ActMatchMessage& message) {
    const auto* person = Find(member);
    if (message.id != match_.id || !match_.Going() || (member != match_.starter && !(person && person->host))) return;
    if (message.action == ActMatchMessage::Action::Stop) { End(Ending::Stopped, member); return; }
    (Playing() ? start_ : go_) = true;
    Consider();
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
    game.check = match_.check;
    game.table = match_.table;
    game.key = Random<std::uint32_t>();
    game.seed = Random<std::uint32_t>();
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
    start_ = false;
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
    Tell(member, go);
}
void RoomMatchHost::Failed(std::uint64_t id, const std::string& reason) { if (id == match_.id && Playing()) End(Ending::Failed, 0, reason); }

void RoomMatchHost::Forget() {
    go_ = start_ = false;
    signature_.reset(); fetch_.reset(); file_.clear();
    blocks_.clear(); feeds_.clear(); waiting_.clear();
    opening_.reset(); in_.clear(); goes_.clear(); port_ = 0;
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
    match_.note = WithoutFolders(note);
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
    flow.gone = true;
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
    bool over = false;
    const auto real = [this](std::size_t player) { return player < in_.size() ? in_[player] : Match::GameHost::kNobody; };
    for (const auto& one : news) {
        over = over || one.kind == News::Kind::Over;
        if (news_.size() >= MatchNewsMessage::kMaximumRows) continue;
        auto& row = news_.emplace_back(MatchNewsRow{one});
        row.player = real(one.player);
        for (auto& side : row.sides) for (auto& player : side) player = real(player);
    }
    if (news_.size() == first && tally_.steps == tally.steps) return;
    tally_ = tally;
    for (const auto& [member, go] : goes_) SendNews(member, first);
    if (over) End(Ending::Played);
}
void RoomMatchHost::SendNews(Member member, std::size_t first) {
    Tell(member, MatchNewsMessage{match_.id, static_cast<std::uint32_t>(first), {news_.begin() + static_cast<std::ptrdiff_t>(first), news_.end()}, tally_});
}

} // namespace War3Map::Collab
