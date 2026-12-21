#pragma once

#include "War3MapCore/MapData/MapPlacements.h"

#include <string_view>

namespace War3Map::MapData {

// 随机放置只看编号是不是这三个占位（原版编辑器 5A1850）；真实类型的记录即使带着随机配置字段，也按固定类型创建。
// 绝不以rawcode首字母猜单位/建筑/物品类别。
[[nodiscard]] inline bool IsRandomPlacementMarker(std::string_view rawcode) noexcept {
    return rawcode == "uDNR" || rawcode == "bDNR" || rawcode == "iDNR";
}

} // namespace War3Map::MapData
