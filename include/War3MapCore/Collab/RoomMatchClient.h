#pragma once

#include "War3MapCore/Collab/RoomMatch.h"

namespace War3Map::Collab {

// 一起测试在每个人自己这一侧：房间里的情形，本机答应了没有。发起的人、被请的人、房主自己的编辑器都用它。
// 只处理消息；下载地图、开游戏由调用的一方看着 Agreed 和 Go 去做。
class RoomMatchClient final {
public:
    using State = MatchPlayer::State;

    [[nodiscard]] bool Able() const noexcept { return able_; } // 连着，而且房主会这个（旧版不会）。为 false 时下面几句说了也不算数
    [[nodiscard]] const RoomMatch& Current() const noexcept { return state_.match; }
    [[nodiscard]] bool Busy() const noexcept { return busy_; } // 房主那边开着一局，现在发起不成。换过房主又换回来时，这一局在本机可能早就完了
    [[nodiscard]] const std::vector<std::uint32_t>& Invitable() const noexcept { return state_.able; } // 现在能请的人，本机也在里面
    // 本机答应过现在这一局、这一份地图；自己发起的也算。没有答应过，房主说什么都不会开游戏。这一局完了，答应也就没有了。
    [[nodiscard]] bool Agreed() const noexcept { return Current().id && agreedId_ == Current().id && agreedMap_ == Current().map.sha256; }
    [[nodiscard]] const std::optional<MatchGoMessage>& Go() const noexcept { return go_; } // 本机该开游戏了
    [[nodiscard]] const std::vector<MatchNewsRow>& Rows() const noexcept { return rows_; }  // 这一局里发生的事
    [[nodiscard]] const Match::GameHost::Tally& Count() const noexcept { return tally_; }

    void Offer(const OfferMatchMessage& offer);
    [[nodiscard]] bool TakeRefused() { return std::exchange(refused_, false); } // 刚才的提议没有成：别人先发起了，或者没送到
    void Answer(bool agree); // 答应以后也可以不参加了。本机马上照办，不等房主说回来
    void Report(State state, std::uint8_t percent = 0, std::string note = {}); // 断线时说的，接上以后会再说；下面这个也是
    void Act(ActMatchMessage::Action action) { Say(act_.emplace(ActMatchMessage{Current().id, action})); }

    // ---- 由 RoomClient 调用 ----
    [[nodiscard]] static bool Mine(RoomMessage type) noexcept { return type == RoomMessage::Match || type == RoomMessage::MatchNews || type == RoomMessage::MatchGo; }
    [[nodiscard]] bool Received(std::uint32_t self, std::string_view message); // 返回 false：不合规则
    void Lost() noexcept { able_ = false; }                                    // 连接断了，或者刚换了一条
    void HostIsOlder(); // 接上了，房主却不会这个（旧版编辑器接着开了房间）：正在测的那一局在本机到此为止
    [[nodiscard]] std::vector<std::string> TakeOutgoing() { return std::exchange(outgoing_, {}); }

private:
    template <class T> void Say(const T& message) { if (able_) outgoing_.push_back(PackMessage(message)); }
    void Forget(); // 现在这一局以外的，答应过什么、说过什么都不算了
    void Finish(); // 这一局完了
    [[nodiscard]] bool OnState(std::uint32_t self, MatchMessage message);
    [[nodiscard]] bool OnNews(MatchNewsMessage message);

    static constexpr std::size_t kFinished = 256;
    MatchMessage state_;
    std::uint32_t self_ = 0;
    bool able_ = false, busy_ = false, refused_ = false;
    std::vector<std::uint64_t> finished_; // 完了的那些局，最近的在后面：再送来也不会又开始
    std::string offered_;        // 本机刚发起的是哪一份地图，等房主编号
    std::uint64_t agreedId_ = 0;
    std::string agreedMap_;
    std::optional<ReportMatchMessage> report_; // 最后一次说的
    std::optional<ActMatchMessage> act_;
    std::optional<MatchGoMessage> go_;
    std::vector<MatchNewsRow> rows_;
    Match::GameHost::Tally tally_;
    std::vector<std::string> outgoing_;
};

} // namespace War3Map::Collab
