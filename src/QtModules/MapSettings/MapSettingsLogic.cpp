#include "MapSettingsLogic.h"

#include "EditorProject.h"
#include "War3MapCore/MapData/MapTerrain.h"
#include "War3MapCore/MapData/WarVKMapSettings.h"

#include <QJsonValue>

#include <algorithm>
#include <array>
#include <utility>

namespace War3Map::Modules {
namespace {

// warvk：云海盒按当前地形算（盒底 = 最低地面 - 100，顶高上限 = 盒底 + 水平尺寸较小者）；算不出时给出原因。
// 与保存时脚本生成用同一函数（WarVKCloudSeaBoxFor）。R5 删除：地形量做成宿主值、检查写进描述文件以后。
MapSettingsLogicResult WarVKLogic(const QtProject::EditorProject& project, const QJsonObject& value) {
    MapSettingsLogicResult result;
    const auto sea = value.value(QStringLiteral("cloud.sea")).toObject();
    if (sea.isEmpty()) return result;
    const MapData::WarVKCloudSea settings{sea.value(QStringLiteral("top")).toDouble(), sea.value(QStringLiteral("cover")).toDouble()};
    const auto ground = project.QueryWarVKMapGround();
    const auto box = ground.Succeeded() && ground.value ? MapData::WarVKCloudSeaBoxFor(settings, *ground.value)
        : Result<MapData::WarVKCloudSeaBox>{std::nullopt, ground.diagnostics};
    if (box.Succeeded() && box.value) {
        result.tooltips["cloud.sea.top"] = QObject::tr("盒底 %1，顶高上限 %2").arg(box.value->bottom, 0, 'f', 1)
            .arg(box.value->bottom + std::min(box.value->sizeX, box.value->sizeY), 0, 'f', 1);
    } else {
        result.diagnostics = box.diagnostics;
    }
    return result;
}

constexpr std::array<std::pair<std::string_view, MapSettingsLogic>, 1> kLogic{{{"warvk", &WarVKLogic}}};
} // namespace

MapSettingsLogic FindMapSettingsLogic(std::string_view pluginId) {
    for (const auto& [id, logic] : kLogic) if (id == pluginId) return logic;
    return nullptr;
}

std::vector<std::string_view> MapSettingsLogicPluginIds() {
    std::vector<std::string_view> ids;
    for (const auto& entry : kLogic) ids.push_back(entry.first);
    return ids;
}

} // namespace War3Map::Modules
