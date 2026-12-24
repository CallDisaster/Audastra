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
    if (!able_) return;
    agreedId_ = agree ? Current().id : 0;
    agreedMap_ = agree ? Current().map.sha256 : std::string();
    report_.reset();
    Say(AnswerMatchMessage{Current().id, Current().map.sha256, agree});
}
void RoomMatchClient::Report(State state, std::uint8_t percent, bool differs, std::string note) {
    note = WithoutFolders(note);
    if (note.size() > MatchPlayer::kMaximumNote) { // 不切断一个字
        auto size = MatchPlayer::kMaximumNote;
        while (size && (static_cast<unsigned char>(note[size]) & 0xC0) == 0x80) --size;
        note.resize(size);
    }
    report_ = ReportMatchMessage{Current().id, state, percent, differs, std::move(note)};
    Say(*report_);
}

bool RoomMatchClient::Received(std::uint32_t self, std::string_view bytes) {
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
        if (message->id == Current().id && Current().stage == Stage::Playing && Agreed() && !go_) go_ = std::move(*message);
        return true;
    }
    default: return false;
    }
}

bool RoomMatchClient::OnState(std::uint32_t self, MatchMessage message) {
    auto& next = message.match;
    if (next.stage > Stage::Over || next.ending > RoomMatch::Ending::Failed || next.note.size() > MatchPlayer::kMaximumNote * 4
        || message.able.size() > kMaximumRoomMembers || (next.stage != Stage::None && (!next.id || !next.Reasonable() || !next.Find(next.starter)))) return false;
    if (next.id && next.id == Current().id) {
        if (!next.SameMatch(Current())) return false; // 定下来以后，地图、座位、请了谁都不再变：答应的就是看到的那样
        if (next.stage < Current().stage) next = Current(); // 完了的不会自己又开始。换过房主又接回先前那个时，他可能还没停
    }
    const bool first = !std::exchange(able_, true);
    if (next.stage == Stage::None && Current().Going()) { // 接着开房间的人不知道有这一局
        next = Current();
        next.stage = Stage::Over;
        next.ending = RoomMatch::Ending::Failed;
        next.note = "房间换了房主，这一局到此为止";
    }
    if (next.id != Current().id) {
        go_.reset();
        rows_.clear();
        tally_ = {};
        report_.reset();
    }
    state_ = std::move(message);
    if (Current().stage == Stage::Asking && Current().starter == self && offered_ == Current().map.sha256) {
        agreedId_ = Current().id;
        agreedMap_ = std::exchange(offered_, {});
    }
    // 断线前后说的话房主不一定听到了：接上以后和他那边记的对一下，不一样就再说一遍。
    const auto* own = Current().Find(self);
    if (!first || !own || !Agreed() || !Current().Going()) return true;
    if (own->state == State::Asked || own->state == State::Declined) Say(AnswerMatchMessage{Current().id, Current().map.sha256, true});
    if (report_ && report_->id == Current().id && (own->state != report_->state || own->percent != report_->percent)) Say(*report_);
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
