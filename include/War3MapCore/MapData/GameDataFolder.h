#pragma once

#include <cstddef>
#include <span>
#include <string>

namespace War3Map { class MapArchiveSession; }

namespace War3Map::MapData {

struct MapSettings;

// 原版的单位、物品、科技这些表有两套，对战的地图用一套，自定义地图用另一套（骑士在两套里是 835 和 800 点生命）。
// 游戏先在归档的 Melee_V1 或 Custom_V1 里找，没有再找不带文件夹的；地图自己带的表永远先用。
// 用哪一套看地图设置里的“游戏数据集”，没有写明的看“对战地图”标记，和 1.27a 一样。
[[nodiscard]] bool UsesCustomGameData(const MapSettings& settings) noexcept;
[[nodiscard]] std::string GameDataFolder(const MapSettings& settings);
// 直接给 war3map.w3i 的内容，或者整张地图。没有设置、读不出来时为空：只看不带文件夹的。
[[nodiscard]] std::string GameDataFolder(std::span<const std::byte> w3i);
[[nodiscard]] std::string GameDataFolder(const MapArchiveSession& archive);

} // namespace War3Map::MapData
