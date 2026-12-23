#pragma once

#include "War3MapCore/Collab/PacketPort.h"
#include "War3MapCore/Collab/RoomProtocol.h"

#include <QElapsedTimer>
#include <QTcpSocket>

#include <functional>
#include <vector>

namespace War3Map::QtCollab {

inline constexpr int kHeartbeatMs = 4000, kSilenceMs = 20000; // 这么久没有任何数据就当作断线
inline constexpr int kGoodbyeMs = 1000; // 说完最后一句，最多等对方这么久来断开

// 和对方的一条加密连接，底下是 TCP 或 UDP。它只管往外写；收到的内容和断开的通知由持有它的一方自己接。
class RoomLink {
public:
    RoomLink() = default;
    virtual ~RoomLink() = default;
    RoomLink(const RoomLink&) = delete;
    RoomLink& operator=(const RoomLink&) = delete;

    virtual void Write(const Collab::PackedMessage& message, const Collab::MessageWay& way = {}) = 0;
    virtual void Limit(std::size_t bytes) = 0;    // 对方发来的一条消息最多这么大
    virtual void End() = 0;                       // 排着的说完以后断开
    virtual void Break() = 0;                     // 马上断开，稍后会有断开的通知
    [[nodiscard]] virtual bool HasRoom() = 0;     // 能不能再塞一块地图数据；不能时，等有了余量会通知
    [[nodiscard]] virtual bool Beat() = 0;        // 每隔 kHeartbeatMs 调用一次；太久没有动静时返回 false
    [[nodiscard]] virtual int LatencyMs() const = 0; // 还没量到时为 0
    [[nodiscard]] virtual bool Relayed() const = 0;

    bool closing = false, admitted = false;
    bool goodbye = false; // 对方已经说了最后一句
};

// 结束时由听到最后一句的一方断开，说的一方只管把收到的读掉：先断开的一方若还有没读的数据，
// 系统会直接重置连接，对方就收不到最后那一句。
class TcpRoomLink final : public RoomLink {
public:
    // relayed：连的是中转服务器，还要等它和房主接通。套接字从此归它，随它一起断开。
    TcpRoomLink(QTcpSocket& socket, Collab::SecureChannel::Role role, const Collab::RoomId& room, const Collab::RoomSecret& secret, bool relayed = false);
    ~TcpRoomLink() override;
    void Write(const Collab::PackedMessage& message, const Collab::MessageWay& way) override; // 发不出去或对方太久不收时断开
    void Limit(std::size_t bytes) override { channel_.Limit(bytes); }
    void End() override;
    void Break() override;
    [[nodiscard]] bool HasRoom() override;
    [[nodiscard]] bool Beat() override;
    [[nodiscard]] int LatencyMs() const override { return latency_; }
    [[nodiscard]] bool Relayed() const override { return relayed_; }

    // 收一段。心跳在这里就答了，不会交出来。返回 false：不知道口令，或者发来的不合规则，应当断开。
    [[nodiscard]] bool Read(std::vector<std::string>& messages);
    void Flush(); // 把通道里待发的字节交给套接字
    [[nodiscard]] bool Agreed() const { return channel_.Agreed(); }
    [[nodiscard]] QTcpSocket* Socket() const { return socket_; }
    [[nodiscard]] int AgeMs() const { return static_cast<int>(opened_.elapsed()); }
    bool waiting = false; // 还没和房主接通

private:
    QTcpSocket* const socket_;
    Collab::SecureChannel channel_;
    QElapsedTimer opened_, heard_;
    const bool relayed_;
    int latency_ = 0;
};

class PacketRoomLink final : public RoomLink {
public:
    // broken：断开的通知，可能在 Break 里面就调用。
    PacketRoomLink(Collab::PacketPort& port, Collab::PacketHub::Peer peer, std::function<void()> broken);
    void Write(const Collab::PackedMessage& message, const Collab::MessageWay& way) override;
    void Limit(std::size_t bytes) override { port_.Limit(peer_, bytes); }
    void End() override;
    void Break() override;
    [[nodiscard]] bool HasRoom() override;
    [[nodiscard]] bool Beat() override { return true; } // 心跳和断线由 PacketHub 管
    [[nodiscard]] int LatencyMs() const override;
    [[nodiscard]] bool Relayed() const override;
    [[nodiscard]] bool Lost() const;
    void Drained(); // 收到 PacketHub 的 Drained 时调用

private:
    Collab::PacketPort& port_;
    const Collab::PacketHub::Peer peer_;
    std::function<void()> broken_;
    qint64 room_;
    bool asked_ = false;
};

} // namespace War3Map::QtCollab
