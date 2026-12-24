#pragma once

#include "War3MapCore/Types.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>

namespace War3Map::Match {

// 只听 127.0.0.1 的一个端口，自己一个线程：编辑器和这台电脑上的魔兽之间靠它说话。
// 别的电脑连不进来，也不会弹防火墙。
class LoopbackPort final {
public:
    using Link = std::uint32_t; // 从 1 起，不重复用
    using Time = std::int64_t;  // 毫秒，只比先后、算差值
    static constexpr Time kNever = INT64_MAX;

    class Handler { // 全部在端口的线程里调用
    public:
        virtual ~Handler() = default;
        virtual void Opened(Link link, Time now) = 0;
        [[nodiscard]] virtual bool Received(Link link, std::string_view bytes, Time now) = 0; // false：断开他
        virtual void Closed(Link link, Time now) = 0; // 他那边断了；自己要求断的不叫
        [[nodiscard]] virtual Time Tick(Time now) = 0; // 每次有事以后、到了上次说的时间时叫一次；返回下次什么时候
    };

    [[nodiscard]] static Result<std::unique_ptr<LoopbackPort>> Open(Handler& handler);
    void Run(); // 端口已经开着，从这时起才理会连上来的
    ~LoopbackPort(); // 全部断开，等线程停下
    LoopbackPort(const LoopbackPort&) = delete;
    LoopbackPort& operator=(const LoopbackPort&) = delete;

    [[nodiscard]] std::uint16_t Port() const noexcept;
    void Post(std::function<void(Time)> work); // 任何线程：到端口的线程里做

    // 下面两个只在端口的线程里用。
    void Send(Link link, std::string_view bytes);
    void Close(Link link); // 已经交给 Send 的发完再断

private:
    struct State;
    explicit LoopbackPort(std::unique_ptr<State> state);
    std::unique_ptr<State> state_;
};

} // namespace War3Map::Match
