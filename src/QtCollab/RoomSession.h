#pragma once

#include "RoomDocument.h"
#include "RoomFolder.h"
#include "RoomMatches.h"
#include "RoomTransport.h"

#include <QElapsedTimer>
#include <QThread>
#include <QTimer>

#include <set>
#include <span>
#include <utility>

namespace War3Map::QtCollab {

// 联机会话：把打开着的地图、房间规则和网络线程接起来。界面只看它的状态和信号。全部在界面线程。
class RoomSession final : public QObject {
    Q_OBJECT
public:
    enum class Phase { Off, Preparing, Connecting, Waiting, Downloading, Opening, Comparing, Live, Lost };
    enum class Role { None, Host, Guest };

    explicit RoomSession(QtProject::EditorProject& project, QObject* parent = nullptr);
    ~RoomSession() override;

    void SetProfile(Collab::MemberProfile profile);
    void SetVersion(std::string version) { version_ = std::move(version); }
    // 返回 true 时别人的修改先等着，见 RoomDocument::HoldWhile。
    void HoldWhile(std::function<bool()> busy) { hold_ = std::move(busy); }

    // 房主：把打开着的地图开成房间。失败时说明原因，什么也没发生。
    [[nodiscard]] Status StartHost(quint16 port = kDefaultRoomPort);
    // 帮大家找到房主的服务器，写进邀请里，来宾不用再设；它要是带中转，直连不了的人也由它传。为空时只能直连。开房以后再改要重新开。
    void SetRelay(const QString& address) { relay_ = address.trimmed(); }
    enum class RelayState { None, Connecting, Ready, Failed };
    [[nodiscard]] RelayState Relay() const noexcept { return relayState_; }
    void Decide(quint64 connection, bool accept, Collab::RoomRights rights = Collab::kEveryArea);
    void SetRights(quint32 member, Collab::RoomRights rights);
    void RemoveMember(quint32 member);
    [[nodiscard]] QString InviteText() const; // 房间开好以后才有
    // 除了网卡上的，别人还能到哪些地址找本机，例如路由器的公网地址。
    void SetExtraAddresses(const QStringList& addresses) { extraAddresses_ = addresses; }
    [[nodiscard]] quint16 Port() const noexcept { return port_; }
    // 来宾
    void StartGuest(const Collab::RoomInvite& invite, const QStringList& recentMaps);
    void Leave();
    // 换房主（RoomSuccession.cpp）。房主断了，过一会儿由名单上的下一个人接着开；他的门开着，大家自己会找过去。
    // 网络断开期间两边各有一个房主的，接通以后人少的并到人多的那边，各自的修改都合进来。
    [[nodiscard]] std::vector<std::uint32_t> Heirs() const; // 除了房主，谁能接着开，按先后
    void GiveRoomTo(quint32 member); // 房主：换他当房主，自己留下来
    void SetSuccessor(quint32 member) { successor_ = member; } // 房主：之后离开时由他接着开；0：关掉房间
    [[nodiscard]] quint32 Successor() const noexcept { return successor_; }
    // 来宾：房主断了，本机的门已经开着，还没有人来。作者可以不等，现在就由自己接着开。
    [[nodiscard]] bool MayTakeOver() const noexcept { return standby_ && standbyPort_; }
    void TakeOver();
    enum class Turn { Took, Given, Merged }; // 本机：接过了断开的房主的房间；房主把房间交给了本机；并到了另一个房主那边
    struct Patience { int lost = 12'000, step = 10'000, look = 5'000, lookAgain = 30'000, meet = 8'000; }; // 毫秒
    static inline Patience patience; // 测试里改短
    void GiveWay(); // 房主：GiveWayAsked 问的那个人，让给他，自己并过去
    void CutForTest(bool cut); // 测试用：像拔了网线一样
    // 离开、关图、存盘之前把两边补齐，返回还差几处。
    // TakeIn：已经收到的别人的修改现在就写进文档；作者有内容写到一半时写不进来。
    // SendOut：来宾自己的修改发给房主，最多等两秒回执。房主自己的地图就是正本，没有要送的。
    int TakeIn(RoomDocument::Moment moment = RoomDocument::Moment::Any);
    int SendOut(RoomDocument::Moment moment = RoomDocument::Moment::Any);

