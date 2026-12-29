// 联机的实机探针（--probe-room <host|guest|solo> <共用目录>；solo 不联机，只量单人改完存盘）：两台真的编辑器各跑一份，一台开房、一台加入，
// 按同一份脚本选中、修改、聊天、撞同一处、刷地形，再各自存盘、截图并写下最后的内容。两台靠共用目录里的小文件对步子。
#include "MainWindow.h"

#include "Commands/MapDataCommands.h"
#include "EditorProject.h"
#include "ProbeStallWatch.h"
#include "RoomController.h"
#include "RoomMatches.h"
#include "RoomPanel.h"
#include "RoomProbeShake.h"
#include "TriggerDirectoryItem.h"
#include "TriggerModule.h"
#include "WorldAnimationPlayer.h"
#include "WorldModule.h"
#include "WorldScreenshotEncoder.h"
#include "WorldViewport.h"

#include "War3MapCore/Collab/MapItems.h"
#include "War3MapCore/Collab/PacketPort.h"
#include "War3MapCore/Collab/TerrainItems.h"
#include "War3MapCore/Hash.h"
#include "War3MapCore/MapArchiveSession.h"
#include "War3MapCore/MapData/PlacementEditing.h"
#include "War3MapCore/MapData/TerrainEditing.h"
#include "War3MapCore/Render/FrameCapture.h"
#include "War3MapCore/Trigger/TriggerCodec.h"
#include "War3MapCore/Trigger/TriggerDirectory.h"
#include "War3MapCore/Trigger/TriggerEditing.h"

#include <QAbstractButton>
#include <QApplication>
#include <QBuffer>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QTimer>
#include <QToolButton>
#include <QTreeView>
#include <QUndoStack>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <memory>
#include <vector>

