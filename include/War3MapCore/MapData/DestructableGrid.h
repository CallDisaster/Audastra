#pragma once
// 有路径贴图的可破坏物在游戏里实际落在哪：读图和脚本创建时都对齐到 64 的格子，不看地图里存的零头。
// 规则按 1.27a 的 270 个样本归纳并逐个吻合（9 种贴图，正负坐标，直角与斜角朝向）。
#include <array>
#include <cstdint>

namespace War3Map::MapData {

using PathTextureSize = std::array<std::uint32_t, 2>; // 路径贴图的像素宽高，每像素 32 世界单位；0=没有可用的贴图

// 换成沿世界 X、Y 的像素数。贴图按朝向 270° 画：朝向 0° 和 180° 交换宽高，其余（包括斜角）不换（Game.dll 6F234F00、6F211540）。
[[nodiscard]] PathTextureSize OrientedPathTexture(PathTextureSize size, double angle);
// 游戏把存在 point 的可破坏物放到哪里：向零取到 32 的格，再按边长落到 64 的格线或格中心。
[[nodiscard]] std::array<float, 2> GameDestructablePoint(std::array<float, 2> point, double angle, PathTextureSize size);
// 离 point 最近、游戏不会再挪动的位置；放置和移动时用，与原版编辑器相同。
[[nodiscard]] std::array<float, 2> NearestDestructablePoint(std::array<float, 2> point, double angle, PathTextureSize size);

} // namespace War3Map::MapData