    // 编辑器发生的事
    void MapOpened();
    void MapOpenFailed(); // 没能打开房间里的地图，或者作者不想关掉现在这张
    bool MapClosing();    // 离开房间。返回 true：离开时又写进来了几处别人的修改
    void MapSaved();

    [[nodiscard]] Phase CurrentPhase() const noexcept { return phase_; }
    [[nodiscard]] Role CurrentRole() const noexcept { return role_; }
    [[nodiscard]] bool Active() const noexcept { return phase_ != Phase::Off; }
    [[nodiscard]] bool Live() const noexcept { return phase_ == Phase::Live; }
    // 来宾的地图已经打开、还没和房间对照完：编号还没换成房间里的，这时的修改对不上，编辑器先不收修改。
    [[nodiscard]] bool Joining() const noexcept { return role_ == Role::Guest && document_ && !entered_; }
    [[nodiscard]] std::uint32_t Self() const { return client_ ? client_->Room().member : 0; }
    using Edit = Collab::RoomClient::Edit;
    // 房主让本机改哪几块。别的块里改了也会换回房间里的内容。
    [[nodiscard]] Collab::RoomRights Rights() const { return client_ ? client_->Rights() : Collab::kEveryArea; }
    [[nodiscard]] bool ViewOnly() const { return !Rights(); }
    [[nodiscard]] bool MayRevert(const Edit& edit) const;
    [[nodiscard]] bool MayChange(const Collab::ItemKey& key) const { return (Collab::AreasOf(key.kind) & Rights()) != 0; }
    [[nodiscard]] QString MapName() const;
    [[nodiscard]] const RoomFolder& Folder() const noexcept { return folder_; }
    [[nodiscard]] const std::map<std::uint32_t, Collab::RoomMember>& Members() const;
    [[nodiscard]] const std::map<Collab::RoomClient::PresenceKey, Collab::MemberPresence>& Presences() const;
    [[nodiscard]] const std::vector<Collab::ChatEntry>& Chat() const;
    [[nodiscard]] const std::vector<Collab::RoomTask>& Tasks() const;
    [[nodiscard]] const std::vector<Collab::RoomChannel>& Channels() const; // 大家自己加的，不含 kRoomChannels
    [[nodiscard]] const std::deque<Edit>& Edits() const; // 进来以后大家的修改，旧的在前
    struct Request { quint64 connection = 0; QString name; QByteArray picture; QString version; };
    [[nodiscard]] const std::vector<Request>& Requests() const noexcept { return requests_; }
    struct Progress { quint64 missing = 0, total = 0, reused = 0; };
    [[nodiscard]] Progress Download() const noexcept { return download_; }
    [[nodiscard]] int LatencyMs() const noexcept { return latency_; }
    [[nodiscard]] bool Relayed() const noexcept { return relayed_; } // 来宾：经服务器中转连着房主
    [[nodiscard]] bool OverPackets() const noexcept { return packets_; } // 来宾：走的是 UDP
    // 不让改的只算刚改的、马上要退回的。
    [[nodiscard]] bool HasUnsent() const { return document_ && (document_->Workspace().HasUnsent() || (edited_ && document_->Workspace().HasForbidden())); }
    [[nodiscard]] std::vector<Collab::ItemKey> HeldItems() const { return document_ ? document_->Workspace().HeldItems() : std::vector<Collab::ItemKey>{}; } // 没有同步、只留在本机的内容
    [[nodiscard]] bool OlderEditorsHere() const { return client_ && !client_->NamesAllowed(); } // 房间里有人的编辑器收不下中文名的文件
    [[nodiscard]] std::uint64_t Sequence() const { return document_ ? document_->Workspace().State().Sequence() : 0; } // 房间里第几次修改
    // 本机的修改都被房间收下，收到的修改也都写进了文档。
    [[nodiscard]] bool Settled() const { return document_ && !HasUnsent() && !document_->Workspace().HasIncoming(); }
    // 别人的修改已经到了，本机开着对话框或有内容写了一半，等了一会儿还没写进来。
    [[nodiscard]] bool Waiting() const noexcept { return waiting_; }
    [[nodiscard]] QString WaitingFor() const { return waiting_ && document_ ? document_->Busy() : QString{}; }

    [[nodiscard]] RoomMatches& Matches() const noexcept { return *matches_; } // 一起测试

