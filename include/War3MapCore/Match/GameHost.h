#pragma once

#include "War3MapCore/Match/MatchTable.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Match {

// 一局局域网游戏的主机，和游戏自带的主机说同一种话（W3GS）。只处理字节和时间，不碰套接字：
// 本机多开的几个窗口经回环地址连过来，联机房间里别人的经房间的通道过来，对它来说都一样。
//
// 游戏只认同一份地图、同一串操作：主机把大家的操作按固定的间隔排好先后，原样发给每个人，自己不懂里面是什么。
// 每走一步，每个魔兽都报一个校验值；几家不一样就是不同步了，记下从什么时候开始、谁和谁不一样。
class GameHost final {
public:
    using Time = std::int64_t; // 毫秒，只比先后、算差值
    using Link = std::uint32_t; // 一条连接，编号由调用的一方定
    static constexpr Time kNever = INT64_MAX;
    static constexpr std::size_t kNobody = static_cast<std::size_t>(-1);

    struct Setup {
        std::string mapPath; // 相对游戏目录，例如 Maps\\Audastra\\1234\\test.w3x
        std::vector<std::string> ownPaths; // 各人放的地方不一样时：第 n 个人的是第 n 项，mapPath 不用填
        MapCheck check;
        Table table;
        std::vector<std::size_t> seats; // 等几个人，各坐 table 的哪一格
        std::vector<std::string> names; // 各人叫什么已经说好时：以它为准，不听他的游戏自己报的
        std::uint32_t version = 27;     // 魔兽是 1 点几；只看得见和自己一样的版本开的局
        std::uint32_t key = 0;          // 这一局的暗号，随机：第 n 个人的是 key + n，别处的游戏连过来时认得出
        std::uint32_t seed = 0;         // 游戏里的随机数从它开始
        Time interval = 50;             // 每隔多久发一次操作
        Time patience = 60'000;         // 一个人卡住这么久就不再等他
        // 等人进来、等大家读图，各最多等多久；到时候进来了的、读完了的先开始，一个也没有就算完了。
        Time gather = kNever, load = kNever;
        [[nodiscard]] const std::string& PathOf(std::size_t player) const { return ownPaths.empty() ? mapPath : ownPaths.at(player); }
    };
    enum class Stage { Gathering, Loading, Playing, Over };
    struct News {
        enum class Kind {
            Arrived,   // 进来了，地图也对得上
            WrongMap,  // 他那边的地图不是这一份
            Started,   // 开局，大家开始读图
            Loaded,    // 他读完图了
            Playing,   // 都读完了
            Left,      // 走了；reason 是游戏给的原因
            Slow,      // 他跟不上了，大家停下来等他
            CaughtUp,  // 跟上了
            OutOfStep, // 不同步：sides 里每一组内部一致，组与组不一致
            Over,      // 人都走了，或者都没来
        } kind = Kind::Arrived;
        std::size_t player = kNobody;
        std::uint32_t reason = 0;
        Time at = 0; // 开打以后过了多久（游戏里的时间）
        std::vector<std::vector<std::size_t>> sides;
    };
    struct Tally { // 走了几步，其中几步比对过校验值，几步不一致
        std::uint64_t steps = 0, compared = 0, apart = 0;
        std::uint64_t last = 0; // 最后比对的是第几步：只剩一个人以后就没得比了
        // 一直比对到了最后。各家报上来有先有后，差几秒不算。
        [[nodiscard]] bool ToTheEnd() const { return last && steps - last <= 60; }
    };

    explicit GameHost(Setup setup);
    ~GameHost();
    GameHost(const GameHost&) = delete;
    GameHost& operator=(const GameHost&) = delete;

    [[nodiscard]] std::string Announcement(std::size_t player, std::uint16_t port) const; // 见下面的 Announcement

    void Open(Link link, Time now, std::size_t player = kNobody); // player：知道这条连接是谁的，他只能是这一个
    // 返回 false：说的不是游戏的话，或者不是这一局的人，应当断开。
    [[nodiscard]] bool Receive(Link link, std::string_view bytes, Time now);
    void Close(Link link, Time now);
    [[nodiscard]] std::string Take(Link link); // 要发给他的
    [[nodiscard]] std::vector<Link> Unwanted(Time now); // 连上来半天没报上名字的，应当断开

    void Skip(std::size_t player, Time now); // 他不会来了，或者走了不再回来：不等他。人都不会来时就算完了
    void Start(Time now);          // 不等没来的，已经进来的先开始
    void GoOn(Time now);           // 开局以后，不等还没读完图的。要有人读完了才行
    void Advance(Time now); // 每次收到东西以后叫一次，到了 Next 说的时间也叫
    [[nodiscard]] Time Next() const;

    [[nodiscard]] Stage CurrentStage() const noexcept;
    [[nodiscard]] std::size_t Present() const noexcept; // 现在有几个人在里面
    [[nodiscard]] bool Here(std::size_t player) const noexcept;
    [[nodiscard]] Tally Count() const noexcept;
    [[nodiscard]] std::vector<News> TakeNews();

private:
    struct State;
    std::unique_ptr<State> state_;
};
// 告诉第 player 个魔兽“局域网里有这一局”的那个包，port 是他要连的本机端口。
[[nodiscard]] std::string Announcement(const GameHost::Setup& setup, std::size_t player, std::uint16_t port);

} // namespace War3Map::Match
