#include "RoomMapRows.h"

#include "EditorProject.h"
#include "ObjectNames.h"
#include "War3MapCore/Collab/MapItems.h"
#include "War3MapCore/Collab/TerrainItems.h"
#include "WorldNavigationBookmark.h"

#include <QCoreApplication>

#include <algorithm>
#include <array>

namespace War3Map::QtApp {
namespace {
using Collab::ItemKind;
using ObjectData::ObjectType;

QString Say(const char* text) { return QCoreApplication::translate("RoomMapRows", text); }
QString Text(const std::string& text) { return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size())); }

struct Row { std::shared_ptr<const MapDocument> map; std::size_t index = 0; };
std::optional<Row> Find(const QtProject::EditorProject& project, const Collab::ItemKey& key) {
    if (!project.mapEdits_) return std::nullopt;
    auto map = project.mapEdits_->SharedSnapshot();
    const auto index = Collab::FindMapRow(*map, key);
    return index ? std::optional(Row{std::move(map), *index}) : std::nullopt;
}
// 一块地形的中间，世界坐标。
std::optional<std::array<int, 2>> BlockCenter(const QtProject::EditorProject& project, const Collab::ItemKey& key) {
    const auto corner = Collab::TerrainItemCorner(key);
    const auto terrain = project.mapEdits_ ? project.mapEdits_->Terrain() : nullptr;
    if (!corner || !terrain) return std::nullopt;
    const std::array size{terrain->header.width, terrain->header.height};
    std::array<int, 2> center{};
    for (std::size_t axis = 0; axis < 2; ++axis) {
        const auto vertex = (std::min)((*corner)[axis] + Collab::kTerrainBlock / 2, size[axis] - 1);
        center[axis] = static_cast<int>(terrain->header.offset[axis] + static_cast<float>(vertex) * static_cast<float>(MapData::TerrainGridSnapshot::tileSize));
    }
    return center;
}
} // namespace

QString MapRowName(const QtProject::EditorProject& project, const Collab::ItemKey& key) {
    if (key.kind == ItemKind::MapOptions) return Say("地图设置");
    if (key.kind == ItemKind::Text) return Say("共用文字");
    if (key.kind == ItemKind::TerrainTextures) return Say("地形贴图表");
    if (Collab::IsTerrainItem(key.kind)) {
        const auto center = BlockCenter(project, key);
        const auto name = key.kind == ItemKind::PathingBlock ? Say("通行限制") : Say("地形");
        return center ? Say("%1（%2，%3）附近").arg(name).arg((*center)[0]).arg((*center)[1]) : name;
    }
    const auto row = Find(project, key);
    const auto placed = [&](const std::string& rawcode, ObjectType first, ObjectType second) {
        const auto name = PlacementPresentation(project, *row->map, rawcode, first, second).name;
        return name.isEmpty() ? Text(rawcode) : name;
    };
    switch (key.kind) {
    case ItemKind::Unit: return row ? placed(row->map->Units()->units[row->index].rawcode, ObjectType::Unit, ObjectType::Item) : Say("单位");
    case ItemKind::Doodad: return row ? placed(row->map->Doodads()->doodads[row->index].rawcode, ObjectType::Doodad, ObjectType::Destructable) : Say("装饰物");
    case ItemKind::Region: return row ? Say("区域 %1").arg(Text(row->map->Regions()->entries[row->index].name)) : Say("区域");
    case ItemKind::Camera: return Say("镜头 %1").arg(Text(Collab::MapItemTitle(key, nullptr)));
    case ItemKind::Sound: return Say("声音 %1").arg(Text(Collab::MapItemTitle(key, nullptr)));
    default: return {};
    }
}

std::optional<Shell::NavigationTarget> MapRowTarget(const QtProject::EditorProject& project, const Collab::ItemKey& key, bool worldPage) {
    if (Collab::IsTerrainItem(key.kind)) {
        const auto center = BlockCenter(project, key);
        return Shell::NavigationTarget{"world", "terrain", center ? QStringLiteral("%1:%2").arg((*center)[0]).arg((*center)[1]) : QString(), {}};
    }
    const auto row = Find(project, key);
    if (!row) return std::nullopt;
    const QVariantMap at{{"sourceIndex", QString::number(row->index)}};
    const auto placed = [&](const char* file, const auto& placement, const char* kind) -> Shell::NavigationTarget {
        if (!worldPage) return {"entities", QString::fromLatin1(kind), {}, at};
        return {"world", "placement", QStringLiteral("%1:%2:%3:%4").arg(QLatin1String(file)).arg(row->index).arg(placement.creationId)
            .arg(QString::fromLatin1(QByteArray::fromStdString(placement.rawcode).toHex())), {}};
    };
    switch (key.kind) {
    case ItemKind::Unit: return placed("units", row->map->Units()->units[row->index], "unit");
    case ItemKind::Doodad: return placed("doodads", row->map->Doodads()->doodads[row->index], "doodad");
    case ItemKind::Region: return Shell::NavigationTarget{"entities", "region", {}, at};
    case ItemKind::Camera: return Shell::NavigationTarget{"entities", "camera", {}, at};
    case ItemKind::Sound: return Shell::NavigationTarget{"sounds", "sound", {}, at};
    default: return std::nullopt;
    }
}

std::optional<Services::WorldObjectId> MapRowId(const QtProject::EditorProject& project, const Collab::ItemKey& key) {
    const auto row = Find(project, key);
    if (!row) return std::nullopt;
    const auto index = static_cast<std::uint32_t>(row->index);
    switch (key.kind) {
    case ItemKind::Unit: return MapData::MakePlacementId(MapData::PlacementFile::Units, index, row->map->Units()->units[row->index]);
    case ItemKind::Doodad: return MapData::MakePlacementId(MapData::PlacementFile::Doodads, index, row->map->Doodads()->doodads[row->index]);
    case ItemKind::Region: return MapData::MakeRegionId(index, row->map->Regions()->entries[row->index]);
    case ItemKind::Camera: return MapData::MakeCameraId(index, row->map->Cameras()->entries[row->index]);
    default: return std::nullopt;
    }
}

std::optional<Collab::ItemKey> WorldTargetItem(const Collab::RoomTarget& target) {
    if (target.page != "world") return std::nullopt;
    const auto decoded = Modules::WorldNavigation::Decode(QJsonDocument::fromJson(QByteArray::fromStdString(target.id)).object());
    if (!decoded) return std::nullopt;
    if (const auto* placement = std::get_if<MapData::PlacementId>(&*decoded))
        return Collab::MakeMapItemKey(placement->file == MapData::PlacementFile::Units ? ItemKind::Unit : ItemKind::Doodad, {placement->creationId, {}, 0});
    if (const auto* region = std::get_if<MapData::RegionId>(&*decoded)) return Collab::MakeMapItemKey(ItemKind::Region, {region->creationNumber, {}, 0});
    return Collab::MakeMapItemKey(ItemKind::Camera, {0, std::get<MapData::CameraId>(*decoded).name, 0});
}

} // namespace War3Map::QtApp
