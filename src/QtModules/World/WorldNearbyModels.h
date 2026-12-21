#pragma once
#include "WorldTerrainAssets.h"
#include "War3MapCore/MapData/PlacementEditing.h"
#include "War3MapCore/Render/ModelAnimation.h"
#include <memory>
#include <span>
#include <vector>

namespace War3Map::Render { struct TerrainCliffs; }
namespace War3Map::Modules {
// 第一次打开大图：镜头附近的模型单独先准备、先显示（只读、静止），全部模型读完后整体替换。
struct NearbyPlacementLimits {
    float radius = 3500;               // 世界单位；默认游戏视角能看到的范围
    std::size_t instances = 1500;      // 最多先显示多少个
    std::size_t models = 48;           // 最多先读多少种模型
    std::size_t minimumRemaining = 40; // 其余模型少于这么多种时不分两次显示
};
// 离 (x, y) 从近到远取，返回 requests 的下标；没有模型路径的跳过。附近没有模型、或全图模型不多时返回空。
[[nodiscard]] std::vector<std::uint32_t> NearbyPlacements(std::span<const Render::ModelInstanceRequest> requests,
    float x, float y, const NearbyPlacementLimits& limits = {});

struct NearbyModels {
    std::shared_ptr<Render::ModelAnimationService> service;
    std::shared_ptr<const Render::AnimationFrame> frame;
    std::vector<MapData::PlacementId> ids; // 与场景的请求序号平行，用来套用隐藏分类
    std::vector<Diagnostic> diagnostics;
};
struct NearbyModelsRequest {
    std::vector<Render::ModelInstanceRequest> models;
    std::vector<MapData::PlacementId> ids;
    std::shared_ptr<const Render::TerrainCliffs> cliffs;
    Render::AnimationSession session;
    War3RenderCore::LocalCamera camera;
};
// 工作线程调用。失败时只留诊断：整图加载照常进行，不影响结果。
[[nodiscard]] NearbyModels PrepareNearbyModels(NearbyModelsRequest request, const WorldTerrainSources& sources,
    const WorldResourceReader* verified);

// 世界页的动画场景上限；整图加载与附近先显示共用。
[[nodiscard]] Render::AnimationLimits WorldAnimationLimits(bool particles);
// 各实例的站立动作错开起点（同一摆放每次相同），避免同种单位动作整齐划一。
void AppendStandPhases(Render::AnimationAdvance& advance, const Render::AnimatedModelScene& scene,
    std::span<const Render::AnimationInstanceSpec> specs);
}
