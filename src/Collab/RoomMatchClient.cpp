#include "War3MapCore/Collab/RoomMatchClient.h"

#include <algorithm>

namespace War3Map::Collab {
using Stage = RoomMatch::Stage;

void RoomMatchClient::Offer(const OfferMatchMessage& offer) {
    if (!able_) return;
    offered_ = offer.terms.map.sha256;
    Say(offer);
}
void RoomMatchClient::Answer(bool agree) {
    const auto own = std::ranges::find(state_.match.players, self_, &MatchPlayer::member);
    if (!able_ || own == state_.match.players.end()) return;
    agreedId_ = agree ? Current().id : 0;
    agreedMap_ = agree ? Current().map.sha256 : std::string();
    report_.reset();
    *own = {own->member, own->seat, agree ? State::Fetching : State::Declined};
    Say(AnswerMatchMessage{Current().id, Current().map.sha256, agree});
}
void RoomMatchClient::Report(State state, std::uint8_t percent, std::string note) {
    report_ = ReportMatchMessage{Current().id, state, percent, MatchNote(note)};
    Say(*report_);
}

void RoomMatchClient::Forget() {
    agreedId_ = 0;
    agreedMap_.clear();
    report_.reset();
    act_.reset();
    go_.reset();
}
void RoomMatchClient::Finish() {
    Forget();
    if (!Current().id || std::ranges::find(finished_, Current().id) != finished_.end()) return;
    if (finished_.size() == kFinished) finished_.erase(finished_.begin());
    finished_.push_back(Current().id);
}
void RoomMatchClient::HostIsOlder() {
    if (!std::exchange(offered_, {}).empty()) refused_ = true;
    busy_ = false;
    if (!Current().Going()) return;
    auto& match = state_.match;
    match.stage = Stage::Over;
    match.ending = RoomMatch::Ending::Failed;
    match.note = "现在的房主用的是旧版编辑器，不会一起测试，这一局到此为止";
    Finish();
}

bool RoomMatchClient::Received(std::uint32_t self, std::string_view bytes) {
    if (std::exchange(self_, self) != self) { Forget(); offered_.clear(); } // 编号换了：房间重新开过，以前答应的不算
    switch (*MessageType(bytes)) {
    case RoomMessage::Match: {
        auto message = UnpackMessage<MatchMessage>(bytes);
        return message && OnState(self, std::move(*message));
    }
    case RoomMessage::MatchNews: {
        auto message = UnpackMessage<MatchNewsMessage>(bytes);
        return message && OnNews(std::move(*message));
    }
    case RoomMessage::MatchGo: {
        auto message = UnpackMessage<MatchGoMessage>(bytes);
        if (!message || message->name.empty() || message->name.size() > Match::kMaximumName) return false;
        if (message->id == Current().id && Current().stage == Stage::Playing && Current().Find(self) && Agreed() && !go_) go_ = std::move(*message);
        return true;
    }
    default: return false;
    }
}

bool RoomMatchClient::OnState(std::uint32_t self, MatchMessage message) {
    auto& next = message.match;
    next.note = MatchNote(next.note);
    for (auto& player : next.players) player.note = MatchNote(player.note);
    if (next.stage > Stage::Over || next.ending > RoomMatch::Ending::Failed || message.able.size() > kMaximumRoomMembers
        || (next.stage != Stage::None && (!next.id || !next.Reasonable() || !next.Find(next.starter)))) return false;
    // 说是本机发起的、正等着人，本机却没有发起过（编辑器重开过，或者已经当它没成）：请房主撤掉，不然谁也发起不了新的。
    const bool stray = next.stage == Stage::Asking && next.starter == self && agreedId_ != next.id && offered_ != next.map.sha256;
    busy_ = next.Going();
    if (next.id && next.id == Current().id) {
        if (next.starter != Current().starter || !next.SameMatch(Current())) return false; // 定下来以后，地图、座位、谁发起的、请了谁都不再变：答应的就是看到的那样
        if (next.stage < Current().stage) next = Current(); // 完了的不会自己又开始。换过房主又接回先前那个时，他可能还没停
    } else if (next.Going() && std::ranges::find(finished_, next.id) != finished_.end()) {
        next.stage = Stage::Over;
        next.ending = RoomMatch::Ending::Failed;
        next.note = "这一局在这边已经结束了";
    }
    const bool first = !std::exchange(able_, true);
    if (next.stage == Stage::None && Current().id) { // 接着开房间的人不知道有这一局。他会说不止一次，结束的原因要留得住
        const bool going = Current().Going();
        next = Current();
        if (going) {
            next.stage = Stage::Over;
            next.ending = RoomMatch::Ending::Failed;
            next.note = "房间换了房主，这一局到此为止";
        }
    }
    if (next.id != Current().id) {
        Finish();
        rows_.clear();
        tally_ = {};
    }
    state_ = std::move(message);
    if (!Current().Going()) Finish();
    if (stray) Say(ActMatchMessage{Current().id, ActMatchMessage::Action::Stop});
    if (Current().stage == Stage::Asking && Current().starter == self && offered_ == Current().map.sha256) {
        agreedId_ = Current().id;
        agreedMap_ = std::exchange(offered_, {});
    } else if (!offered_.empty() && (first || busy_)) {
        offered_.clear();
        refused_ = true;
    }
    // 断线前后说的话房主不一定听到了：接上以后和他那边记的对一下，不一样就再说一遍。
    const auto* own = Current().Find(self);
    if (!first || !own) return true;
    if (!Current().Going()) { // 换过房主又换回来，这一局这边已经收了：别让大家等他。发起的人不能说不参加，只能说来不了
        if (!busy_ || stray) return true; // 上面已经请房主撤掉了
        if (Current().starter == self) Say(ReportMatchMessage{Current().id, State::Unable, 0, "中间换过房主，他那边已经结束了"});
        else Say(AnswerMatchMessage{Current().id, Current().map.sha256, false});
        return true;
    }
    const bool out = own->state == State::Asked || own->state == State::Declined;
    const bool coming = own->state == State::Fetching || own->state == State::Ready || own->state == State::Playing;
    if (Agreed() ? out : coming) Say(AnswerMatchMessage{Current().id, Current().map.sha256, Agreed()});
    if (report_ && (own->state != report_->state || own->percent != report_->percent)) Say(*report_);
    if (act_) Say(*act_);
    return true;
}

bool RoomMatchClient::OnNews(MatchNewsMessage message) {
    const auto known = [&](std::size_t player) { return player == Match::GameHost::kNobody || player < Current().players.size(); };
    const auto fine = [&](const MatchNewsRow& row) {
        return row.kind <= Match::GameHost::News::Kind::Over && known(row.player) && row.sides.size() <= Match::kMaximumSeats
            && std::ranges::all_of(row.sides, [&](const auto& side) { return side.size() <= Match::kMaximumSeats && std::ranges::all_of(side, known); });
    };
    if (message.first > MatchNewsMessage::kMaximumRows || message.rows.size() > MatchNewsMessage::kMaximumRows - message.first) return false;
    if (message.id != Current().id || message.first > rows_.size()) return true; // 换了一局，或者中间缺了：会从头再给
    if (!std::ranges::all_of(message.rows, fine)) return false;
    rows_.resize(message.first);
    for (auto& row : message.rows) rows_.push_back(std::move(row));
    tally_ = message.tally;
    return true;
}

} // namespace War3Map::Collab
