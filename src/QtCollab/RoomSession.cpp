#include "RoomSession.h"

#include "EditorProject.h"
#include "War3MapCore/Feedback/RunLog.h"
#include "War3MapCore/Hash.h"
#include "War3MapCore/MapArchiveSession.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QRandomGenerator>
#include <QScopedValueRollback>
#include <QThreadPool>
#include <QUndoStack>

namespace War3Map::QtCollab {
using namespace Collab;
namespace {
constexpr int kFlushMs = 150, kIntegrateMs = 90, kPresenceMs = 80; // 连续修改并成一份发；别人的修改稍攒一下再写进文档
constexpr qint64 kWaitingMs = 2000; // 别人的修改等了这么久还写不进来，才在面板上说
constexpr qint64 kReceiptMs = 2000; // 来宾离开前，最多等这么久房主的回执
QByteArray Bytes(const std::string& text) { return {text.data(), static_cast<qsizetype>(text.size())}; }
QString Text(const std::string& text) { return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size())); }
QString PathText(const std::filesystem::path& path) { return QString::fromStdWString(path.wstring()); }
std::int64_t Now() { return QDateTime::currentMSecsSinceEpoch(); }
QString FirstReason(const std::vector<Diagnostic>& diagnostics) { return diagnostics.empty() ? QString() : Text(diagnostics.front().message); }
} // namespace

RoomSession::RoomSession(QtProject::EditorProject& project, QObject* parent) : QObject(parent), project_(project), matches_(new RoomMatches(*this)) {
    flush_.setSingleShot(true);
    flush_.setInterval(kFlushMs);
    connect(&flush_, &QTimer::timeout, this, &RoomSession::Flush);
    integrate_.setSingleShot(true);
    integrate_.setInterval(kIntegrateMs);
    connect(&integrate_, &QTimer::timeout, this, &RoomSession::Integrate);
    presence_.setSingleShot(true);
    presence_.setInterval(kPresenceMs);
    connect(&presence_, &QTimer::timeout, this, [this] {
        if (!client_) return;
        for (const auto& [agent, presence] : ownPresence_) client_->SetPresence(agent, presence);
        Pump();
    });
    for (auto* timer : {&takeOver_, &look_, &meet_}) timer->setSingleShot(true);
    connect(&takeOver_, &QTimer::timeout, this, &RoomSession::OpenStandby);
    connect(&look_, &QTimer::timeout, this, [this] { Look(relayState_ == RelayState::Failed); });
    connect(&meet_, &QTimer::timeout, this, &RoomSession::EndLook);
}

RoomSession::~RoomSession() {
    if (client_ && role_ == Role::Guest) { client_->Leave(); Pump(); }
    StopWorkers();
    for (const auto& thread : threads_) if (thread) (void)thread->wait(3000);
}

const std::map<std::uint32_t, RoomMember>& RoomSession::Members() const {
    static const std::map<std::uint32_t, RoomMember> none;
    return client_ ? client_->Members() : none;
}
const std::map<RoomClient::PresenceKey, MemberPresence>& RoomSession::Presences() const {
    static const std::map<RoomClient::PresenceKey, MemberPresence> none;
    return client_ ? client_->Presences() : none;
}
const std::vector<RoomChannel>& RoomSession::Channels() const {
    static const std::vector<RoomChannel> none;
    return client_ ? client_->Channels() : none;
}
const std::vector<RoomTask>& RoomSession::Tasks() const {
    static const std::vector<RoomTask> none;
    return client_ ? client_->Tasks() : none;
}
const std::deque<RoomSession::Edit>& RoomSession::Edits() const {
    static const std::deque<Edit> none;
    return client_ ? client_->Edits() : none;
}
const std::vector<ChatEntry>& RoomSession::Chat() const {
    static const std::vector<ChatEntry> none;
    return client_ ? client_->Chat() : none;
}
QString RoomSession::MapName() const {
    return client_ && !client_->Room().map.name.empty() ? Text(client_->Room().map.name) : QFileInfo(PathText(project_.sourceArchivePath_)).fileName();
}

void RoomSession::Log(const QString& line) { RunLog::Info("联机", line.toStdString()); }

void RoomSession::SetPhase(Phase phase) {
    if (std::exchange(phase_, phase) == phase) return;
    static constexpr const char* names[]{"结束", "正在开房间", "正在连接", "等房主同意", "正在取地图", "正在打开地图", "正在对照内容", "连上了", "断开"};
    Log(QString::fromUtf8(names[static_cast<int>(phase)]) + (phase == Phase::Live ? QStringLiteral("，%1，%2 人在线").arg(role_ == Role::Host ? QStringLiteral("房主") : QStringLiteral("来宾"))
        .arg(std::ranges::count_if(Members(), [](const auto& item) { return item.second.online; })) : QString{}));
    emit PhaseChanged();
}

void RoomSession::SetProfile(MemberProfile profile) {
    profile_ = std::move(profile);
    if (!client_) return;
    client_->SetProfile(profile_);
    Pump();
}

