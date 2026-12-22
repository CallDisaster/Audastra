#include "WorldGroundObjects.h"
#include "War3MapCore/Feedback/RunLog.h"
#include "War3MapCore/Render/ModelStandPose.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <exception>
#include <functional>
#include <utility>

namespace War3Map::Modules {
namespace {

std::string PathTextureFile(const std::string& path) {
    const auto name = path.find_last_of("\\/");
    return path.find('.', name == std::string::npos ? 0 : name) == std::string::npos ? path + ".tga" : path;
}

// 只要宽和高：TGA 头第 12 字节起两个小端 16 位数。
MapData::PathTextureSize TgaSize(std::span<const std::byte> bytes) {
    if (bytes.size() < 18) return {};
    const auto word = [&](std::size_t at) { return std::to_integer<std::uint32_t>(bytes[at]) | std::to_integer<std::uint32_t>(bytes[at + 1]) << 8; };
    const std::array size{word(12), word(14)};
    return size[0] && size[1] && size[0] <= 1024 && size[1] <= 1024 ? size : MapData::PathTextureSize{};
}

// 占地范围：每个像素 32 世界单位，以放置点为中心。
MapData::FlyerObstacle Obstacle(const Render::ModelInstanceRequest& request, MapData::PathTextureSize size) {
    const auto sides = MapData::OrientedPathTexture(size, request.angle);
    const float halfX = 16.0f * static_cast<float>(sides[0]), halfY = 16.0f * static_cast<float>(sides[1]);
    return {request.position[0] - halfX, request.position[1] - halfY, request.position[0] + halfX, request.position[1] + halfY,
        request.groundObject->flyOver};
}

} // namespace

void WorldGroundObjects::Load(std::span<const Render::ModelInstanceRequest> requests, const Resources::ResourceResolver& resolver) {
    std::shared_ptr<PathTextureSizes> sizes; // 有新贴图才复制一份
    for (const auto& request : requests) {
        if (!request.groundObject) continue;
        if (request.groundObject->walkable && !request.modelPath.empty() && !models_.contains(request.modelPath)) {
            std::shared_ptr<const Render::ModelSurfaceIndex> index;
            if (const auto bytes = resolver.Read(request.modelPath); bytes.Succeeded() && bytes.value) {
                auto parsed = Render::ParseMdx(bytes.value->bytes);
                if (!parsed.Succeeded()) parsed = Render::ParseMdxRigidStaticPreview(bytes.value->bytes, {});
                if (parsed.Succeeded() && parsed.value) {
                    Render::PoseModelForStand(*parsed.value);
                    const Render::ModelSurfaceSource source{0, std::make_shared<const Render::MdxModel>(std::move(*parsed.value)),
                        {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}};
                    Render::ModelSurfaceLimits limits; limits.skipUnselectable = true;
                    auto built = Render::ModelSurfaceIndex::Build(std::span(&source, 1), limits);
                    if (built.value && !built.value->Empty()) index = std::make_shared<const Render::ModelSurfaceIndex>(std::move(*built.value));
                }
            }
            models_.emplace(request.modelPath, std::move(index));
        }
        const auto& texture = request.groundObject->pathTexture;
        if (!texture.empty() && !(sizes ? *sizes : *pathTextures_).contains(texture)) {
            if (!sizes) sizes = std::make_shared<PathTextureSizes>(*pathTextures_);
            const auto bytes = resolver.Read(PathTextureFile(texture));
            sizes->emplace(texture, bytes.Succeeded() && bytes.value ? TgaSize(bytes.value->bytes) : MapData::PathTextureSize{});
        }
    }
    if (sizes) pathTextures_ = std::move(sizes);
}

bool WorldGroundObjects::TryLoad(std::span<const Render::ModelInstanceRequest> requests,
    const std::function<const Resources::ResourceResolver*()>& open) {
    std::string reason = "来源打不开";
    try {
        const auto* resolver = open();
        if (resolver) {
            Load(requests, *resolver);
            return true;
        }
    } catch (const std::exception& error) {
        reason = error.what();
    } catch (...) {
        reason = "未知错误";
    }
    RunLog::Warning("世界加载", "没能补读桥和树的模型，站在上面的物体先按地面高度显示，下次编辑或重新加载时再读。原因：" + reason);
    return false;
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
        if (!request.groundObject->pathTexture.empty()) {
            if (const auto size = pathTextures_->find(request.groundObject->pathTexture); size == pathTextures_->end()) incomplete_ = true;
            else if (size->second[0] && request.groundObject->flyOver > 0) obstacles.push_back(Obstacle(request, size->second));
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
    ground.terrain = terrain.get();
    ground.pathTextures = objects.PathTextures();
    (void)SnapDestructables(requests, ground);
    (void)objects.Update(requests);
    ground.surfaces = objects.Surfaces();
    ground.flyers = objects.Flyers(terrainFlyers);
    (void)RegroundPlacements(requests, ground);
}

} // namespace War3Map::Modules
