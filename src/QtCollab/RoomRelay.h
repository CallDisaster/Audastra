#pragma once

#include "War3MapCore/Collab/SecureChannel.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QObject>
#include <QString>

#include <array>
#include <optional>

class QTcpSocket;
class QTimer;

// 经过中转服务器的联机：两边都连到服务器，由它把字节原样转给对方。内容从头到尾由 SecureChannel 加密，
// 服务器看得到的只有房间号的摘要、两边的地址和流量大小。服务器程序在 tools/relay，约定写在它的开头。
namespace War3Map::QtCollab {

inline constexpr quint16 kDefaultRelayPort = 47900;

struct RelayAddress { QString host; quint16 port = kDefaultRelayPort; };
// “主机”或“主机:端口”，IPv6 写成 [地址]:端口；写错时为空。
[[nodiscard]] std::optional<RelayAddress> ParseRelayAddress(const QString& text);

enum class RelayKind : char { Host = 1, Guest = 2, Accept = 3 };
using RelayKey = std::array<std::uint8_t, 16>;
[[nodiscard]] RelayKey RelayTag(const Collab::RoomId& room);
// 连上以后先说的一句：key 是房间摘要或凭据，owner 是这个房间的房主才知道的一串随机数，rank 是第几个接手的。
[[nodiscard]] QByteArray RelayHello(RelayKind kind, const RelayKey& key, const RelayKey& owner = {}, quint64 rank = 0);
inline constexpr char kRelayReady = 'R', kRelayKnock = 'G', kRelayPing = 'P', kRelayOpen = 'O', kRelayTaken = 'T'; // 服务器说的话

// 房主那边常驻的一条连接：登记房间，有人来时再单独连一条去接他；断了自己重连。
class RelayDoor final : public QObject {
    Q_OBJECT
public:
    RelayDoor(RelayAddress address, const Collab::RoomId& room, const RelayKey& owner, quint64 rank, QObject* parent);
    void Open();
    void SetRank(quint64 rank);
    void Again(); // 没登记上的话，不等了，现在就再试
    void Shut();

signals:
    void ReadyChanged(bool ready);
    void Taken(); // 登记不上：有后接手的房主在
    void Knocked(QTcpSocket* socket); // 已经和来的人接通，之后和直接连进来的一样；接手的一方负责收尾

private:
    void Read();
    void Lose();
    void Fetch(const RelayKey& token);

    RelayAddress address_;
    RelayKey tag_{}, owner_{};
    quint64 rank_ = 0;
    QTcpSocket* socket_ = nullptr;
    QTimer *retry_ = nullptr, *watch_ = nullptr;
    QElapsedTimer heard_;
    QByteArray pending_;
    int attempts_ = 0;
    bool ready_ = false, shut_ = false;
};

} // namespace War3Map::QtCollab
