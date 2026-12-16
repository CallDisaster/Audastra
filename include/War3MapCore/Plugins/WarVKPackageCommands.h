#pragma once
// WarVK 包里的 Lua 生成的命令（R5）：测试联动、map_warvk_get、世界页预览都从这里取，和存图初始化同一份
// （plugins/warvk/lua/warvk/commands.lua）。编辑器只解析、核对设置，交给 Lua 带类型的值（MapData::WarVKMapSettingsJson），
// 自己不拼命令。数据通路的无界面宿主（OfficialLua.h），哪个线程调都行。不依赖 Qt。
#include "War3MapCore/MapData/MapTerrain.h"
#include "War3MapCore/MapData/WarVKMapSettings.h"
#include "War3MapCore/Services/WarVKLiveLink.h"
#include "War3MapCore/Types.h"

#include <optional>
#include <string>

namespace War3Map::Plugins {

// Lua 的 commandSet 原样结果（JSON 对象文本）：settings、lights、pointShadow，另有 effective（实际写出的两个昼夜开关，
// 不写的没有这一项）、warnings（[{code, message}]），给了 ground 且设了云海时 cloudSea（query 和盒的中心、尺寸、
// 盒底、羽化）或 cloudSeaProblem（{code, message}）。map_warvk_get 用。
[[nodiscard]] Result<std::string> WarVKPackageCommandSetJson(const MapData::WarVKMapSettings& settings,
    const std::optional<MapData::TerrainGround>& ground = std::nullopt);
// 设置不合法、天空模型路径不是 UTF-8、包不在（PLUGIN_OFFICIAL_LUA_ABSENT）或 Lua 出错时失败。
// 结果的 pointShadowConfig 按设置填（值变了就重发，见 Services::WarVKLiveLinkMapState）。
[[nodiscard]] Result<Services::WarVKLiveLinkMapState> WarVKPackageCommandSet(const MapData::WarVKMapSettings& settings);

} // namespace War3Map::Plugins
