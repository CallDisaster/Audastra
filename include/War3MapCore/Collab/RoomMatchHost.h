#pragma once

#include "War3MapCore/Collab/BlockFeed.h"
#include "War3MapCore/Collab/RoomMatch.h"

#include <map>
#include <set>

namespace War3Map::Collab {

// 房主那一侧的一起测试：谁发起、谁参加，把测试地图转给同意的人，替各人的魔兽和主机传话。和 RoomHost 一样只处理消息；
// 主机、地图文件和下载由调用的一方（网络线程）管，这里告诉它什么时候该做什么。同时只有一局。
class RoomMatchHost final {
public:
    using Member = std::uint32_t;
    using News = Match::GameHost::News;
    using Tally = Match::GameHost::Tally;
    struct Person {
        Member id = 0;
        std::string name;
        bool here = false, host = false; // here：在线，而且他的编辑器会一起测试
        bool operator==(const Person&) const = default;
    };
    struct Outgoing { Member to = 0; std::string message; MessageWay way; };

    // ---- 房间这边（RoomHost）----
    void Meet(std::vector<Person> people); // 名单变了
    void Arrived(Member member);           // 刚进来，或者换了连接接上了：现在的情形从头告诉他，没送到的话再说一遍
    void Gone(Member member);              // 自己离开的、被请出去的，不等他了
    void Beat(std::int64_t nowMs);         // 每隔几秒叫一次：断线太久的不再等，没人管的提议自己结束
    [[nodiscard]] static bool Mine(RoomMessage type) noexcept; // 这种话归这里管
    [[nodiscard]] bool Received(Member member, std::string_view message, std::int64_t nowMs); // 返回 false：不合规则，断开这个人
    [[nodiscard]] std::optional<Outgoing> NextBlock(Member member); // 正在给他传测试地图时，下一块
    [[nodiscard]] std::vector<Outgoing> TakeOutgoing() { return std::exchange(outgoing_, {}); }
    [[nodiscard]] const RoomMatch& Current() const noexcept { return match_; }
    [[nodiscard]] bool Playing() const noexcept { return match_.stage == RoomMatch::Stage::Playing; }
    [[nodiscard]] bool Playing(Member member) const; // 他的魔兽正和主机说着话
    [[nodiscard]] bool StartedHere() const { const auto* starter = Find(match_.starter); return starter && starter->host; } // 房主自己发起的

    // ---- 测试地图 ----
    // 发起的人不是房主时，要先跟他要。返回要哪一份；换过连接时会再给一次，还缺哪些用 Ask 说。
    [[nodiscard]] std::shared_ptr<const FileSignature> TakeFetch() { return std::exchange(fetch_, nullptr); }
    void Ask(std::vector<BlockRange> ranges);
    [[nodiscard]] std::vector<GiveMatchBlockMessage> TakeBlocks() { return std::exchange(blocks_, {}); }
    void HaveFile(const std::string& sha256, std::filesystem::path file); // 这份地图在这里了
    void NoFile(const std::string& sha256, const std::string& reason);    // 要不来或者存不下

    // ---- 对局的主机 ----
    struct Opening {
        std::uint64_t id = 0;
        Match::GameHost::Setup game;
        std::vector<Member> members; // 与 game.seats 同序，谁坐在那里；0：房主自己，他的魔兽直接连主机
    };
    [[nodiscard]] std::optional<Opening> TakeOpening() { return std::exchange(opening_, std::nullopt); } // 该开主机了
    [[nodiscard]] bool TakeStart() { return std::exchange(start_, false); }                               // 主机不用再等没进来的了
    [[nodiscard]] bool TakeGoOn() { return std::exchange(goOn_, false); }                                 // 主机不用再等没读完图的了
    // 下面这些的 id 不是正在打的那一局时不起作用：主机在另一个线程里，它说的可能晚到。
    void Opened(std::uint64_t id, std::uint16_t port);
    void Failed(std::uint64_t id, const std::string& reason);
    void Told(std::uint64_t id, const std::vector<News>& news, const Tally& tally);
    void Said(std::uint64_t id, Member member, std::string_view bytes); // 主机要对他的魔兽说的；空的：让他断开
    struct Words { Member member = 0; std::string bytes; };             // 空的：他那边断开了，或者不会来了；0 是房主自己
    [[nodiscard]] std::vector<Words> TakeWords() { return std::exchange(words_, {}); }

private:
    class Allowance { // 一个人最多能说多少：平时攒着，一下子说得太多就用完了
    public:
        Allowance(std::uint64_t perSecond, std::uint64_t atOnce) : perSecond_(perSecond), atOnce_(atOnce * 1000), left_(atOnce_) {}
        [[nodiscard]] bool Take(std::uint64_t amount, std::int64_t nowMs);

