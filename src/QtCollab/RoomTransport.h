#pragma once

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
class QTcpSocket;
class QTimer;

// 联机的网络收发，全部在后台线程运行；界面线程只通过排队的信号和槽与它们来往。
namespace War3Map::QtCollab {

inline constexpr quint16 kDefaultRoomPort = 47800;
inline constexpr int kHeartbeatMs = 4000, kSilenceMs = 20000; // 这么久没有任何数据就当作断线
inline constexpr int kIntroduceMs = 10000; // 连上以后这么久还说不出口令的，断开
inline constexpr int kGoodbyeMs = 1000; // 说完最后一句，最多等对方这么久来断开

// 一条已经加密的连接。
// 结束时由听到最后一句的一方断开，说的一方只管把收到的读掉：先断开的一方若还有没读的数据，
// 系统会直接重置连接，对方就收不到最后那一句。
struct RoomLink {
    QTcpSocket* socket = nullptr;
    std::unique_ptr<Collab::SecureChannel> channel;
    QElapsedTimer opened, heard;
    bool closing = false, admitted = false;
    bool waiting = false; // 连上了中转服务器，还没和房主接通
    bool goodbye = false; // 对方已经说了最后一句
    void Write(std::string_view message, bool compress = true); // 发不出去或对方太久不收时断开
    void Flush(); // 把通道里待发的字节交给套接字
};

// 房主：监听、收发，规则在 Collab::RoomHost。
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
    void Adopt(QTcpSocket* socket);
    void Read(quint64 connection);
    void Close(quint64 connection);
    void Finish();
    void Pump();
    void Feed(quint64 connection);
    void Beat();
    void Sign();
    [[nodiscard]] static std::int64_t Now();

    static constexpr quint64 kOwn = 1;
    Setup setup_;
    std::unique_ptr<Collab::RoomHost> host_;
    QTcpServer* server_ = nullptr;
    RelayDoor* door_ = nullptr;
    QTimer* beat_ = nullptr;
    std::map<quint64, RoomLink> links_;
    std::set<quint64> requests_;
    quint64 next_ = kOwn + 1;
    std::uint64_t signing_ = 0; // 正在算指纹的是第几份文件
    bool stopping_ = false, finished_ = false;
    // 线程池里算指纹的那一份也拿着它。交回结果和本对象销毁用同一把锁，不会交给已经销毁的对象。
    struct Life { std::mutex mutex; std::atomic_bool alive{true}; void End() { const std::lock_guard lock(mutex); alive = false; } };
    std::shared_ptr<Life> life_ = std::make_shared<Life>();
};

// 来宾：同时试邀请码里的全部地址，用最先通的一条；断线后自动重连；下载地图。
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
    void Connected(const QString& address);
    void Disconnected();                       // 之后自动重连
    void Unreachable(const QStringList& tried); // 一轮全部连不上；之后继续重试
    void Received(const QByteArray& message);
    void MapProgress(qulonglong missing, qulonglong total, qulonglong reused);
    void MapReady(const QString& file, const QString& sha256);
    void MapFailed(const QString& reason);
    void Latency(int ms);
    void Stopped();

private:
    void Dial();
    [[nodiscard]] QTcpSocket* Prepare(bool relayed);
    void DialRelay();
    void Read(QTcpSocket* socket);
    void Lose(QTcpSocket* socket);
    void Retry();
    void Beat();
    void Deliver(const std::string& message);
    void Finish();
    [[nodiscard]] bool Chosen(const QTcpSocket* socket) const { return chosen_ && chosen_ == socket; }

    Collab::RoomInvite invite_;
    std::map<QTcpSocket*, RoomLink> links_; // 选定之前可能有几条在试
    QTcpSocket* chosen_ = nullptr;
    QTimer *retry_ = nullptr, *beat_ = nullptr, *dialLimit_ = nullptr;
    QTimer* relayDelay_ = nullptr; // 先让直连试一会儿，再走中转
    int attempts_ = 0;
    bool stopping_ = false, finished_ = false;
    std::unique_ptr<Collab::MapDownload> download_;
    QString downloadTarget_;
    QElapsedTimer clock_, progress_;
};

// 邀请码里写哪些地址：本机所有在用的网卡（局域网、虚拟局域网）和公网 IPv6。
[[nodiscard]] QStringList LocalRoomAddresses();

} // namespace War3Map::QtCollab