    void Say(Collab::SayMessage message);
    void EditTask(Collab::EditTaskMessage message); // 能不能领到由房主说了算，结果看 TasksChanged
    void EditChannel(Collab::EditChannelMessage message);
    void SetPresence(bool agent, Collab::MemberPresence presence);
    // 冲突处换成本机的内容、退回一次修改。现在动不了文档时（正在保存、开着对话框、只能看）返回 false。
    [[nodiscard]] bool TakeMine(std::span<const Collab::SharedWorkspace::Notice> notices, const QString& label);
    [[nodiscard]] bool RevertEdit(std::uint64_t sequence, const QString& label);

signals:
    void PhaseChanged();
    void MembersChanged();
    void PresenceChanged();
    void ChatArrived(int count); // 最后 count 条是新的
    void ChatCut();              // 换了房主，后面几条没有了；重新收到的随后就来
    void TasksChanged();
    void ChannelsChanged();
    void EditsChanged();
    void RequestsChanged();
    void ProgressChanged();
    void Failed(const QString& reason); // 房间开不了、进不去或中断；随后回到 Off
    void Left(const QString& reason);   // 房间结束：自己离开时 reason 为空
    void Unreachable(const QString& reason); // 还连不上，会一直再试
    void HostChanged(War3Map::QtCollab::RoomSession::Turn turn, quint32 host); // host：现在的房主
    // 另一台编辑器也开着这个房间，按规矩该并过去。可是请出去的人里有能接手的，他也能这样说，所以由作者定；一个人只问一次。
    void GiveWayAsked(quint32 host);
    void MemberRemoved(const QString& name);
    void OpenMap(const QString& file);  // 地图已经在本机，请编辑器打开它，之后会经 MapOpened 告诉会话
    void Integrated(const War3Map::QtCollab::RoomDocument::Integrated& result);
    void UndoBlocked(int places);
    void UndoRenamed(const std::vector<War3Map::Collab::RenamedItem>& renamed);
    void UndoRefused(const std::vector<War3Map::Collab::ItemKey>& items);
    void HeldChanged();
    void MapUnreadable(); // 房主：给别人下载的地图副本读不出来
    void RelayChanged();
    void Withdrawn(War3Map::Collab::RoomRights areas); // 改了不让改的，已经换回去；是哪几块

private:
    friend class RoomMatches; // 会话的一部分，单独放一个文件
    // 一个网络线程。它的信号是排着队送来的：已经不用了的那个留下的，按编号认出来，不再处理。
    template <class Worker> struct Running {
        Worker* worker = nullptr;
        quint64 id = 0;
        explicit operator bool() const noexcept { return worker != nullptr; }
    };
    [[nodiscard]] Running<HostWorker> NewHost(HostWorker::Setup setup);
    [[nodiscard]] Running<GuestWorker> NewGuest(const std::vector<Collab::MemberPlaces>& places = {});
    [[nodiscard]] QString TroubleText(RoomTrouble trouble, const QStringList& tried) const;
    template <class Worker> [[nodiscard]] Running<Worker> Launch(Worker* worker, quint64 id);
    template <class Worker> void Stop(Running<Worker>& run);
    template <class Function> [[nodiscard]] auto From(quint64 id, Function function) {
        return [this, id, function = std::move(function)](auto&&... values) {
            if (id == host_.id || id == guest_.id || id == standby_.id || id == scout_.id) function(std::forward<decltype(values)>(values)...);
        };
    }
    template <class Worker, class Function> static void Ask(const Running<Worker>& run, Function function, Qt::ConnectionType type = Qt::QueuedConnection) {
        if (run) QMetaObject::invokeMethod(run.worker, [worker = run.worker, function = std::move(function)] { function(*worker); }, type);
    }

