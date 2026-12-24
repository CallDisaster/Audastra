#pragma once

#include "MatchDesk.h"
#include "MatchGate.h"
#include "RoomLink.h"
#include "RoomRelay.h"
#include "War3MapCore/Collab/RoomClient.h"
#include "War3MapCore/Collab/RoomHost.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QStringList>

#include <map>
#include <memory>
#include <set>

class QTcpServer;
class QTimer;

// 联机的网络收发，全部在后台线程运行；界面线程只通过排队的信号和槽与它们来往。UDP 的收发另有自己的线程，见 PacketPort。
// CutForTest：测试用，为 true 时这一台像拔了网线一样。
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
        Collab::RoomHost::Past past;
        std::optional<Collab::RoomInheritance> from; // 接手别人的房间：items 和 past 里的记录不用
        std::filesystem::path matchFolder; // 别人发起一起测试时，收来的地图放在这里
    };
    explicit HostWorker(Setup setup);
    ~HostWorker() override;
    [[nodiscard]] MatchDesk* Desk() const { return desk_.get(); } // 只在它自己的线程里用；关了门以后为空

public slots:
    void Start();
    void FromOwn(const QByteArray& message);
    void Decide(quint64 connection, bool accept, Collab::RoomRights rights);
    void SetRights(quint32 member, Collab::RoomRights rights);
    void Remove(quint32 member);
    void ReplaceBase(const War3Map::Collab::RoomHost::Base& base);
    void HandOver(const War3Map::Collab::MemberPlaces& to, bool leaves); // 让位：告诉大家去找谁。从这时起不再收任何人的修改
    void FindRelay(); // 登记不上服务器的话，现在就再试一次
    void Shut(); // 从这时起不再收任何人的修改，并告诉大家房间关了
    void Stop();
    void CutForTest(bool cut);

signals:
    void Started(quint16 port, const QString& error); // port 为 0 时开不了
    void RelayChanged(bool ready);
    void RelayTaken(); // 服务器上已经有后接手的房主
    void Returned();   // 自己还没进来，已经有人来了：原来就在房间里的，或者拿着邀请码的
    void Met();        // 自己还没进来，另一个房主找来了
    void ToOwn(const QByteArray& message);
    void JoinRequested(quint64 connection, const QString& name, const QByteArray& picture, const QString& version);
    void JoinRequestGone(quint64 connection);
    void ChatRecorded(const QByteArray& entries); // PackMessage(ChatMessage)，供落盘
    void MapUnreadable(); // 给别人下载的那份地图读不出来；换了新文件再重新开始
    void MatchFileHere(quint64 match, const QString& file); // 见 MatchDesk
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
    [[nodiscard]] bool GiveBlock(quint64 connection, RoomLink& link); // 返回 false：他现在不要，或者塞不下了
    void Trickle();
    void Beat();
    void Sign();
    void Rank(); // 接手的次序变了，重新登记
    [[nodiscard]] bool Alone() const { return !host_->Admitted(kOwn); }
    void RelayNews();
    void TakeServerNews();
    [[nodiscard]] static std::int64_t Now();

    static constexpr quint64 kOwn = 1;
    Setup setup_;
    std::unique_ptr<Collab::RoomHost> host_;
    std::unique_ptr<MatchDesk> desk_; // 用着 host_ 里的规则，先于它销毁
    QTcpServer* listener_ = nullptr;
    RelayDoor* door_ = nullptr;
    QTimer *beat_ = nullptr, *trickle_ = nullptr;
    quint64 trickled_ = 0; // 上一块给了哪一条连接
    std::unique_ptr<Collab::PacketPort> port_; // 比 links_ 后销毁
    std::map<quint64, std::unique_ptr<RoomLink>> links_;
    std::map<Collab::PacketHub::Peer, quint64> peers_; // UDP 的连接在 links_ 里是哪一条
    std::set<quint64> requests_;
    quint64 next_ = kOwn + 1;
    std::uint64_t signing_ = 0; // 正在算指纹的是第几份文件
    quint64 rank_ = 0;
    quint32 salt_ = 0; // 两个人同时接手、次序一样时，由它分先后
    Collab::PacketHub::Server server_; // UDP 那边的服务器怎么样了
    QElapsedTimer taken_;              // 上次说有后接手的房主是什么时候
    bool doorReady_ = false, relayReady_ = false, cut_ = false;
    bool stopping_ = false, finished_ = false;
    WorkerLife life_;
};

// 来宾一轮下来全部连不上，是到了哪一步。
enum class RoomTrouble {
    NoAnswer, // 邀请里没有服务器，写着的地址都没有回音
    NoServer, // 服务器也没有回音
    NoRoom,   // 服务器上没有这个房间
    NoWay,    // 服务器找到了房主，但两边直连不了，它又不传内容
};

