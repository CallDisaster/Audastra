#pragma once

#include "War3MapCore/Collab/ByteStream.h"
#include "War3MapCore/Collab/RoomProtocol.h"
#include "War3MapCore/Match/GameHost.h"
#include "War3MapCore/Match/GameIdentity.h"
#include "War3MapCore/Match/MatchPlan.h"
#include "War3MapCore/Services/MapTestExtras.h"

// 一起测试：房间里的几个人打一局，试现在这张地图。谁都能发起，被请到的人自己点同意才算参加，只对这一局、这一份地图有效。
// 发起的人把地图做好，经房主转给同意的人；对局的主机开在房主的编辑器里，各人的魔兽只连自己电脑上的编辑器，
// 说的话走房间的连接，不另外开端口。房主走了，这一局就结束。
namespace War3Map::Collab {

struct MatchPlayer { // 请来的一个人，发起的人自己也在里面
    enum class State : std::uint8_t {
        Asked,    // 还没回答
        Declined, // 不参加
        Fetching, // 同意了，正在取地图
        Ready,    // 地图到了，随时能开始。note 不空时是要大家知道的，例如 war3patch.mpq 和发起的人的不是同一份
        Unable,   // 来不了，原因在 note 里
        Playing,  // 开打的时候他在里面
        Missed,   // 开打的时候他还没准备好
    };
    std::uint32_t member = 0;
    std::uint8_t seat = 0; // 坐 Table::seats 的哪一格
    State state = State::Asked;
    std::uint8_t percent = 0; // 地图取了多少
    std::string note;
    static void Fields(auto& self, auto& archive) { archive(self.member, self.seat, self.state, self.percent, self.note); }
    bool operator==(const MatchPlayer&) const = default;
    static constexpr std::size_t kMaximumNote = 480; // 整局的说明也一样
};
struct MatchTerms { // 打的是哪张图、谁坐哪里
    enum class Lua : std::uint8_t { // 发起的人要地图里的 Lua 用哪个环境跑。真正用上的见 extras
        Owned, // 没有 Lua，或者手写的 Lua 用编辑器自带的环境
        Ydwe,  // 手写的 Lua 用 YDWE 的引擎
        Whole, // 整张图是编辑器生成的 Lua
    };
    MapFile map; // 测试用的那一份，不是房间对齐用的那一份
    Match::GameIdentity game; // 发起的人用的游戏
    Match::MapCheck check;
    Match::Table table; // 电脑的位子也定好了；没给人也不是电脑的空着
    std::vector<MatchPlayer> players; // 按座位的先后
    Lua lua = Lua::Owned;
    Services::MapTestExtras extras; // 发起的人那边实际会装进游戏的。各人要一样，不然各算各的
    std::vector<std::string> programs; // 图里带着的程序文件，见 MatchMap::programs。收到图的人自己再看一遍，有没说到的就不开
    static void Fields(auto& self, auto& archive) {
        archive(self.map, self.game.version, self.game.library, self.game.patch, self.game.tables, self.check.size, self.check.crc, self.check.hash, self.check.sha1);
        archive(self.table.layout, self.table.width, self.table.height);
        SeatFields(self.table.seats, archive);
        archive(self.players, self.lua, self.extras, self.programs);
    }
    [[nodiscard]] const MatchPlayer* Find(std::uint32_t member) const {
        const auto found = std::ranges::find(players, member, &MatchPlayer::member);
        return found == players.end() ? nullptr : &*found;
    }
    [[nodiscard]] bool Reasonable() const; // 每个数都在游戏和编辑器认得的范围里，一个人只坐一格
    [[nodiscard]] bool SameMatch(const MatchTerms& other) const; // 除了各人到了哪一步，全都一样

private:
    template <class Seats> static void SeatFields(Seats& seats, MessageWriter& archive) {
        archive.out.Number(seats.size());
        for (const auto& seat : seats) archive(seat.colour, seat.team, seat.race, seat.computer, seat.skill);
    }
    template <class Seats> static void SeatFields(Seats& seats, MessageReader& archive) {
        seats.clear();
        for (auto count = archive.in.Count(5); count && archive.in.Ok(); --count) {
            auto& seat = seats.emplace_back();
            archive(seat.colour, seat.team, seat.race, seat.computer, seat.skill);
        }
    }
};
struct RoomMatch : MatchTerms {
    enum class Stage : std::uint8_t { None, Asking, Playing, Over };
    enum class Ending : std::uint8_t {
        Played,  // 大家都打完走了，各人的游戏停在哪里就在哪里
        Stopped, // 发起的人或者房主结束的，见 endedBy
        Failed,  // 打不成，原因在 note 里
    };
    std::uint64_t id = 0; // 每次发起换一个；0：从来没有过
    Stage stage = Stage::None;
    std::uint32_t starter = 0;
    Ending ending = Ending::Played; // stage 为 Over 时才有意义
    std::uint32_t endedBy = 0;
    std::string note;
    static void Fields(auto& self, auto& archive) {
        MatchTerms::Fields(self, archive);
        archive(self.id, self.stage, self.starter, self.ending, self.endedBy, self.note);
    }
    [[nodiscard]] bool Going() const noexcept { return stage == Stage::Asking || stage == Stage::Playing; }
    // 谁能让它先开始、能结束它：发起的人和房主；开打以后发起的人不在了，在打的人也可以，不能让他们干等。
    [[nodiscard]] bool MayAct(std::uint32_t member, bool host, bool starterHere) const {
        const auto* player = Find(member);
        return Going() && (host || member == starter || (stage == Stage::Playing && !starterHere && player && player->state == MatchPlayer::State::Playing));
    }
};
[[nodiscard]] std::string MatchExtension(const MapFile& map); // .w3x 或者 .w3m：每台电脑上、每个人的游戏里都用同一个
// 测试地图放在这个人的游戏目录里的哪里：Maps\Audastra\<16 位十六进制>\test.w3x。各人的不一样，两个编辑器用着同一个游戏目录时也放得下。
[[nodiscard]] std::string MatchFolder(const RoomMatch& match, std::uint32_t member);
[[nodiscard]] std::string MatchGamePath(const RoomMatch& match, std::uint32_t member);
// 来不了、打不成的原因房间里的人都看得到，发出去以前、收下以后都过一遍：本机的路径只留文件名（文件夹里常有用户名），
// 换行这类控制字符换成空格，太长的截短。它只是给人看的，写成什么样都不算不合规则。
[[nodiscard]] std::string MatchNote(std::string_view text);
// 告诉自己电脑上的魔兽“局域网里有这一局”；key、port 见 MatchGoMessage。
[[nodiscard]] std::string MatchAnnouncement(const RoomMatch& match, std::uint32_t member, std::uint32_t key, std::uint16_t port);

// ---- 房主 → 来宾 ----
struct MatchMessage { // 有变化就整份发一次。刚进来时也发，来宾由此知道房主会这个
    static constexpr auto kType = RoomMessage::Match;
    RoomMatch match;
    std::vector<std::uint32_t> able; // 现在能请的人
    static void Fields(auto& self, auto& archive) { archive(self.match, self.able); }
};
struct MatchNewsRow : Match::GameHost::News { // player 和 sides 里是 MatchTerms::players 的下标
    static void Fields(auto& self, auto& archive) { archive(self.kind, self.player, self.reason, self.at, self.sides); }
};
struct MatchNewsMessage { // 主机那边发生的事，只给参加的人
    static constexpr auto kType = RoomMessage::MatchNews;
    std::uint64_t id = 0;
    std::uint32_t first = 0; // rows 从第几条起；重新连上时从头再给一遍
    std::vector<MatchNewsRow> rows;
    Match::GameHost::Tally tally;
    static void Fields(auto& self, auto& archive) { archive(self.id, self.first, self.rows, self.tally.steps, self.tally.compared, self.tally.apart, self.tally.last); }
    static constexpr std::size_t kMaximumRows = 1000;
};
struct MatchGoMessage { // 可以开游戏了
    static constexpr auto kType = RoomMessage::MatchGo;
    std::uint64_t id = 0;
    std::uint32_t key = 0;  // 他的魔兽进来时说的暗号
    std::string name;       // 在游戏里叫什么，大家都不一样
    std::uint16_t port = 0; // 本机的哪个端口。来宾的由他自己的编辑器开了门再填
    static void Fields(auto& self, auto& archive) { archive(self.id, self.key, self.name, self.port); }
};

// ---- 来宾 → 房主 ----
struct OfferMatchMessage {
    static constexpr auto kType = RoomMessage::OfferMatch;
    MatchTerms terms;
    std::uint32_t blockSize = 0; // 地图各块的指纹，见 FileSignature
    std::string signature;
    static void Fields(auto& self, auto& archive) { archive(self.terms, self.blockSize, self.signature); }
    [[nodiscard]] bool Reasonable() const; // 每块多大是定好的：太小的话，对方光是找相同的块就要算很久
};
struct AnswerMatchMessage {
    static constexpr auto kType = RoomMessage::AnswerMatch;
    std::uint64_t id = 0;
    std::string sha256; // 答应的是哪一份地图
    bool agree = false;
    static void Fields(auto& self, auto& archive) { archive(self.id, self.sha256, self.agree); }
};
struct ReportMatchMessage { // 同意以后自己这边的进展：只有 Fetching、Ready、Unable。开打以后只有 Unable：他的游戏没能打开，或者已经关了
    static constexpr auto kType = RoomMessage::ReportMatch;
    std::uint64_t id = 0;
    MatchPlayer::State state = MatchPlayer::State::Fetching;
    std::uint8_t percent = 0;
    std::string note;
    static void Fields(auto& self, auto& archive) { archive(self.id, self.state, self.percent, self.note); }
};
struct ActMatchMessage { // 谁能说见 RoomMatch::MayAct。每一句只在它那一段里有用，重连以后再说一遍也不会弄错
    static constexpr auto kType = RoomMessage::ActMatch;
    enum class Action : std::uint8_t {
        Stop,
        Begin, // 还在问的时候：不等没准备好的
        Start, // 主机开了以后：不等游戏还没进来的
        GoOn,  // 开局以后：不等图还没读完的
    };
    std::uint64_t id = 0;
    Action action = Action::Stop;
    static void Fields(auto& self, auto& archive) { archive(self.id, self.action); }
};

// ---- 游戏和主机之间说的话。说完了就是那一头断开了 ----
template <RoomMessage Type> struct MatchBytesMessage {
    static constexpr auto kType = Type;
    std::uint64_t id = 0;
    ByteStream::Part part;
    static void Fields(auto& self, auto& archive) { archive(self.id, self.part); }
};
using MatchPlayMessage = MatchBytesMessage<RoomMessage::MatchPlay>;
using MatchDataMessage = MatchBytesMessage<RoomMessage::MatchData>;
// 地图：发起的人 → 房主 → 同意的人。
struct WantMatchFileMessage { static constexpr auto kType = RoomMessage::WantMatchFile; static void Fields(auto&, auto&) {} };
using MatchFileMessage = FileInfoOf<RoomMessage::MatchFile>;
using WantMatchBlocksMessage = WantBlocksOf<RoomMessage::WantMatchBlocks>;
using MatchBlockMessage = FileDataOf<RoomMessage::MatchBlock>;
using AskMatchBlocksMessage = WantBlocksOf<RoomMessage::AskMatchBlocks>;
using GiveMatchBlockMessage = FileDataOf<RoomMessage::GiveMatchBlock>;

} // namespace War3Map::Collab