namespace {
using War3Map::QtCollab::RoomSession;
using Phase = RoomSession::Phase;

struct Step {
    QString name;
    std::function<bool()> ready;
    std::function<void()> act;
    int timeoutMs = 60000;
    int settleMs = 0; // 条件满足后再等一会儿，让界面画完
};
struct Probe {
    QString role;
    QDir directory;
    std::vector<Step> steps;
    std::size_t index = 0;
    QElapsedTimer clock, step, settle;
    bool settling = false;
    bool letIn = false; // 后面再有人申请也让他进来
    QJsonArray record;
    QElapsedTimer beat;
    qint64 slowest = 0; // 这一步里界面线程最长一次没有响应
    std::unique_ptr<ProbeStallWatch> watch;
    std::string savedFrom; // 存盘以前打开的是哪一份文件
    std::unique_ptr<War3Map::QtApp::RoomShake> shake; // 乱点模式
};

// 地图里可用的触发器不够时补几个原创的，内容只用原版就有的事件、条件和动作。
// 名字的字节数或英文数字要各不相同：脚本名对汉字只按字节数换算，一样长的会撞名。
void AddSampleTriggers(War3Map::QtProject::EditorProject& project) {
    using namespace War3Map::Trigger;
    if (!project.triggerDocument_ || !project.uiCatalog_ || !project.triggerUndoStack_) return;
    auto& document = *project.triggerDocument_;
    const auto category = TriggerDirectoryEditor::AddCategory(document, "演示");
    if (!category.Succeeded()) return;
    const std::pair<const char*, std::vector<std::pair<UiDefinitionKind, const char*>>> samples[]{
        {"开局准备", {{UiDefinitionKind::Event, "MapInitializationEvent"}, {UiDefinitionKind::Action, "DisplayTextToForce"}, {UiDefinitionKind::Action, "TriggerSleepAction"},
            {UiDefinitionKind::Action, "IfThenElseMultiple"}, {UiDefinitionKind::Action, "DisplayTextToForce"}, {UiDefinitionKind::Action, "PauseGameOn"}}},
        {"每波出怪 1", {{UiDefinitionKind::Event, "TriggerRegisterTimerEventPeriodic"}, {UiDefinitionKind::Action, "ForLoopAMultiple"}, {UiDefinitionKind::Action, "AdjustPlayerStateBJ"},
            {UiDefinitionKind::Action, "TriggerSleepAction"}, {UiDefinitionKind::Action, "DisplayTextToForce"}}},
        {"英雄升级奖励", {{UiDefinitionKind::Event, "TriggerRegisterAnyUnitEventBJ"}, {UiDefinitionKind::Condition, "OperatorCompareInteger"}, {UiDefinitionKind::Action, "SetUnitLifePercentBJ"},
            {UiDefinitionKind::Action, "DisplayTextToForce"}, {UiDefinitionKind::Action, "DoNothing"}}},
        {"胜负判定 2", {{UiDefinitionKind::Event, "TriggerRegisterTimerEventSingle"}, {UiDefinitionKind::Condition, "OperatorCompareBoolean"}, {UiDefinitionKind::Action, "CustomVictoryBJ"},
            {UiDefinitionKind::Action, "TriggerSleepAction"}, {UiDefinitionKind::Action, "DisplayTextToForce"}}},
        {"天气变化 3", {{UiDefinitionKind::Event, "TriggerRegisterTimerEventPeriodic"}, {UiDefinitionKind::Action, "SetTimeOfDay"}, {UiDefinitionKind::Action, "TriggerSleepAction"},
            {UiDefinitionKind::Action, "DisplayTextToForce"}, {UiDefinitionKind::Action, "DoNothing"}}},
    };
    emit project.TriggerDocumentAboutToChange();
    for (const auto& [name, statements] : samples) {
        const auto trigger = TriggerDocumentEditor::AddTrigger(document, *category.value, name);
        if (!trigger.Succeeded()) continue;
        for (const auto& [kind, function] : statements) (void)TriggerDocumentEditor::AppendRootEca(document, *project.uiCatalog_, *trigger.value, kind, function);
    }
    emit project.TriggerDocumentChanged();
    project.ObserveTriggerEdit();
}

// 改一处地图资料：和各页面一样，先写会话，再把回执推进撤销栈。
template <class Row, class File, class Change> void EditRows(War3Map::QtProject::EditorProject& project, const File* file, std::vector<Row> File::*rows,
    War3Map::Status (War3Map::MapData::MapDataEditSession::*write)(const File&), const QString& label, Change change) {
    if (!project.mapEdits_) return;
    auto next = file ? *file : File{};
    change(next.*rows);
    const auto revision = project.mapEdits_->Revision();
    if ((project.mapEdits_.get()->*write)(next).Succeeded() && project.mapEdits_->Revision() != revision)
        War3Map::QtProject::PushMapDataEdit(project, label, "probe");
}
void EditMap(War3Map::QtProject::EditorProject& project, bool host) {
    using namespace War3Map::MapData;
    if (!project.mapEdits_) return;
    const auto map = [&] { return project.mapEdits_->SharedSnapshot(); };
    // 各挪一个不同的单位，各建一个同名的区域和镜头，改地图设置里不同的两项。
    EditRows(project, map()->Units() ? &*map()->Units() : nullptr, &UnitPlacements::units, &MapDataEditSession::EditUnits, QStringLiteral("移动单位"), [&](auto& units) {
        std::size_t skip = host ? 0 : 1;
        for (auto& unit : units) if (unit.rawcode != "sloc" && skip-- == 0) { unit.position[0] += host ? 64.0f : -64.0f; break; }
    });
    const auto number = NextRegionNumber(*map());
    EditRows(project, map()->Regions() ? &*map()->Regions() : nullptr, &RegionsDocument::entries, &MapDataEditSession::EditRegions, QStringLiteral("新建区域"), [&](auto& regions) {
        RegionRecord region{};
        region.left = host ? -256.0f : 128.0f; region.right = region.left + 128; region.bottom = -64; region.top = 64;
        region.name = "Meeting"; region.creationNumber = number.value_or(0); region.colorBgra = {255, 128, 128, 255};
        regions.push_back(region);
    });
    EditRows(project, map()->Cameras() ? &*map()->Cameras() : nullptr, &CamerasDocument::entries, &MapDataEditSession::EditCameras, QStringLiteral("新建镜头"), [&](auto& cameras) {
        CameraRecord camera{};
        camera.targetX = host ? 100.0f : 200.0f; camera.targetDistance = 1650; camera.angleOfAttack = 304; camera.fieldOfView = 70; camera.farClippingPlane = 5000;
        camera.name = "Overlook";
        cameras.push_back(camera);
    });
    if (const auto now = map(); now->Settings()) {
        auto settings = *now->Settings();
        if (host) settings.author = "Room host"; else settings.recommendedPlayers = "2 v 2";
        if (project.mapEdits_->EditSettings(settings).Succeeded()) War3Map::QtProject::PushMapDataEdit(project, QStringLiteral("修改地图设置"), "probe");
    }
}
// 各刷几笔地形：抬高、铺贴图、荒芜和禁止通行都有，最后一笔两人刷在同一处。
void EditGround(War3Map::QtProject::EditorProject& project, bool host) {
    using namespace War3Map::MapData;
    if (!project.mapEdits_ || !project.mapEdits_->Terrain()) return;
    const auto header = project.mapEdits_->Terrain()->header;
    const auto stroke = [&](TerrainBrush brush, double x, double y, const QString& label) {
        const TerrainStrokePoint at{header.offset[0] + 128.0 * std::round((header.width - 1) * x), header.offset[1] + 128.0 * std::round((header.height - 1) * y)};
        const auto revision = project.mapEdits_->Revision();
        if (project.mapEdits_->EditTerrain(brush, std::span(&at, 1)).Succeeded() && project.mapEdits_->Revision() != revision)
            War3Map::QtProject::PushMapDataEdit(project, label, "probe");
    };
    TerrainBrush raise, paint, second;
    raise.kind = TerrainBrushKind::Raise; raise.radius = 4; raise.strength = host ? 96.0f : 48.0f;
    paint.groundTexture = host ? header.groundTilesets.front() : header.groundTilesets.back(); paint.radius = 3;
    second.kind = host ? TerrainBrushKind::Blight : TerrainBrushKind::PathingRestriction; second.radius = 2;
    stroke(raise, host ? 0.4 : 0.6, 0.5, QStringLiteral("抬高地面"));
    stroke(paint, host ? 0.42 : 0.58, 0.5, QStringLiteral("铺贴图"));
    stroke(second, host ? 0.35 : 0.65, 0.6, QStringLiteral("荒芜和通行"));
    stroke(raise, 0.5, 0.4, QStringLiteral("抬高同一处"));
}
// 存盘以后文件里的各个成员；两台各存各的，内容应当相同（镜头、声音、文字和触发器里新建内容的先后可以不同）。
QJsonObject SavedMembers(const War3Map::QtProject::EditorProject& project) {
    QJsonObject members;
    if (!project.archiveSession_) return members;
    for (const auto* name : {"war3map.w3e", "war3map.wpm", "war3map.shd", "war3map.doo", "war3mapUnits.doo", "war3map.w3i", "war3map.w3r", "war3map.w3c", "war3map.w3s", "war3map.wts",
            "war3map.wtg", "war3map.wct", "war3map.j", "war3map.w3u"}) {
        const auto bytes = project.archiveSession_->ReadMember(name);
        const auto sha = bytes.Succeeded() ? War3Map::Sha256(*bytes.value) : War3Map::Result<std::string>{};
        members.insert(QLatin1String(name), sha.Succeeded() ? QString::fromStdString(*sha.value).left(12) : QStringLiteral("-"));
    }
    return members;
}
// 各导入一个文件；导入文件的清单（路径、大小、内容）两台应当相同。
void ImportSample(War3Map::QtProject::EditorProject& project, bool host) {
    const auto bytes = std::make_shared<const std::vector<std::byte>>(2000, host ? std::byte{'h'} : std::byte{'g'});
    // 中文名的那个，对方是 0.8.3 或更早的版本时只留在本机
    std::vector<War3Map::QtProject::EditorProject::ImportPayload> payloads{
        {host ? QStringLiteral("war3mapImported\\probe-roof.blp") : QStringLiteral("war3mapImported\\probe-door.blp"), bytes},
        {host ? QStringLiteral("war3mapImported\\屋顶.blp") : QStringLiteral("war3mapImported\\大门.blp"), bytes}};
    (void)project.AddImportPayloads(payloads, true, QStringLiteral("导入文件"));
}
QJsonArray PendingFiles(const War3Map::QtProject::EditorProject& project) {
    QStringList rows;
    for (const auto& entry : project.CaptureAssets().imports) {
        const auto sha = entry.ownedPayload ? War3Map::Sha256(*entry.ownedPayload) : War3Map::Result<std::string>{};
        rows << QStringLiteral("%1 %2 %3").arg(entry.archivePath).arg(entry.size).arg(sha.Succeeded() ? QString::fromStdString(*sha.value).left(8) : QString{});
    }
    rows.sort();
    return QJsonArray::fromStringList(rows);
}
// 地图资料全部条目的摘要：两台应当相同。另记几样看得懂的数。
QJsonObject MapSummary(War3Map::QtProject::EditorProject& project) {
    using namespace War3Map::Collab;
    if (!project.mapEdits_) return {};
    MapDataSource source({[&] { return project.mapEdits_.get(); }, {}, {}});
    TerrainSource ground({[&] { return project.mapEdits_.get(); }, {}});
    auto items = source.Reset(), blocks = ground.Reset();
    if (!items.Succeeded() || !blocks.Succeeded()) return {{"error", "unreadable"}};
    items.value->merge(*blocks.value);
    std::string all;
    QJsonObject counts;
    for (const auto& [key, value] : *items.value) {
        all += static_cast<char>(key.kind) + key.id + '\0' + *value;
        const auto kind = QString::number(static_cast<int>(key.kind));
        counts.insert(kind, counts.value(kind).toInt() + 1);
    }
    const auto sha = War3Map::Sha256(std::as_bytes(std::span(all.data(), all.size())));
    QJsonArray named;
    const auto map = project.mapEdits_->SharedSnapshot();
    if (map->Regions()) for (const auto& region : map->Regions()->entries) if (region.name.starts_with("Meeting")) named.append(QString::fromStdString(region.name));
    if (map->Cameras()) for (const auto& camera : map->Cameras()->entries) if (camera.name.starts_with("Overlook")) named.append(QString::fromStdString(camera.name));
    return {{"sha", sha.Succeeded() ? QString::fromStdString(*sha.value) : QString{}}, {"counts", counts}, {"named", named},
        {"unreadable", static_cast<int>(source.Unreadable())}, {"settings", map->Settings() ? QString::fromStdString(map->Settings()->author + " / " + map->Settings()->recommendedPlayers) : QString{}}};
}
} // namespace

