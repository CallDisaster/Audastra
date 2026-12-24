// 两台编辑器在同一个进程里真的走一遍网络：开房、同意、下载地图、对照、同时修改、撤销、聊天、断线、存盘后再加入。
#include "CollabTestSupport.h"

#include "AssetOwnedPayload.h"
#include "Commands/MapDataCommands.h"
#include "EditorProject.h"
#include "RoomAssignments.h"
#include "RoomPrograms.h"
#include "RoomSession.h"
#include "War3MapCore/MapArchiveSession.h"
#include "War3MapCore/Mpq/MpqWriter.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QNetworkDatagram>
#include <QStandardItemModel>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QUdpSocket>
#include <QUndoStack>

#include <bit>
#include <iostream>
#include <set>
#include <sstream>

using namespace CollabTest;
using namespace War3Map::QtCollab;
using QtProject::EditorProject;
using Phase = RoomSession::Phase;

namespace {
template <class Done> void Wait(Done done, const std::string& what, int limitMs = 20'000) {
    QElapsedTimer clock;
    clock.start();
    while (!done()) {
        Require(clock.elapsed() < limitMs, "timed out: " + what);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(1);
    }
}

using Files = std::vector<std::pair<std::string, std::vector<std::byte>>>;
Files StartFiles() {
    std::vector<std::byte> noise(700'000);
    std::mt19937 random(5);
    for (auto& byte : noise) byte = static_cast<std::byte>(random());
    return {{"war3mapImported\\noise.bin", std::move(noise)}, {"scripts\\wave.lua", std::vector<std::byte>(40, std::byte{'-'})}};
}

void WriteMap(const std::filesystem::path& file, const TriggerDocument& document, const UiCatalog& catalog, const Files& imported, const MapDocument& map, const GroundFiles& ground) {
    const auto encoded = WtgWctCodec{}.Serialize(document, catalog);
    Require(encoded.Succeeded(), "encode map triggers");
    std::vector<Mpq::MpqBuildFile> files{{"war3map.wtg", encoded.value->wtg, false}, {"war3map.wct", encoded.value->wct, false}, {"war3map.w3e", ground.terrain, false}, {"war3map.wpm", ground.pathing, false}};
    for (const auto& [name, bytes] : imported) files.push_back({name, bytes, false});
    for (const auto kind : {MapDataKind::Settings, MapDataKind::Units, MapDataKind::Doodads, MapDataKind::Regions, MapDataKind::Cameras, MapDataKind::Sounds, MapDataKind::Strings})
        files.push_back({map.Member(kind).memberName, map.Member(kind).sources.front().data, false});
    Require(Mpq::WriteMpqArchive(file, files).Succeeded(), "write map archive");
}

// 编辑器里原来的撤销命令：记着整份文档的前后样子。
class WholeDocumentCommand final : public QUndoCommand {
public:
    WholeDocumentCommand(EditorProject& project, const QString& text, TriggerDocument before, TriggerDocument after)
        : QUndoCommand(text), project_(project), before_(std::move(before)), after_(std::move(after)) {}
    void undo() override { *project_.triggerDocument_ = before_; }
    void redo() override { if (!std::exchange(first_, false)) *project_.triggerDocument_ = after_; }

private:
    EditorProject& project_;
    TriggerDocument before_, after_;
    bool first_ = true;
};
class WholeUnitsCommand final : public QUndoCommand {
public:
    WholeUnitsCommand(EditorProject& project, ObjectData::LniObjectDocument before, ObjectData::LniObjectDocument after)
        : QUndoCommand(QStringLiteral("units")), project_(project), before_(std::move(before)), after_(std::move(after)) {}
    void undo() override { *project_.objectDocuments_[0] = before_; }
    void redo() override { if (!std::exchange(first_, false)) *project_.objectDocuments_[0] = after_; }

private:
    EditorProject& project_;
    ObjectData::LniObjectDocument before_, after_;
    bool first_ = true;
};

// 中转服务器的最小实现，约定和 tools/relay 里的相同。
class TestRelay final : public QObject {
public:
    TestRelay() {
        Require(server_.listen(QHostAddress::LocalHost), "the relay listens");
        connect(&server_, &QTcpServer::newConnection, this, [this] { while (auto* socket = server_.nextPendingConnection()) Take(socket); });
    }
    [[nodiscard]] QString Address() const { return QStringLiteral("127.0.0.1:%1").arg(server_.serverPort()); }
    [[nodiscard]] int Pairs() const { return pairs_; }
    [[nodiscard]] int Taken() const { return taken_; }
    void Restart() { for (auto* socket : std::set(sockets_)) socket->abort(); }

private:
    void Take(QTcpSocket* socket) {
        sockets_.insert(socket);
        connect(socket, &QTcpSocket::readyRead, this, [this, socket] {
            if (const auto peer = peers_.find(socket); peer != peers_.end()) { peer->second->write(socket->readAll()); return; }
            if (greeted_.contains(socket)) { (void)socket->readAll(); return; } // 房主答的 P
            if (socket->bytesAvailable() < 46) return;
            const auto hello = socket->read(46), key = hello.mid(6, 16);
            Require(hello.startsWith("AUDR\x01"), "the relay is greeted");
            greeted_.insert(socket);
            if (hello[5] == 1) {
                quint64 rank = 0;
                for (int i = 0; i < 8; ++i) rank |= static_cast<quint64>(static_cast<quint8>(hello[38 + i])) << (8 * i);
                auto* old = std::exchange(hosts_[key], socket);
                if (old && rank < ranks_[key]) { hosts_[key] = old; ++taken_; socket->write("T"); socket->disconnectFromHost(); return; }
                ranks_[key] = rank;
                if (old) old->abort();
                socket->write("RP");
            }
            else if (hello[5] == 2) {
                const auto host = hosts_.find(key);
                if (host == hosts_.end() || !host->second) { socket->write("N"); socket->disconnectFromHost(); return; }
                const auto token = QByteArray::number(++tokens_).rightJustified(16, '0');
                waiting_[token] = socket;
                host->second->write("G" + token);
            } else {
                auto* guest = waiting_.contains(key) ? std::exchange(waiting_[key], nullptr) : nullptr;
                if (!guest) { socket->write("N"); socket->disconnectFromHost(); return; }
                peers_[guest] = socket;
                peers_[socket] = guest;
                guest->write("O");
                socket->write("O");
                ++pairs_;
            }
        });
        connect(socket, &QTcpSocket::disconnected, this, [this, socket] {
            sockets_.erase(socket);
            greeted_.erase(socket);
            for (auto& [key, host] : hosts_) if (host == socket) host = nullptr;
            for (auto& [token, guest] : waiting_) if (guest == socket) guest = nullptr;
            if (const auto peer = peers_.find(socket); peer != peers_.end()) {
                auto* other = peer->second;
                peers_.erase(peer);
                peers_.erase(other);
                other->disconnectFromHost();
            }
            socket->deleteLater();
        });
    }
    std::set<QTcpSocket*> sockets_, greeted_;
    std::map<QByteArray, QTcpSocket*> hosts_, waiting_;
    std::map<QTcpSocket*, QTcpSocket*> peers_;
    std::map<QByteArray, quint64> ranks_;
    int tokens_ = 0, pairs_ = 0, taken_ = 0;
    QTcpServer server_; // 最先销毁：它的套接字断开时还要用上面这些
};

// 一台电脑：工程和联机会话，打开地图的方式与主窗口相同（换工程内容、重置修订、通知会话）。
struct Desk {
    const Library& library;
    QString maps; // 这台电脑自己的 Map 文件夹
    EditorProject project;
    RoomSession session{project};
    RoomPrograms programs{project};
    Peer hand; // 只借它的随机修改
    QString lost, failure;
    std::size_t notices = 0, blocked = 0, integrated = 0, reverted = 0;
    bool code = false; // 收到过别人改的触发器、脚本或导入文件
    QString opened;
    std::vector<RoomSession::Turn> turns;
    QStringList started, stopped, told; // 本机的 AI 开始做的、被叫停的；作者看到的通知
    RoomAssignments assignments{session,
        {[this](const QString&, const QString& text, QString& error) {
             if (text.contains(QStringLiteral("broken"))) { error = QStringLiteral("no model"); return QString(); }
             started << text;
             return QStringLiteral("run %1").arg(started.size());
         },
            [this](const QString& run) { stopped << run; }, [](const QString&) {}},
        [this](const char* key, int, const QString& title, const QString& text, RoomAssignments::Actions) { told << QStringLiteral("%1|%2|%3").arg(QLatin1String(key), title, text); },
        [](const std::string&) {}};

    Desk(const Library& shared, unsigned seed, const char* name, const QTemporaryDir& home)
        : library(shared), maps(home.filePath(QString::fromLatin1(name) + QStringLiteral("/Map"))), hand(StartDocument(shared.catalog), shared.catalog, seed) {
        project.triggerUndoStack_ = new QUndoStack(&project);
        project.triggerUndoStack_->setUndoLimit(64);
        for (auto& stack : project.objectUndoStacks_) { stack = new QUndoStack(&project); stack->setUndoLimit(64); }
        QObject::connect(project.triggerUndoStack_, &QUndoStack::indexChanged, &project, [this] { project.ObserveTriggerEdit(); });
        QObject::connect(project.objectUndoStacks_[0], &QUndoStack::indexChanged, &project, [this] { project.ObserveObjectEdit(0); });
        for (auto* stack : project.MapDataUndoStacks()) QObject::connect(stack, &QUndoStack::indexChanged, &project, [this] { (void)project.ObserveMapDataEdit("test"); });
        session.SetProfile({name, {}});
        session.SetVersion("test");
        session.SetExtraAddresses({QStringLiteral("127.0.0.1")});
        QObject::connect(&session, &RoomSession::HostChanged, &project, [this](RoomSession::Turn turn, quint32) { turns.push_back(turn); });
        QObject::connect(&session, &RoomSession::OpenMap, &project, [this](const QString& file) { Open(file); }, Qt::QueuedConnection);
        QObject::connect(&session, &RoomSession::Failed, &project, [this](const QString& reason) { failure = reason; });
        QObject::connect(&session, &RoomSession::Left, &project, [this](const QString& reason) { lost = reason; });
        QObject::connect(&session, &RoomSession::Integrated, &project, [this](const RoomDocument::Integrated& result) {
            ++integrated;
            notices += result.notices.size();
            programs.FilesReceived(result.assets);
            code |= result.code;
            Require(result.rejected.empty() && result.missingFunctions.empty(), "everything can be written" + (result.rejected.empty() ? std::string{} : ", refused kind " + std::to_string(static_cast<int>(result.rejected.front().kind))));
        });
        QObject::connect(&session, &RoomSession::UndoBlocked, &project, [this](int places) { blocked += static_cast<std::size_t>(places); });
    }
    [[nodiscard]] Status Host() {
        RoomFolder::UseLibraryRoot(maps);
        return session.StartHost(0);
    }
    void Join(const RoomInvite& invite) {
        RoomFolder::UseLibraryRoot(maps);
        session.StartGuest(invite, {});
    }
    void Open(const QString& file) {
        // 新的地图放进来时，还开着的那份不能动：作者可能正要保存它。
        if (project.archiveSession_) Require(project.archiveSession_->VerifySourceUnchanged().Succeeded(), "the open map is left alone while a new one arrives");
        session.MapClosing();
        for (auto* stack : project.objectUndoStacks_) stack->clear();
        project.triggerUndoStack_->clear();
        project.AssetUndoStack()->clear();
        const std::filesystem::path path(file.toStdWString());
        auto archive = MapArchiveSession::Open(path);
        Require(archive.Succeeded(), "open map: " + Reason(archive.diagnostics));
        project.archiveSession_ = std::make_shared<MapArchiveSession>(std::move(*archive.value));
        project.sourceArchivePath_ = path;
        project.projectRoot_ = path.parent_path();
        const auto wtg = project.archiveSession_->ReadMember("war3map.wtg"), wct = project.archiveSession_->ReadMember("war3map.wct");
        Require(wtg.Succeeded() && wct.Succeeded(), "read triggers");
        auto parsed = WtgWctCodec{}.Parse(*wtg.value, *wct.value, library.catalog);
        Require(parsed.Succeeded(), "parse triggers");
        project.ReplaceTriggerWorkspace(std::make_shared<UiCatalog>(library.catalog), std::make_unique<TriggerDocument>(std::move(*parsed.value)));
        project.objectDocuments_[0] = ParseUnits(kStartUnits);
        project.pendingImports_.clear();
        project.assetEdits_.clear();
        project.NotifyImportsChanged();
        project.LoadMapDocument();
        Require(project.mapEdits_ && project.mapEdits_->Terrain(), "map data and terrain");
        project.ResetEditTracking();
        Require(project.editTrackingReady_ && !project.editTrackingFailed_, "edit tracking");
        opened = file;
        if (session.Active()) programs.MapReceived();
        session.MapOpened();
    }
    void Import(const QString& path, std::string_view content) {
        const auto* first = reinterpret_cast<const std::byte*>(content.data());
        std::vector<EditorProject::ImportPayload> payloads{{path, std::make_shared<const std::vector<std::byte>>(first, first + content.size())}};
        const auto problem = project.RecordAssetEdit(QStringLiteral("import"), [&](QtProject::AssetState& state) { return project.PrepareImportPayloads(state, payloads, true); });
        Require(problem.isEmpty(), "import a file: " + problem.toStdString());
    }
    void Save() {
        // 和真的保存一样：先写成新文件，再换掉原来的。
        auto fresh = project.sourceArchivePath_;
        fresh += L".new";
        Files imported;
        for (const auto& entry : project.AssetEntries()) {
            const auto read = QtProject::ReadOwnedMapAsset(project, entry.path, QtProject::kOwnedAssetReadMaxBytes);
            Require(read.Succeeded(), "read imported file: " + Reason(read.diagnostics));
            imported.emplace_back(entry.path.toStdString(), *read.value->bytes);
        }
        GroundFiles ground{*SerializeMapTerrain(*project.mapEdits_->Terrain()).value, *project.ReadMapMember("war3map.wpm").value};
        for (auto& member : project.mapEdits_->Replacements()) if (member.name == "war3map.wpm") ground.pathing = std::move(member.data);
        WriteMap(fresh, *project.triggerDocument_, library.catalog, imported, *project.mapEdits_->SharedSnapshot(), ground);
        project.archiveSession_.reset();
        std::filesystem::rename(fresh, project.sourceArchivePath_);
        auto archive = MapArchiveSession::Open(project.sourceArchivePath_);
        Require(archive.Succeeded(), "reopen after save");
        project.archiveSession_ = std::make_shared<MapArchiveSession>(std::move(*archive.value));
        project.LoadMapDocument(true);
        project.pendingImports_.clear();
        project.assetEdits_.clear();
        project.NotifyImportsChanged();
        project.CommitMapEditBaseline();
        session.MapSaved();
    }
    // 像作者那样改一下：经撤销栈，有时撤销或重做。
    void Work() {
        auto& stack = *project.triggerUndoStack_;
        auto& units = *project.objectUndoStacks_[0];
        const auto areas = project.MapDataUndoStacks();
        auto& any = hand.Pick(5) == 0 ? units : hand.Pick(4) == 0 ? *project.AssetUndoStack() : hand.Pick(2) ? stack : *areas[static_cast<std::size_t>(hand.Pick(3))];
        switch (hand.Pick(19)) {
        case 11: case 12: EditFiles(); return;
        case 13: { // 从改动记录里挑一条退回去，谁的都行
            const auto& edits = session.Edits();
            if (!edits.empty() && session.RevertEdit(edits[static_cast<std::size_t>(hand.Pick(static_cast<int>(edits.size())))].sequence, QStringLiteral("revert"))) ++reverted;
            return;
        }
        case 0: case 1: case 2: any.undo(); return;
        case 3: case 4: any.redo(); return;
        case 5: case 6: case 7: case 8: case 9: {
            // 编辑器里就是这样：先写会话，再把回执推进对应分区的撤销栈。
            const auto revision = project.mapEdits_->Revision();
            MapEditing(*project.mapEdits_, hand.random).Edit();
            if (project.mapEdits_->Revision() != revision) QtProject::PushMapDataEdit(project, QStringLiteral("map"), "map");
            return;
        }
        case 10: {
            const auto before = *project.objectDocuments_[0];
            *hand.units = before;
            hand.EditUnits();
            *project.objectDocuments_[0] = *hand.units;
            units.push(new WholeUnitsCommand(project, before, *hand.units));
            return;
        }
        default: {
            auto before = *project.triggerDocument_;
            hand.document = before;
            do hand.Edit(library.catalog); while (hand.Pick(5) == 0);
            *project.triggerDocument_ = hand.document;
            stack.push(new WholeDocumentCommand(project, QStringLiteral("edit %1").arg(hand.edits), std::move(before), hand.document));
        }
        }
    }
    // 不动地图中间那块地的一次修改。
    void WorkElsewhere() {
        const auto middle = Ground();
        const auto revision = project.mapEdits_->Revision();
        MapEditing(*project.mapEdits_, hand.random).Edit();
        if (project.mapEdits_->Revision() == revision) return;
        if (Ground() != middle) Require(project.mapEdits_->Undo(), "take a stroke in the middle back");
        else QtProject::PushMapDataEdit(project, QStringLiteral("map"), "map");
    }
    // 导入、替换、移动或删除一个文件，和资源页一样经资源撤销栈。
    void EditFiles() {
        static const QStringList names{"war3mapImported\\roof.blp", "war3mapImported\\noise.bin", "scripts\\wave.lua", "Sound\\horn.mp3", "Textures\\Grass.tga"};
        const auto from = names[hand.Pick(5)], to = names[hand.Pick(5)];
        const auto entries = project.AssetEntries();
        const auto present = [&](const QString& path) { return std::ranges::any_of(entries, [&](const auto& entry) { return EditorProject::AssetKey(entry.path) == EditorProject::AssetKey(path); }); };
        const auto kind = hand.Pick(5);
        const auto problem = project.RecordAssetEdit(QStringLiteral("files"), [&](QtProject::AssetState& state) -> QString {
            if (kind == 0) return present(from) ? project.RemoveAsset(state, from) : QString();
            if (kind == 1) return present(from) && !present(to) ? project.MoveAsset(state, from, to) : QString();
            std::vector<std::byte> bytes(1 + static_cast<std::size_t>(hand.Pick(3000)));
            for (auto& byte : bytes) byte = static_cast<std::byte>(hand.random());
            std::vector<EditorProject::ImportPayload> payloads{{from, std::make_shared<const std::vector<std::byte>>(std::move(bytes))}};
            return project.PrepareImportPayloads(state, payloads, true);
        });
        Require(problem.isEmpty(), "edit imported files: " + problem.toStdString() + " " + Reason(project.archiveSession_->ReadExactMember(from.toStdString()).diagnostics)
            + " in " + project.sourceArchivePath_.string());
    }
    [[nodiscard]] std::map<std::string, std::string> Imported() const {
        std::map<std::string, std::string> files;
        for (const auto& entry : project.AssetEntries()) {
            const auto read = QtProject::ReadOwnedMapAsset(project, entry.path, QtProject::kOwnedAssetReadMaxBytes);
            Require(read.Succeeded(), "read imported file: " + Reason(read.diagnostics));
            files[entry.path.toStdString()] = std::to_string(entry.size) + " " + read.value->sha256.substr(0, 8);
        }
        return files;
    }
    [[nodiscard]] std::string Content() const {
        const auto bytes = WtgWctCodec{}.EncodeForIdentity(*project.triggerDocument_);
        Require(bytes.Succeeded(), "encode for compare: " + Reason(bytes.diagnostics));
        std::string text(reinterpret_cast<const char*>(bytes.value->wtg.data()), bytes.value->wtg.size());
        text.append(reinterpret_cast<const char*>(bytes.value->wct.data()), bytes.value->wct.size());
        std::map<std::string, std::string> rows;
        for (const auto& row : project.objectDocuments_[0]->Objects()) {
            auto& out = rows[row.key.rawcode];
            out = row.parentRawcode.value_or("");
            std::set<std::string> fields;
            for (const auto& field : row.modifications) fields.insert(field.key.fieldId + std::to_string(field.key.level.value_or(0)) + "="
                + std::to_string(field.value.index()) + (std::holds_alternative<std::int32_t>(field.value) ? std::to_string(std::get<std::int32_t>(field.value)) : ""));
            for (const auto& field : fields) out += "|" + field;
        }
        for (const auto& [id, row] : rows) text += "\n" + id + row;
        return text;
    }
    // 抬高一小块地。
    void RaiseGround() {
        TerrainBrush brush;
        brush.kind = TerrainBrushKind::Raise;
        const TerrainStrokePoint center{0, 0};
        const auto raised = project.mapEdits_->EditTerrain(brush, std::span(&center, 1));
        Require(raised.Succeeded(), "raise ground: " + Reason(raised.diagnostics));
        QtProject::PushMapDataEdit(project, QStringLiteral("ground"), "ground");
    }
    [[nodiscard]] float Ground() const { const auto terrain = project.mapEdits_->Terrain(); return terrain->vertices[terrain->header.height / 2 * terrain->header.width + terrain->header.width / 2].position[2]; }
    // 工程里最近几条诊断，写进失败说明。
    [[nodiscard]] std::string Problems() const {
        std::string text;
        const auto rows = project.diagnosticsModel_->rowCount();
        for (int row = (std::max)(0, rows - 4); row < rows; ++row) {
            text += "\n  ";
            for (int column = 0; column < project.diagnosticsModel_->columnCount(); ++column)
                text += project.diagnosticsModel_->index(row, column).data().toString().toStdString() + " | ";
        }
        return text;
    }
};

// 只能看的人新加的共用文字留在自己那里（文件里删不掉），别的都要一样。
std::string WithoutExtraTexts(const std::string& difference) {
    std::istringstream lines(difference);
    std::string text;
    for (std::string line; std::getline(lines, line);)
        if (!line.empty() && !(line.starts_with(" kind " + std::to_string(static_cast<int>(ItemKind::Text)) + " ") && line.ends_with(" missing on the first"))) text += "\n" + line;
    return text;
}

void Settle(std::initializer_list<Desk*> desks, const std::string& where, bool looking = false) {
    const auto sequence = [&] { return (*desks.begin())->session.Sequence(); };
    Wait([&] { return std::ranges::all_of(desks, [&](Desk* desk) { return desk->session.Live() && desk->session.Settled() && desk->session.Sequence() == sequence(); }); },
        "changes arrive everywhere: " + where);
    const auto& front = **desks.begin();
    const auto first = front.Content();
    for (auto* desk : desks) {
        Require(desk->Content() == first, "all editors show the same content: " + where);
        if (const auto own = front.Imported(), other = desk->Imported(); own != other) {
            std::string text = "all editors have the same imported files: " + where;
            for (const auto& [path, content] : own) text += "\n  first " + path + " " + content;
            for (const auto& [path, content] : other) text += "\n  other " + path + " " + content;
            Require(false, text);
        }
        auto different = MapDifference(*front.project.mapEdits_, *desk->project.mapEdits_);
        if (looking) different = WithoutExtraTexts(different);
        Require(different.empty(), "all editors show the same map: " + where + different);
        RequireMapNames(*desk->project.mapEdits_, where);
        Require(desk->project.editTrackingReady_ && !desk->project.editTrackingFailed_, "edit tracking: " + where);
    }
}

// 自己加的频道；把事情交给别人和别人的 AI：对方同意了才开始，结果写回清单，请的人收到通知。
void RunTogether(Desk& host, Desk& guest) {
    using Action = EditTaskMessage::Action;
    using State = RoomTask::State;
    using Answer = RoomAssignments::Answer;
    host.session.EditChannel({EditChannelMessage::Action::Add, {}, "Boss 战"});
    Wait([&] { return guest.session.Channels().size() == 1; }, "a new channel");
    const auto channel = guest.session.Channels().front();
    guest.session.Say({false, channel.id, "这里说", {}});
    Wait([&] { return host.session.Chat().back().channel == channel.id && channel.name == "Boss 战"; }, "words in the new channel");

    const auto ask = [&](const std::string& text, bool agent) {
        host.session.EditTask({Action::Add, false, 0, text, {{{"triggers", "trigger", {}, "5"}, "Start0", {}}}, 0, guest.session.Self(), agent});
        Wait([&] { return !guest.session.Tasks().empty() && guest.session.Tasks().back().text == text; }, "the task arrives: " + text);
        return guest.session.Tasks().back().id;
    };
    const auto at = [&](Desk& desk, std::uint64_t id) {
        const auto task = std::ranges::find(desk.session.Tasks(), id, &RoomTask::id);
        return task == desk.session.Tasks().end() ? RoomTask{} : *task;
    };
    const auto told = [&](Desk& desk, const QString& part) { return std::ranges::any_of(desk.told, [&](const QString& line) { return line.contains(part); }); };
    auto id = ask("nobody can", true);
    Require(!at(guest, id).asked && !guest.assignments.Asked(Answer::Take), "an assistant that is not there is not asked");
    guest.session.SetProfile({"Guest", {}, true});
    Wait([&] { return host.session.Members().at(guest.session.Self()).profile.assistant; }, "everybody sees the assistant");

    id = ask("改出怪速度", true);
    Require(guest.assignments.Asked(Answer::Take) && guest.assignments.Asked(Answer::Trust) && guest.started.empty() && told(guest, QStringLiteral("Host 请你的 AI 做一件事|改出怪速度")),
        "the author is asked first");
    guest.assignments.Reply(Answer::Take);
    Wait([&] { return guest.started.size() == 1; }, "the assistant starts");
    Require(guest.started.back().contains(QStringLiteral("改出怪速度")) && guest.started.back().contains(QStringLiteral("page=triggers kind=trigger id=5"))
        && at(guest, id).state == State::Taken && at(guest, id).agent && !guest.assignments.Asked(Answer::Take), "it knows what to do");
    guest.assignments.AssistantFinished(QStringLiteral("run 1"), true, QStringLiteral("已经改快"));
    Wait([&] { return at(host, id).state == State::Done; }, "the result comes back");
    Require(at(host, id).result == "已经改快" && told(host, QStringLiteral("Guest 的 AI 做完了|改出怪速度：已经改快")), "whoever asked is told");

    id = ask("加一段对话", true);
    guest.assignments.Reply(Answer::Trust);
    Wait([&] { return guest.started.size() == 2; }, "starts again");
    host.session.EditTask({Action::Remove, false, id, {}, {}});
    Wait([&] { return guest.stopped == QStringList{QStringLiteral("run 2")}; }, "a task taken off the list stops the assistant");
    id = ask("再来一件", true);
    Wait([&] { return guest.started.size() == 3; }, "no more questions about this person");
    guest.assignments.AssistantFinished(QStringLiteral("run 3"), false, QStringLiteral("没有额度"));
    Wait([&] { return at(host, id).state == State::Open; }, "what failed goes back");
    Require(told(host, QStringLiteral("Guest 的 AI 没有做，放回去了|再来一件")) && told(guest, QStringLiteral("你的 AI 没有做完")), "both are told");
    id = ask("broken", true);
    Wait([&] { return told(guest, QStringLiteral("没能开始|no model")) && at(host, id).state == State::Open; }, "an assistant that cannot start gives it back");

    id = ask("你来画地形", false);
    Wait([&] { return guest.assignments.Asked(Answer::Take); }, "a person is asked");
    Require(!guest.assignments.Asked(Answer::Trust) && guest.started.size() == 3, "that is for the person");
    guest.assignments.Reply(Answer::Decline);
    Wait([&] { return at(host, id).declined == "Guest" && !at(host, id).asked; }, "declined");
    Require(told(host, QStringLiteral("Guest 没接|你来画地形")), "whoever asked is told");
    guest.session.EditTask({Action::Ask, false, id, {}, {}, 0, guest.session.Self(), true});
    Wait([&] { return guest.started.size() == 4 && at(host, id).state == State::Taken; }, "the own assistant needs no question");
    Require(host.started.empty() && host.stopped.empty(), "the other side does nothing");
    std::cout << "working together ok\n";
}

void Run(const Library& library, unsigned seed) {
    QTemporaryDir home;
    Require(home.isValid(), "temporary folder");
    const auto source = std::filesystem::path(home.filePath(QStringLiteral("Meadow Defense.w3x")).toStdWString());
    WriteMap(source, StartDocument(library.catalog), library.catalog, StartFiles(), StartMap(), StartGround());

    Desk host(library, seed, "Host", home), guest(library, seed + 11, "Guest", home);
    host.Open(QString::fromStdWString(source.wstring()));
    for (int i = 0; i < 12; ++i) host.Work(); // 开房前就有没存盘的修改
    auto started = host.Host();
    Require(started.Succeeded(), "host starts: " + Reason(started.diagnostics));
    Wait([&] { return host.session.Live() || !host.failure.isEmpty(); }, "room opens");
    Require(host.failure.isEmpty(), "room opens: " + host.failure.toStdString());

    const auto code = host.session.InviteText();
    const auto invite = RoomInvite::FromText(code.toStdString());
    Require(invite.has_value() && invite->addresses.front() == "127.0.0.1", "invite text");
    guest.Join(*invite);
    Wait([&] { return !host.session.Requests().empty(); }, "join request");
    Require(guest.session.CurrentPhase() == Phase::Waiting || guest.session.CurrentPhase() == Phase::Connecting, "guest waits");
    host.session.Decide(host.session.Requests().front().connection, true);
    Wait([&] { return guest.session.Live() || !guest.failure.isEmpty(); }, "guest enters");
    Require(guest.failure.isEmpty(), "guest enters: " + guest.failure.toStdString());
    Require(QFileInfo(guest.opened).fileName() == QStringLiteral("Meadow Defense.w3x") && guest.opened.contains(QStringLiteral("/Map/")), "guest map file");
    Settle({&host, &guest}, "after joining");
    std::cout << "join ok, reused " << guest.session.Download().reused / 1024 << " KB\n";

    for (int round = 0; round < 60; ++round) {
        host.Work();
        if (round % 3) guest.Work();
        if (round % 7 == 0) QTest::qWait(5);
        if (round % 20 == 19) Settle({&host, &guest}, "round " + std::to_string(round));
    }
    Settle({&host, &guest}, "after editing");
    Require(host.integrated && guest.integrated, "both wrote foreign changes");
    std::cout << "editing ok, notices " << host.notices + guest.notices << " blocked undo " << host.blocked + guest.blocked << "\n";

    // 各自退到底再重做到头：只动自己的步骤，两边始终一致。
    std::vector<QUndoStack*> stacks{guest.project.triggerUndoStack_, guest.project.objectUndoStacks_[0], guest.project.AssetUndoStack()};
    for (auto* stack : guest.project.MapDataUndoStacks()) stacks.push_back(stack);
    for (auto* stack : stacks) while (stack->canUndo()) stack->undo();
    Settle({&host, &guest}, "guest undid everything");
    for (auto* stack : stacks) while (stack->canRedo()) stack->redo();
    Settle({&host, &guest}, "guest redid everything");
    std::cout << "undo ok\n";

    // 抬高的地也到对方那里；中间别人改过地图、动过别处的地形，照样只撤销自己这一笔。
    const auto level = guest.Ground();
    guest.RaiseGround();
    const auto raised = guest.Ground();
    Require(raised > level, "the ground is higher");
    Settle({&host, &guest}, "after raising ground");
    Require(guest.Ground() == raised && host.Ground() == raised, "the ground is higher on both");
    for (int i = 0; i < 12; ++i) host.WorkElsewhere();
    Settle({&host, &guest}, "after other changes");
    auto& world = *guest.project.MapDataUndoStacks()[0];
    world.undo();
    Settle({&host, &guest}, "after undoing ground");
    Require(guest.Ground() == level, "undo ground" + guest.Problems());
    world.redo();
    Settle({&host, &guest}, "after redoing ground");
    Require(host.Ground() == raised, "redo ground" + guest.Problems());

    // 改动记录里有这一笔。房主把它退回去，两边都低下来；这次退回自己也能撤销。
    {
        const auto find = [&](Desk& desk) {
            const auto& edits = desk.session.Edits();
            const auto found = std::find_if(edits.rbegin(), edits.rend(), [&](const auto& edit) { return edit.member == guest.session.Self() && std::ranges::any_of(edit.revisions, [](const auto& revision) { return IsTerrainItem(revision.key.kind); }); });
            Require(found != edits.rend(), "the change is listed under its author");
            return *found;
        };
        const auto edit = find(host);
        Require(find(guest).sequence == edit.sequence, "its author sees the same change");
        Require(host.session.RevertEdit(edit.sequence, QStringLiteral("back")), "take a change back");
        Settle({&host, &guest}, "after taking a change back");
        Require(guest.Ground() == level && host.Ground() == level, "the change is gone on both");
        host.project.MapDataUndoStacks()[0]->undo();
        Settle({&host, &guest}, "after undoing that");
        Require(guest.Ground() == raised && host.Ground() == raised, "taking a change back can be undone");
        world.undo();
        Settle({&host, &guest}, "after the author undid it too");
        Require(host.Ground() == level, "the author can still undo it");
    }
    std::cout << "ground ok, reverted " << host.reverted + guest.reverted << "\n";

    // 来宾放进来的程序文件：房主测试前要点头，来宾自己的不用；点过头的不再问，换了内容重新问。
    host.programs.Allow(host.programs.Waiting());
    guest.programs.Allow(guest.programs.Waiting());
    guest.Import(QStringLiteral("plugins\\helper.DLL"), "first build");
    guest.Import(QStringLiteral("plugins\\readme.txt"), "not a program");
    Settle({&host, &guest}, "after importing a program");
    Require(host.programs.Waiting().size() == 1 && host.programs.Waiting().front().path == QStringLiteral("plugins\\helper.DLL"), "the host is asked about the program");
    Require(guest.programs.Waiting().empty(), "nobody is asked about a file of their own");
    host.programs.Allow(host.programs.Waiting());
    Require(host.programs.Waiting().empty(), "asked only once");
    guest.Import(QStringLiteral("plugins\\helper.DLL"), "second build");
    Settle({&host, &guest}, "after replacing the program");
    Require(host.programs.Waiting().size() == 1, "asked again about other content");
    host.programs.Allow(host.programs.Waiting());
    guest.Import(QStringLiteral("plugins\\helper.dat"), "MZ a program under another name");
    guest.Import(QStringLiteral("plugins\\notes.dat"), "M Z only looks like one");
    Settle({&host, &guest}, "after importing a disguised program");
    Require(host.programs.Waiting().size() == 1 && host.programs.Waiting().front().path == QStringLiteral("plugins\\helper.dat"), "a program is known by its content too");
    host.programs.Allow(host.programs.Waiting());
    // 别人写的触发器、脚本和其他导入文件：每个房间问一次，没联过机的地图不问。
    host.programs.CodeReceived();
    Require(!host.programs.CodeWaiting(), "a map that was never shared is not asked about");
    host.programs.UseRoom(QStringLiteral("meadow"));
    Require(!host.programs.CodeWaiting(), "nothing has arrived in this room");
    host.code = false;
    for (int i = 0; i < 200 && !host.code; ++i) { guest.Work(); Settle({&host, &guest}, "until code arrives"); }
    Require(host.code, "a changed trigger or script is recognised as code");
    host.programs.CodeReceived();
    Require(host.programs.CodeWaiting(), "asked before the first test");
    host.programs.UseRoom(QStringLiteral("another"));
    Require(!host.programs.CodeWaiting(), "other maps are not affected");
    host.programs.UseRoom(QStringLiteral("meadow"));
    host.programs.AllowCode();
    host.programs.CodeReceived();
    Require(!host.programs.CodeWaiting(), "asked only once per room");
    std::cout << "programs ok\n";

    guest.session.Say({false, "triggers", "看看这个", {{{"triggers", "trigger", {}, "5"}, "Start0", {}}}});
    Wait([&] { return !host.session.Chat().empty() && host.session.Chat().back().text == "看看这个"; }, "chat");
    Require(host.session.Chat().back().cards.size() == 1 && host.session.Chat().back().author == "Guest", "chat card");
    // 聊天里的图片：只有最近几张留着，旧的只剩文字。
    const auto send = [&](Desk& from, Desk& to, int number) {
        const auto picture = "\x89PNG\r\n\x1a\n" + std::string(2000, 'p') + std::to_string(number);
        from.session.Say({false, "all", "图 " + std::to_string(number), {}, picture});
        Wait([&] { return to.session.Chat().back().picture == picture; }, "picture " + std::to_string(number));
    };
    const auto first = host.session.Chat().size();
    for (int i = 0; i <= static_cast<int>(ChatEntry::kKeptPictures); ++i) send(i % 2 ? guest : host, i % 2 ? host : guest, i);
    for (auto* desk : {&host, &guest}) {
        Wait([&] { return desk->session.Chat().size() == first + ChatEntry::kKeptPictures + 1; }, "all pictures");
        Require(desk->session.Chat()[first].picture.empty() && desk->session.Chat()[first].text == "图 0" && !desk->session.Chat()[first + 1].picture.empty(), "only the newest pictures are kept");
    }
    std::cout << "chat ok\n";
    RunTogether(host, guest);
    guest.session.SetPresence(false, {{"triggers", "statement", "5", "9"}, 1, true, "2/0", "unit type", {}});
    Wait([&] { return host.session.Presences().contains({guest.session.Self(), false}); }, "presence");
    std::cout << "presence ok\n";

    host.Save();
    Require(host.session.Live(), "still in the room after saving");
    std::cout << "saved\n";
    for (int i = 0; i < 10; ++i) { host.Work(); guest.Work(); }
    Settle({&host, &guest}, "after saving");
    std::cout << "saving ok\n";

    Desk late(library, seed + 22, "Late", home);
    late.Join(*invite);
    Wait([&] { return !host.session.Requests().empty(); }, "second request");
    host.session.Decide(host.session.Requests().front().connection, true);
    for (int i = 0; i < 6; ++i) { host.Work(); QTest::qWait(3); } // 加入期间别人照常修改
    Wait([&] { return late.session.Live() || !late.failure.isEmpty(); }, "late guest enters");
    Require(late.failure.isEmpty(), "late guest enters: " + late.failure.toStdString());
    Require(!late.programs.Waiting().empty() || std::ranges::none_of(late.project.AssetEntries(), [](const auto& entry) { return entry.path.endsWith(QStringLiteral(".DLL")); }),
        "programs in a received map are asked about");
    for (int i = 0; i < 20; ++i) { host.Work(); guest.Work(); late.Work(); }
    Settle({&host, &guest, &late}, "three editors");
    std::cout << "late join ok, reused " << late.session.Download().reused / 1024 << " KB of " << late.session.Download().total / 1024 << "\n";

    guest.session.Leave();
    Require(!guest.session.Active() && guest.lost.isEmpty(), "guest leaves");
    while (guest.project.triggerUndoStack_->canUndo()) guest.project.triggerUndoStack_->undo(); // 离开后照样能撤销自己的步骤
    guest.Work();
    { // 房间这时只剩撤销记录还记着。只留地图这一栏，再改一处、一路撤回去：换掉记录时它不能在半途被释放。
        auto& steps = *guest.project.MapDataUndoStacks()[0];
        guest.project.triggerUndoStack_->clear();
        guest.project.AssetUndoStack()->clear();
        for (auto* stack : guest.project.objectUndoStacks_) stack->clear();
        for (auto* stack : guest.project.MapDataUndoStacks()) if (stack != &steps) stack->clear();
        guest.RaiseGround();
        while (steps.canUndo()) { steps.undo(); QTest::qWait(1); }
        while (steps.canRedo()) { steps.redo(); QTest::qWait(1); }
        Require(guest.project.editTrackingReady_ && !guest.project.editTrackingFailed_, "editing goes on after leaving");
    }
    Settle({&host, &late}, "after one left");
    host.session.Leave();
    Wait([&] { return !late.session.Active(); }, "room closes");
    Require(!late.lost.isEmpty(), "guest is told the room closed");

    // 再开一次：同一张地图、同一个房间编号，聊天记录还在。
    started = host.Host();
    Require(started.Succeeded(), "host starts again: " + Reason(started.diagnostics));
    Wait([&] { return host.session.Live() || !host.failure.isEmpty(); }, "room opens again");
    Require(std::ranges::any_of(host.session.Chat(), [](const auto& entry) { return entry.text == "看看这个"; }), "chat history is kept");
    std::cout << "leave and reopen ok\n";

    // 对方正在不停地发东西时关房间或离开：最后一句也要送到，不能被当成断线。
    for (int round = 0; round < 8; ++round) {
        const auto again = RoomInvite::FromText(host.session.InviteText().toStdString());
        Require(again.has_value(), "invite again");
        if (round % 3 == 1) { // 房主又存过盘：来宾要重新下载，而上一份还开着
            const auto saved = host.project.archiveSession_->SourceSha256();
            for (int tries = 0; tries < 50 && host.project.archiveSession_->SourceSha256() == saved; ++tries) { host.Work(); host.Save(); } // 有的随手一改什么也没变
            Require(host.project.archiveSession_->SourceSha256() != saved, "the host saves something new");
        }
        late.lost.clear();
        const auto before = late.opened;
        late.Join(*again);
        Wait([&] { return !host.session.Requests().empty(); }, "request in round " + std::to_string(round));
        host.session.Decide(host.session.Requests().front().connection, true);
        Wait([&] { return late.session.Live() || !late.failure.isEmpty(); }, "guest enters in round " + std::to_string(round));
        Require(late.failure.isEmpty(), "guest enters: " + late.failure.toStdString());
        Require(round % 3 != 1 || (late.opened != before && QFileInfo::exists(before)), "a new download gets a place of its own");
        const bool hostLeaves = round % 2 == 0;
        auto &talking = hostLeaves ? late.session : host.session, &leaving = hostLeaves ? host.session : late.session;
        QTimer chatter;
        QObject::connect(&chatter, &QTimer::timeout, &talking, [&] { for (int i = 0; i < 20; ++i) talking.Say({false, "triggers", std::string(200, 'x'), {}}); });
        chatter.start(0);
        QTest::qWait(20 + round * 3);
        leaving.Leave();
        if (hostLeaves) {
            Wait([&] { return !late.session.Active(); }, "the guest hears that the room closed, round " + std::to_string(round), 3000);
            Require(!late.lost.isEmpty(), "the reason reaches the guest");
            started = host.Host();
            Require(started.Succeeded(), "host starts in round " + std::to_string(round) + ": " + Reason(started.diagnostics));
            Wait([&] { return host.session.Live() || !host.failure.isEmpty(); }, "room opens in round " + std::to_string(round));
        } else {
            Wait([&] { return std::ranges::count_if(host.session.Members(), [](const auto& item) { return item.second.online; }) == 1; }, "the host sees that the guest left", 3000);
        }
    }
    std::cout << "closing while the other side talks ok\n";

    // 邀请里没有一个地址连得上：经过中转进来。服务器断过一次，两边自己接回去，期间的修改不丢。
    if (host.session.Active()) host.session.Leave();
    TestRelay relay;
    host.session.SetRelay(relay.Address());
    started = host.Host();
    Require(started.Succeeded(), "host starts with a relay: " + Reason(started.diagnostics));
    Wait([&] { return host.session.Live() && host.session.Relay() == RoomSession::RelayState::Ready; }, "the room is known to the relay");
    auto distant = RoomInvite::FromText(host.session.InviteText().toStdString());
    Require(distant && QString::fromStdString(distant->relay) == relay.Address(), "the invite names the relay");
    distant->addresses = {"127.0.0.1"};
    distant->port = 1; // 没人在听
    late.lost.clear();
    late.Join(*distant);
    Wait([&] { return !host.session.Requests().empty(); }, "request through the relay", 20000);
    host.session.Decide(host.session.Requests().front().connection, true);
    Wait([&] { return late.session.Live() || !late.failure.isEmpty(); }, "guest enters through the relay");
    Require(late.failure.isEmpty() && relay.Pairs() >= 1, "guest enters through the relay: " + late.failure.toStdString());
    for (int i = 0; i < 20; ++i) { host.Work(); late.Work(); }
    Settle({&host, &late}, "through the relay");

    // 只让看：来宾照样能动手，改的全部退回，撤销里也不留；允许修改以后恢复正常。
    int withdrawn = 0;
    RoomRights areas = 0;
    QObject::connect(&late.session, &RoomSession::Withdrawn, [&](RoomRights gone) { ++withdrawn; areas |= gone; });
    host.session.SetRights(late.session.Self(), 0);
    Wait([&] { return late.session.ViewOnly(); }, "the guest may only look");
    const auto sequence = host.session.Sequence();
    const int steps = late.project.triggerUndoStack_->count();
    for (int i = 0; i < 30; ++i) late.Work();
    Settle({&host, &late}, "only looking", true);
    Require(withdrawn > 0 && host.session.Sequence() == sequence, "what a viewer changes goes back");
    Require(late.project.triggerUndoStack_->count() <= steps + 2, "nothing is left to undo");
    // 只让改触发器：触发器里改的照样到房主那里，别的退回去，撤销里也只留触发器的。
    withdrawn = 0;
    areas = 0;
    host.session.SetRights(late.session.Self(), kTriggerArea);
    Wait([&] { return late.session.Rights() == kTriggerArea; }, "the guest may change triggers");
    for (int i = 0; i < 60; ++i) late.Work();
    Settle({&host, &late}, "only triggers", true);
    Require(withdrawn > 0 && areas && !(areas & kTriggerArea) && host.session.Sequence() > sequence, "triggers are taken, the rest goes back");
    host.session.SetRights(late.session.Self(), kEveryArea);
    Wait([&] { return !late.session.ViewOnly(); }, "the guest may edit again");
    for (int i = 0; i < 30; ++i) late.Work();
    Settle({&host, &late}, "editing again");
    Require(host.session.Sequence() > sequence, "the guest is heard again");
    std::cout << "view only ok, went back " << withdrawn << " times\n";
    const auto pairs = relay.Pairs();
    relay.Restart();
    for (int i = 0; i < 10; ++i) { host.Work(); late.Work(); QTest::qWait(5); }
    // 进来以后知道了房主在哪，这一次也可能直接就连上了。
    Wait([&] { return late.session.Live() && (relay.Pairs() > pairs || !late.session.Relayed()); }, "both find each other again", 30000);
    Settle({&host, &late}, "after the relay was gone");
    late.session.Leave();
    host.session.Leave();
    std::cout << "relay ok\n";
}

// 收下的修改还没写进地图，就离开、关图或者存盘：房主那份里不能少；写不进来、送不到的要说得出有几处。
void RunInterrupted(const Library& library) {
    QTemporaryDir home;
    Require(home.isValid(), "temporary folder");
    const auto source = std::filesystem::path(home.filePath(QStringLiteral("Meadow Defense.w3x")).toStdWString());
    WriteMap(source, StartDocument(library.catalog), library.catalog, StartFiles(), StartMap(), StartGround());
    Desk host(library, 5, "Host", home), guest(library, 6, "Guest", home);
    host.Open(QString::fromStdWString(source.wstring()));
    bool hostBusy = false, guestBusy = false;
    host.session.HoldWhile([&] { return hostBusy; });
    guest.session.HoldWhile([&] { return guestBusy; });
    const auto meet = [&](const std::string& where) {
        hostBusy = guestBusy = false;
        guest.lost.clear();
        if (host.session.Active()) host.session.Leave();
        Wait([&] { return !guest.session.Active(); }, "the last room is over: " + where);
        const auto started = host.Host();
        Require(started.Succeeded(), "host starts: " + where + Reason(started.diagnostics));
        Wait([&] { return host.session.Live() || !host.failure.isEmpty(); }, "room opens: " + where);
        const auto invite = RoomInvite::FromText(host.session.InviteText().toStdString());
        Require(invite.has_value(), "invite: " + where);
        guest.lost.clear();
        guest.Join(*invite);
        Wait([&] { return !host.session.Requests().empty(); }, "request: " + where);
        host.session.Decide(host.session.Requests().front().connection, true);
        Wait([&] { return guest.session.Live() || !guest.failure.isEmpty(); }, "guest enters: " + where);
        Require(guest.failure.isEmpty(), "guest enters: " + where + guest.failure.toStdString());
        Settle({&host, &guest}, where);
    };
    // 一边改一处，房间已经收下，另一边忙着还没写。
    const auto arrive = [&](Desk& from, Desk& to, const std::string& where) {
        from.RaiseGround();
        Wait([&] { return from.session.Settled() && !to.session.Settled(); }, "the change is taken: " + where);
        Require(to.session.TakeIn() > 0 && to.Ground() != from.Ground(), "a busy author is told what is still waiting: " + where);
    };
    for (const std::string way : {"leaving", "closing the map", "saving"}) {
        meet(way);
        hostBusy = true;
        arrive(guest, host, way);
        hostBusy = false;
        if (way == "leaving") host.session.Leave();
        else if (way == "closing the map") host.session.MapClosing();
        else Require(host.session.TakeIn() == 0, "everything is written before saving");
        Require(host.Ground() == guest.Ground(), "a change the room has taken is in the host's map after " + way);
    }

    int taken = 0, told = 0;
    for (const int wait : {0, 120, 140, 146, 150, 152, 154, 156, 158, 162, 170, 190}) { // 对方刚改完就关房间：要么房主那份里有，要么对方知道没有送到
        const auto where = "closing after " + std::to_string(wait) + " ms";
        meet(where);
        guest.RaiseGround();
        QTest::qWait(wait);
        QThread::msleep(30); // 网络线程照常收发，界面还没轮到处理
        host.session.Leave();
        Wait([&] { return !guest.session.Active(); }, "the guest hears it: " + where);
        const bool written = host.Ground() == guest.Ground(), warned = guest.lost.contains(QStringLiteral("没来得及发给房主"));
        Require(written != warned, where + (written ? ": the guest is told although the change arrived" : ": the change is lost without a word"));
        ++(written ? taken : told);
    }

    meet("the guest leaves");
    guest.RaiseGround();
    Require(guest.session.SendOut() == 0, "the last change is handed over");
    guest.session.Leave();
    Wait([&] { return host.Ground() == guest.Ground(); }, "it reaches the host");

    meet("the guest is busy");
    guestBusy = true;
    arrive(host, guest, "the guest is busy");
    guest.Import(QStringLiteral("war3mapImported\\late.txt"), "late");
    Require(guest.session.SendOut() > 0, "the guest is told what the host does not have yet");
    guestBusy = false;
    Require(guest.session.TakeIn() == 0 && guest.session.SendOut() == 0, "nothing is left once the author is done");
    Settle({&host, &guest}, "after waiting");
    guestBusy = true;
    arrive(host, guest, "the host leaves first");
    host.session.Leave();
    Wait([&] { return !guest.session.Active(); }, "the room is over");
    Require(guest.lost.contains(QStringLiteral("没来得及写进你这份地图")), "the guest is told what is missing: " + guest.lost.toStdString());
    std::cout << "interrupted ok, " << taken << " written and " << told << " told\n";
}
// UDP 不通、忽然通了、又忽然断了：换着路走，一处修改不少，聊天里也不说谁离开过。
void RunRoutes(const Library& library) {
    QTemporaryDir home;
    Require(home.isValid(), "temporary folder");
    const auto source = std::filesystem::path(home.filePath(QStringLiteral("Meadow Defense.w3x")).toStdWString());
    WriteMap(source, StartDocument(library.catalog), library.catalog, StartFiles(), StartMap(), StartGround());
    Desk host(library, 8, "Host", home), guest(library, 9, "Guest", home);
    host.Open(QString::fromStdWString(source.wstring()));
    const auto started = host.Host();
    Require(started.Succeeded(), "routes: host starts: " + Reason(started.diagnostics));
    Wait([&] { return host.session.Live() || !host.failure.isEmpty(); }, "routes: room opens");
    const auto invite = RoomInvite::FromText(host.session.InviteText().toStdString());
    Require(invite.has_value(), "routes: invite");

    auto& cut = PacketPort::cutForTest;
    cut = true;
    guest.Join(*invite);
    Wait([&] { return !host.session.Requests().empty(); }, "routes: join request over TCP");
    host.session.Decide(host.session.Requests().front().connection, true);
    Wait([&] { return guest.session.Live() || !guest.failure.isEmpty(); }, "routes: guest enters over TCP");
    Require(guest.failure.isEmpty() && !guest.session.OverPackets(), "routes: TCP is used while UDP is blocked");
    const auto greetings = [&] { return std::ranges::count_if(host.session.Chat(), [](const auto& entry) { return entry.member == 0; }); };
    const auto said = greetings();
    const auto work = [&](const std::string& where, bool packets) {
        QElapsedTimer clock;
        clock.start();
        while (guest.session.OverPackets() != packets || !guest.session.Live()) {
            Require(clock.elapsed() < 20'000, "routes: " + where);
            host.Work();
            guest.Work();
            QTest::qWait(5);
        }
        std::cout << where << " after " << clock.elapsed() << " ms\n";
        for (int i = 0; i < 10; ++i) { host.Work(); guest.Work(); QTest::qWait(5); }
        Settle({&host, &guest}, "routes: " + where);
    };
    work("TCP while UDP is blocked", false);
    cut = false;
    work("UDP opens", true);
    cut = true;
    work("UDP dies", false);
    Require(greetings() == said, "routes: nobody is said to have left");
    cut = false;
    guest.session.Leave();
    host.session.Leave();
    Wait([&] { return !guest.session.Active() && !host.session.Active(); }, "routes: the end");
    std::cout << "routes ok\n";
}
// 连不上的人要知道是到了哪一步：服务器没有回音，还是服务器上没有这个房间。
void RunTroubles(const Library& library) {
    QTemporaryDir home;
    Require(home.isValid(), "temporary folder");
    const auto source = std::filesystem::path(home.filePath(QStringLiteral("Meadow Defense.w3x")).toStdWString());
    WriteMap(source, StartDocument(library.catalog), library.catalog, StartFiles(), StartMap(), StartGround());
    Desk host(library, 31, "Host", home), guest(library, 32, "Guest", home);
    host.Open(QString::fromStdWString(source.wstring()));
    Require(host.Host().Succeeded(), "troubles: host starts");
    Wait([&] { return host.session.Live(); }, "troubles: room opens");
    auto invite = RoomInvite::FromText(host.session.InviteText().toStdString());
    Require(invite.has_value(), "troubles: invite");
    host.session.Leave();
    Wait([&] { return !host.session.Active(); }, "troubles: host leaves");

    QUdpSocket server;
    // 来宾每块网卡各用各的套接字，127.0.0.1 到不了。
    const auto own = std::ranges::find_if(invite->addresses, [](const auto& address) { return address.find(':') == std::string::npos && !address.starts_with("127."); });
    Require(own != invite->addresses.end() && server.bind(QHostAddress::AnyIPv4), "troubles: server socket");
    bool answers = false;
    QObject::connect(&server, &QUdpSocket::readyRead, &server, [&] {
        while (server.hasPendingDatagrams()) {
            const auto packet = server.receiveDatagram();
            const auto knock = packet.data(); // B2、房间摘要、来宾的编号、招呼。答 B6、编号：没有这个房间
            if (answers && knock.size() > 33 && knock[0] == '\xb2') server.writeDatagram(packet.makeReply(QByteArray(1, '\xb6') + knock.mid(17, 16)));
        }
    });
    invite->relay = *own + ":" + std::to_string(server.localPort());
    QString reason;
    QObject::connect(&guest.session, &RoomSession::Unreachable, &server, [&](const QString& text) { reason = text; });
    guest.Join(*invite);
    Wait([&] { return !reason.isEmpty(); }, "troubles: a silent server");
    Require(reason.contains(QStringLiteral("连不上服务器 ") + QString::fromStdString(invite->relay)), "troubles: a silent server is named: " + reason.toStdString());
    answers = true;
    Wait([&] { return reason.contains(QStringLiteral("服务器上没有这个房间")); }, "troubles: no such room");
    guest.session.Leave();
    Wait([&] { return !guest.session.Active(); }, "troubles: the end");
    std::cout << "troubles ok\n";
}
// 旧地图里几件摆放共用一个编号，换成新编号只能在房间外面做：换过没保存的开不了房间；房间里不给换，以前换的也撤不回去。
// 每试一次，两边都要相同，之后的普通修改照常送到。
void RunSharedNumbers(const Library& library) {
    QTemporaryDir home;
    Require(home.isValid(), "temporary folder");
    const auto source = std::filesystem::path(home.filePath(QStringLiteral("Old Orchard.w3x")).toStdWString());
    WriteMap(source, StartDocument(library.catalog), library.catalog, StartFiles(), RepeatedMap(), StartGround());
    Desk host(library, 41, "Host", home), guest(library, 42, "Guest", home);
    host.Open(QString::fromStdWString(source.wstring()));
    const auto renumber = [](Desk& desk) {
        const auto changed = RenumberRepeatedPlacements(*desk.project.mapEdits_);
        if (!changed.Succeeded()) return changed.diagnostics.front().code;
        if (*changed.value) QtProject::PushMapDataEdit(desk.project, QStringLiteral("numbers"), "numbers");
        return std::to_string(*changed.value);
    };
    const auto meet = [&](const std::string& where) {
        const auto started = host.Host();
        Require(started.Succeeded(), where + ": host starts: " + Reason(started.diagnostics));
        Wait([&] { return host.session.Live() || !host.failure.isEmpty(); }, where + ": room opens");
        const auto invite = RoomInvite::FromText(host.session.InviteText().toStdString());
        Require(invite.has_value(), where + ": invite");
        guest.Join(*invite);
        Wait([&] { return !host.session.Requests().empty(); }, where + ": join request");
        host.session.Decide(host.session.Requests().front().connection, true);
        Wait([&] { return guest.session.Live() || !guest.failure.isEmpty(); }, where + ": guest enters");
        Require(guest.failure.isEmpty(), where + ": guest enters: " + guest.failure.toStdString());
    };
    const auto same = [&](const std::string& where) {
        Wait([&] { return host.session.Settled() && guest.session.Settled() && host.session.Sequence() == guest.session.Sequence(); }, where);
        const auto different = MapDifference(*host.project.mapEdits_, *guest.project.mapEdits_);
        Require(different.empty(), "both show the same map: " + where + different);
    };
    auto& steps = *host.project.MapDataUndoStacks()[0];

    meet("shared numbers");
    for (auto* desk : {&host, &guest}) Require(renumber(*desk) == "MAP_PLACEMENT_NUMBERS_SHARED", "nobody replaces numbers in a room");
    same("nothing was replaced");
    guest.session.Leave();
    host.session.Leave();
    Wait([&] { return !guest.session.Active() && !host.session.Active(); }, "both left");

    Require(renumber(host) == "2" && steps.count() == 1, "one unit and one doodad get new numbers outside a room");
    const auto early = host.Host();
    Require(!early.Succeeded() && early.diagnostics.front().code == "COLLAB_NUMBERS_UNSAVED" && !host.session.Active(), "the new numbers have to be saved first");
    host.Save();
    meet("new numbers");
    Settle({&host, &guest}, "new numbers");
    const auto numbers = MapContent(*host.project.mapEdits_);
    steps.undo();
    Settle({&host, &guest}, "after trying to take the new numbers back");
    Require(MapContent(*host.project.mapEdits_) == numbers && !steps.canUndo() && !steps.canRedo(), "the numbers stay and the step is gone" + host.Problems());
    Require(host.Problems().find("MAP_UNDO_REFUSED") != std::string::npos, "the author is told why" + host.Problems());
    steps.redo();
    Settle({&host, &guest}, "after redo");
    Require(MapContent(*host.project.mapEdits_) == numbers, "redo changes nothing");

    // 以前共用编号的那一件现在能改，来宾改的房主看得到，撤销也送得到。
    const auto unit = [](Desk& desk) { return desk.project.mapEdits_->SharedSnapshot()->Units()->units[9]; };
    const auto before = unit(guest);
    auto moved = *guest.project.mapEdits_->SharedSnapshot()->Units();
    moved.units[9].position[0] += 64;
    Require(guest.project.mapEdits_->EditUnits(moved).Succeeded(), "the unit can be moved now");
    QtProject::PushMapDataEdit(guest.project, QStringLiteral("move"), "move");
    Settle({&host, &guest}, "after moving");
    Require(unit(host).position[0] == before.position[0] + 64, "the host sees it move");
    guest.project.MapDataUndoStacks()[0]->undo();
    Settle({&host, &guest}, "after undoing the move");
    Require(unit(host).position == before.position, "the host sees it go back");
    for (int i = 0; i < 30; ++i) { host.Work(); guest.Work(); QTest::qWait(2); }
    Settle({&host, &guest}, "after more edits");
    guest.session.Leave();
    host.session.Leave();
    Wait([&] { return !guest.session.Active() && !host.session.Active(); }, "numbers: the end");
    std::cout << "shared numbers ok\n";
}
// 房主断了由别人接着开，他回来以后两边并到一起；让位给别人、离开时交给别人。谁改的、谁说的都不丢。
void RunSuccession(const Library& library) {
    using Role = RoomSession::Role;
    using Turn = RoomSession::Turn;
    const auto usual = std::exchange(RoomSession::patience, {400, 2500, 300, 1500, 3000});
    QTemporaryDir home;
    Require(home.isValid(), "temporary folder");
    const auto source = std::filesystem::path(home.filePath(QStringLiteral("Meadow Defense.w3x")).toStdWString());
    WriteMap(source, StartDocument(library.catalog), library.catalog, StartFiles(), StartMap(), StartGround());
    TestRelay relay;
    Desk host(library, 21, "Host", home), first(library, 22, "First", home), second(library, 23, "Second", home), late(library, 24, "Late", home);
    host.Open(QString::fromStdWString(source.wstring()));
    host.session.SetRelay(relay.Address());
    const auto started = host.Host();
    Require(started.Succeeded(), "succession: host starts: " + Reason(started.diagnostics));
    Wait([&] { return host.session.Live() && host.session.Relay() == RoomSession::RelayState::Ready; }, "succession: room opens");
    const auto join = [&](Desk& desk, const RoomInvite& invite, Desk& door) {
        const auto where = "succession: " + desk.maps.section(QLatin1Char('/'), -2, -2).toStdString() + " enters";
        desk.Join(invite);
        Wait([&] { return !door.session.Requests().empty(); }, where + ", request");
        door.session.Decide(door.session.Requests().front().connection, true);
        Wait([&] { return desk.session.Live() || !desk.failure.isEmpty(); }, where);
        Require(desk.failure.isEmpty(), where + desk.failure.toStdString());
    };
    const auto invite = RoomInvite::FromText(host.session.InviteText().toStdString());
    Require(invite.has_value(), "succession: invite");
    join(first, *invite, host);
    join(second, *invite, host);
    int said = 0;
    std::map<std::string, int> spoken, apart; // apart：断了网的人自己说的，接通以后别人才听得到
    const Desk* away = nullptr;
    const auto work = [&](std::initializer_list<Desk*> desks, int rounds) {
        for (int i = 0; i < rounds; ++i) for (auto* desk : desks) {
            desk->Work();
            QTest::qWait(3);
            if (i % 5) continue;
            const auto line = "line " + std::to_string(++said);
            (desk == away ? apart : spoken)[line] = 1;
            desk->session.Say({false, "all", line, {}});
        }
    };
    const auto meet = [&](std::initializer_list<Desk*> desks, Desk& keeper, const std::string& where, int limit = 40'000) {
        QElapsedTimer clock;
        clock.start();
        while (!std::ranges::all_of(desks, [&](Desk* desk) { return desk->session.Live() && desk->session.CurrentRole() == (desk == &keeper ? Role::Host : Role::Guest)
            && std::ranges::count_if(desk->session.Members(), [](const auto& row) { return row.second.online; }) == static_cast<std::ptrdiff_t>(desks.size()); })) {
            std::string state;
            for (auto* desk : desks) state += " " + std::to_string(static_cast<int>(desk->session.CurrentRole())) + "/" + std::to_string(static_cast<int>(desk->session.CurrentPhase())) + desk->failure.toStdString() + desk->lost.toStdString();
            Require(clock.elapsed() < limit, "succession: " + where + state);
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            QThread::msleep(1);
        }
        std::cout << where << " after " << clock.elapsed() << " ms\n";
        work(desks, 10);
        Settle(desks, "succession: " + where);
        const auto count = [](const auto& chat) { std::map<std::string, int> lines; for (const auto& entry : chat) if (entry.word) ++lines[entry.text]; return lines; };
        const auto different = [&](const std::map<std::string, int>& lines) {
            std::string text;
            for (const auto& [line, times] : lines) if (times != 1 || !spoken.contains(line)) text += " " + line + " x" + std::to_string(times);
            for (const auto& [line, times] : spoken) if (!lines.contains(line)) text += " no " + line;
            return text;
        };
        for (auto* desk : desks) {
            QTest::qWait(30);
            const auto name = desk->maps.section(QLatin1Char('/'), -2, -2).toStdString() + ", " + where + ":";
            Wait([&] { return count(desk->session.Chat()).size() >= spoken.size(); }, "every line is heard by " + name + different(count(desk->session.Chat())), 5000);
            const auto heard = different(count(desk->session.Chat())), kept = different(count(desk->session.Folder().LoadChat()));
            Require(heard.empty(), "every line is heard once by " + name + heard);
            Require(kept.empty(), "every line is on disk once for " + name + kept);
        }
    };
    meet({&host, &first, &second}, host, "three inside");
    Require(first.session.Heirs().size() == 2 && first.session.Heirs().front() == first.session.Self(), "succession: whoever came first is next");

    host.session.CutForTest(true);
    away = &host;
    work({&host, &first, &second}, 20);
    meet({&first, &second}, first, "the host is gone");
    Require(first.turns == std::vector{Turn::Took} && second.turns.empty(), "succession: the author is told that the room is in his hands now");
    auto distant = *invite;
    distant.addresses = {"127.0.0.1"};
    distant.port = 1; // 邀请码里的房主已经不在了，经中转找到接着开的人
    join(late, distant, first);
    work({&host, &first, &second, &late}, 20);
    meet({&first, &second, &late}, first, "somebody new with the old invite");
    host.session.CutForTest(false);
    away = nullptr;
    spoken.merge(apart);
    meet({&host, &first, &second, &late}, first, "the old host is back");
    Require(host.turns == std::vector{Turn::Merged}, "succession: the old host is told that he is a guest now");

    first.session.GiveRoomTo(second.session.Self());
    work({&host, &first, &second, &late}, 5);
    meet({&host, &first, &second, &late}, second, "the room is given away");
    Require(second.turns == std::vector{Turn::Given} && first.turns.size() == 1, "succession: he is told who gave it to him");
    for (auto* desk : {&host, &first, &second, &late}) {
        const auto& chat = desk->session.Chat();
        const auto note = std::find_if(chat.rbegin(), chat.rend(), [](const auto& entry) { return !entry.member; });
        Require(note != chat.rend() && note->author == "Second" && note->text == "host", "succession: nobody is said to come or go when the room is given away");
    }

    second.Work();
    spoken["line " + std::to_string(++said)] = 1; // 临走说的、改的，别人也要有
    second.session.Say({false, "all", "line " + std::to_string(said), {}});
    second.session.SetSuccessor(host.session.Self());
    second.session.Leave();
    Require(!second.session.Active(), "succession: he is gone at once");
    work({&host, &first, &late}, 5);
    meet({&host, &first, &late}, host, "the host leaves");
    for (auto* desk : {&host, &first, &late}) {
        std::vector<std::string> notes; // 离开的人先走，接着开的人后当上房主
        for (const auto& entry : desk->session.Chat()) if (!entry.member) notes.push_back(entry.author + " " + entry.text);
        std::string all;
        for (const auto& note : notes) all += note + "; ";
        Require(notes.size() >= 2 && notes[notes.size() - 2] == "Second left" && notes.back() == "Host host", "succession: who left and who goes on: " + all);
    }
    second.Open(QString::fromStdWString(second.project.sourceArchivePath_.wstring()));
    const auto fresh = RoomInvite::FromText(host.session.InviteText().toStdString());
    Require(fresh.has_value(), "succession: a new invite");
    second.failure.clear();
    join(second, *fresh, host);
    meet({&host, &first, &late, &second}, host, "everybody again");

    // 请出去的人手里也有接手的凭证：以后再有人说自己是房主，先问作者，作者点头才并过去。
    std::vector<quint32> asked;
    QStringList removed;
    QObject::connect(&host.session, &RoomSession::GiveWayAsked, &host.project, [&](quint32 member) { asked.push_back(member); });
    QObject::connect(&host.session, &RoomSession::MemberRemoved, &host.project, [&](const QString& name) { removed << name; });
    const auto merged = host.turns.size();
    host.session.RemoveMember(late.session.Self());
    Wait([&] { return !late.session.Active(); }, "succession: he is removed");
    Require(removed == QStringList{QStringLiteral("Late")}, "succession: the author reads whom he removed");
    meet({&host, &first, &second}, host, "one is removed");
    auto& next = host.session.Heirs().front() == first.session.Self() ? first : second; // 换过房主以后，先进来的编号不一定小
    auto& other = &next == &first ? second : first;
    host.session.CutForTest(true);
    meet({&first, &second}, next, "the host is gone again");
    host.session.CutForTest(false);
    Wait([&] { return !asked.empty(); }, "succession: the author is asked before he gives way");
    QTest::qWait(1000); // 之后再找到他，不再问，也不自己让
    Require(asked == std::vector<quint32>{next.session.Self()} && host.session.CurrentRole() == Role::Host && host.turns.size() == merged, "succession: he gives way without a word");
    host.session.GiveWay();
    meet({&host, &first, &second}, next, "the author agrees");
    Require(host.turns.size() == merged + 1 && host.turns.back() == Turn::Merged, "succession: he is a guest again");
    for (auto* desk : {&host, &other, &next}) desk->session.Leave();
    RoomSession::patience = usual;
    std::cout << "succession ok, taken " << relay.Taken() << " times\n";
}
} // namespace

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    std::cout.setf(std::ios::unitbuf);
    try {
        const Library library;
        QElapsedTimer clock;
        clock.start();
        // 参数按顺序做：routes、interrupted、troubles、numbers、succession、随机种子；tcp 之后的不走 UDP。不写参数时做前四样和一个种子。
        std::vector<std::string> todo(argv + 1, argv + argc);
        if (todo.empty()) todo = {"routes", "interrupted", "troubles", "numbers", "11"};
        for (const auto& what : todo) {
            if (what == "tcp") { PacketPort::cutForTest = true; continue; }
            if (what == "routes") RunRoutes(library);
            else if (what == "interrupted") RunInterrupted(library);
            else if (what == "troubles") RunTroubles(library);
            else if (what == "numbers") RunSharedNumbers(library);
            else if (what == "succession") RunSuccession(library);
            else Run(library, static_cast<unsigned>(std::stoul(what)));
            std::cout << what << " took " << clock.restart() / 1000.0 << " s\n";
        }
    } catch (const std::exception& error) {
        std::cout << "FAILED: " << error.what() << "\n";
        return 1;
    }
    return 0;
}
