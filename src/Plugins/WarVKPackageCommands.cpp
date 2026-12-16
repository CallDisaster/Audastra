#include "War3MapCore/Plugins/WarVKPackageCommands.h"

#include "War3MapCore/PluginEntries.h"
#include "War3MapCore/Plugins/OfficialLua.h"

#include <nlohmann/json.hpp>

#include <string>

namespace War3Map::Plugins {
namespace {
// 地面范围按 JSON 的数交给 Lua（double 原值，nlohmann 的最短往返写法）。
std::string Number(double value) { return nlohmann::json(value).dump(); }
} // namespace

Result<std::string> WarVKPackageCommandSetJson(const MapData::WarVKMapSettings& settings, const std::optional<MapData::TerrainGround>& ground) {
    if (auto valid = MapData::ValidateWarVKMapSettings(settings); !valid.Succeeded()) return {std::nullopt, valid.diagnostics};
    std::string input = "{\"settings\":" + MapData::WarVKMapSettingsJson(settings);
    if (ground)
        input += ",\"terrainGround\":{\"west\":" + Number(ground->west) + ",\"south\":" + Number(ground->south) + ",\"east\":"
            + Number(ground->east) + ",\"north\":" + Number(ground->north) + ",\"lowest\":" + Number(ground->lowest) + "}";
    input += "}";
    return CallOfficialLua(kWarVKPluginId, "commandSet", input);
}

Result<Services::WarVKLiveLinkMapState> WarVKPackageCommandSet(const MapData::WarVKMapSettings& settings) {
    auto result = WarVKPackageCommandSetJson(settings);
    if (!result.Succeeded() || !result.value) return {std::nullopt, std::move(result.diagnostics)};
    auto state = Services::ParseWarVKLiveLinkMapState(*result.value);
    if (state.Succeeded() && state.value) state.value->pointShadowConfig = settings.pointShadow;
    return state;
}

} // namespace War3Map::Plugins