bool MainWindow::EnableRoomProbe(const QString& role, const QString& directory) {
    const bool host = role == QLatin1String("host");
    const bool solo = role == QLatin1String("solo");
    if (!room_ || (!host && !solo && role != QLatin1String("guest")) || !QDir().mkpath(directory)) return false;
    auto probe = std::make_shared<Probe>();
    probe->role = role;
    probe->directory = QDir(directory);
    probe->clock.start();
    probe->step.start();
    probe->beat.start();
    // AUDASTRA_PROBE_STALL_MS：查较短的停顿时调小，隔四分之一采一次栈。
    const int stallMs = qEnvironmentVariableIntValue("AUDASTRA_PROBE_STALL_MS");
    const auto progress = probe->directory.filePath(role + QStringLiteral("-progress.txt"));
    probe->watch = stallMs > 0 ? std::make_unique<ProbeStallWatch>(progress, stallMs, (std::max)(stallMs / 4, 50), 40) : std::make_unique<ProbeStallWatch>(progress);
    War3Map::QtCollab::RoomFolder::UseLibraryRoot(probe->directory.filePath(role + QStringLiteral("-library")));

    auto* session = &room_->Session();
    auto* project = project_.get();
    const auto put = [probe](const QString& name, const QByteArray& bytes) {
        QFile file(probe->directory.filePath(name + QStringLiteral(".tmp")));
        if (file.open(QIODevice::WriteOnly)) { file.write(bytes); file.close(); }
        QFile::remove(probe->directory.filePath(name));
        QFile::rename(file.fileName(), probe->directory.filePath(name));
    };
    const auto has = [probe](const QString& name) { return QFile::exists(probe->directory.filePath(name)); };
    const auto shot = [this, probe](const QString& name) {
        for (int i = 0; i < 3; ++i) QCoreApplication::sendPostedEvents(); // 先做完排着的排版，不截到改到一半的样子
        grab().save(probe->directory.filePath(probe->role + QLatin1Char('-') + name + QStringLiteral(".png")));
    };
    const auto online = [session] { return std::ranges::count_if(session->Members(), [](const auto& item) { return item.second.online; }); };
    const auto other = [session]() -> const War3Map::Collab::MemberPresence* {
        for (const auto& [who, presence] : session->Presences()) if (who.member != session->Self() && !who.agent) return &presence;
        return nullptr;
    };
    // 脚本用的几条：第一个语句够多的触发器、它的两条语句，和两台都会改名的另一个触发器。
    using War3Map::Trigger::TriggerRecord;
    const auto sample = [project](std::size_t nth) -> const TriggerRecord* {
        const auto* document = project->triggerDocument_.get();
        if (!document) return nullptr;
        for (const auto& trigger : document->triggers)
            if (trigger.type == 0 && !trigger.customTextFlag && trigger.ecas.size() >= 4 && nth-- == 0) return &trigger;
        return nullptr;
    };
    const auto statement = [project, sample](std::size_t position) -> War3Map::StableId {
        const auto* trigger = sample(0);
        if (!trigger || position >= trigger->ecas.size()) return 0;
        return project->triggerDocument_->ecaNodes[trigger->ecas[position]].id;
    };
    const auto select = [this, sample, statement](std::size_t position) {
        if (const auto* trigger = sample(0))
            room_->GoTo({{"triggers", "statement", std::to_string(trigger->id), std::to_string(statement(position))}, {}, {}});
    };
    const auto rename = [this](const TriggerRecord* trigger, const QString& name) {
        if (!trigger) return;
        TriggerDirectoryItem item;
        item.triggerId = trigger->id;
        item.categoryId = trigger->categoryId;
        (void)triggersModule_->RenameDirectoryItem(item, name);
    };
    const auto named = [project](const QString& name) {
        const auto* document = project->triggerDocument_.get();
        return document && std::ranges::any_of(document->triggers, [&](const auto& trigger) { return trigger.name.text == name.toStdString(); });
    };
    const auto say = [this, session](const QString& text, bool selection) {
        session->Say({false, "triggers", text.toStdString(), selection ? room_->SelectionCards() : std::vector<War3Map::Collab::ChatCard>{}});
    };
    const auto live = [session, online] { return session->Live() && online() >= 2; };
    const auto always = [] { return true; };
    // 存盘在后台进行；换成了新文件才算真的存过。
    const auto save = [this, probe, project] {
        probe->savedFrom = project->archiveSession_ ? project->archiveSession_->SourceSha256() : std::string{};
        SaveMapInPlace();
    };
    const auto saved = [probe, project] {
        return !project->savingMap_ && project->archiveSession_ && project->archiveSession_->SourceSha256() != probe->savedFrom;
    };
    // 乱点模式：时间到之前每次轮到就随手做一件事。弹出来的窗口关掉并记下来。
    const auto shaking = [this, probe] {
        auto& shake = *probe->shake;
        if (!shake.clock.isValid()) shake.clock.start();
        if (auto* dialog = QApplication::activeModalWidget()) {
            shake.dialogs << dialog->windowTitle();
            dialog->close();
            return false;
        }
        if (shake.acting) return false;
        const QScopedValueRollback acting(shake.acting, true);
        War3Map::QtApp::RoomShake::CloseEditors(*this);
        if (shake.clock.elapsed() > shake.seconds * 1000) return true;
        if (shake.Pick(3)) return false;
        QElapsedTimer took;
        took.start();
        const auto what = ShakeRoom(shake);
        ++shake.done[what];
        auto& slowest = shake.slowest[what];
        slowest = (std::max)(slowest, took.elapsed());
        return false;
    };
    auto& steps = probe->steps;
    const auto press = [](auto wanted) { // 在开着的询问框里点一下，返回它问的话
        auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        const auto text = box ? box->text() : QString{};
        if (box) for (auto* button : box->buttons()) if (wanted(*box, button)) { button->click(); break; }
        return text;
    };
    const auto asked = [] { return QApplication::activeModalWidget() != nullptr; };
    const auto finish = [this, probe, project, session, put] {
        // 两台最后的触发器内容要逐字节相同。
        QJsonObject result{{"role", probe->role}, {"steps", probe->record}, {"sequence", static_cast<double>(session->Sequence())}};
        if (project->triggerDocument_ && project->uiCatalog_) {
            const auto encoded = War3Map::Trigger::WtgWctCodec{}.Serialize(*project->triggerDocument_, *project->uiCatalog_);
            if (encoded.Succeeded()) {
                for (const auto& [name, bytes] : {std::pair{"wtg", &encoded.value->wtg}, std::pair{"wct", &encoded.value->wct}})
                    if (const auto sha = War3Map::Sha256(*bytes); sha.Succeeded()) result.insert(QLatin1String(name), QString::fromStdString(*sha.value));
            } else result.insert("encode_error", QString::fromStdString(encoded.diagnostics.empty() ? "unknown" : encoded.diagnostics.front().message));
            result.insert("triggers", static_cast<int>(project->triggerDocument_->triggers.size()));
        }
        result.insert("map", MapSummary(*project));
        result.insert("files", PendingFiles(*project));
        QJsonArray tasks;
        for (const auto& task : session->Tasks())
            tasks.append(QStringLiteral("%1 %2 %3").arg(QString::fromStdString(task.text)).arg(static_cast<int>(task.state)).arg(QString::fromStdString(task.ownerName)));
        result.insert("tasks", tasks);
        result.insert("saved", SavedMembers(*project));
        QStringList unsaved; // 存过盘以后还有哪一类没保存
        if (project->HasPendingTerrainCommit()) unsaved << "terrain stroke";
        if (project->editRevision_.IsDirty(War3Map::EditSaveTarget::Map)) unsaved << "revision";
        if (project->triggerDirty_) unsaved << "triggers";
        if (project->HasPendingAssetEdits()) unsaved << "files";
        if (project->mapEdits_ && project->mapEdits_->IsDirty()) unsaved << "map data";
        for (std::size_t type = 0; type < project->objectDirty_.size(); ++type) if (project->objectDirty_[type]) unsaved << QStringLiteral("objects %1").arg(type);
        result.insert("unsaved_changes", unsaved.join(", "));
        result.insert("held", static_cast<int>(session->HeldItems().size()));
        result.insert("way", QJsonObject{{"udp", session->OverPackets()}, {"relayed", session->Relayed()}, {"latency_ms", session->LatencyMs()}});
        put(probe->role + QStringLiteral("-result.json"), QJsonDocument(result).toJson());
    };

    if (QFile file(probe->directory.filePath("avoid.txt")); file.open(QIODevice::ReadOnly)) // 两台电脑的外网试验：不走虚拟局域网
        War3Map::Collab::PacketPort::avoidForTest = file.readAll().trimmed().toStdString();
    if (QFile file(probe->directory.filePath("shake.txt")); file.open(QIODevice::ReadOnly)) {
        const auto words = QString::fromUtf8(file.readAll()).simplified().split(QLatin1Char(' '));
        probe->shake = std::make_unique<War3Map::QtApp::RoomShake>(*project, words.value(1).toUInt() * 2 + (host ? 0 : 1));
        probe->shake->seconds = words.value(0).toInt();
        room_->RegisterTools(probe->shake->tools);
        triggersModule_->SetConfirmHandler([](const QString&, const QString&, const QStringList&) { return true; });
    }
    if (solo) {
        steps.push_back({"entities", [this] { return !project_->sourceArchivePath_.empty() && project_->triggerDocument_; }, [this] { ActivateModule("entities"); }, 60000, 1500});
        steps.push_back({"map", always, [this] { EditMap(*project_, true); }, 60000, 1500});
        steps.push_back({"undo", always, [this] { project_->mapDataUndoStack_->undo(); }, 60000, 1500});
        steps.push_back({"ground", always, [this] { EditGround(*project_, true); }, 60000, 1500});
        steps.push_back({"save", always, save, 60000, 1500});
        steps.push_back({"saved", saved, [shot, finish] { shot("end"); finish(); }, 240000});
    } else if (host) {
        steps.push_back({"sample-content", [this] { return !project_->sourceArchivePath_.empty() && project_->triggerDocument_; }, [this, sample] {
            if (!sample(3)) AddSampleTriggers(*project_);
        }, 60000, 300});
        steps.push_back({"open-room", [sample] { return sample(3) != nullptr; }, [this, probe, session] {
            room_->SetProfile(tr("小林"), {});
            if (QFile relay(probe->directory.filePath("relay.txt")); relay.open(QIODevice::ReadOnly)) room_->SetServer(QString::fromUtf8(relay.readAll()).trimmed());
            room_->ShowPanel();
            const auto status = session->StartHost(47811);
            if (!status.Succeeded()) probe->record.append(QJsonObject{{"start_error", QString::fromStdString(status.diagnostics.front().message)}});
        }, 15000, 500});
        steps.push_back({"write-invite", [session, has] { return session->Live() && (!has("relay.txt") || session->Relay() == RoomSession::RelayState::Ready); }, [session, put, shot] { shot("1-room"); put("invite.txt", session->InviteText().toUtf8()); }, 120000, 300});
        steps.push_back({"accept", [session] { return !session->Requests().empty(); }, [session, probe, shot] {
            shot("2-request");
            session->Decide(session->Requests().front().connection, true);
            probe->letIn = probe->directory.exists("more.txt"); // 演练途中还会有别人进来，例如旧版本的编辑器
        }, 180000, 300});
        steps.push_back({"select", live, [select] { select(1); }, 240000, 500});
    } else {
        steps.push_back({"join", [has] { return has("invite.txt"); }, [this, probe, session] {
            room_->SetProfile(tr("阿宁"), {});
            room_->ShowPanel();
            QFile file(probe->directory.filePath("invite.txt"));
            if (!file.open(QIODevice::ReadOnly)) return;
            auto invite = War3Map::Collab::RoomInvite::FromText(QString::fromUtf8(file.readAll()).toStdString());
            if (invite && QFile::exists(probe->directory.filePath("relay.txt"))) invite->addresses.clear(); // 只留中转这一条路
            if (invite) session->StartGuest(*invite, {});
        }, 180000});
        steps.push_back({"waiting", [session, live] { return session->CurrentPhase() == Phase::Waiting || live(); }, [shot] { shot("1-waiting"); }, 60000, 200}); // 房主一直让人进来时，一眨眼就过去了
        steps.push_back({"joined", live, [select] { select(0); }, 240000, 500});
    }
    if (has("world.txt")) { // 两边都开着世界页（要在有显卡的桌面上跑）：各改一轮，存下对方改完以后渲染器真正画完的那一帧
        const auto mine = probe->role, others = host ? QStringLiteral("guest") : QStringLiteral("host");
        const auto drawn = [this] {
            auto* view = worldModule_->Viewport();
            const auto* player = view && view->RendererReady() && view->VertexCount() ? worldModule_->AnimationPlayer() : nullptr;
            return player && (player->Ready() || worldModule_->TerrainOnlySceneReady());
        };
        const auto picture = [this, probe](const QString& name) {
            auto* view = worldModule_->Viewport();
            auto frame = view->CaptureCompletedFrame(view->DocumentRevision(), War3Map::Render::kMaximumFrameCaptureBytes);
            QString problem = frame.Succeeded() ? QString{} : QString::fromStdString(frame.diagnostics.front().message);
            if (frame.Succeeded()) {
                War3Map::Modules::WorldScreenshotEncoder encoder;
                const auto encoded = encoder.Submit(War3Map::Modules::MakeWorldScreenshotEncodeInput(std::move(*frame.value))) ? encoder.Finish() : std::nullopt;
                QFile file(probe->directory.filePath(probe->role + QLatin1Char('-') + name + QStringLiteral(".png")));
                if (!encoded || !encoded->Succeeded() || !file.open(QIODevice::WriteOnly) || file.write(encoded->png) != encoded->png.size()) problem = QStringLiteral("not written");
            }
            if (!problem.isEmpty()) probe->record.append(QJsonObject{{"picture", name}, {"problem", problem}});
        };
        const auto change = [this, host] { EditMap(*project_, host); EditGround(*project_, host); };
        steps.push_back({"world", always, [this] { ActivateModule("world"); }, 60000, 1000});
        steps.push_back({"world-drawn", drawn, [this, put, mine] {
            auto camera = worldModule_->Viewport()->SaveCamera();
            camera["x"] = 0; camera["y"] = 0; camera["distance"] = 7000;
            (void)worldModule_->Viewport()->RestoreCamera(camera);
            put(mine + QStringLiteral("-drawn"), "1");
        }, 180000, 3000});
        steps.push_back({"world-before", [has, others] { return has(others + QStringLiteral("-drawn")); }, [picture] { picture("world-1-before"); }, 180000, 3000});
        if (host) steps.push_back({"world-change", always, [change, put] { change(); put("host-changed", "1"); }, 60000, 2000});
        steps.push_back({"world-other", [session, has, others] { return session->Settled() && has(others + QStringLiteral("-changed")); }, [picture] { picture("world-2-other"); }, 60000, 5000});
        if (!host) steps.push_back({"world-change", always, [change, put] { change(); put("guest-changed", "1"); }, 60000, 500});
        steps.push_back({"world-end", [session, has] { return session->Settled() && has("guest-changed"); }, [this, picture, shot, finish] {
            picture("world-3-end");
            shot("world");
            finish();
        }, 60000, 6000});
        if (host) steps.push_back({"leave", [has] { return has("guest-result.json"); }, [session] { session->Leave(); }});
    } else if (QFile hosts(probe->directory.filePath("hosts.txt")); hosts.open(QIODevice::ReadOnly)) {
        // 换房主。crash：房主的程序直接没了，来宾按“由我接着开房间”；否则房主从成员菜单里让位，接手的人关窗口时再交回来。
        const bool crash = hosts.readAll().trimmed() == "crash";
        const auto hosting = [session] { return session->Live() && session->CurrentRole() == RoomSession::Role::Host; };
        const auto takeOver = [this] { return room_->Panel().findChild<QPushButton*>(QStringLiteral("roomTakeOver")); };
        if (crash && host) {
            steps.push_back({"last-edit", [has] { return has("guest-in"); }, [rename, sample] { rename(sample(1), QStringLiteral("断开前改名 E")); }});
            steps.push_back({"crash", [has] { return has("guest-heard"); }, [finish] { finish(); std::_Exit(0); }});
        } else if (crash) {
            steps.push_back({"in", [session] { return session->Settled(); }, [put] { put("guest-in", "1"); }});
            steps.push_back({"heard", [named, session] { return named(QStringLiteral("断开前改名 E")) && session->Settled(); }, [put] { put("guest-heard", "1"); }});
            steps.push_back({"alone", [session] { return session->CurrentPhase() == Phase::Lost; }, [rename, sample, shot] { shot("2-alone"); rename(sample(2), QStringLiteral("断开后改名 F")); }, 60000, 500});
            steps.push_back({"offered", [takeOver] { return takeOver() && takeOver()->isVisible(); }, [shot, takeOver] { shot("3-offered"); takeOver()->click(); }, 60000, 500});
            steps.push_back({"host-now", hosting, [shot, save] { shot("4-host-now"); save(); }, 30000, 1500});
            steps.push_back({"saved", saved, [finish] { finish(); }, 120000, 1000});
        } else if (host) {
            steps.push_back({"give", [session, has] { return session->Settled() && has("guest-in"); }, [this, probe] {
                QTimer::singleShot(400, this, [probe] {
                    auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
                    if (!menu) return;
                    menu->grab().save(probe->directory.filePath("host-2-menu.png"));
                    for (auto* action : menu->actions()) if (action->text() == War3Map::QtCollab::RoomPanel::tr("让他当房主")) { menu->close(); action->trigger(); return; }
                    menu->close();
                });
                if (auto* more = room_->Panel().findChild<QToolButton*>(QStringLiteral("roomMemberMore"))) more->click();
            }});
            steps.push_back({"guest-now", [session, hosting] { return session->Live() && !hosting(); }, [rename, sample, shot] { shot("3-guest-now"); rename(sample(1), QStringLiteral("让位后改名 E")); }, 30000, 800});
            steps.push_back({"heard", [named, session] { return named(QStringLiteral("接手后改名 F")) && session->Settled(); }, [put] { put("host-heard", "1"); }});
            steps.push_back({"back", hosting, [shot, save] { shot("4-back"); save(); }, 60000, 1500});
            steps.push_back({"saved", saved, [finish, session] { finish(); session->Leave(); }, 120000, 1000});
        } else {
            steps.push_back({"in", [session] { return session->Settled(); }, [put] { put("guest-in", "1"); }});
            steps.push_back({"host-now", hosting, [shot, rename, sample] { shot("2-host-now"); rename(sample(2), QStringLiteral("接手后改名 F")); }, 60000, 1200});
            steps.push_back({"heard", [named, session, has] { return named(QStringLiteral("让位后改名 E")) && session->Settled() && has("host-heard"); }, [this, finish] {
                finish();
                QTimer::singleShot(0, this, [this] { close(); });
            }, 60000, 500});
            steps.push_back({"asked-room", asked, [probe, press] {
                QApplication::activeModalWidget()->grab().save(probe->directory.filePath("guest-3-asked.png"));
                press([](const QMessageBox& box, QAbstractButton* button) { return box.buttonRole(button) == QMessageBox::AcceptRole; });
            }, 60000, 300});
            steps.push_back({"asked-save", asked, [press] { press([](const QMessageBox& box, QAbstractButton* button) { return box.buttonRole(button) == QMessageBox::DestructiveRole; }); }, 60000, 300});
            steps.push_back({"closed", [this, session] { return !session->Active() && !isVisible(); }, [] {}});
        }
    } else if (QFile plan(probe->directory.filePath("match.txt")); plan.open(QIODevice::ReadOnly)) {
        // 房间里一起测试，内容是“谁发起（host 或 guest） 打多少秒”：两台各开自己的魔兽（要在有显卡的桌面上跑），打的时候照样改地图，最后由发起的人结束。
        using Stage = War3Map::Collab::RoomMatch::Stage;
        using Kind = War3Map::Match::GameHost::News::Kind;
        const auto words = QString::fromUtf8(plan.readAll()).simplified().split(QLatin1Char(' '));
        const auto milliseconds = words.value(1).toInt() * 1000;
        const auto others = host ? QStringLiteral("guest") : QStringLiteral("host");
        auto* matches = &session->Matches();
        const auto click = [this](const char* name) { if (auto* button = room_->Panel().findChild<QAbstractButton*>(QLatin1String(name)); button && button->isVisible()) button->click(); };
        const auto picture = [probe](const QString& name, const char* object) {
            for (auto* window : QApplication::topLevelWidgets())
                if (window->isVisible() && window->objectName() == QLatin1String(object)) window->grab().save(probe->directory.filePath(probe->role + QLatin1Char('-') + name + QStringLiteral(".png")));
        };
        const auto playing = std::make_shared<QElapsedTimer>();
        if (words.value(0) == probe->role) {
            steps.push_back({"match-ask", [session, matches] { return session->Settled() && !matches->Invitable().empty(); }, [this, shot, click] {
                shot("m1-room");
                QTimer::singleShot(0, this, [click] { click("roomTest"); });
            }, 60000, 1000});
            steps.push_back({"match-seats", asked, [picture] {
                picture("m2-seats", "matchTestDialog");
                if (auto* start = QApplication::activeModalWidget()->findChild<QPushButton*>(QStringLiteral("primaryButton"))) start->click();
            }, 60000, 500});
            // 来宾图里的触发器是房主写的，在自己电脑上运行以前要问一句。
            if (!host) steps.push_back({"match-code", asked, [press] { press([](const QMessageBox& box, QAbstractButton* button) { return box.buttonRole(button) == QMessageBox::AcceptRole; }); }, 60000, 500});
        } else {
            steps.push_back({"match-asked", [matches] { return matches->Asked(); }, [shot, click] { shot("m2-asked"); click("roomMatchAgree"); }, 240000, 1000});
        }
        steps.push_back({"match-playing", [matches, playing] {
            if (std::ranges::find(matches->Rows(), Kind::Playing, &War3Map::Match::GameHost::News::kind) == matches->Rows().end()) return false;
            if (!playing->isValid()) playing->start();
            return true;
        }, [this, host] { EditMap(*project_, host); EditGround(*project_, host); }, 300000, 2000});
        steps.push_back({"match-played", [playing, milliseconds] { return playing->elapsed() >= milliseconds; }, [shot, picture, put, probe] {
            shot("m3-playing");
            picture("m3-window", "matchTestWindow");
            put(probe->role + QStringLiteral("-played"), "1");
        }, milliseconds + 60000});
        if (words.value(0) == probe->role) steps.push_back({"match-stop", [has, others] { return has(others + QStringLiteral("-played")); }, [click] { click("roomMatchStop"); }, 60000, 500});
        steps.push_back({"match-over", [this, matches, session] { return matches->Current().stage == Stage::Over && RunningMapTest(false, false).isEmpty() && session->Settled(); }, [matches, probe, shot, picture, finish] {
            const auto tally = matches->Count();
            QJsonArray news;
            for (const auto& row : matches->Rows())
                news.append(QStringLiteral("%1/%2/%3@%4").arg(static_cast<int>(row.kind)).arg(static_cast<qint64>(static_cast<std::ptrdiff_t>(row.player))).arg(row.reason).arg(row.at));
            probe->record.append(QJsonObject{{"match", QJsonObject{{"steps", static_cast<double>(tally.steps)}, {"compared", static_cast<double>(tally.compared)},
                {"apart", static_cast<double>(tally.apart)}, {"news", news}, {"ending", static_cast<int>(matches->Current().ending)}, {"note", QString::fromStdString(matches->Current().note)}}}});
            shot("m4-over");
            picture("m4-window", "matchTestWindow");
            finish();
        }, 120000, 2000});
        if (host) steps.push_back({"leave", [has] { return has("guest-result.json"); }, [session] { session->Leave(); }});
    } else if (probe->shake) { // 乱点结束后等两边都没有要发要收的，再比较
        const auto own = probe->role + QStringLiteral("-shaken"), others = (host ? QStringLiteral("guest") : QStringLiteral("host")) + QStringLiteral("-shaken");
        steps.push_back({"shake", shaking, [probe, put, own] {
            QJsonObject done, slowest;
            for (const auto& [what, count] : probe->shake->done) done.insert(what, count);
            for (const auto& [what, ms] : probe->shake->slowest) if (ms >= 100) slowest.insert(what, ms);
            probe->record.append(QJsonObject{{"done", done}, {"slow_ms", slowest}, {"dialogs", QJsonArray::fromStringList(probe->shake->dialogs)},
                {"problems", QJsonArray::fromStringList(probe->shake->problems)}});
            put(own, "1");
        }, probe->shake->seconds * 1000 + 60000});
        // 最后一次改名撞上已有的名字时，按回车编辑框还留着等人改，别人的改动也就一直等着：按几次不行就取消。
        steps.push_back({"calm", [this, session, has, others, tries = 0]() mutable {
            War3Map::QtApp::RoomShake::CloseEditors(*this, ++tries > 20 ? Qt::Key_Escape : Qt::Key_Return);
            return session->Settled() && has(others);
        }, [shot] { shot("shaken"); }, 60000, 5000});
        steps.push_back({"compare", [session] { return session->Settled(); }, [finish] { finish(); }, 60000, 500});
        if (host) steps.push_back({"leave", [has] { return has("guest-result.json"); }, [session] { session->Leave(); }});
    } else if (host) {
        steps.push_back({"see-other", [other, statement] { const auto* at = other(); return at && at->at.kind == "statement" && at->at.id == std::to_string(statement(2)); }, [shot] { shot("3-presence"); }, 60000, 500});
        steps.push_back({"edit", always, [this, rename, sample, say] {
            triggersModule_->SetSelectedEcaEnabled(false);
            rename(sample(1), QStringLiteral("联机改名 A"));
            say(tr("这条先停用了，你看下"), true);
        }});
        steps.push_back({"other-edited", [named] { return named(QStringLiteral("联机改名 B")); }, [shot, put] { shot("4-edited"); put("host-ready", "1"); }, 60000, 500});
        steps.push_back({"clash", [has] { return has("guest-ready"); }, [rename, sample] { rename(sample(3), QStringLiteral("撞名 A")); }});
        steps.push_back({"clash-settled", [session, has] { return session->Settled() && has("guest-clashed"); }, [shot, put] { shot("5-clash"); put("host-clashed", "1"); }, 60000, 800});
        steps.push_back({"undo", [has] { return has("guest-undone"); }, [this] { project_->triggerUndoStack_->undo(); }});
        steps.push_back({"map", [session] { return session->Settled(); }, [this, session, put, sample] {
            using War3Map::Collab::EditTaskMessage;
            const auto* trigger = sample(1);
            session->EditTask({EditTaskMessage::Action::Add, false, 0, tr("第二波的出怪点往北挪一点").toStdString(),
                trigger ? std::vector{room_->CardFor({"triggers", "trigger", {}, std::to_string(trigger->id)})} : std::vector<War3Map::Collab::ChatCard>{}});
            session->EditTask({EditTaskMessage::Action::Add, false, 0, tr("给开局加一段说明").toStdString(), {}});
            EditMap(*project_, true);
            ImportSample(*project_, true);
            put("host-map", "1");
        }, 60000, 500});
        steps.push_back({"map-settled", [session, has] { return session->Settled() && has("guest-map"); }, [this] {
            ActivateModule("entities");
            room_->ShowTasks();
        }, 60000, 1500});
        steps.push_back({"map-undo", always, [this, shot, put] {
            shot("6-map");
            project_->MapDataUndoStacks()[0]->undo(); // 撤销自己新建的镜头，别人的留着
            put("host-map-undone", "1");
        }, 60000, 1500});
        steps.push_back({"ground", [has] { return has("guest-ground"); }, [this, put] { EditGround(*project_, true); put("host-ground", "1"); }});
        // 从改动记录里把对方最后一笔退回去。
        steps.push_back({"revert", [session] { return session->Settled(); }, [this, session, probe] {
            room_->Panel().ShowEdits();
            const auto& edits = session->Edits();
            const auto last = std::find_if(edits.rbegin(), edits.rend(), [&](const auto& edit) { return edit.member != session->Self(); });
            if (last != edits.rend()) room_->Panel().RevertRequested(last->sequence);
            probe->record.append(QJsonObject{{"edits", static_cast<int>(edits.size())}});
        }, 60000, 1500});
        steps.push_back({"save", [session] { return session->Settled(); }, [shot, save, put] { shot("6-edits"); put("host-reverted", "1"); save(); }, 60000, 1500});
        steps.push_back({"saved", saved, [put] { put("host-saved", "1"); }, 120000});
        steps.push_back({"finish", [this, session, has] { return !project_->savingMap_ && session->Settled() && has("host-saved") && has("guest-finish"); }, [shot, finish] { shot("7-end"); finish(); }, 240000, 1500});
        // 收尾时对方还在改。先是刚收到、还没写进地图就关窗口：要写进来，并问要不要保存。
        const auto ending = std::make_shared<QJsonObject>();
        steps.push_back({"close-window", [session, has] { return has("guest-result.json") && !session->Settled(); }, [this] { QTimer::singleShot(0, this, [this] { close(); }); }, 60000, 0}); // 收到到写入只隔几十毫秒
        steps.push_back({"close-window-asked", asked, [ending, press] { ending->insert("window_room", press([](const QMessageBox& box, QAbstractButton* button) { return box.buttonRole(button) == QMessageBox::DestructiveRole; })); }, 60000, 300});
        steps.push_back({"close-window-save", asked, [ending, named, press] {
            const bool written = named(QStringLiteral("临走改名 C"));
            ending->insert("close_window", QJsonObject{{"written", written}, {"asked", press([](const QMessageBox& box, QAbstractButton* button) { return box.buttonRole(button) == QMessageBox::RejectRole; })}});
        }, 60000, 300});
        // 然后关房间：确认的框开着时对方又改一处，点“关闭”以后地图里要有。
        steps.push_back({"close-room", [session, asked] { return session->Settled() && !asked(); }, [this] {
            if (auto* leave = room_->Panel().findChild<QToolButton*>(QStringLiteral("roomLeave"))) QTimer::singleShot(0, leave, &QToolButton::click);
        }, 60000, 500});
        steps.push_back({"close-room-asked", asked, [put] { put("host-asked", "1"); }, 60000, 300});
        steps.push_back({"close-room-now", [has] { return has("guest-last"); }, [ending, named, press] {
            const bool early = named(QStringLiteral("最后改名 D"));
            ending->insert("close_room", QJsonObject{{"written_while_asking", early}, {"asked", press([](const QMessageBox& box, QAbstractButton* button) { return box.buttonRole(button) == QMessageBox::DestructiveRole; })}});
        }, 60000, 300});
        steps.push_back({"left", [session] { return !session->Active(); }, [shot, ending, named, put] {
            ending->insert("written_after_closing", named(QStringLiteral("最后改名 D")));
            put("host-ending.json", QJsonDocument(*ending).toJson());
            shot("8-left");
        }, 60000, 300});
    } else {
        steps.push_back({"see-other", [other, statement] { const auto* at = other(); return at && at->at.kind == "statement" && at->at.id == std::to_string(statement(1)); }, [select] { select(2); }, 60000, 300});
        steps.push_back({"other-edited", [named, session] { return named(QStringLiteral("联机改名 A")) && !session->Chat().empty(); }, [shot, rename, sample, say, select] {
            shot("2-edited");
            rename(sample(2), QStringLiteral("联机改名 B"));
            select(2);
            say(tr("收到，我改旁边这个"), true);
        }, 60000, 800});
        steps.push_back({"clash", [has] { return has("host-ready"); }, [rename, sample, put] { put("guest-ready", "1"); rename(sample(3), QStringLiteral("撞名 B")); }});
        steps.push_back({"clash-settled", [session] { return session->Settled(); }, [shot, put] { shot("3-clash"); put("guest-clashed", "1"); }, 60000, 1500});
        steps.push_back({"undo", [has] { return has("host-clashed"); }, [this, put] { project_->triggerUndoStack_->undo(); put("guest-undone", "1"); }});
        steps.push_back({"map", [has, session] { return has("host-map") && session->Tasks().size() == 2; }, [this, session, put] {
            using War3Map::Collab::EditTaskMessage;
            session->EditTask({EditTaskMessage::Action::Take, true, session->Tasks().front().id, {}, {}});
            EditMap(*project_, false);
            ImportSample(*project_, false);
            for (const auto& [id, member] : session->Members()) if (id != session->Self()) room_->Panel().FollowRequested(id, false);
            QByteArray picture; // 发一张自己的画面
            QBuffer buffer(&picture);
            buffer.open(QIODevice::WriteOnly);
            grab().toImage().scaled(800, 800, Qt::KeepAspectRatio, Qt::SmoothTransformation).save(&buffer, "JPG", 80);
            session->Say({false, "all", tr("我这边现在是这样").toStdString(), {}, picture.toStdString()});
            put("guest-map", "1");
        }});
        // 跟着对方走：对方换到物体管理，这边也过来。
        steps.push_back({"map-settled", [this, session, has] { return session->Settled() && has("host-map-undone") && CurrentModule() == "entities"; }, [shot] { shot("4-follow"); }, 60000, 1500});
        steps.push_back({"ground", [session] { return session->Settled(); }, [this, put] { EditGround(*project_, false); put("guest-ground", "1"); }});
        steps.push_back({"save", [session, has] { return session->Settled() && has("host-reverted"); }, save, 60000, 2000});
        steps.push_back({"saved", saved, [put] { put("guest-saved", "1"); }, 120000});
        steps.push_back({"finish", [this, session, has] { return !project_->savingMap_ && session->Settled() && has("guest-saved") && has("host-saved"); },
            [shot, put, finish] { put("guest-finish", "1"); shot("4-end"); finish(); }, 240000, 2500});
        steps.push_back({"late-change", [has] { return has("host-result.json"); }, [rename, sample] { rename(sample(1), QStringLiteral("临走改名 C")); }, 60000, 1000});
        steps.push_back({"last-change", [has] { return has("host-asked"); }, [rename, sample] { rename(sample(1), QStringLiteral("最后改名 D")); }, 60000, 300});
        steps.push_back({"last-taken", [session] { return session->Settled(); }, [put] { put("guest-last", "1"); }, 60000, 500});
        steps.push_back({"closed", [session] { return !session->Active(); }, [shot] { shot("5-closed"); }, 60000, 300});
    }

    auto* timer = new QTimer(this);
    timer->setInterval(20);
    connect(timer, &QTimer::timeout, this, [this, probe, timer, session, finish] {
        probe->slowest = (std::max)(probe->slowest, probe->beat.restart());
        if (probe->letIn && !session->Requests().empty()) session->Decide(session->Requests().front().connection, true);
        const auto end = [&](bool passed) {
            timer->stop();
            if (!passed) { grab().save(probe->directory.filePath(probe->role + QStringLiteral("-failed.png"))); finish(); }
            QCoreApplication::exit(passed ? 0 : 4);
        };
        if (probe->index >= probe->steps.size()) { end(true); return; }
        auto& step = probe->steps[probe->index];
        probe->watch->Beat(step.name);
        if (!step.ready()) {
            probe->settling = false;
            if (probe->step.elapsed() < step.timeoutMs) return;
            // 开着的窗口不在主窗口的截图里：记下是哪个，别人的修改可能正是在等它。
            const auto open = [](const QWidget* widget) {
                if (!widget) return QString{};
                const auto* box = qobject_cast<const QMessageBox*>(widget);
                return QStringLiteral("%1 %2 %3").arg(QLatin1String(widget->metaObject()->className()), widget->windowTitle(), box ? box->text() : QString{});
            };
            probe->record.append(QJsonObject{{"step", step.name}, {"timed_out", true}, {"phase", static_cast<int>(session->CurrentPhase())}, {"waiting_for", session->WaitingFor()},
                {"modal", open(QApplication::activeModalWidget())}, {"popup", open(QApplication::activePopupWidget())}});
            end(false);
            return;
        }
        if (!std::exchange(probe->settling, true)) probe->settle.start();
        if (probe->settle.elapsed() < step.settleMs) return;
        const auto waited = probe->step.elapsed();
        QElapsedTimer acting;
        acting.start();
        // 动作里可能打开地图而转入自己的事件循环：先把序号推过去。
        ++probe->index;
        probe->settling = false;
        step.act();
        probe->record.append(QJsonObject{{"step", step.name}, {"waited_ms", waited}, {"act_ms", acting.elapsed()}, {"longest_stall_ms", std::exchange(probe->slowest, 0)}, {"at_ms", probe->clock.elapsed()}});
        probe->beat.restart();
        probe->step.restart();
    });
    timer->start();
    return true;
}
