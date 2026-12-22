#include "WorldGroundObjects.h"
#include "War3MapCore/Render/MdxPose.h"
#include "War3MapCore/Render/ModelAnimation.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <utility>

namespace War3Map::Modules {
namespace {

std::string PathTextureFile(const std::string& path) {
    const auto name = path.find_last_of("\\/");
    return path.find('.', name == std::string::npos ? 0 : name) == std::string::npos ? path + ".tga" : path;
}

// 只要宽和高：TGA 头第 12 字节起两个小端 16 位数。
std::array<std::uint32_t, 2> TgaSize(std::span<const std::byte> bytes) {
    if (bytes.size() < 18) return {};
    const auto word = [&](std::size_t at) { return std::to_integer<std::uint32_t>(bytes[at]) | std::to_integer<std::uint32_t>(bytes[at + 1]) << 8; };
    const std::array size{word(12), word(14)};
    return size[0] && size[1] && size[0] <= 1024 && size[1] <= 1024 ? size : std::array<std::uint32_t, 2>{};
}

// 换成站立动作起点的姿势；采样不出的几何体保持绑定姿势。
void PoseForStand(Render::MdxModel& model) {
    const auto stand = Render::FindAnimationSequence(model.sequences, "Stand", {});
    if (!stand) return;
    std::vector<std::vector<std::array<float, 3>>> posed(model.geosets.size());
    for (std::size_t i = 0; i < posed.size(); ++i) {
        if (!model.geosets[i].visibleInStand || model.geosets[i].indices.empty()) continue;
        const Render::MdxRigidSkinRequest request{i, *stand, 0, 0, {}};
        auto sampled = model.rigidStaticPreviewSource ? Render::SampleMdxRigidStaticPreviewGeoset(model, request)
            : Render::SampleMdxRigidSkinnedGeoset(model, request);
        if (sampled.Succeeded() && sampled.value) posed[i] = std::move(sampled.value->positions);
    }
    for (std::size_t i = 0; i < posed.size(); ++i)
        if (posed[i].size() == model.geosets[i].positions.size() && !posed[i].empty()) model.geosets[i].positions = std::move(posed[i]);
}

// 占地范围：每个像素 32 世界单位，以放置点为中心。游戏只认正 0° 和 180°，其余朝向一律按转了 90° 交换宽高（6F234F00、6F211540）。
MapData::FlyerObstacle Obstacle(const Render::ModelInstanceRequest& request, std::array<std::uint32_t, 2> size) {
    constexpr double turn = 2 * std::numbers::pi;
    double angle = std::fmod(static_cast<double>(request.angle), turn);
    if (angle < 0) angle += turn;
    const bool upright = angle < 0.001 || turn - angle < 0.001 || std::abs(angle - std::numbers::pi) < 0.001;
    const float halfX = 16.0f * static_cast<float>(size[upright ? 0 : 1]), halfY = 16.0f * static_cast<float>(size[upright ? 1 : 0]);
    return {request.position[0] - halfX, request.position[1] - halfY, request.position[0] + halfX, request.position[1] + halfY,
        request.groundObject->flyOver};
}

} // namespace

void WorldGroundObjects::Load(std::span<const Render::ModelInstanceRequest> requests, const Resources::ResourceResolver& resolver) {
    for (const auto& request : requests) {
        if (!request.groundObject || request.previewGhost) continue;
        if (request.groundObject->walkable && !request.modelPath.empty() && !models_.contains(request.modelPath)) {
            std::shared_ptr<const Render::ModelSurfaceIndex> index;
            if (const auto bytes = resolver.Read(request.modelPath); bytes.Succeeded() && bytes.value) {
                auto parsed = Render::ParseMdx(bytes.value->bytes);
                if (!parsed.Succeeded()) parsed = Render::ParseMdxRigidStaticPreview(bytes.value->bytes, {});
                if (parsed.Succeeded() && parsed.value) {
                    PoseForStand(*parsed.value);
                    const Render::ModelSurfaceSource source{0, std::make_shared<const Render::MdxModel>(std::move(*parsed.value)),
                        {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}};
                    Render::ModelSurfaceLimits limits; limits.skipUnselectable = true;
                    auto built = Render::ModelSurfaceIndex::Build(std::span(&source, 1), limits);
                    if (built.value && !built.value->Empty()) index = std::make_shared<const Render::ModelSurfaceIndex>(std::move(*built.value));
                }
            }
            models_.emplace(request.modelPath, std::move(index));
        }
        if (request.groundObject->flyOver > 0 && !footprints_.contains(request.groundObject->pathTexture)) {
            const auto bytes = resolver.Read(PathTextureFile(request.groundObject->pathTexture));
            footprints_.emplace(request.groundObject->pathTexture,
                bytes.Succeeded() && bytes.value ? TgaSize(bytes.value->bytes) : std::array<std::uint32_t, 2>{});
        }
    }
}

bool WorldGroundObjects::Update(std::span<const Render::ModelInstanceRequest> requests) {
    std::vector<Walkable> walkables;
    std::vector<MapData::FlyerObstacle> obstacles;
    std::vector<Render::WalkablePlacement> placements;
    incomplete_ = false;
    for (const auto& request : requests) {
        if (!request.groundObject || request.previewGhost) continue;
        if (request.groundObject->walkable && !request.modelPath.empty()) {
            if (const auto model = models_.find(request.modelPath); model == models_.end()) incomplete_ = true;
            else if (model->second) {
                walkables.push_back({request.modelPath, Render::ModelInstanceTransform(request)});
                placements.push_back({model->second, walkables.back().transform});
            }
        }
        if (request.groundObject->flyOver > 0) {
            if (const auto size = footprints_.find(request.groundObject->pathTexture); size == footprints_.end()) incomplete_ = true;
            else if (size->second[0]) obstacles.push_back(Obstacle(request, size->second));
        }
    }
    const bool sameSurfaces = walkables == walkables_, sameObstacles = obstacles == obstacles_;
    if (!sameSurfaces) { walkables_ = std::move(walkables); surfaces_ = Render::WalkableSurfaces::Build(placements); }
    if (!sameObstacles) { obstacles_ = std::move(obstacles); raisedFrom_.reset(); raised_.reset(); }
    return !sameSurfaces || !sameObstacles;
}

std::shared_ptr<const MapData::FlyerHeightMap> WorldGroundObjects::Flyers(
    const std::shared_ptr<const MapData::FlyerHeightMap>& terrain) const {
    if (!terrain || obstacles_.empty()) return terrain;
    if (raisedFrom_ != terrain) { raised_ = terrain->Raised(obstacles_); raisedFrom_ = terrain; }
    return raised_;
}

void WorldGroundWork::Apply(std::span<Render::ModelInstanceRequest> requests, const Resources::ResourceResolver& resolver) {
    objects.Load(requests, resolver);
    (void)objects.Update(requests);
    ground.terrain = terrain.get();
    ground.surfaces = objects.Surfaces();
    ground.flyers = objects.Flyers(terrainFlyers);
    (void)RegroundPlacements(requests, ground);
}

} // namespace War3Map::Modules
