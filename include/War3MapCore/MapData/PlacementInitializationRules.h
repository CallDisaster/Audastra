#pragma once

#include "War3MapCore/MapData/MapPlacements.h"

#include <string_view>

namespace War3Map::MapData {

// mode=0本身不是随机对象标记：真实经典固定记录保留level=1/class=0，原版编辑器也会写出level=0/class=0。
// level=0的依据：游戏自带地图中53张有这种记录（1255处非占位放置，另有起始位置），原脚本都按记录本身的
// 固定类型创建（CreateUnit / CreateBlightedGoldmine），不当随机处理。其他等级或分类仍未证实，继续拒绝。
// 此函数只判断已证配置形式，不授予对象类别、来源、唯一身份或保存资格；随机占位ID由调用方另行拒绝。
[[nodiscard]] inline bool IsKnownFixedPlacementConfig(const RandomUnitConfig& config) noexcept {
    const auto* defaults = std::get_if<RandomAnyUnit>(&config);
    return std::holds_alternative<std::monostate>(config)
        || (defaults && (defaults->level == 1 || defaults->level == 0) && defaults->itemClass == 0);
}

// 保留的完整随机占位ID；绝不以rawcode首字母猜单位/建筑/物品类别。
[[nodiscard]] inline bool IsRandomPlacementMarker(std::string_view rawcode) noexcept {
    return rawcode == "uDNR" || rawcode == "bDNR" || rawcode == "iDNR";
}

} // namespace War3Map::MapData