    private:
        std::uint64_t perSecond_, atOnce_, left_; // 后两个按千分之一算
        std::int64_t since_ = 0;
    };
    // 他的魔兽平时一秒说几百字节，靠动作同步数据的地图也就几 KB。
    static constexpr std::uint64_t kWordsPerSecond = 64 * 1024, kWordsAtOnce = 1024 * 1024;
    // 他的编辑器答应、报进展、来要地图，一局里也就十几句；每一句都要转告大家，由不得他一直说。发起一局要房主找一遍地图，算很多句。
    static constexpr std::uint64_t kAsksPerSecond = 10, kAsksAtOnce = 100, kAsksToOffer = 25;
    static constexpr std::int64_t kAwayMs = 60'000;      // 断线这么久就不等他了
    static constexpr std::int64_t kQuietMs = 15 * 60'000; // 发起以后这么久谁都没有动静，就算了
    struct Flow { // 一个人的魔兽和主机之间
        ByteStream words;
        bool gone = false; // 主机和他已经没有关系了：他那边断开了，或者主机让他断开
        Allowance allowed{kWordsPerSecond, kWordsAtOnce};
    };
    template <class T> void Tell(Member to, const T& message, MessageWay way = {}) { if (Here(to)) outgoing_.push_back({to, PackMessage(message), way}); }
    [[nodiscard]] const Person* Find(Member member) const;
    [[nodiscard]] bool Here(Member member) const { const auto* person = Find(member); return person && person->here; }
    [[nodiscard]] bool Hears(Member member) const; // 这一局里发生了什么要说给他听
    [[nodiscard]] MatchPlayer* Player(Member member);
    [[nodiscard]] bool OnOffer(Member member, OfferMatchMessage message);
    void OnAnswer(Member member, const AnswerMatchMessage& message);
    [[nodiscard]] bool OnReport(Member member, ReportMatchMessage message);
    void OnAct(Member member, const ActMatchMessage& message);
    void OnWords(Member member, const MatchPlayMessage& message, std::int64_t nowMs);
    void Publish();
    void NotComing(MatchPlayer& player, std::string_view why); // 开打以后，他不会再进来了：主机不用等他
    void SayLeft(bool now); // 还没开局，魔兽就断开了的：不等他了。now：不等他的编辑器来说为什么
    void Consider(); // 人齐了就开局
    void Open(const std::vector<std::size_t>& in);
    void TellGo(Member member);
    void End(RoomMatch::Ending ending, Member by = 0, std::string note = {});
    void Forget(); // 上一局的东西都不要了
    void TellState(Member member);
    void GiveFiles(); // 来要过地图、而且答应了的，给他
    void Flush(Member member);
    void Cut(Member member); // 他的话不合规则或者太多：只断开他的魔兽，房间不受影响
    void SendNews(Member member, std::size_t first);

    std::vector<Person> people_;
    std::map<Member, Allowance> asks_;
    RoomMatch match_;
    std::map<Member, std::int64_t> away_; // 请来的人里谁不在，从什么时候起
    std::int64_t moved_ = 0;              // 最近一次有动静
    bool fed_ = false;                    // 上次 Beat 以后给过谁地图
    bool go_ = false, start_ = false, goOn_ = false; // 说过不等了：没准备好的；游戏没进来的；图没读完的
    bool begun_ = false;                             // 主机开局了，大家开始读图
    std::shared_ptr<const FileSignature> signature_, fetch_;
    std::filesystem::path file_;
    std::vector<GiveMatchBlockMessage> blocks_;
    std::map<Member, std::shared_ptr<BlockFeed>> feeds_;
    std::set<Member> waiting_; // 来要过地图，还没给：他的回答还没到，或者地图还没到这里
    std::set<Member> absent_;  // 发起的时候不在，或者没开打就离开了房间：来了再问他一次
    std::optional<Opening> opening_;
    std::vector<std::size_t> in_;          // 主机那边的第几个人是 match_.players 的第几个
    std::map<std::size_t, bool> left_;     // 还没开局，魔兽就断开了的（主机那边的第几个人）；Beat 看到过没有
    std::map<Member, MatchGoMessage> goes_; // 开局时告诉每个人的
    std::uint16_t port_ = 0;                // 主机在这台电脑上的端口；0：还没开好
    std::vector<MatchNewsRow> news_;
    Tally tally_;
    std::map<Member, Flow> flows_;
    std::vector<Words> words_;
    std::vector<Outgoing> outgoing_;
};

} // namespace War3Map::Collab
