// 联机探针的乱点模式：两台编辑器同时经真的各页面随手改，查崩溃、卡住和最后内容不一致。
// 共用目录里有 shake.txt（内容是“秒数 随机种子”）时，--probe-room 用它代替固定的脚本。
#include "RoomProbeShake.h"

#include "Commands/MapDataCommands.h"
#include "EditorProject.h"
#include "MainWindow.h"
#include "RoomController.h"
#include "RoomPanel.h"
#include "TriggerDirectoryItem.h"
#include "TriggerModule.h"

#include "War3MapCore/MapData/PlacementEditing.h"
#include "War3MapCore/MapData/TerrainEditing.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLineEdit>
#include <QUndoStack>

#include <cmath>
#include <span>

namespace War3Map::QtApp {
namespace {
constexpr const char* kPages[]{"triggers", "objects", "variables", "entities", "sounds", "assets", "map-settings", "triggers"};
// 名字来自一个小池子，两边常常撞上。
QString SomeName(RoomShake& shake) {
    static const QStringList names{QStringLiteral("开局"), QStringLiteral("刷怪 1"), QStringLiteral("刷怪 2"), QStringLiteral("Boss 来了"), QStringLiteral("结算"), QStringLiteral("音乐"),
        QStringLiteral("天气 A"), QStringLiteral("天气 B"), QStringLiteral("商店"), QStringLiteral("复活")};
    return names[shake.Pick(static_cast<int>(names.size()))] + (shake.Pick(3) ? QString() : QStringLiteral(" %1").arg(shake.Pick(40)));
}
template <class File, class Change>
void EditMapFile(QtProject::EditorProject& project, const std::optional<File>& file, Status (MapData::MapDataEditSession::*write)(const File&), const QString& label, Change change) {
    auto next = file ? *file : File{};
    change(next);
    const auto revision = project.mapEdits_->Revision();
    if ((project.mapEdits_.get()->*write)(next).Succeeded() && project.mapEdits_->Revision() != revision) QtProject::PushMapDataEdit(project, label, "probe");
}
void EditMap(QtProject::EditorProject& project, RoomShake& shake) {
    using namespace MapData;
    if (!project.mapEdits_) return;
    const auto map = project.mapEdits_->SharedSnapshot();
    const auto near0 = [&] { return static_cast<float>(shake.Pick(40) * 64 - 1280); };
    switch (shake.Pick(6)) {
    case 0: case 1:
        if (map->Units() && !map->Units()->units.empty()) EditMapFile(project, map->Units(), &MapDataEditSession::EditUnits, QStringLiteral("移动单位"), [&](auto& units) {
            auto& unit = units.units[static_cast<std::size_t>(shake.Pick(static_cast<int>((std::min<std::size_t>)(units.units.size(), 200))))];
            if (unit.rawcode != "sloc") { unit.position[0] = near0(); unit.position[1] = near0(); }
        });
        return;
    case 2: case 3: EditMapFile(project, map->Regions(), &MapDataEditSession::EditRegions, QStringLiteral("改区域"), [&](auto& regions) {
            if (!regions.entries.empty() && shake.Pick(3) == 0) { regions.entries.erase(regions.entries.begin() + shake.Pick(static_cast<int>(regions.entries.size()))); return; }
            const auto number = NextRegionNumber(*map);
            RegionRecord region{};
            region.left = near0(); region.right = region.left + 256; region.bottom = near0(); region.top = region.bottom + 192;
            region.name = (QStringLiteral("Area ") + QString::number(shake.Pick(12))).toStdString();
            region.creationNumber = number.value_or(0);
            region.colorBgra = {255, 128, 128, 255};
            regions.entries.push_back(region);
        });
        return;
    case 4: EditMapFile(project, map->Cameras(), &MapDataEditSession::EditCameras, QStringLiteral("改镜头"), [&](auto& cameras) {
            if (!cameras.entries.empty() && shake.Pick(3) == 0) { cameras.entries.erase(cameras.entries.begin() + shake.Pick(static_cast<int>(cameras.entries.size()))); return; }
            CameraRecord camera{};
            camera.targetX = near0(); camera.targetY = near0(); camera.targetDistance = 1650; camera.angleOfAttack = 304; camera.fieldOfView = 70; camera.farClippingPlane = 5000;
            camera.name = (QStringLiteral("View ") + QString::number(shake.Pick(12))).toStdString();
            cameras.entries.push_back(camera);
        });
        return;
    default:
        if (map->Settings()) {
            auto settings = *map->Settings();
            (shake.Pick(2) ? settings.author : settings.recommendedPlayers) = SomeName(shake).toStdString();
            if (project.mapEdits_->EditSettings(settings).Succeeded()) QtProject::PushMapDataEdit(project, QStringLiteral("改地图设置"), "probe");
        }
    }
}
void EditGround(QtProject::EditorProject& project, RoomShake& shake) {
    using namespace MapData;
    if (!project.mapEdits_ || !project.mapEdits_->Terrain()) return;
    const auto header = project.mapEdits_->Terrain()->header;
    static constexpr TerrainBrushKind kinds[]{TerrainBrushKind::Raise, TerrainBrushKind::Lower, TerrainBrushKind::Texture, TerrainBrushKind::Blight, TerrainBrushKind::CliffLevel,
        TerrainBrushKind::Noise, TerrainBrushKind::PathingRestriction};
    TerrainBrush brush;
    brush.kind = kinds[shake.Pick(7)];
    brush.radius = 1 + shake.Pick(4);
    brush.strength = 32.0f * static_cast<float>(1 + shake.Pick(4));
    if (brush.kind == TerrainBrushKind::CliffLevel) brush.levelDelta = shake.Pick(3) - 1;
    brush.groundTexture = header.groundTilesets[static_cast<std::size_t>(shake.Pick(static_cast<int>(header.groundTilesets.size())))];
    const TerrainStrokePoint at{header.offset[0] + 128.0 * (8 + shake.Pick(static_cast<int>(header.width) - 16)), header.offset[1] + 128.0 * (8 + shake.Pick(static_cast<int>(header.height) - 16))};
    const auto revision = project.mapEdits_->Revision();
    if (project.mapEdits_->EditTerrain(brush, std::span(&at, 1)).Succeeded() && project.mapEdits_->Revision() != revision) QtProject::PushMapDataEdit(project, QStringLiteral("刷地形"), "probe");
}
void ImportFile(QtProject::EditorProject& project, RoomShake& shake) {
    std::vector<std::byte> bytes(static_cast<std::size_t>(100 + shake.Pick(4000)), static_cast<std::byte>(shake.Pick(256)));
    const auto name = shake.Pick(6);
    std::vector<QtProject::EditorProject::ImportPayload> payloads{{(name ? QStringLiteral("war3mapImported\\shake-%1.blp") : QStringLiteral("war3mapImported\\乱点%1.blp")).arg(name),
        std::make_shared<const std::vector<std::byte>>(std::move(bytes))}};
    (void)project.AddImportPayloads(payloads, true, QStringLiteral("导入文件"));
}
} // namespace

// 就地改名的输入框开着时，别人的修改不会写进来；真的作者会按回车。
void RoomShake::CloseEditors(QWidget& window, Qt::Key key) {
    for (auto* view : window.findChildren<QAbstractItemView*>())
        for (auto* editor : view->viewport()->findChildren<QLineEdit*>(Qt::FindDirectChildrenOnly)) {
            QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier);
            QApplication::sendEvent(editor, &press);
        }
}