std::unique_ptr<RoomClient> RoomSession::NewClient() { return std::make_unique<RoomClient>(profile_, version_); }

// ---- 房主 ----
Status RoomSession::StartHost(quint16 port) {
    if (Active()) return Status::Failure("Collab", "COLLAB_ALREADY_IN_ROOM", "已经在一个房间里。");
    if (!project_.archiveSession_ || project_.sourceArchivePath_.empty())
        return Status::Failure("Collab", "COLLAB_NO_MAP_FILE", "请先打开一张 w3x 或 w3m 地图；展开目录请先另存为地图。");
    if (project_.savingMap_ || project_.mapOpening_) return Status::Failure("Collab", "COLLAB_MAP_BUSY", "地图正在打开或保存，请稍后再试。");
    auto document = std::make_shared<RoomDocument>(project_);
    firstMember_ = QRandomGenerator::global()->bounded(1u, 60'000u);
    auto items = document->Start({firstMember_, 1});
    if (!items.Succeeded()) { Status failed; failed.diagnostics = std::move(items.diagnostics); return failed; }
    ++run_;
    role_ = Role::Host;
    folder_ = RoomFolder::ForMap(PathText(project_.sourceArchivePath_));
    SweepLeftovers();
    started_ = std::move(*items.value);
    openedSha_ = Text(project_.archiveSession_->SourceSha256());
    AttachDocument(std::move(document));
    SetPhase(Phase::Preparing);
    MakeBase([this, port](std::optional<RoomHost::Base> base) {
        if (base) OpenDoors(port, std::move(*base));
        else End(tr("磁盘上的地图和打开时不一样，或者复制不了。请重新打开地图后再试。"), true);
    });
    return Status::Ok();
}

void RoomSession::MakeBase(std::function<void(std::optional<RoomHost::Base>)> done) {
    auto identities = document_ ? document_->FileIdentities() : Result<std::string>::Failure("Collab", "COLLAB_NO_DOCUMENT", "");
    if (!identities.Succeeded() || !project_.archiveSession_ || !folder_.Valid()) { done({}); return; }
    const auto source = PathText(project_.sourceArchivePath_);
    const auto sha = project_.archiveSession_->SourceSha256();
    // 房间期间别人随时可能来取，所以留一份不会变的副本。
    QThreadPool::globalInstance()->start([this, guard = QPointer<RoomSession>(this), run = run_, source, sha, team = folder_.Team(),
                                             identities = std::move(*identities.value), done = std::move(done)]() mutable {
        const QDir folder(team);
        (void)QDir().mkpath(team);
        const auto name = QStringLiteral("base-%1.w3x").arg(Text(sha).left(16));
        const auto target = folder.filePath(name);
        const auto matches = [&] {
            const auto hash = Sha256File(std::filesystem::path(target.toStdWString()));
            return hash.Succeeded() && *hash.value == sha;
        };
        bool ready = QFileInfo::exists(target) && matches();
        if (!ready) {
            (void)QFile::remove(target);
            ready = QFile::copy(source, target) && matches();
        }
        // 新的一份做好了才清以前的：没做成的话，房间还在用上一份。正在发给别人的那份也删得掉，他手里开着的照样读得完。
        if (ready) for (const auto& old : folder.entryInfoList({QStringLiteral("base-*.w3x")}, QDir::Files))
            if (old.fileName() != name) (void)QFile::remove(old.absoluteFilePath());
        std::optional<RoomHost::Base> base;
        if (ready) base = RoomHost::Base{{QFileInfo(source).fileName().toStdString(), sha, static_cast<std::uint64_t>(QFileInfo(target).size())},
            std::filesystem::path(target.toStdWString()), std::move(identities)};
        QMetaObject::invokeMethod(QCoreApplication::instance(), [this, guard, run, base = std::move(base), done = std::move(done)]() mutable {
            if (guard && run_ == run) done(std::move(base));
        }, Qt::QueuedConnection);
    });
}

void RoomSession::OpenDoors(quint16 port, RoomHost::Base base) {
    HostWorker::Setup setup;
    FillRandom(setup.room.data(), setup.room.size());
    FillRandom(setup.secret.data(), setup.secret.size());
    invite_ = {setup.room, setup.secret, 0, {}, {}};
    setup.port = port;
    setup.relay = ParseRelayAddress(relay_);
    if (setup.relay) invite_.relay = relay_.toStdString();
    relayState_ = setup.relay ? RelayState::Connecting : RelayState::None;
    setup.roomKey = folder_.EnsureRoomKey();
    setup.version = version_;
    setup.items = started_;
    setup.base = std::move(base);
    setup.past = {folder_.LoadChat(), folder_.LoadTasks(), folder_.LoadChannels(), firstMember_};
    setup.matchFolder = std::filesystem::path(folder_.Team().toStdWString());
    storedChat_ = setup.past.chat.size(); // 开房时从 1 重新编号
    host_ = NewHost(std::move(setup));
}

// 编辑器上次被强行关掉时，收到一半的、收好了的测试地图会留在 Map 文件夹里。
void RoomSession::SweepLeftovers() {
    QThreadPool::globalInstance()->start([library = std::filesystem::path(RoomFolder::LibraryRoot().toStdWString())] { SweepMatchFiles(library); });
}

// ---- 网络线程 ----
template <class Worker> RoomSession::Running<Worker> RoomSession::Launch(Worker* worker, quint64 id) {
    auto* thread = new QThread;
    worker->moveToThread(thread);
    connect(thread, &QThread::started, worker, &Worker::Start);
    connect(worker, &Worker::Stopped, thread, &QThread::quit, Qt::DirectConnection);
    connect(thread, &QThread::finished, worker, &QObject::deleteLater);
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    std::erase_if(threads_, [](const auto& old) { return !old; });
    threads_.push_back(thread);
    if (cut_) worker->CutForTest(true);
    thread->setObjectName(QStringLiteral("audastra-room"));
    thread->start();
    return {worker, id};
}

template <class Worker> void RoomSession::Stop(Running<Worker>& run) {
    Ask(run, [](Worker& worker) { worker.Stop(); });
    run = {};
}

void RoomSession::StopWorkers() {
    Stop(host_); Stop(standby_); Stop(guest_); Stop(scout_);
}

RoomSession::Running<HostWorker> RoomSession::NewHost(HostWorker::Setup setup) {
    auto* worker = new HostWorker(std::move(setup));
    const auto id = ++workers_;
    const auto on = [&](auto signal, auto function) { connect(worker, signal, this, From(id, std::move(function))); };
    on(&HostWorker::Started, [this, id](quint16 opened, const QString& error) {
        if (id == standby_.id) { OnStandby(opened); return; }
        if (!opened) { End(tr("开不了端口：%1").arg(error), true); return; }
        port_ = opened;
        client_ = NewClient();
        client_->Connected();
        AfterClient();
    });
    on(&HostWorker::ToOwn, [this](const QByteArray& message) { OnMessage(message); });
    on(&HostWorker::JoinRequested, [this](quint64 connection, const QString& name, const QByteArray& picture, const QString& version) {
        requests_.push_back({connection, name, picture, version});
        emit RequestsChanged();
    });
    on(&HostWorker::JoinRequestGone, [this](quint64 connection) {
        if (std::erase_if(requests_, [&](const Request& request) { return request.connection == connection; })) emit RequestsChanged();
    });
    on(&HostWorker::MapUnreadable, [this] { emit MapUnreadable(); });
    on(&HostWorker::MatchFileHere, [this](quint64 match, const QString& file) { matches_->HostFile(match, file); });
    on(&HostWorker::RelayChanged, [this, id](bool ready) {
        if (id != host_.id) { standbyRelay_ = ready; return; }
        relayState_ = ready ? RelayState::Ready : RelayState::Failed;
        Log(ready ? QStringLiteral("在服务器上登记好了") : QStringLiteral("在服务器上登记不上"));
        emit RelayChanged();
    });
    on(&HostWorker::RelayTaken, [this, id] { if (id == host_.id) Look(true); });
    on(&HostWorker::Returned, [this, id] { if (id == standby_.id) TakeOver(); });
    on(&HostWorker::Met, [this, id] { if (id == standby_.id) { CloseStandby(); PlanTakeOver(0); } });
    return Launch(worker, id);
}

void RoomSession::Decide(quint64 connection, bool accept, RoomRights rights) {
    if (!host_) return;
    std::erase_if(requests_, [&](const Request& request) { return request.connection == connection; });
    Ask(host_, [=](HostWorker& host) { host.Decide(connection, accept, rights); });
    emit RequestsChanged();
}

void RoomSession::SetRights(quint32 member, RoomRights rights) { Ask(host_, [=](HostWorker& host) { host.SetRights(member, rights); }); }
void RoomSession::RemoveMember(quint32 member) {
    const auto found = Members().find(member);
    if (!host_ || found == Members().end()) return;
    const auto name = Text(found->second.profile.name);
    Ask(host_, [=](HostWorker& host) { host.Remove(member); });
    emit MemberRemoved(name);
}

RoomPlaces RoomSession::OwnPlaces() const {
    RoomPlaces places{role_ == Role::Host ? port_ : kept_ ? kept_->localPort() : quint16{0}, {}};
    for (const auto& address : extraAddresses_ + LocalRoomAddresses())
        if (const auto text = address.trimmed().toStdString(); !text.empty() && places.addresses.size() < RoomPlaces::kMaximumCount
            && std::ranges::find(places.addresses, text) == places.addresses.end()) places.addresses.push_back(text);
    return places;
}

QString RoomSession::InviteText() const {
    if (role_ != Role::Host || !port_) return {};
    auto invite = invite_;
    auto own = OwnPlaces();
    invite.port = own.port;
    invite.addresses = std::move(own.addresses);
    return Text(invite.ToText());
}

// ---- 来宾 ----
void RoomSession::StartGuest(const RoomInvite& invite, const QStringList& recentMaps) {
    if (Active()) return;
    ++run_;
    role_ = Role::Guest;
    recentMaps_ = recentMaps;
    fetch_ = Fetch::None;
    openedSha_.clear(); triedSha_.clear(); wantedFile_.clear();
    violations_ = 0;
    invite_ = invite;
    SweepLeftovers();
    client_ = NewClient();
    guest_ = NewGuest();
    SetPhase(Phase::Connecting);
}

RoomSession::Running<GuestWorker> RoomSession::NewGuest(const std::vector<MemberPlaces>& places) {
    auto* worker = new GuestWorker(invite_, places);
    const auto id = ++workers_;
    const auto on = [&](auto signal, auto function) { connect(worker, signal, this, From(id, std::move(function))); };
    on(&GuestWorker::Connected, [this, id] {
        if (id == scout_.id) { Ask(scout_, [hello = Bytes(PackMessage(client_->Greeting()))](GuestWorker& scout) { scout.Send(hello); }); return; }
        CloseStandby();
        client_->Connected();
        AfterClient();
    });
    on(&GuestWorker::Received, [this, id](const QByteArray& message) { if (id == scout_.id) OnScout(message); else OnMessage(message); });
    // 下面这些，出去找人的那一个不会有，或者不用管。
    const auto own = [&](auto signal, auto function) { on(signal, [this, id, function = std::move(function)](auto&&... values) { if (id == guest_.id) function(std::forward<decltype(values)>(values)...); }); };
    own(&GuestWorker::Moved, [this] { Log(QStringLiteral("换了一条路")); client_->Moved(); AfterClient(); });
    own(&GuestWorker::Disconnected, [this](int silentMs) {
        Log(QStringLiteral("和房主断开，之前 %1 毫秒没有声音").arg(silentMs));
        client_->Disconnected();
        AfterClient();
        PlanTakeOver(silentMs);
    });
    own(&GuestWorker::Unreachable, [this](RoomTrouble trouble, const QStringList& tried) { emit Unreachable(TroubleText(trouble, tried)); });
    own(&GuestWorker::MapProgress, [this](qulonglong missing, qulonglong total, qulonglong reused) {
        download_ = {missing, total, reused};
        emit ProgressChanged();
    });
    own(&GuestWorker::MapReady, [this](const QString& file, const QString&) { PlaceGuestMap(file, true); });
    own(&GuestWorker::MapFailed, [this](const QString& reason) { End(tr("地图没有收下来：%1").arg(reason), true); });
    own(&GuestWorker::MatchProgress, [this](quint64 number, int percent) { matches_->FileProgress(number, percent); });
    own(&GuestWorker::MatchFileHere, [this](quint64 number, const QString& file) { matches_->FileHere(number, file); });
    own(&GuestWorker::MatchFileFailed, [this](quint64 number, const QString& reason) { matches_->FileFailed(number, reason); });
    own(&GuestWorker::MatchGiveFailed, [this](const QString& reason) { matches_->GiveFailed(reason); });
    own(&GuestWorker::MatchDoorOpen, [this](quint64 match, quint16 port) { matches_->DoorOpen(match, port); });
    own(&GuestWorker::Measured, [this](int ms, bool relayed, bool packets) { latency_ = ms; relayed_ = relayed; packets_ = packets; emit MembersChanged(); });
    return Launch(worker, id);
}

QString RoomSession::TroubleText(RoomTrouble trouble, const QStringList& tried) const {
    const auto server = QString::fromStdString(invite_.relay);
    const auto places = tried.join(QStringLiteral("、"));
    switch (trouble) {
    case RoomTrouble::NoServer: return places.isEmpty() ? tr("连不上服务器 %1").arg(server) : tr("连不上服务器 %1，也连不上 %2").arg(server, places);
    case RoomTrouble::NoRoom: return tr("服务器上没有这个房间：房主没开着，或者他连不上服务器");
    case RoomTrouble::NoWay:
        return tr("找到房主了，但两边的路由器不让直接连接。请房主在路由器上把 %1 端口（TCP 和 UDP）转到自己的电脑，或者换一台带中转的服务器重新开房间").arg(invite_.port);
    case RoomTrouble::NoAnswer: break;
    }
    return tr("连不上：%1").arg(places);
}

void RoomSession::PrepareGuestMap() {
    const auto map = client_->Room().map;
    const bool opened = document_ && document_->Current() && !openedSha_.isEmpty();
    // 房间认得最近几份文件，先拿已经打开的那份去对照；不认得时它会再让我们取一次。
    if (opened && (openedSha_ == Text(map.sha256) || triedSha_ != openedSha_)) {
        triedSha_ = openedSha_;
        ReadyToCompare();
        return;
    }
    if (fetch_ == Fetch::Searching || fetch_ == Fetch::Opening) return; // 已经在办，做完会接着往下走
    if (fetch_ == Fetch::Downloading) { // 断线重连，接着下载
        Ask(guest_, [target = folder_.Team(QStringLiteral("download.part"))](GuestWorker& guest) { guest.FetchMap(target, {}); });
        return;
    }
    fetch_ = Fetch::Searching;
    SetPhase(Phase::Downloading);
    QThreadPool::globalInstance()->start([this, guard = QPointer<RoomSession>(this), run = run_, map, key = client_->Room().roomKey, recent = recentMaps_] {
        const auto folder = RoomFolder::ForRoom(key, Text(map.name));
        const auto match = folder.Valid() ? FindLocalMap(map, folder, recent) : LocalMapMatch{};
        QMetaObject::invokeMethod(QCoreApplication::instance(), [this, guard, run, folder, match] {
            if (!guard || run_ != run || fetch_ != Fetch::Searching) return;
            if (!folder.Valid()) { End(tr("Map 文件夹不能写入。"), true); return; }
            folder_ = folder;
            const auto chat = folder_.LoadChat();
            storedChat_ = chat.empty() ? 0 : chat.back().number;
            if (!match.same.isEmpty()) { PlaceGuestMap(match.same, false); return; }
            fetch_ = Fetch::Downloading;
            Ask(guest_, [target = folder_.Team(QStringLiteral("download.part")), old = match.similar](GuestWorker& guest) { guest.FetchMap(target, old); });
        }, Qt::QueuedConnection);
    });
}

void RoomSession::PlaceGuestMap(const QString& file, bool move) {
    fetch_ = Fetch::Searching;
    QThreadPool::globalInstance()->start([this, guard = QPointer<RoomSession>(this), run = run_, file, move, folder = folder_, map = client_->Room().map,
                                             key = client_->Room().roomKey, open = PathText(project_.sourceArchivePath_)]() mutable {
        // 下载期间房主可能又存过盘，以真正收到的内容为准。
        if (const auto hash = Sha256File(std::filesystem::path(file.toStdWString())); hash.Succeeded()) map.sha256 = *hash.value;
        const auto placed = folder.Place(file, move, map, key, open);
        QMetaObject::invokeMethod(QCoreApplication::instance(), [this, guard, run, placed] {
            if (!guard || run_ != run) return;
            if (placed.isEmpty()) End(tr("地图放不进 Map 文件夹，请检查磁盘空间。"), true);
            else RequestOpen(placed);
        }, Qt::QueuedConnection);
    });
}

void RoomSession::RequestOpen(const QString& file) {
    fetch_ = Fetch::Opening;
    wantedFile_ = file;
    SetPhase(Phase::Opening);
    emit OpenMap(file);
}

void RoomSession::MapOpened() {
    if (!Active()) return;
    const bool wanted = role_ == Role::Guest && fetch_ == Fetch::Opening && project_.archiveSession_
        && QFileInfo(PathText(project_.sourceArchivePath_)) == QFileInfo(wantedFile_);
    if (!wanted) { End(tr("已经打开另一张地图，联机结束。"), false); return; }
    fetch_ = Fetch::None;
    openedSha_ = Text(project_.archiveSession_->SourceSha256());
    AttachDocument(std::make_shared<RoomDocument>(project_));
    emit PhaseChanged(); // 从这时起到对照完不收修改，见 Joining
    if (!Active()) return;
    // 打开期间可能断过线；连着的时候才对照，否则等重新连上。
    if (client_->CurrentStage() == RoomClient::Stage::Opening) { triedSha_ = openedSha_; ReadyToCompare(); }
}

void RoomSession::MapOpenFailed() {
    if (Active() && fetch_ == Fetch::Opening) End(tr("没有打开房间里的地图，联机结束。"), false);
}

bool RoomSession::MapClosing() {
    if (!Active() || fetch_ == Fetch::Opening) return false;
    wrote_ = false;
    End(tr("地图已经关闭，联机结束。"), false);
    return wrote_;
}

void RoomSession::MapSaved() {
    if ((!host_ && !standby_) || !document_ || !document_->Current()) return;
    MakeBase([this](std::optional<RoomHost::Base> base) {
        if (!base) return; // 换不了就继续用上一份：后来的人多补几条修改，结果相同
        const auto replace = [base = std::move(*base)](HostWorker& host) { host.ReplaceBase(base); };
        Ask(host_, replace); Ask(standby_, replace);
    });
}

// ---- 两边相同的部分 ----
void RoomSession::AttachDocument(std::shared_ptr<RoomDocument> document) {
    if (document_) document_->disconnect(this);
    document_ = std::move(document);
    document_->HoldWhile([this] { return hold_ && hold_(); });
    connect(document_.get(), &RoomDocument::Edited, this, [this](const QString& label) {
        if (!label.isEmpty() && !labels_.contains(label)) labels_ << label;
        edited_ = true;
        if (!flush_.isActive()) flush_.start();
    });
    connect(document_.get(), &RoomDocument::UndoBlocked, this, &RoomSession::UndoBlocked);
    connect(document_.get(), &RoomDocument::UndoRenamed, this, &RoomSession::UndoRenamed);
    connect(document_.get(), &RoomDocument::UndoRefused, this, &RoomSession::UndoRefused);
    connect(document_.get(), &RoomDocument::HeldChanged, this, &RoomSession::HeldChanged);
    connect(document_.get(), &RoomDocument::Detached, this, [this] { End(tr("触发器或函数库已经整份换掉，联机结束。"), false); }, Qt::QueuedConnection);
}

void RoomSession::ReadyToCompare() {
    client_->MapReady(document_->Workspace(), openedSha_.toStdString(), [this](const std::string& identities) {
        return role_ == Role::Host ? Result<RoomDocument::Items>::Success(std::exchange(started_, {}))
                                   : document_->Join(identities, {client_->Room().member, client_->Room().seat});
    });
    AfterClient();
}

void RoomSession::OnMessage(const QByteArray& message) {
    if (!client_) return;
    const std::string_view bytes(message.constData(), static_cast<std::size_t>(message.size()));
    if (!client_->Received(bytes)) {
        // 自己开的房间：一局测试出了问题就只丢掉那一局，房间不能跟着没了。
        if (const auto type = MessageType(bytes); type && role_ == Role::Host && RoomMatchClient::Mine(*type)) { Log(QStringLiteral("一起测试的内容读不懂，结束这一局")); matches_->Stop(); return; }
        if (role_ == Role::Guest && ++violations_ <= 3) Ask(guest_, [](GuestWorker& guest) { guest.Reconnect(); });
        else { Log(QStringLiteral("内容读不懂")); End(tr("房间发来的内容读不懂，联机结束。"), true); }
        return;
    }
    AfterClient();
}

void RoomSession::Pump() {
    if (!client_) return;
    for (const auto& message : client_->TakeOutgoing()) {
        Ask(host_, [bytes = Bytes(message)](HostWorker& host) { host.FromOwn(bytes); });
        Ask(guest_, [bytes = Bytes(message)](GuestWorker& guest) { guest.Send(bytes); });
    }
}

void RoomSession::AfterClient() {
    Pump();
    const auto news = client_->TakeNews();
    const auto run = run_;
    if (news.members) emit MembersChanged();
    if (news.presence && run == run_) emit PresenceChanged();
    if (news.chatCut && run == run_) { // 换了房主，那以后的聊天重新收
        if (storedChat_ > *news.chatCut) folder_.DropChat(static_cast<std::size_t>(storedChat_ - *news.chatCut));
        storedChat_ = (std::min)(storedChat_, *news.chatCut);
        shownChat_ = (std::min)(shownChat_, *news.chatCut);
        emit ChatCut();
    }
    if (news.chat && run == run_) {
        std::vector<ChatEntry> unsaved;
        const auto& chat = client_->Chat();
        for (const auto& entry : chat) if (entry.number > storedChat_) unsaved.push_back(entry);
        if (folder_.Valid() && !unsaved.empty()) { folder_.AppendChat(unsaved); storedChat_ = unsaved.back().number; }
        const auto fresh = std::ranges::count_if(chat, [&](const auto& entry) { return entry.number > shownChat_; });
        if (!chat.empty()) shownChat_ = chat.back().number;
        if (fresh) emit ChatArrived(static_cast<int>(fresh));
    }
    if (news.tasks && run == run_) {
        folder_.SaveTasks(client_->Tasks()); // 谁都存一份：以后由谁再开这个房间都接得上
        emit TasksChanged();
    }
    if (news.channels && run == run_) {
        folder_.SaveChannels(client_->Channels());
        emit ChannelsChanged();
    }
    if (news.edits && run == run_) emit EditsChanged();
    if (run != run_) return; // 界面在上面的信号里离开了房间
    if (news.succession) Ask(guest_, [others = Others()](GuestWorker& guest) { guest.SetPlaces(others); });
    if (news.succession || news.members) PlanLook();
    if (news.astray) Log(QStringLiteral("核对出和房间不一样，已经重新对照，内容不同的有 %1 处").arg(*news.astray));
    withdrawn_ |= news.withdrawn;
    if (!document_ || !document_->Workspace().HasIncoming()) withdrawn_ = 0;
    if (news.items && document_) {
        document_->NoteHeld();
        if (document_->Workspace().HasIncoming()) { if (!integrate_.isActive()) integrate_.start(); }
        else if (HasUnsent()) { if (!flush_.isActive()) flush_.start(); }
        else edited_ = false;
    }
    if (news.stage) EnterStage();
    if ((news.match || news.stage) && run == run_) matches_->Refresh();
}

void RoomSession::EnterStage() {
    using Stage = RoomClient::Stage;
    using Reason = RoomClient::EndReason;
    switch (client_->CurrentStage()) {
    case Stage::Greeting: SetPhase(role_ == Role::Host ? Phase::Preparing : Phase::Connecting); break;
    case Stage::Waiting: SetPhase(Phase::Waiting); break;
    case Stage::Opening: if (role_ == Role::Host) ReadyToCompare(); else PrepareGuestMap(); break;
    case Stage::Comparing: SetPhase(Phase::Comparing); break;
    case Stage::Live:
        violations_ = 0;
        entered_ = true;
        SetPhase(Phase::Live);
        if (!Live()) return;
        document_->Entered({Self(), client_->Room().seat});
        ReportPlaces();
        presence_.start();
        integrate_.start();
        PlanLook();
        break;
    case Stage::Lost: SetPhase(Phase::Lost); break;
    case Stage::Ended:
        switch (client_->Reason()) {
        case Reason::Declined: End(tr("房主没有同意加入。"), true); break;
        case Reason::Full: End(tr("房间已经满了。"), true); break;
        case Reason::Version: End(tr("两边的 Audastra 版本不能联机。房主的版本是 %1。").arg(Text(client_->HostVersion())), true); break;
        case Reason::Mismatch: End(Text(client_->Failure()), true); break;
        case Reason::Closed: End(tr("房主关闭了房间。") + Stranded(), false); break;
        default: End({}, false); break;
        }
        break;
    }
}

void RoomSession::Flush() {
    if (!Live() || !document_ || !document_->Current()) return;
    // 不让改的只退回作者自己改的；写入别人的内容引起的小调整留在本机，不来回换。
    const bool taken = !edited_ || client_->TakeBack();
    const auto label = labels_.size() > 3 ? tr("%1 等 %2 样").arg(labels_.mid(0, 3).join(QStringLiteral("、"))).arg(labels_.size()) : labels_.join(QStringLiteral("、"));
    const bool sent = client_->Flush(label.toStdString(), Now()); // 没发：还在等上一份的回执，或有别人的修改没并进来；之后会再来
    if (sent) { labels_.clear(); document_->Sent(); }
    if (taken && !document_->Workspace().HasUnsent()) edited_ = false; // 退不掉的（新加的共用文字）留在本机，不再等
    AfterClient();
}

void RoomSession::Integrate() {
    if (!Live() || !document_ || !document_->Current()) return;
    if (!document_->Workspace().HasIncoming() || document_->Idle()) { WriteIn(); return; }
    integrate_.start();
    if (!blocked_.isValid()) blocked_.start();
    else if (!waiting_ && blocked_.elapsed() > kWaitingMs) {
        waiting_ = true;
        Log(QStringLiteral("别人的修改先等着：%1").arg(document_->Busy()));
        emit MembersChanged();
    }
}

void RoomSession::WriteIn() {
    const auto run = run_;
    if (std::exchange(waiting_, false)) { Log(QStringLiteral("等了 %1 毫秒，写进来了").arg(blocked_.elapsed())); emit MembersChanged(); }
    blocked_.invalidate();
    if (run != run_) return;
    if (document_->Workspace().HasIncoming()) {
        const auto withdrawn = std::exchange(withdrawn_, RoomRights{});
        const auto result = document_->Integrate(withdrawn != 0);
        wrote_ = wrote_ || (result && result->after != result->before);
        if (result) emit Integrated(*result);
        if (run != run_) return;
        if (withdrawn) emit Withdrawn(withdrawn);
        if (run != run_) return;
    }
    if (HasUnsent() && !flush_.isActive()) flush_.start();
}

bool RoomSession::Entered() const {
    return entered_ && fetch_ == Fetch::None && document_ && document_->Current();
}

int RoomSession::Unsent() const {
    return role_ == Role::Guest && Entered() && HasUnsent() ? static_cast<int>(document_->Workspace().UnsentCount()) : 0;
}

void RoomSession::Hear() {
    if (!host_ && !guest_) return;
    Ask(host_, [](HostWorker&) {}, Qt::BlockingQueuedConnection);
    Ask(guest_, [](GuestWorker&) {}, Qt::BlockingQueuedConnection);
    QCoreApplication::sendPostedEvents(this, QEvent::MetaCall);
}

int RoomSession::TakeIn(RoomDocument::Moment moment) {
    // 重新连上以后正在对照的那一小会儿，账本还没有补齐，不写。
    const auto writable = [this] { return Entered() && phase_ != Phase::Opening && phase_ != Phase::Comparing; };
    const auto run = run_;
    if (writable()) Hear();
    if (run != run_ || !writable()) return 0;
    if (document_->Workspace().HasIncoming() && document_->Idle(moment)) WriteIn();
    return run == run_ && writable() ? static_cast<int>(document_->Workspace().IncomingCount()) : 0;
}

int RoomSession::SendOut(RoomDocument::Moment moment) {
    const QPointer<RoomSession> alive(this);
    const auto run = run_;
    QElapsedTimer waited;
    waited.start();
    if (role_ == Role::Guest && Entered() && !document_->Workspace().RecordLocal().empty()) edited_ = true;
    while (Live() && Unsent()) {
        const int received = TakeIn(moment); // 有别人的修改没写进来时发不出去
        if (run != run_) return 0;
        if (received || waited.elapsed() > kReceiptMs) break;
        Flush();
        if (run != run_ || !Unsent()) break;
        QEventLoop loop;
        QTimer::singleShot(15, &loop, &QEventLoop::quit);
        loop.exec(QEventLoop::ExcludeUserInputEvents);
        if (!alive || run != run_) return 0;
    }
    return run == run_ ? Unsent() : 0;
}

QString RoomSession::Stranded() {
    const int received = TakeIn(), unsent = Unsent();
    QString text;
    if (unsent) text += tr("你有 %1 处修改没来得及发给房主，只在你这份地图里。").arg(unsent);
    if (received) text += tr("别人的 %1 处修改没来得及写进你这份地图。").arg(received);
    return text;
}

void RoomSession::Say(SayMessage message) {
    if (!client_) return;
    client_->Say(std::move(message));
    Pump();
}

void RoomSession::EditTask(EditTaskMessage message) {
    if (!client_) return;
    client_->EditTask(std::move(message));
    Pump();
}

void RoomSession::EditChannel(EditChannelMessage message) {
    if (!client_) return;
    client_->EditChannel(std::move(message));
    Pump();
}

void RoomSession::SetPresence(bool agent, MemberPresence presence) {
    auto& own = ownPresence_[agent];
    if (own == presence) return;
    own = std::move(presence);
    if (Active() && !presence_.isActive()) presence_.start();
}

bool RoomSession::TakeMine(std::span<const SharedWorkspace::Notice> notices, const QString& label) {
    if (!Live() || !document_ || !document_->Idle() || !std::ranges::all_of(notices, [this](const auto& notice) { return MayChange(notice.key); })) return false;
    for (const auto& notice : notices) document_->TakeMine(notice, label);
    return true;
}

bool RoomSession::RevertEdit(std::uint64_t sequence, const QString& label) {
    if (!Live() || !document_ || !document_->Idle()) return false;
    const auto& edits = client_->Edits();
    const auto edit = std::ranges::find(edits, sequence, &Edit::sequence);
    if (edit == edits.end() || !MayRevert(*edit)) return false;
    document_->Revert(edit->revisions, label);
    return true;
}

bool RoomSession::MayRevert(const Edit& edit) const {
    return std::ranges::all_of(edit.revisions, [this](const auto& revision) { return MayChange(revision.key); });
}

void RoomSession::Leave() {
    End({}, false);
}

void RoomSession::End(const QString& reason, bool failure) {
    if (!Active() || ending_) return;
    {
        // 房间答应收下的修改，房主这份里就要有；来宾这份也尽量补齐。房主先停止收，再把收到的写进来。
        const QScopedValueRollback ending(ending_, true);
        if (host_) {
            const auto heirs = Heirs();
            const bool handing = Live() && std::ranges::find(heirs, successor_) != heirs.end();
            for (int i = 0; i < (handing ? 3 : 1) && HasUnsent(); ++i) { Flush(); if (handing) (void)TakeIn(); }
            Ask(host_, [to = handing ? successor_ : 0](HostWorker& host) { if (to) host.HandOver({to, {}}, true); else host.Shut(); }, Qt::BlockingQueuedConnection);
        }
        (void)TakeIn();
    }
    if (client_ && role_ == Role::Guest) { client_->Leave(); Pump(); } // 房主先说了结束时不会再发
    ++run_;
    for (auto* timer : {&flush_, &integrate_, &presence_, &takeOver_, &look_, &meet_}) timer->stop();
    StopWorkers();
    client_.reset();
    if (document_) {
        document_->disconnect(this);
        document_->HoldWhile({});
        document_->Left();
        document_.reset(); // 撤销栈里还有房间里的步骤时，由那些步骤继续持有
        project_.SetRoomSeat(0);
    }
    started_.clear();
    entered_ = edited_ = waiting_ = false;
    withdrawn_ = 0;
    blocked_.invalidate();
    labels_.clear();
    shownChat_ = 0;
    role_ = Role::None;
    port_ = standbyPort_ = 0;
    kept_.reset();
    missing_.clear();
    successor_ = yieldTo_ = 0;
    rivals_.clear();
    opening_ = standbyRelay_ = false;
    relayState_ = RelayState::None;
    fetch_ = Fetch::None;
    openedSha_.clear(); triedSha_.clear(); wantedFile_.clear();
    download_ = {};
    latency_ = 0;
    relayed_ = packets_ = false;
    requests_.clear();
    ownPresence_.clear();
    folder_ = {};
    matches_->Refresh();
    SetPhase(Phase::Off);
    if (failure) emit Failed(reason); else emit Left(reason);
}

} // namespace War3Map::QtCollab
