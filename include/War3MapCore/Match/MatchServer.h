#pragma once

#include "War3MapCore/Match/GameHost.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace War3Map::Match {

// 一局的主机，连同它的线程和 127.0.0.1 上的端口。这台电脑上的魔兽直接连过来；房间里别人的，由房间把收到的话交给它。
// 除了两个回调，全部函数可以在任何线程调用。
class MatchServer final {
public:
    using Member = std::uint32_t;
    struct Setup {
        GameHost::Setup game;
        std::vector<Member> members;                                    // 与 game.seats 同序，谁是房间里别的电脑上的人；0 和不够长的是这台电脑上的
        std::function<void()> changed;                                  // 有新消息了，来调用 TakeNews。在主机的线程里调用，不要在里面等别的
        std::function<void(Member member, std::string bytes)> toMember; // 交给房间里的这个人；空的表示让他断开。也在主机的线程里
    };
    [[nodiscard]] static Result<std::unique_ptr<MatchServer>> Open(Setup setup);
    ~MatchServer(); // 这一局结束，全部断开
    MatchServer(const MatchServer&) = delete;
    MatchServer& operator=(const MatchServer&) = delete;

    [[nodiscard]] std::uint16_t Port() const noexcept;
    [[nodiscard]] std::string Announcement(std::size_t player) const; // 这台电脑上第 player 个魔兽要的公告
    void Start();                                                     // 不等没来的，已经进来的先开始
    void GoOn();                                                      // 开局以后，不等还没读完图的
    // 房间转来的。空的表示他那边断了，或者不会来了：不再等他，后面再说什么也不听；0 是这台电脑上的那一个不会来了。不在 members 里的人不理。
    void FromMember(Member member, std::string bytes);
    [[nodiscard]] std::vector<GameHost::News> TakeNews();
    [[nodiscard]] GameHost::Tally Count() const;

private:
    struct State;
    explicit MatchServer(std::unique_ptr<State> state);
    std::unique_ptr<State> state_;
};

// 房间里不是房主的人用：自己电脑上的魔兽连到这里，说的话经房间送给主机，主机的话再送回来。
// 只放行这一局用得到的那几种包，别的程序连上来说别的话会被断开。
class MatchDoor final {
public:
    struct Setup {
        std::uint32_t key = 0;                         // 这台电脑上的魔兽该说的暗号，见 GameHost::Setup::key
        std::function<void(std::string bytes)> toHost; // 交给房间；空的表示游戏断开了。在它自己的线程里调用
    };
    [[nodiscard]] static Result<std::unique_ptr<MatchDoor>> Open(Setup setup);
    ~MatchDoor();
    MatchDoor(const MatchDoor&) = delete;
    MatchDoor& operator=(const MatchDoor&) = delete;

    [[nodiscard]] std::uint16_t Port() const noexcept;
    void FromHost(std::string bytes); // 房间转来的；空的表示主机让断开

private:
    struct State;
    explicit MatchDoor(std::unique_ptr<State> state);
    std::unique_ptr<State> state_;
};

} // namespace War3Map::Match
