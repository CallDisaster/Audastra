#pragma once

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

// 联机会话的测试共用：一台台编辑器在同一个进程里，网络是真的。
namespace CollabTest {
using namespace War3Map::QtCollab;
using QtProject::EditorProject;
using Phase = RoomSession::Phase;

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
inline Files StartFiles() {
    std::vector<std::byte> noise(700'000);
    std::mt19937 random(5);
    for (auto& byte : noise) byte = static_cast<std::byte>(random());
    return {{"war3mapImported\\noise.bin", std::move(noise)}, {"scripts\\wave.lua", std::vector<std::byte>(40, std::byte{'-'})}};
}

inline void WriteMap(const std::filesystem::path& file, const TriggerDocument& document, const UiCatalog& catalog, const Files& imported, const MapDocument& map, const GroundFiles& ground) {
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
inline std::string WithoutExtraTexts(const std::string& difference) {
    std::istringstream lines(difference);
    std::string text;
    for (std::string line; std::getline(lines, line);)
        if (!line.empty() && !(line.starts_with(" kind " + std::to_string(static_cast<int>(ItemKind::Text)) + " ") && line.ends_with(" missing on the first"))) text += "\n" + line;
    return text;
}

inline void Settle(std::initializer_list<Desk*> desks, const std::string& where, bool looking = false) {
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

} // namespace CollabTest
