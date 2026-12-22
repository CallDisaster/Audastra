#pragma once

#include "War3MapCore/MapData/UnitGroundHeight.h"
#include "War3MapCore/Render/ModelSurfaceIndex.h"

#include <array>
#include <cstddef>
#include <memory>
#include <optional>
#include <vector>

namespace War3Map::Render {

// 一个可通行的可破坏物（物编 walkable：桥、坡道、升降平台）。
struct WalkablePlacement {
    std::shared_ptr<const ModelSurfaceIndex> model; // 模型自身坐标；同种模型共用一份
    std::array<float, 12> transform{};              // ModelInstanceTransform 的结果
};

// 全部可通行可破坏物的表面。游戏在 (x, y) 处从 z = 2560 到 -2560 竖直向下取最高的命中，单位站在它与地面的高者上
// （Game.dll 1.27a 6F765350、6F76FAB0）。移动、增删桥只重建这份名单，不重建模型的三角形索引。
class WalkableSurfaces final : public MapData::GroundSurface {
public:
    // 没有一个能站人时返回空。
    [[nodiscard]] static std::shared_ptr<const WalkableSurfaces> Build(const std::vector<WalkablePlacement>& placements);
    [[nodiscard]] std::optional<float> Sample(double x, double y) const override;
    [[nodiscard]] std::size_t Count() const noexcept { return entries_.size(); }

private:
    struct Entry {
        std::shared_ptr<const ModelSurfaceIndex> model;
        std::array<double, 12> toModel{};
        double minX = 0, minY = 0, minZ = 0, maxX = 0, maxY = 0, maxZ = 0;
    };
    std::vector<Entry> entries_; // 按 minX 升序
    double widest_ = 0;          // 最宽的一个在 X 方向的跨度
};

} // namespace War3Map::Render
