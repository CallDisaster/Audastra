#pragma once
// 插件画在世界页视口里的标记（audastra.world.set_markers）：只是编辑器里的提示线，不进地图、不建撤销。
#include "War3MapCore/Types.h"

#include <array>
#include <cstdint>
#include <string_view>
#include <vector>

namespace War3Map::Plugins {

struct WorldMarker {
    enum class Kind : std::uint8_t { Circle, Rect, Line, Cross };
    Kind kind = Kind::Circle;
    // circle、cross：中心一个点；rect：左下、右上两个点；line：至少两个点，依次相连。世界坐标。
    std::vector<std::array<float, 2>> points;
    float radius = 0;                      // circle 的半径；cross 从中心到端点的长度
    std::array<float, 3> color{0.36f, 0.80f, 0.63f};
};

inline constexpr std::size_t kWorldMarkerLimit = 1000;        // 一个插件最多的标记数
inline constexpr std::size_t kWorldMarkerPointLimit = 20000;  // 其中折线的点数合计
// 标记贴着地面画，长的线和大的圆会拆成很多小段；一个插件的小段合计不超过这么多。
inline constexpr std::size_t kWorldMarkerSegmentLimit = 60000;
// 全部插件合计：世界页一次最多画 262144 段，要给选择框、区域、镜头这些留出余地。
inline constexpr std::size_t kWorldMarkerSegmentTotal = 180000;

// json：标记的数组。写错的整份拒绝并说明是第几个，不画一半。
[[nodiscard]] Result<std::vector<WorldMarker>> ParseWorldMarkers(std::string_view json);

} // namespace War3Map::Plugins