QString RoomShake::Objects(QtProject::EditorProject& project) {
    static const std::pair<const char*, const char*> bases[]{{"unit", "hfoo"}, {"unit", "Hpal"}, {"item", "ratf"}, {"ability", "AHhb"}, {"upgrade", "Rhme"}};
    const auto [kind, base] = bases[Pick(5)];
    const auto token = tools.Invoke("editor_state", {}).value("binding_token");
    if (made.isEmpty() || Pick(3) == 0) {
        const auto created = tools.Invoke("objects_create", {{"binding_token", token}, {"kind", kind}, {"base_id", base}, {"name", SomeName(*this)}, {"new_id", NewCode(base)}});
        if (created.value("ok").toBool()) made << QStringLiteral("%1 %2").arg(QLatin1String(kind), created.value("id").toString(lastCode));
        return QStringLiteral("create object");
    }
    if (Pick(5) == 0) {
        for (auto* stack : project.objectUndoStacks_) if (stack && stack->canUndo()) { if (Pick(2) || !stack->canRedo()) stack->undo(); else stack->redo(); break; }
        return QStringLiteral("undo objects");
    }
    const auto row = made[Pick(static_cast<int>(made.size()))].split(QLatin1Char(' '));
    (void)tools.Invoke("objects_set_fields", {{"binding_token", token}, {"kind", row[0]}, {"id", row[1]},
        {"changes", QJsonArray{QJsonObject{{"field", row[0] == QLatin1String("unit") ? "unam" : row[0] == QLatin1String("item") ? "unam" : row[0] == QLatin1String("ability") ? "anam" : "gnam"},
            {"value", SomeName(*this)}}}}});
    return QStringLiteral("edit object");
}