// 来宾：TCP 和 UDP 同时试邀请码里的全部地址，用最好的一条；断线后自动重连，房主让位以后去找新的；下载地图。
// 从好到差：UDP 直连、TCP 直连、UDP 中转、TCP 中转。用着的 UDP 没了回音就让 TCP 顶上，过几分钟再看 UDP 通了没有。
class GuestWorker final : public QObject {
    Q_OBJECT
public:
    // places 见 SetPlaces。
    explicit GuestWorker(Collab::RoomInvite invite, const std::vector<Collab::MemberPlaces>& places = {});
    ~GuestWorker() override;
    [[nodiscard]] MatchGate* Gate() const { return gate_.get(); } // 只在它自己的线程里用；停下以后为空

public slots:
    void Start();
    // 邀请码以外还可能在哪里找到房主：房间里别的人，他们可能接着开。先找的在前。
    void SetPlaces(const std::vector<War3Map::Collab::MemberPlaces>& places);
    void UseRelay(bool use);
    void Send(const QByteArray& message);
    // 开始或继续下载地图；target 是临时文件，oldFile 可以为空。
    void FetchMap(const QString& target, const QString& oldFile);
    void Reconnect(); // 收到读不懂的内容：断开重来
    void Stop();
    void CutForTest(bool cut);

signals:
    void Connected();
    void Moved();                              // 换了一条更好的路，没有断过
    void Disconnected(int silentMs);           // 之后自动重连。silentMs：断开之前已经有这么久没有回音
    void Unreachable(War3Map::QtCollab::RoomTrouble trouble, const QStringList& tried); // 一轮全部连不上；之后继续重试
    void Received(const QByteArray& message);
    void MapProgress(qulonglong missing, qulonglong total, qulonglong reused);
    void MapReady(const QString& file, const QString& sha256);
    void MapFailed(const QString& reason);
    void Measured(int latencyMs, bool relayed, bool packets); // packets：走的是 UDP
    void MatchProgress(quint64 number, int percent); // 这几个见 MatchGate
    void MatchFileHere(quint64 number, const QString& file);
    void MatchFileFailed(quint64 number, const QString& reason);
    void MatchGiveFailed(const QString& reason);
    void MatchDoorOpen(quint64 match, quint16 port);
    void Stopped();

private:
    struct Place { std::string address; quint16 port = 0; bool operator==(const Place&) const = default; };
    [[nodiscard]] std::vector<Place> Places() const;
    void Dial();
    void DialRelay();
    void DialPackets();
    void EndPackets();
    void TakePackets();
    [[nodiscard]] QTcpSocket* Prepare(bool relayed, Place place);
    [[nodiscard]] bool Dialing(const Place& place) const { return std::ranges::any_of(sockets_, [&](const auto& row) { return row.second.place == place; }); }
    void Read(QTcpSocket* socket);
    void Settle(); // 有更好的就换过去，更差的不再试
    void Choose(RoomLink& link);
    void Retire(RoomLink& link);
    [[nodiscard]] int Rank(const RoomLink& link) const;
    void LoseSocket(QTcpSocket* socket);
    void LosePackets();
    void AfterLoss(bool chosen, int silentMs = 0);
    void Retry();
    [[nodiscard]] RoomTrouble Trouble() const;
    [[nodiscard]] bool RelayCarries() const { return relayed_ && !invite_.relay.empty() && !(port_ && port_->GetServer().onlyIntroduces); }
    void Beat();
    void Measure();
    void Deliver(const std::string& message);
    void Finish();

    struct Socket { std::unique_ptr<TcpRoomLink> link; Place place; }; // place 为空：中转
    Collab::RoomInvite invite_;
    std::vector<Place> others_;
    std::unique_ptr<Collab::PacketPort> port_; // 比 packets_ 后销毁
    Collab::PacketHub::Peer peer_ = 0;         // 正在找的或者已经通了的；0：现在不试 UDP
    std::unique_ptr<PacketRoomLink> packets_;  // 通了才有
    std::map<QTcpSocket*, Socket> sockets_;                       // 正在试的和通了的
    std::vector<std::unique_ptr<TcpRoomLink>> retired_;           // 换下来的，房主认得新的那条以后才断开
    RoomLink* chosen_ = nullptr;
    QTimer *retry_ = nullptr, *beat_ = nullptr, *late_ = nullptr, *settle_ = nullptr; // late_：太久连不上的不再等
    QTimer* relayDelay_ = nullptr; // 先让直连试一会儿，再走中转
    int attempts_ = 0;
    bool relayed_ = true; // 能不能走中转
    bool stopping_ = false, finished_ = false, cut_ = false;
    std::unique_ptr<Collab::MapDownload> download_;
    QString downloadTarget_;
    std::unique_ptr<MatchGate> gate_;
    QElapsedTimer packetsDialed_, progress_; // packetsDialed_：最近一次开始或停止试 UDP 的时间
};

// 邀请码里写哪些地址：本机所有在用的网卡（局域网、虚拟局域网）和公网 IPv6。
[[nodiscard]] QStringList LocalRoomAddresses();
void LogNetworkTrouble(const char* why); // 见 PacketPort::Setup::trouble，写进运行日志

} // namespace War3Map::QtCollab
