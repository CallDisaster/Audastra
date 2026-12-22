#include "War3MapCore/Render/ModelSurfaceIndex.h"
#include "War3MapCore/Render/WalkableSurfaces.h"
#include "War3MapCore/Render/WorldModelScene.h"

#include <cmath>
#include <iostream>
#include <memory>
#include <numbers>
#include <stdexcept>
#include <vector>

namespace {
using namespace War3Map;
using namespace War3Map::Render;

void Require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

// 原创合成几何：z=0 平面上 [-h, h]² 的正方形，两个三角形。
MdxGeoset Square(float h, float z = 0) {
    MdxGeoset geoset;
    geoset.positions = {{-h, -h, z}, {h, -h, z}, {h, h, z}, {-h, h, z}};
    geoset.indices = {0, 1, 2, 0, 2, 3};
    return geoset;
}

std::shared_ptr<const MdxModel> Model(std::vector<MdxGeoset> geosets) {
    auto model = std::make_shared<MdxModel>();
    model->geosets = std::move(geosets);
    return model;
}

ModelSurfaceSource Place(std::uint32_t id, std::shared_ptr<const MdxModel> model, std::array<float, 3> position,
    float scale = 1, float angle = 0) {
    ModelInstanceRequest request;
    request.position = position; request.scale = {scale, scale, scale}; request.angle = angle;
    return {id, std::move(model), ModelInstanceTransform(request)};
}

void DropFindsTopmostSurfaceAndSource() {
    auto hidden = Square(100, 1000); hidden.visibleInStand = false;
    const auto square = Model({Square(100), hidden});
    const std::vector<ModelSurfaceSource> sources{Place(7, square, {0, 0, 50}), Place(9, square, {0, 0, 200}, 0.5f, std::numbers::pi_v<float> / 2)};
    auto built = ModelSurfaceIndex::Build(sources);
    Require(built.Succeeded() && built.value && built.value->TriangleCount() == 4 && built.value->SourceCount() == 2,
        "两个摆放各两个三角形，站立不可见的几何体不进索引");
    const auto& index = *built.value;
    const auto top = index.Drop(10, 10);
    Require(top && std::abs(top->position[2] - 200) < 1e-3 && top->source == 9 && top->normal[2] > 0.999, "重叠处取最高的表面");
    const auto lower = index.Drop(80, 80);
    Require(lower && std::abs(lower->position[2] - 50) < 1e-3 && lower->source == 7, "缩小的上层不覆盖处落到下层");
    Require(!index.Drop(500, 500), "表面以外没有落点");
    const auto ray = index.Raycast({0, 0, 1000}, {0, 0, -2}, 10000);
    Require(ray && std::abs(ray->distance - 400) < 1e-3 && ray->source == 9, "距离按方向向量长度计");
    Require(!index.Raycast({0, 0, 1000}, {0, 0, -1}, 700), "超出最大距离不命中");
    const auto below = index.Raycast({0, 0, 0}, {0, 0, 1}, 10000);
    Require(below && below->source == 7 && below->normal[2] < -0.999, "从下往上命中时法线朝向射线来处");
}

void SlopeNormalAndTransform() {
    // 沿 X 方向 45° 的斜面：z = x。
    MdxGeoset slope;
    slope.positions = {{0, -50, 0}, {100, -50, 100}, {100, 50, 100}, {0, 50, 0}};
    slope.indices = {0, 1, 2, 0, 2, 3};
    const std::vector<ModelSurfaceSource> sources{Place(1, Model({slope}), {1000, 2000, 10})};
    const auto index = *ModelSurfaceIndex::Build(sources).value;
    const auto hit = index.Drop(1050, 2000);
    Require(hit && std::abs(hit->position[2] - 60) < 1e-3, "斜面高度随位置变化并带实例平移");
    Require(std::abs(hit->normal[2] - std::cos(std::numbers::pi / 4)) < 1e-6 && hit->normal[0] < 0, "45° 斜面的法线");
}

void ManyTrianglesMatchBruteForce() {
    // 64×64 格、每格两个三角形的起伏面 z = 3·(i mod 5) + 2·(j mod 3)（按格的整体高度，便于逐点核对）。
    MdxGeoset grid;
    constexpr int n = 64;
    for (int j = 0; j < n; ++j) for (int i = 0; i < n; ++i) {
        const float z = 3.0f * (i % 5) + 2.0f * (j % 3);
        const auto base = static_cast<std::uint16_t>(grid.positions.size());
        grid.positions.push_back({i * 10.0f, j * 10.0f, z});
        grid.positions.push_back({i * 10.0f + 10, j * 10.0f, z});
        grid.positions.push_back({i * 10.0f + 10, j * 10.0f + 10, z});
        grid.positions.push_back({i * 10.0f, j * 10.0f + 10, z});
        for (const auto offset : {0, 1, 2, 0, 2, 3}) grid.indices.push_back(static_cast<std::uint16_t>(base + offset));
    }
    const std::vector<ModelSurfaceSource> sources{Place(3, Model({grid}), {0, 0, 0})};
    const auto index = *ModelSurfaceIndex::Build(sources).value;
    Require(index.TriangleCount() == n * n * 2, "全部三角形进入索引");
    for (int j = 0; j < n; ++j) for (int i = 0; i < n; ++i) {
        const auto hit = index.Drop(i * 10.0 + 3.7, j * 10.0 + 6.1);
        if (!hit || std::abs(hit->position[2] - (3.0 * (i % 5) + 2.0 * (j % 3))) > 1e-3) throw std::runtime_error("逐格落点与几何不符");
    }
}

void TriangleBudgetSkipsWholePlacements() {
    const auto square = Model({Square(10)});
    const std::vector<ModelSurfaceSource> sources{Place(1, square, {0, 0, 0}), Place(2, square, {0, 0, 50}), Place(3, nullptr, {0, 0, 0})};
    ModelSurfaceLimits limits; limits.maxTriangles = 3;
    auto built = ModelSurfaceIndex::Build(sources, limits);
    Require(built.Succeeded() && built.value->TriangleCount() == 2 && built.value->SourceCount() == 1, "超出上限的摆放整块跳过");
    Require(built.diagnostics.size() == 1 && built.diagnostics[0].code == "MODEL_SURFACE_SKIPPED"
        && built.diagnostics[0].severity == DiagnosticSeverity::Warning, "跳过的摆放给出警告而不是失败");
    const auto hit = built.value->Drop(0, 0);
    Require(hit && hit->source == 1, "收进的摆放照常可用");
    Require(ModelSurfaceIndex::Build({}).value->Empty() && !ModelSurfaceIndex::Build({}).value->Drop(0, 0), "空索引没有落点");
}

// 桥这类可通行的可破坏物：单位在 (x, y) 处站到哪个高度。
void WalkableSurfacesTakeTheHighestStandableFace() {
    auto hidden = Square(100, 500); hidden.visibleInStand = false;
    auto unselectable = Square(100, 400); unselectable.selectionFlags = 4;
    const std::vector<ModelSurfaceSource> bridge{{0, Model({Square(100, 20), Square(100, -40), hidden, unselectable}), {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}}};
    ModelSurfaceLimits limits; limits.skipUnselectable = true;
    auto built = ModelSurfaceIndex::Build(bridge, limits);
    Require(built.Succeeded() && built.value->TriangleCount() == 4, "隐藏的和不可选的几何体不能站");
    Require(ModelSurfaceIndex::Build(bridge).value->TriangleCount() == 6, "其他用途照旧收不可选的几何体");
    const auto model = std::make_shared<const ModelSurfaceIndex>(std::move(*built.value));
    const auto place = [&](std::array<float, 3> position, std::array<float, 3> scale = {1, 1, 1}, float angle = 0) {
        ModelInstanceRequest request; request.position = position; request.scale = scale; request.angle = angle;
        return WalkablePlacement{model, ModelInstanceTransform(request)};
    };
    const auto near = [](std::optional<float> height, double expected) { return height && std::abs(*height - expected) < 0.01; };
    const float quarter = std::numbers::pi_v<float> / 2;
    // 第二个转 90°、X 方向放大 3 倍、高度放大 2 倍（先转再沿世界轴缩放，所以仍沿 X 伸长）；第三个叠在第一个上方。
    const auto surfaces = WalkableSurfaces::Build({place({0, 0, 100}), place({1000, 0, 50}, {3, 1, 2}, quarter), place({50, 0, 300}, {0.5f, 0.5f, 1})});
    Require(surfaces && surfaces->Count() == 3, "三座桥");
    Require(near(surfaces->Sample(-60, 10), 120), "桥面高度 = 摆放高度 + 模型里的高度，不取下层的面");
    Require(near(surfaces->Sample(50, 10), 320), "两座桥重叠处站在高的那座");
    Require(near(surfaces->Sample(1290, 0), 90) && near(surfaces->Sample(1000, 90), 90), "旋转和缩放以后的范围");
    Require(!surfaces->Sample(1310, 0) && !surfaces->Sample(1000, 110) && !surfaces->Sample(500, 0), "桥外没有表面");
    // 游戏只从 z = 2560 往下找到 -2560：更高的桥面不算，落到下面那层。
    const auto high = WalkableSurfaces::Build({place({0, 0, 2570})});
    Require(near(high->Sample(0, 0), 2530), "超过 2560 的面不算");
    Require(!WalkableSurfaces::Build({place({0, 0, 2700})})->Sample(0, 0) && !WalkableSurfaces::Build({place({0, 0, -2700})})->Sample(0, 0),
        "整座桥都在范围外时没有表面");
    Require(!WalkableSurfaces::Build({}) && !WalkableSurfaces::Build({{nullptr, {}}, place({0, 0, 0}, {0, 0, 0})}), "没有能站的面时为空");
    // 很多桥：和逐个取最高的结果一致。
    std::vector<WalkablePlacement> many;
    for (int i = 0; i < 60; ++i) many.push_back(place({static_cast<float>(i * 37 % 900), static_cast<float>(i * 53 % 700), static_cast<float>(i * 29 % 400)},
        {0.3f + 0.05f * static_cast<float>(i % 9), 0.6f, 1}, 0.2f * static_cast<float>(i)));
    const auto all = WalkableSurfaces::Build(many);
    for (int i = 0; i < 400; ++i) {
        const double x = i * 71 % 1100 - 100, y = i * 97 % 900 - 100;
        std::optional<float> expected;
        for (const auto& one : many)
            if (const auto height = WalkableSurfaces::Build({one})->Sample(x, y); height && (!expected || *height > *expected)) expected = height;
        const auto actual = all->Sample(x, y);
        Require(actual.has_value() == expected.has_value() && (!actual || std::abs(*actual - *expected) < 0.01), "很多桥时与逐个查的结果一致");
    }
}
} // namespace

int main() {
    try {
        DropFindsTopmostSurfaceAndSource();
        SlopeNormalAndTransform();
        ManyTrianglesMatchBruteForce();
        TriangleBudgetSkipsWholePlacements();
        WalkableSurfacesTakeTheHighestStandableFace();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
