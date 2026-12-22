#pragma once

#include "War3MapCore/MapData/MapSettings.h"

#include <array>
#include <cstdint>
#include <optional>

namespace War3Map::Modules {

// 地图设置中影响世界环境的输入：W3I 环境字段，以及“使用地形迷雾”“自定义水面颜色”两个选项。
struct WorldEnvironmentInputs {
    MapData::MapEnvironmentSettings settings;
    bool terrainFog = false;
    bool customWaterColor = false; // 不勾选时游戏不调用 SetWaterBaseColor，settings.waterColor 不起作用
};
[[nodiscard]] std::optional<WorldEnvironmentInputs> CaptureWorldEnvironment(const MapData::MapSettings* settings);
// 两次输入只有雾不同时可只重算雾；光照环境或水面颜色不同须重新读取。
[[nodiscard]] bool SameWorldLighting(const WorldEnvironmentInputs& left, const WorldEnvironmentInputs& right);
[[nodiscard]] bool SameWorldWaterColor(const WorldEnvironmentInputs& left, const WorldEnvironmentInputs& right);
[[nodiscard]] bool SameWorldFog(const WorldEnvironmentInputs& left, const WorldEnvironmentInputs& right);

// 水面颜色 RGBA；没有自定义时为白色。
[[nodiscard]] std::array<std::uint8_t, 4> WorldWaterTint(const WorldEnvironmentInputs& inputs);

} // namespace War3Map::Modules