QString RoomShake::Assist() {
    const auto status = tools.Invoke("room_status", {});
    if (!status.value("ok").toBool()) problems << QStringLiteral("room_status: ") + QString::fromUtf8(QJsonDocument(status).toJson(QJsonDocument::Compact)).left(300);
    const auto tasks = status.value("tasks").toArray();
    const auto call = [&](const char* tool, const QJsonObject& arguments) {
        const auto result = tools.Invoke(QLatin1String(tool), arguments);
        const auto code = result.value("diagnostics").toArray().at(0).toObject().value("code").toString(); // 刚被别人领走或删掉的不算错
        if (!result.value("ok").toBool() && code != QLatin1String("ROOM_TASK_TAKEN") && code != QLatin1String("ROOM_TASK_ID"))
            problems << QLatin1String(tool) + QStringLiteral(": ") + QString::fromUtf8(QJsonDocument(result).toJson(QJsonDocument::Compact)).left(300);
    };
    QJsonArray targets;
    for (const auto& member : status.value("members").toArray()) {
        auto at = member.toObject().value("looking_at").toObject();
        for (const auto* extra : {"name", "trigger_name"}) at.remove(extra);
        if (at.contains("id") && at.value("page") != QLatin1String("entities")) { targets.append(at); break; }
    }
    switch (Pick(4)) {
    case 0: call("room_say", {{"text", QStringLiteral("我来改 ") + SomeName(*this)}, {"channel", Pick(2) ? "ai" : "triggers"}}); break;
    case 1: call("room_report", {{"activity", Pick(3) ? QStringLiteral("整理 ") + SomeName(*this) : QString()}}); break;
    default:
        if (tasks.isEmpty() || Pick(3) == 0) call("room_task", {{"action", "add"}, {"text", SomeName(*this)}});
        else {
            static constexpr const char* actions[]{"take", "finish", "release", "remove"};
            call("room_task", {{"action", actions[Pick(4)]}, {"id", tasks[Pick(static_cast<int>(tasks.size()))].toObject().value("id")}, {"text", QStringLiteral("好了")}});
        }
    }
    return QStringLiteral("assistant");
}

QString RoomShake::NewCode(const char* base) {
    lastCode = QLatin1Char(base[0]) + QStringLiteral("%1").arg(Pick(36 * 36 * 36), 3, 36, QLatin1Char('0')).toUpper();
    return lastCode;
}
} // namespace War3Map::QtApp