    static void Log(const QString& line); // 运行日志。会随错误报告发出去：不写人名、地址和地图里的名字
    void SetPhase(Phase phase);
    void End(const QString& reason, bool failure);
    void StopWorkers();
    [[nodiscard]] std::unique_ptr<Collab::RoomClient> NewClient();
    void OnMessage(const QByteArray& message);
    void AfterClient(); // 发出 RoomClient 攒下的消息，按它的消息更新状态
    void Pump();
    void EnterStage();
    void AttachDocument(std::shared_ptr<RoomDocument> document);
    void PrepareGuestMap();
    void PlaceGuestMap(const QString& file, bool move);
    void RequestOpen(const QString& file);
    void ReadyToCompare();
    void Flush();
    void Integrate();
    void WriteIn();
    void Hear(); // 网络线程已经收下、还没轮到界面处理的，现在就处理
    [[nodiscard]] bool Entered() const;  // 进来以后，账本和打开着的地图一直对得上；断线期间也是
    [[nodiscard]] int Unsent() const;
    [[nodiscard]] QString Stranded();    // 房主先结束时两边还差着的内容
    void MakeBase(std::function<void(std::optional<Collab::RoomHost::Base>)> done);
    static void SweepLeftovers();
    void OpenDoors(quint16 port, Collab::RoomHost::Base base);
    // 换房主
    [[nodiscard]] Collab::RoomPlaces OwnPlaces() const;
    void ReportPlaces();                 // 告诉房主：以后到哪里找本机
    void PlanTakeOver(int silentMs);     // 刚断开：轮到本机时把门打开
    void OpenStandby();
    void OnStandby(quint16 port);        // 门开了；0：开不了
    void CloseStandby();
    [[nodiscard]] std::vector<Collab::MemberPlaces> Others() const;
    [[nodiscard]] std::vector<Collab::MemberPlaces> Missing() const; // 断了的人，没有说过再见
    void PlanLook();                     // 当着房主有人断了：他那边可能也有个房主，过一会儿出去找
    void Look(bool relay);
    void OnScout(const QByteArray& message);
    void EndLook();
    void StepDown(const Collab::MemberPlaces& to); // 让位给他，从这时起本机是来宾，由调用的一方接上他

    QtProject::EditorProject& project_;
    RoomMatches* const matches_;
    Collab::MemberProfile profile_;
    std::function<bool()> hold_;
    std::string version_;
    Phase phase_ = Phase::Off;
    Role role_ = Role::None;
    quint64 run_ = 0; // 每次开始加一；后台任务回来时对不上就作废
    quint64 workers_ = 0;
    Running<HostWorker> host_, standby_; // standby_：来宾这边门已经开了，还没有人来
    Running<GuestWorker> guest_, scout_; // scout_：当着房主，出去找另一个房主
    std::unique_ptr<Collab::RoomClient> client_;
    std::shared_ptr<RoomDocument> document_;
    RoomDocument::Items started_; // 房主开房时的内容，对照时原样交回
    std::uint32_t firstMember_ = 1; // 房主自己这次的编号
    Collab::RoomInvite invite_;
    quint16 port_ = 0, standbyPort_ = 0;
    std::unique_ptr<QTcpSocket> kept_; // 来宾：接手时要开的端口，先占着
    QStringList extraAddresses_;
    QTimer takeOver_, look_, meet_;
    std::vector<std::uint32_t> missing_; // 上次出去找的是谁
    int looks_ = 0; // 为他们找过几次
    std::vector<quint32> rivals_; // 问过作者要不要让给谁
    quint32 yieldTo_ = 0;          // 作者同意让给他
    quint32 successor_ = 0;
    bool opening_ = false, cut_ = false; // opening_：正在准备开门用的地图副本
    bool standbyRelay_ = false; // 开着的门在中转服务器登记上了
    QString relay_;
    RelayState relayState_ = RelayState::None;
    RoomFolder folder_;
    QStringList recentMaps_;
    enum class Fetch { None, Searching, Downloading, Opening }; // 来宾的地图准备到哪一步
    Fetch fetch_ = Fetch::None;
    QString wantedFile_, openedSha_, triedSha_;
    std::vector<Request> requests_;
    Progress download_;
    int latency_ = 0, violations_ = 0;
    bool relayed_ = false, packets_ = false;
    QStringList labels_; // 上次发送以后做过的几样修改的名字
    QTimer flush_, integrate_, presence_;
    std::map<bool, Collab::MemberPresence> ownPresence_;
    std::uint64_t storedChat_ = 0, shownChat_ = 0; // 已经落盘、已经告诉界面的聊天到第几条
    bool entered_ = false; // 对照完过一次，断线重连时照样能编辑
    bool edited_ = false;              // 上次发送以后本机改过
    Collab::RoomRights withdrawn_ = 0; // 这几块里有作废的修改还没换回去
    QElapsedTimer blocked_; // 别人的修改从什么时候开始写不进来
    bool waiting_ = false, ending_ = false;
    bool wrote_ = false; // 写进来过别人的修改，见 MapClosing
    std::vector<QPointer<QThread>> threads_; // 开过的网络线程，退出前等它们结束
};

} // namespace War3Map::QtCollab
