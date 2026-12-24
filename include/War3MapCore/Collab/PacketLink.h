#pragma once

#include "War3MapCore/Collab/SecureChannel.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Collab {

// 握手算出来的密钥和连接编号。编号是随机数：收到的包认 own，发出的包写 other，不看对方的地址。
struct PacketKeys {
    std::array<std::uint8_t, 32> send{}, receive{};
    std::uint64_t own = 0, other = 0;
};

// 跑在 UDP 上的可靠连接。只处理字节和时间，不碰套接字，所以能在测试里接上模拟的坏网络。
// 每个包单独加密、单独编号，编号从不重用；丢了哪个包，就把里面的内容装进新的包再发，别的包不用跟着等。
//   · 三条各自有序的通道：Game 放一起测试时的游戏数据，Talk 放修改和聊天，Bulk 放地图数据。排在前面的有话要发时，后面的让路。
//     0.8.0 认不得 Game，收到就断开：只能发给说过自己会的人，见 RoomProtocol 的 kMatchAbility。
//   · 光标位置这类只有最新一份有用的内容走 SendLatest：旧的还没发出去就直接换掉。
//   · 发多快见 PacketPace：照着量到的送达速度发，不会因为随机丢包就慢下来，也不把路由器的缓冲塞满。
//   · 丢包的网络上，刚发出的几条小消息会很快再发一份，不等确认说丢了才补。
class PacketLink final {
public:
    using Time = std::int64_t; // 微秒，只比先后、算差值
    static constexpr Time kNever = INT64_MAX;
    static constexpr std::size_t kPacketBytes = 1200;             // 一个包最多这么大，套在隧道里也走得通
    static constexpr std::size_t kWindowBytes = 8u * 1024 * 1024; // 一条通道最多有这么多还没确认
    static constexpr std::size_t kMaximumSlots = 256;

    enum class Lane : std::uint8_t { Talk, Bulk, Game };
    enum class Got : std::uint8_t { Nothing, Late, Newest }; // 不是给这条连接的，或者收过了；迟到的；比收到过的都新
    struct Health {
        Time rtt = 0, shortest = 0; // 平滑后的往返时间；最近最短的一次。还没量到时为 0
        double loss = 0;            // 最近丢包的比例
        double speed = 0;           // 估计的送达速度，字节每秒
    };

    // 收到的包是给哪条连接的；不是这种包时为空。
    [[nodiscard]] static std::optional<std::uint64_t> Target(std::string_view packet) noexcept;

    // rtt 是握手时量到的往返时间，不知道就写 0。
    explicit PacketLink(const PacketKeys& keys, Time now, Time rtt = 0);
    ~PacketLink();
    PacketLink(const PacketLink&) = delete;
    PacketLink& operator=(const PacketLink&) = delete;

    void Limit(std::size_t bytes) noexcept;             // 对方发来的一条消息最多这么大，超过就当作坏了
    void Send(Lane lane, const PackedMessage& message); // 一定送到，同一条通道里先后不变
    // 同一格里只有最新的一份有用：旧的换掉，丢了只补最新的。与别的消息不保证先后。
    void SendLatest(std::uint32_t slot, const PackedMessage& message);
    void Close(); // Talk 里排着的都送到以后，告诉对方断开

    // 收到一个包，完整的消息按顺序追加到 messages。别人伪造的、传坏了的包不影响连接。
    [[nodiscard]] Got Receive(std::string_view packet, Time now, std::vector<std::string>& messages);
    // 一直调用到为空：每次给出一个现在就要发的包。
    [[nodiscard]] std::optional<std::string> NextPacket(Time now);
    // 期间没有收到包、也没有新内容时，到这个时间再调用 NextPacket。
    [[nodiscard]] Time NextTime(Time now) const;
    void Moved(Time now); // 换了一条路，原来量的速度和往返时间作废

    [[nodiscard]] std::size_t Waiting(Lane lane) const noexcept; // 排着队还没发出去的字节
    [[nodiscard]] bool Quiet() const noexcept;     // 要发的全都送到了
    [[nodiscard]] bool Confirmed() const noexcept; // 收到过对方一个正确的包，对方确实知道口令
    [[nodiscard]] bool Closed() const noexcept;    // 对方说了再见
    [[nodiscard]] bool Broken() const noexcept;    // 对方发来了不合规则的内容，不能再用
    [[nodiscard]] Time Heard() const noexcept;     // 最近一次收到对方的包
    [[nodiscard]] Time Unanswered(Time now) const noexcept; // 问了话以后等了多久还没有回音；没在等时为 0
    [[nodiscard]] Health GetHealth() const noexcept;

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace War3Map::Collab
