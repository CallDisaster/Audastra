#pragma once

#include "WorldPlacementModels.h"
#include "War3MapCore/Render/WalkableSurfaces.h"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace War3Map::Modules {

// 摆放里与地面有关的可破坏物：桥这类可通行的按模型表面，树这类带飞越高度的抬高飞行高度图；有路径贴图的落在格子上。
// 模型和路径贴图由后台线程读取（Load），读过的留在本对象里；之后移动、增删桥和树在主线程按已读的内容重新算（Update），
// 不重读模型。可复制：后台线程用自己的副本，完成后主线程整体换上。
class WorldGroundObjects {
public:
    // 后台线程调用：读取 requests 用到而还没读过的模型与路径贴图。读不到的也记下来，不反复重试。
    void Load(std::span<const Render::ModelInstanceRequest> requests, const Resources::ResourceResolver& resolver);
    // 按 requests 重建表面与抬高范围（位置须已由 SnapDestructables 对齐）；与之前相同时返回 false。还没读过资源的物体先不算，Incomplete 为 true。
    bool Update(std::span<const Render::ModelInstanceRequest> requests);
    [[nodiscard]] bool Incomplete() const noexcept { return incomplete_; }
    // 后台补读一次：open 打开来源并交出解析器，打不开时返回空。打不开或中途出错返回 false。
    [[nodiscard]] bool TryLoad(std::span<const Render::ModelInstanceRequest> requests,
        const std::function<const Resources::ResourceResolver*()>& open) noexcept;
    // 补读结束后是否马上再读一次。来源打不开时再读多少次都一样：按地面显示，等下次编辑或整图加载。
    [[nodiscard]] bool ReadAgain(bool loaded) const noexcept { return loaded && incomplete_; }

    [[nodiscard]] const std::shared_ptr<const Render::WalkableSurfaces>& Surfaces() const noexcept { return surfaces_; }
    // terrain 是只按地形算出的飞行高度图；没有抬高范围时原样返回。
    [[nodiscard]] std::shared_ptr<const MapData::FlyerHeightMap> Flyers(
        const std::shared_ptr<const MapData::FlyerHeightMap>& terrain) const;
    [[nodiscard]] const std::shared_ptr<const PathTextureSizes>& PathTextures() const noexcept { return pathTextures_; }

private:
    struct Walkable {
        std::string model;
        std::array<float, 12> transform{};
        friend bool operator==(const Walkable&, const Walkable&) = default;
    };
    std::map<std::string, std::shared_ptr<const Render::ModelSurfaceIndex>, std::less<>> models_; // 空=读过，没有能站的面
    std::shared_ptr<const PathTextureSizes> pathTextures_ = std::make_shared<const PathTextureSizes>();
    std::vector<Walkable> walkables_;
    std::vector<MapData::FlyerObstacle> obstacles_;
    std::shared_ptr<const Render::WalkableSurfaces> surfaces_;
    bool incomplete_ = false;
    mutable std::shared_ptr<const MapData::FlyerHeightMap> raisedFrom_, raised_; // 只在所属线程用
};

// 后台线程用的一份落地事实：主线程取好值，线程里读完资源再重新落地。
struct WorldGroundWork {
    WorldGroundObjects objects;
    WorldPlacementGround ground;
    std::shared_ptr<const MapData::TerrainGridSnapshot> terrain;     // ground.terrain 指向它
    std::shared_ptr<const MapData::FlyerHeightMap> terrainFlyers;
    void Apply(std::span<Render::ModelInstanceRequest> requests, const Resources::ResourceResolver& resolver);
};

} // namespace War3Map::Modules
