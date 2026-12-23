#include "RoomSession.h"

#include "EditorProject.h"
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

RoomSession::RoomSession(QtProject::EditorProject& project, QObject* parent) : QObject(parent), project_(project) {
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
}

RoomSession::~RoomSession() {
    if (client_ && role_ == Role::Guest) { client_->Leave(); Pump(); }
    StopWorker();
    for (const auto& thread : closing_) if (thread) (void)thread->wait(3000);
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

void RoomSession::SetPhase(Phase phase) {
    if (std::exchange(phase_, phase) != phase) emit PhaseChanged();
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
        for (const auto& old : folder.entryInfoList({QStringLiteral("base-*.w3x")}, QDir::Files))
            if (old.fileName() != name) (void)QFile::remove(old.absoluteFilePath()); // 正在发给别人的那份删不掉，下次再清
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
    storedChat_ = setup.past.chat.size(); // 开房时从 1 重新编号
    host_ = new HostWorker(std::move(setup));
    thread_ = new QThread;
    host_->moveToThread(thread_);
    connect(thread_, &QThread::started, host_, &HostWorker::Start);
    connect(host_, &HostWorker::Started, this, WhileHere([this](quint16 opened, const QString& error) {
        if (!opened) { End(tr("开不了端口：%1").arg(error), true); return; }
        port_ = opened;
        client_ = NewClient();
        client_->Connected();
        AfterClient();
    }));
    connect(host_, &HostWorker::ToOwn, this, WhileHere([this](const QByteArray& message) { OnMessage(message); }));
    connect(host_, &HostWorker::JoinRequested, this, WhileHere([this](quint64 connection, const QString& name, const QByteArray& picture, const QString& version) {
        requests_.push_back({connection, name, picture, version});
        emit RequestsChanged();
    }));
    connect(host_, &HostWorker::MapUnreadable, this, WhileHere([this] { emit MapUnreadable(); }));
    connect(host_, &HostWorker::RelayChanged, this, WhileHere([this](bool ready) {
        relayState_ = ready ? RelayState::Ready : RelayState::Failed;
        emit RelayChanged();
    }));
    connect(host_, &HostWorker::JoinRequestGone, this, WhileHere([this](quint64 connection) {
        if (std::erase_if(requests_, [&](const Request& request) { return request.connection == connection; })) emit RequestsChanged();
    }));
    thread_->setObjectName(QStringLiteral("audastra-room"));
    thread_->start();
}

void RoomSession::Decide(quint64 connection, bool accept, RoomRights rights) {
    if (!host_) return;
    std::erase_if(requests_, [&](const Request& request) { return request.connection == connection; });
    QMetaObject::invokeMethod(host_, [host = host_, connection, accept, rights] { host->Decide(connection, accept, rights); }, Qt::QueuedConnection);
    emit RequestsChanged();
}

void RoomSession::SetRights(quint32 member, RoomRights rights) {
    if (host_) QMetaObject::invokeMethod(host_, [host = host_, member, rights] { host->SetRights(member, rights); }, Qt::QueuedConnection);
}

void RoomSession::RemoveMember(quint32 member) {
    if (host_) QMetaObject::invokeMethod(host_, [host = host_, member] { host->Remove(member); }, Qt::QueuedConnection);
}

QString RoomSession::InviteText(const QStringList& extra) const {
    if (role_ != Role::Host || !port_) return {};
    auto invite = invite_;
    invite.port = port_;
    for (const auto& address : extra + LocalRoomAddresses())
        if (const auto text = address.trimmed().toStdString(); !text.empty() && std::ranges::find(invite.addresses, text) == invite.addresses.end()) invite.addresses.push_back(text);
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
    client_ = NewClient();
    guest_ = new GuestWorker(invite);
    thread_ = new QThread;
    guest_->moveToThread(thread_);
    connect(thread_, &QThread::started, guest_, &GuestWorker::Start);
    connect(guest_, &GuestWorker::Connected, this, WhileHere([this] { client_->Connected(); AfterClient(); }));
    connect(guest_, &GuestWorker::Moved, this, WhileHere([this] { client_->Moved(); AfterClient(); }));
    connect(guest_, &GuestWorker::Disconnected, this, WhileHere([this] { client_->Disconnected(); AfterClient(); }));
    connect(guest_, &GuestWorker::Unreachable, this, WhileHere([this](const QStringList& tried) { emit Unreachable(tried); }));
    connect(guest_, &GuestWorker::Received, this, WhileHere([this](const QByteArray& message) { OnMessage(message); }));
    connect(guest_, &GuestWorker::MapProgress, this, WhileHere([this](qulonglong missing, qulonglong total, qulonglong reused) {
        download_ = {missing, total, reused};
        emit ProgressChanged();
    }));
    connect(guest_, &GuestWorker::MapReady, this, WhileHere([this](const QString& file, const QString&) { PlaceGuestMap(file, true); }));
    connect(guest_, &GuestWorker::MapFailed, this, WhileHere([this](const QString& reason) { End(tr("地图没有收下来：%1").arg(reason), true); }));
    connect(guest_, &GuestWorker::Measured, this, WhileHere([this](int ms, bool relayed, bool packets) { latency_ = ms; relayed_ = relayed; packets_ = packets; emit MembersChanged(); }));
    SetPhase(Phase::Connecting);
    thread_->setObjectName(QStringLiteral("audastra-room"));
    thread_->start();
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
        QMetaObject::invokeMethod(guest_, [guest = guest_, target = folder_.Team(QStringLiteral("download.part"))] { guest->FetchMap(target, {}); }, Qt::QueuedConnection);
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
            QMetaObject::invokeMethod(guest_, [guest = guest_, target = folder_.Team(QStringLiteral("download.part")), old = match.similar] { guest->FetchMap(target, old); },
                Qt::QueuedConnection);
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

void RoomSession::MapClosing() {
    if (Active() && fetch_ != Fetch::Opening) End(tr("地图已经关闭，联机结束。"), false);
}

void RoomSession::MapSaved() {
    if (role_ != Role::Host || !host_ || !document_ || !document_->Current()) return;
    MakeBase([this](std::optional<RoomHost::Base> base) {
        // 换不了就继续用上一份：后来的人多补几条修改，结果相同。
        if (base && host_) QMetaObject::invokeMethod(host_, [host = host_, base = std::move(*base)] { host->ReplaceBase(base); }, Qt::QueuedConnection);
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
    if (!client_->Received({message.constData(), static_cast<std::size_t>(message.size())})) {
        if (role_ == Role::Guest && ++violations_ <= 3) QMetaObject::invokeMethod(guest_, &GuestWorker::Reconnect, Qt::QueuedConnection);
        else End(tr("房间发来的内容读不懂，联机结束。"), true);
        return;
    }
    AfterClient();
}

void RoomSession::Pump() {
    if (!client_) return;
    for (const auto& message : client_->TakeOutgoing()) {
        if (host_) QMetaObject::invokeMethod(host_, [host = host_, bytes = Bytes(message)] { host->FromOwn(bytes); }, Qt::QueuedConnection);
        else if (guest_) QMetaObject::invokeMethod(guest_, [guest = guest_, bytes = Bytes(message)] { guest->Send(bytes); }, Qt::QueuedConnection);
    }
}

void RoomSession::AfterClient() {
    Pump();
    const auto news = client_->TakeNews();
    const auto run = run_;
    if (news.members) emit MembersChanged();
    if (news.presence && run == run_) emit PresenceChanged();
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
        if (role_ == Role::Host) folder_.SaveTasks(client_->Tasks());
        emit TasksChanged();
    }
    if (news.channels && run == run_) {
        if (role_ == Role::Host) folder_.SaveChannels(client_->Channels());
        emit ChannelsChanged();
    }
    if (news.edits && run == run_) emit EditsChanged();
    if (run != run_) return; // 界面在上面的信号里离开了房间
    withdrawn_ |= news.withdrawn;
    if (!document_ || !document_->Workspace().HasIncoming()) withdrawn_ = 0;
    if (news.items && document_) {
        if (document_->Workspace().HasIncoming()) { if (!integrate_.isActive()) integrate_.start(); }
        else if (HasUnsent()) { if (!flush_.isActive()) flush_.start(); }
        else edited_ = false;
    }
    if (news.stage) EnterStage();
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
        presence_.start();
        integrate_.start();
        break;
    case Stage::Lost: SetPhase(Phase::Lost); break;
    case Stage::Ended:
        switch (client_->Reason()) {
        case Reason::Declined: End(tr("房主没有同意加入。"), true); break;
        case Reason::Full: End(tr("房间已经满了。"), true); break;
        case Reason::NotReady: End(tr("房主的地图还没有准备好，请稍后再试。"), true); break;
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
    else if (!waiting_ && blocked_.elapsed() > kWaitingMs) { waiting_ = true; emit MembersChanged(); }
}

void RoomSession::WriteIn() {
    const auto run = run_;
    blocked_.invalidate();
    if (std::exchange(waiting_, false)) emit MembersChanged();
    if (run != run_) return;
    if (document_->Workspace().HasIncoming()) {
        const auto withdrawn = std::exchange(withdrawn_, RoomRights{});
        const auto result = document_->Integrate(withdrawn != 0);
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
    QObject* worker = host_ ? static_cast<QObject*>(host_) : guest_;
    if (!worker) return;
    QMetaObject::invokeMethod(worker, [] {}, Qt::BlockingQueuedConnection);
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
            if (HasUnsent()) Flush();
            QMetaObject::invokeMethod(host_, &HostWorker::Shut, Qt::BlockingQueuedConnection);
        }
        (void)TakeIn();
    }
    if (client_ && role_ == Role::Guest) { client_->Leave(); Pump(); } // 房主先说了结束时不会再发
    ++run_;
    flush_.stop(); integrate_.stop(); presence_.stop();
    StopWorker();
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
    port_ = 0;
    relayState_ = RelayState::None;
    fetch_ = Fetch::None;
    openedSha_.clear(); triedSha_.clear(); wantedFile_.clear();
    download_ = {};
    latency_ = 0;
    relayed_ = packets_ = false;
    requests_.clear();
    ownPresence_.clear();
    folder_ = {};
    SetPhase(Phase::Off);
    if (failure) emit Failed(reason); else emit Left(reason);
}

void RoomSession::StopWorker() {
    if (!thread_) return;
    auto* thread = std::exchange(thread_, nullptr);
    const auto finish = [&](auto* worker) {
        worker->disconnect(this);
        connect(worker, &std::remove_pointer_t<decltype(worker)>::Stopped, thread, &QThread::quit, Qt::DirectConnection);
        connect(thread, &QThread::finished, worker, &QObject::deleteLater);
        QMetaObject::invokeMethod(worker, &std::remove_pointer_t<decltype(worker)>::Stop, Qt::QueuedConnection);
    };
    if (host_) finish(std::exchange(host_, nullptr));
    else if (guest_) finish(std::exchange(guest_, nullptr));
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    std::erase_if(closing_, [](const auto& old) { return !old; });
    closing_.push_back(thread);
}

} // namespace War3Map::QtCollab