QString MainWindow::ShakeRoom(War3Map::QtApp::RoomShake& shake) {
    auto& triggers = *triggersModule_;
    const auto* document = project_->triggerDocument_.get();
    if (!document || document->triggers.empty()) return QStringLiteral("nothing to edit");
    const auto trigger = [&]() -> const War3Map::Trigger::TriggerRecord& { return document->triggers[static_cast<std::size_t>(shake.Pick(static_cast<int>(document->triggers.size())))]; };
    const auto item = [&] {
        const auto& chosen = trigger();
        TriggerDirectoryItem row;
        row.triggerId = chosen.id;
        row.categoryId = chosen.categoryId;
        return row;
    };
    const auto statement = [&] { // 选中随便一条语句
        const auto& chosen = trigger();
        if (chosen.ecas.empty()) return false;
        const auto node = document->ecaNodes[chosen.ecas[static_cast<std::size_t>(shake.Pick(static_cast<int>(chosen.ecas.size())))]].id;
        room_->GoTo({{"triggers", "statement", std::to_string(chosen.id), std::to_string(node)}, {}, {}});
        return true;
    };
    const auto undo = [&](QUndoStack* stack) { if (stack) { if (shake.Pick(3)) stack->undo(); else stack->redo(); } };
    switch (shake.Pick(33)) {
    case 0: case 1: (void)statement(); return QStringLiteral("select statement");
    case 2: case 3: (void)triggers.RenameDirectoryItem(item(), War3Map::QtApp::SomeName(shake)); return QStringLiteral("rename trigger");
    case 4: triggers.NewTrigger(); return QStringLiteral("new trigger");
    case 5: triggers.SelectDirectoryItems({item()}); triggers.DuplicateCurrentTrigger(); return QStringLiteral("duplicate trigger");
    case 6: if (document->triggers.size() < 5) return QStringLiteral("skip"); triggers.SelectDirectoryItems({item()}); triggers.DeleteCurrentItem(); return QStringLiteral("delete trigger");
    case 7: triggers.SelectDirectoryItems({item(), item()}); triggers.SetSelectedTriggerFlags(shake.Pick(2) == 0, shake.Pick(2) == 0); return QStringLiteral("trigger flags");
    case 8: if (statement()) triggers.DuplicateSelectedEca(); return QStringLiteral("duplicate statement");
    case 9: if (statement()) triggers.DeleteSelectedEca(); return QStringLiteral("delete statement");
    case 10: if (statement()) triggers.MoveSelectedEca(shake.Pick(2) ? 1 : -1); return QStringLiteral("move statement");
    case 11: if (statement()) triggers.SetSelectedEcaEnabled(shake.Pick(2) == 0); return QStringLiteral("disable statement");
    case 12: if (statement()) { triggers.CopySelectedEca(false); if (statement()) triggers.PasteEca(); } return QStringLiteral("paste statement");
    case 13: triggers.SelectDirectoryItems({item()}); triggers.CopyCurrentTrigger(); triggers.PasteTrigger(); return QStringLiteral("paste trigger");
    case 14: if (shake.Pick(4) == 0) triggers.NewCategory(); return QStringLiteral("new category");
    case 15: case 16: undo(project_->triggerUndoStack_); return QStringLiteral("undo triggers");
    case 17: (void)shake.tools.Invoke("variables_create", {{"binding_token", shake.tools.Invoke("editor_state", {}).value("binding_token")},
            {"name", QStringLiteral("count_%1").arg(shake.Pick(20))}, {"type_name", shake.Pick(2) ? "integer" : "unit"}});
        return QStringLiteral("new variable");
    case 18: case 19: return shake.Objects(*project_);
    case 20: case 21: War3Map::QtApp::EditMap(*project_, shake); return QStringLiteral("map data");
    case 22: War3Map::QtApp::EditGround(*project_, shake); return QStringLiteral("ground");
    case 23: { const auto stacks = project_->MapDataUndoStacks(); undo(stacks[static_cast<std::size_t>(shake.Pick(static_cast<int>(stacks.size())))]); return QStringLiteral("undo map"); }
    case 24: War3Map::QtApp::ImportFile(*project_, shake); return QStringLiteral("import");
    case 25: ActivateModule(War3Map::QtApp::kPages[shake.Pick(8)]); return QStringLiteral("switch page");
    case 26: ActivateModule("triggers"); triggers.SetBlueprintVisible(shake.Pick(2) == 0); return QStringLiteral("blueprint");
    case 27: {
        const auto& edits = room_->Session().Edits();
        if (!edits.empty()) emit room_->Panel().RevertRequested(edits[static_cast<std::size_t>(shake.Pick(static_cast<int>(edits.size())))].sequence);
        return QStringLiteral("take back");
    }
    case 30: case 31: case 32: return shake.Assist();
    case 28: {
        const auto& members = room_->Session().Members();
        for (const auto& [id, member] : members) if (id != room_->Session().Self()) { emit room_->Panel().FollowRequested(id, false); break; }
        if (shake.Pick(2)) room_->Panel().ShowEdits(); else room_->Panel().ShowTasks();
        return QStringLiteral("follow");
    }
    default: triggers.SetSearchText(shake.Pick(2) ? QString() : QStringLiteral("天气")); return QStringLiteral("search");
    }
}
