#pragma once

#include "RoomLink.h"
#include "RoomRelay.h"
#include "War3MapCore/Collab/RoomClient.h"
#include "War3MapCore/Collab/RoomHost.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QStringList>

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <set>

class QTcpServer;
class QTimer;

// 联机的网络收发，全部在后台线程运行；界面线程只通过排队的信号和槽与它们来往。UDP 的收发另有自己的线程，见 PacketPort。
namespace War3Map::QtCollab {

inline constexpr quint16 kDefaultRoomPort = 47800;
// 房主：在同一个端口上听 TCP 和 UDP，规则在 Collab::RoomHost。
class HostWorker final : public QObject {
    Q_OBJECT
public:
    struct Setup {
        Collab::RoomId room{};
        Collab::RoomSecret secret{};
        quint16 port = kDefaultRoomPort;
        std::optional<RelayAddress> relay;
        std::string roomKey, version;
        std::map<Collab::ItemKey, Collab::ItemValue> items;
        Collab::RoomHost::Base base;
        std::vector<Collab::ChatEntry> chat;
        std::vector<Collab::RoomTask> tasks;
        std::uint32_t firstMember = 1; // 房主自己的编号，见 RoomHost::Open
    };
    explicit HostWorker(Setup setup);
    ~HostWorker() override;

public slots:
    void Start();
    void FromOwn(const QByteArray& message);
    void Decide(quint64 connection, bool accept, bool viewOnly);
    void SetViewOnly(quint32 member, bool viewOnly);
    void Remove(quint32 member);
    void ReplaceBase(const War3Map::Collab::RoomHost::Base& base);
    void Shut(); // 从这时起不再收任何人的修改，并告诉大家房间关了
    void Stop();

signals:
    void Started(quint16 port, const QString& error); // port 为 0 时开不了
    void RelayChanged(bool ready);
    void ToOwn(const QByteArray& message);
    void JoinRequested(quint64 connection, const QString& name, const QByteArray& picture, const QString& version);
    void JoinRequestGone(quint64 connection);
    void ChatRecorded(const QByteArray& entries); // PackMessage(ChatMessage)，供落盘
    void MapUnreadable(); // 给别人下载的那份地图读不出来；换了新文件再重新开始
    void Stopped();

private:
    void Accept();
    void Adopt(QTcpSocket* socket, bool relayed);
    void Read(quint64 connection);
    void TakePackets();
    [[nodiscard]] bool Hear(quint64 connection, const std::string& message); // 返回 false：不合规则，应当断开
    void Close(quint64 connection);
    void Finish();
    void Pump();
    void Feed(quint64 connection);
    void Beat();
    void Sign();
    void RelayNews();
    [[nodiscard]] static std::int64_t Now();

    static constexpr quint64 kOwn = 1;
    Setup setup_;
    std::unique_ptr<Collab::RoomHost> host_;
    QTcpServer* server_ = nullptr;
    RelayDoor* door_ = nullptr;
    QTimer* beat_ = nullptr;
    std::unique_ptr<Collab::PacketPort> port_; // 比 links_ 后销毁
    std::map<quint64, std::unique_ptr<RoomLink>> links_;
    std::map<Collab::PacketHub::Peer, quint64> peers_; // UDP 的连接在 links_ 里是哪一条
    std::set<quint64> requests_;
    quint64 next_ = kOwn + 1;
    std::uint64_t signing_ = 0; // 正在算指纹的是第几份文件
    bool doorReady_ = false, relayReady_ = false;
    bool stopping_ = false, finished_ = false;
    // 线程池里算指纹的那一份也拿着它。交回结果和本对象销毁用同一把锁，不会交给已经销毁的对象。
    struct Life { std::mutex mutex; std::atomic_bool alive{true}; void End() { const std::lock_guard lock(mutex); alive = false; } };
    std::shared_ptr<Life> life_ = std::make_shared<Life>();
};

// 来宾：TCP 和 UDP 同时试邀请码里的全部地址，用最好的一条；断线后自动重连；下载地图。
// 从好到差：UDP 直连、TCP 直连、UDP 中转、TCP 中转。用着的 UDP 没了回音就让 TCP 顶上，过几分钟再看 UDP 通了没有。
class GuestWorker final : public QObject {
    Q_OBJECT
public:
    explicit GuestWorker(Collab::RoomInvite invite);
    ~GuestWorker() override;

public slots:
    void Start();
    void Send(const QByteArray& message);
    // 开始或继续下载地图；target 是临时文件，oldFile 可以为空。
    void FetchMap(const QString& target, const QString& oldFile);
    void Reconnect(); // 收到读不懂的内容：断开重来
    void Stop();

signals:
    void Connected();
    void Moved();                              // 换了一条更好的路，没有断过
    void Disconnected();                       // 之后自动重连
    void Unreachable(const QStringList& tried); // 一轮全部连不上；之后继续重试
    void Received(const QByteArray& message);
    void MapProgress(qulonglong missing, qulonglong total, qulonglong reused);
    void MapReady(const QString& file, const QString& sha256);
    void MapFailed(const QString& reason);
    void Measured(int latencyMs, bool relayed, bool packets); // packets：走的是 UDP
    void Stopped();

private:
    void Dial();
    void DialRelay();
    void DialPackets();
    void EndPackets();
    void TakePackets();
    [[nodiscard]] QTcpSocket* Prepare(bool relayed);
    void Read(QTcpSocket* socket);
    void Settle(); // 有更好的就换过去，更差的不再试
    void Choose(RoomLink& link);
    void Retire(RoomLink& link);
    [[nodiscard]] int Rank(const RoomLink& link) const;
    void LoseSocket(QTcpSocket* socket);
    void LosePackets();
    void AfterLoss(bool chosen);
    void Retry();
    void Beat();
    void Measure();
    void Deliver(const std::string& message);
    void Finish();

    Collab::RoomInvite invite_;
    std::unique_ptr<Collab::PacketPort> port_; // 比 packets_ 后销毁
    Collab::PacketHub::Peer peer_ = 0;         // 正在找的或者已经通了的；0：现在不试 UDP
    std::unique_ptr<PacketRoomLink> packets_;  // 通了才有
    std::map<QTcpSocket*, std::unique_ptr<TcpRoomLink>> sockets_; // 正在试的和通了的
    std::vector<std::unique_ptr<TcpRoomLink>> retired_;           // 换下来的，房主认得新的那条以后才断开
    RoomLink* chosen_ = nullptr;
    QTimer *retry_ = nullptr, *beat_ = nullptr, *dialLimit_ = nullptr, *settle_ = nullptr;
    QTimer* relayDelay_ = nullptr; // 先让直连试一会儿，再走中转
    int attempts_ = 0;
    bool stopping_ = false, finished_ = false;
    std::unique_ptr<Collab::MapDownload> download_;
    QString downloadTarget_;
    QElapsedTimer packetsDialed_, progress_; // packetsDialed_：最近一次开始或停止试 UDP 的时间
};

// 邀请码里写哪些地址：本机所有在用的网卡（局域网、虚拟局域网）和公网 IPv6。
[[nodiscard]] QStringList LocalRoomAddresses();

} // namespace War3Map::QtCollab
