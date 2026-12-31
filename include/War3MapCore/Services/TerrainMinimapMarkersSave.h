#pragma once

#include "War3MapCore/Services/MapSaveService.h"
#include "War3MapCore/MapData/TerrainSavePlan.h"

namespace War3Map::Services {

// 这次保存以后地图里会是哪些图标。
struct MinimapMarkerPlan {
    // 空：原来的图标一个字节都不动。
    std::shared_ptr<const TerrainMinimapMarkers> owner;
    // 只在第一次要往地图里放归属记录时才有：确认不了不影响通行就改用它，只写图标。
    std::shared_ptr<const TerrainMinimapMarkers> withoutProvenance;
    std::vector<Diagnostic> notes;
};
// 只算不写，保存和“当前编辑”的小地图共用。原来就是自动生成的图标按最终内容更新；手动摆的保留，
// 地图尺寸或可玩范围变了就跟着地面换位置。
[[nodiscard]] Result<MinimapMarkerPlan> PlanMinimapMarkers(const MapArchiveSession& source,
    const std::filesystem::path& gameRoot, std::span<const MemberReplacement> replacements,
    std::span<const std::string> removals);

// 普通保存最终阶段共用的图标编排。能力不足保留来源MMP并警告；
// 实际I/O、来源变化或最终输出冲突仍失败。必须先于MapBLP准备调用。
[[nodiscard]] Status PrepareTerrainMinimapMarkers(MapSaveTask& task,
    const std::filesystem::path& gameRoot, const MapData::MapDataEditSession* edits,
    std::shared_ptr<const MapData::TerrainSavePlan>& plan);

} // namespace War3Map::Services
