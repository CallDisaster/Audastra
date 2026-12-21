// 太阳阴影逐级联裁剪的判定（src/Render/Backend/ShadowCasterCull.h）：盒子外接范围的公式、x/y 两侧与远端裁、近端不裁、
// 跨边缘与余量带内不裁、非均匀缩放加旋转、非仿射矩阵、模型盒子的建法、蒙皮的组盒子（多组、空组、越界、追加前缀）
// 与组矩阵加实例变换后的世界盒子，以及与 8 个角逐个变换的随机对照（静态与蒙皮各一组）；
// 点光裁剪用的外接球：平移时就是盒子的半对角线，随机变换下 8 个角都在球内，无效盒子与非有限结果半径为 0。

#include "ShadowCasterCull.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace War3Map::Render;
using war3_lighting::Mat4;
using war3_lighting::Vec4;

namespace {

void Require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

// 正交光：裁剪 x = 0.01·x，y = 0.01·y，z = 0.5 + 0.001·z（行向量）。
Mat4 OrthoLight() {
    Mat4 light;
    light[0] = Vec4(0.01f, 0, 0, 0);
    light[1] = Vec4(0, 0.01f, 0, 0);
    light[2] = Vec4(0, 0, 0.001f, 0);
    light[3] = Vec4(0, 0, 0.5f, 1);
    return light;
}

struct Transform { float m[12]; };

Transform Translate(float x, float y, float z) { return {{1, 0, 0, x, 0, 1, 0, y, 0, 0, 1, z}}; }

// 先按 (sx, sy, sz) 缩放、再绕 z 转 angle、再平移（世界 = R·S·p + t）。
Transform ScaledRotated(float sx, float sy, float sz, float angle, float x, float y, float z) {
    const float c = std::cos(angle), s = std::sin(angle);
    return {{c * sx, -s * sy, 0, x, s * sx, c * sy, 0, y, 0, 0, sz, z}};
}

// 游戏摆放倾斜物体的变换：横滚、俯仰、朝向之后沿世界轴缩放、再平移（世界 = S·Rz·Ry·Rx·p + t）。
Transform Placed(const std::array<float, 3>& scale, float yaw, float pitch, float roll, float x, float y, float z) {
    const float cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch), cr = std::cos(roll), sr = std::sin(roll);
    return {{scale[0] * cp * cy, scale[0] * (sr * sp * cy - cr * sy), scale[0] * (cr * sp * cy + sr * sy), x,
        scale[1] * cp * sy, scale[1] * (sr * sp * sy + cr * cy), scale[1] * (cr * sp * sy - sr * cy), y,
        -scale[2] * sp, scale[2] * sr * cp, scale[2] * cr * cp, z}};
}

CasterBox UnitBox() {
    CasterBox box;
    for (int i = 0; i < 3; ++i) { box.center[i] = 0; box.half[i] = 1; }
    box.valid = true;
    return box;
}

void Basics() {
    const auto light = OrthoLight();
    const auto box = UnitBox();
    Require(AffineCasterLight(light), "ortho light is affine");
    Require(!CasterOutsideCascade(light, Translate(0, 0, 0).m, box), "centre box is inside");
    // 最近裁剪 z：0.5 + 0.001·(z − 1)。
    const auto centre = TestCasterInCascade(light, Translate(0, 0, 0).m, box);
    Require(!centre.outside && std::abs(centre.nearest - 0.499f) < 1e-6f, "nearest clip depth of the centre box");
    Require(TestCasterInCascade(light, Translate(0, 0, -100).m, box).nearest < centre.nearest, "box nearer the sun sorts first");
    Require(CasterOutsideCascade(light, Translate(102, 0, 0).m, box), "box beyond +x is culled");
    Require(CasterOutsideCascade(light, Translate(-102, 0, 0).m, box), "box beyond -x is culled");
    Require(CasterOutsideCascade(light, Translate(0, 102, 0).m, box), "box beyond +y is culled");
    Require(CasterOutsideCascade(light, Translate(0, -102, 0).m, box), "box beyond -y is culled");
    Require(!CasterOutsideCascade(light, Translate(100, 0, 0).m, box), "box straddling the +x edge is kept");
    Require(!CasterOutsideCascade(light, Translate(-100.5f, 50, 0).m, box), "box straddling the -x edge is kept");
    // 远端：z = 502 时盒子的裁剪 z 为 1.001..1.003。
    Require(CasterOutsideCascade(light, Translate(0, 0, 502).m, box), "box beyond the far side is culled");
    Require(!CasterOutsideCascade(light, Translate(0, 0, 500).m, box), "box straddling the far side is kept");
    // 远端余量 1e-5：近侧在 1.000005 时不裁，在 1.00003 时裁。
    Require(!CasterOutsideCascade(light, Translate(0, 0, 501.005f).m, box), "within the far margin is kept");
    Require(CasterOutsideCascade(light, Translate(0, 0, 501.03f).m, box), "past the far margin is culled");
    // 近端不裁：z = -2000 时裁剪 z 为 -1.5。
    Require(!CasterOutsideCascade(light, Translate(0, 0, -2000).m, box), "box before the near side is kept");
    // 刚出边一点点（小于余量）不裁。
    Require(!CasterOutsideCascade(light, Translate(101.005f, 0, 0).m, box), "within the margin is kept");
}

// 缩放 (2,1,1) 后绕 z 转 45°：x 方向外接半宽 = 2·cos45 + 1·sin45 ≈ 2.1213，最大列长只有约 1.58。
void NonUniformScaleAndRotation() {
    const auto light = OrthoLight();
    const auto box = UnitBox();
    const float angle = 0.78539816f;
    const float reach = 2.0f * std::cos(angle) + std::sin(angle);
    // 盒子左缘刚在 +x 边外（裁剪 x 约 1.0005）：裁。
    Require(CasterOutsideCascade(light, ScaledRotated(2, 1, 1, angle, 100.05f + reach, 0, 0).m, box),
        "rotated non-uniform box just outside +x is culled");
    // 用最大列长（约 1.58）当半宽会把这一例也裁掉，实际它还有一角在里面：不能裁。
    Require(!CasterOutsideCascade(light, ScaledRotated(2, 1, 1, angle, 100.0f + 1.6f, 0, 0).m, box),
        "rotated non-uniform box with a corner inside is kept");
}

void NonAffine() {
    auto light = OrthoLight();
    light[2].w = 0.5f; // 透视
    Require(!AffineCasterLight(light), "perspective light is not affine");
    light = OrthoLight();
    light[3].w = 2.0f;
    Require(!AffineCasterLight(light), "w scale is not affine");
}

void InvalidInputs() {
    const auto light = OrthoLight();
    CasterBox box = UnitBox();
    box.valid = false;
    Require(!CasterOutsideCascade(light, Translate(1000, 0, 0).m, box), "invalid box is never culled");
    Require(std::isinf(TestCasterInCascade(light, Translate(0, 0, 0).m, box).nearest), "invalid box sorts last");
    auto nan = Translate(1000, 0, 0);
    nan.m[3] = std::numeric_limits<float>::quiet_NaN();
    Require(!CasterOutsideCascade(light, nan.m, UnitBox()), "NaN transform is never culled");
}

void Boxes() {
    // 模型 0：两个网格；模型 1：没有网格；模型 2：索引越界；模型 3：网格越界。
    const std::vector<War3RenderModelVertexV2> vertices{
        {-1, 2, 3, 0, 0, 1, 0, 0}, {5, -4, 0, 0, 0, 1, 0, 0}, {0, 0, 10, 0, 0, 1, 0, 0}, {7, 7, 7, 0, 0, 1, 0, 0}};
    const std::vector<std::uint16_t> indices{0, 1, 0, 0, 1, 9};
    const std::vector<War3RenderModelMeshV2> meshes{{0, 2, 0, 0, 0}, {2, 2, 2, 0, 0}, {4, 2, 0, 0, 0}};
    const std::vector<War3RenderModelV2> models{{0, 2}, {2, 0}, {2, 1}, {2, 5}};
    const auto boxes = BuildCasterBoxes(vertices, indices, meshes, models);
    Require(boxes.size() == 4, "one box per model");
    // 模型 0 用到顶点 0、1（网格 0）与 2（网格 1 的 baseVertex 2 + 索引 0）。
    const auto& b = boxes[0];
    Require(b.valid && b.center[0] == 2 && b.center[1] == -1 && b.center[2] == 5
        && b.half[0] == 3 && b.half[1] == 3 && b.half[2] == 5, "box of model 0");
    Require(!boxes[1].valid && !boxes[2].valid && !boxes[3].valid, "empty or broken models have no box");
}

War3RenderModelVertexV2 At(float x, float y, float z) { return {x, y, z, 0, 0, 1, 0, 0}; }

bool BoxIs(const CasterBox& box, float cx, float cy, float cz, float hx, float hy, float hz) {
    return box.valid && box.center[0] == cx && box.center[1] == cy && box.center[2] == cz
        && box.half[0] == hx && box.half[1] == hy && box.half[2] == hz;
}

// 蒙皮模型的组盒子：组序号 = 网格 firstGroup + 顶点局部组号；没有顶点的组无效；局部组号越界、网格组片段越出模型组数、
// 索引越界与没有网格的模型不可裁；追加时只读后缀数据建新模型，引用前缀数据的新模型不可裁。
void SkinnedBoxes() {
    const std::vector<War3RenderModelVertexV2> vertices{At(0, 0, 0), At(2, 0, 0), At(0, 4, 0), At(10, 10, 10),
        At(12, 10, 10), At(-1, -1, -1), At(5, 5, 5)};
    const std::vector<std::uint32_t> groups{0, 0, 1, 0, 0, 3, 0};
    const std::vector<std::uint16_t> indices{0, 1, 2, 0, 1, 0, 0, 9};
    std::vector<War3RenderModelMeshV2> meshes{{0, 3, 0, 0, 0}, {3, 2, 3, 0, 0}, {5, 1, 5, 0, 0}, {6, 1, 6, 0, 0},
        {7, 1, 0, 0, 0}};
    std::vector<std::pair<std::uint32_t, std::uint32_t>> meshGroups{{0, 2}, {1, 1}, {0, 1}, {1, 2}, {0, 1}};
    std::vector<War3RenderModelV2> models{{0, 2}, {2, 1}, {3, 1}, {4, 1}, {5, 0}};
    std::vector<std::uint32_t> groupCounts{3, 1, 2, 1, 0};
    SkinnedCasterBoxes out;
    AppendSkinnedCasterBoxes(out, vertices, indices, groups, meshes, meshGroups, models, groupCounts, 0, 0);
    Require(out.modelFirst == std::vector<std::uint32_t>{0, 3, 4, 6, 7} && out.modelGroups == groupCounts
        && out.boxes.size() == 7, "one box per model group");
    Require(out.modelCullable == std::vector<std::uint8_t>{1, 0, 0, 0, 0}, "only the intact model is cullable");
    // 组 0：网格 0 的顶点 0、1；组 1：网格 0 的顶点 2 与网格 1（片段起点 1）的顶点 3、4；组 2 没有顶点。
    Require(BoxIs(out.boxes[0], 1, 0, 0, 1, 0, 0), "group 0 box");
    Require(BoxIs(out.boxes[1], 6, 7, 5, 6, 3, 5), "group 1 box covers both meshes");
    Require(!out.boxes[2].valid, "group without vertices has no box");

    // 追加：前缀 7 个顶点、8 个索引；模型 5 读后缀（单组，蒙皮提交的静态物件），模型 6 的网格指向前缀索引。
    const std::vector<War3RenderModelVertexV2> suffix{At(100, 0, 0), At(100, 0, 50)};
    const std::vector<std::uint32_t> suffixGroups{0, 0};
    const std::vector<std::uint16_t> suffixIndices{0, 1};
    meshes.push_back({8, 2, 7, 0, 0});
    meshes.push_back({0, 1, 0, 0, 0});
    meshGroups.push_back({0, 1});
    meshGroups.push_back({0, 1});
    models.push_back({5, 1});
    models.push_back({6, 1});
    groupCounts.push_back(1);
    groupCounts.push_back(1);
    AppendSkinnedCasterBoxes(out, suffix, suffixIndices, suffixGroups, meshes, meshGroups, models, groupCounts, 7, 8);
    Require(out.modelFirst.size() == 7 && out.modelFirst[5] == 7 && out.modelFirst[6] == 8 && out.boxes.size() == 9,
        "append builds only the new models");
    Require(out.modelCullable == std::vector<std::uint8_t>{1, 0, 0, 0, 0, 1, 0}, "appended model reading the prefix is not cullable");
    Require(BoxIs(out.boxes[7], 100, 0, 25, 0, 0, 25) && BoxIs(out.boxes[1], 6, 7, 5, 6, 3, 5), "appended box and prefix box");
}

// 两个组的并：组 0 单位阵，组 1 沿 x 放大 2 倍并平移 100；实例平移 (10, 0, 5)。
void SkinnedUnion() {
    const auto box = UnitBox();
    const float g0[12]{1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
    const float g1[12]{2, 0, 0, 0, 1, 0, 0, 0, 1, 100, 0, 0};
    const auto t = Translate(10, 0, 5);
    float lo[3] = {std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
    float hi[3] = {-lo[0], -lo[1], -lo[2]};
    Require(UniteSkinnedGroupBox(lo, hi, t.m, g0, box) && UniteSkinnedGroupBox(lo, hi, t.m, g1, box), "finite groups unite");
    const auto world = WorldCasterBox(lo, hi);
    Require(BoxIs(world, 60.5f, 0, 5, 51.5f, 1, 1), "union of both group boxes in world space");
    const auto light = OrthoLight();
    Require(!CasterOutsideCascade(light, kCasterIdentityTransform, world), "union reaching inside is kept");
    // 只有组 1 时整个在 +x 边外（裁剪 x 1.08..1.12）：裁；并上组 0 后不裁。
    float lo1[3] = {lo[0], lo[1], lo[2]}, hi1[3] = {hi[0], hi[1], hi[2]};
    lo1[0] = std::numeric_limits<float>::max(); hi1[0] = -lo1[0];
    Require(UniteSkinnedGroupBox(lo1, hi1, t.m, g1, box), "group 1 alone");
    Require(CasterOutsideCascade(light, kCasterIdentityTransform, WorldCasterBox(lo1, hi1)), "group 1 alone is outside");
    float g2[12]{1, 0, 0, 0, 1, 0, 0, 0, 1, std::numeric_limits<float>::infinity(), 0, 0};
    Require(!UniteSkinnedGroupBox(lo, hi, t.m, g2, box), "non-finite group matrix is reported");
    float empty[3] = {std::numeric_limits<float>::max(), 0, 0}, none[3] = {-std::numeric_limits<float>::max(), 0, 0};
    Require(!WorldCasterBox(empty, none).valid, "empty world box is invalid");
}

// 随机组矩阵（任意 3×3 加平移）与随机实例变换：并入的范围与盒子 8 个角先经组矩阵、再经实例变换后的范围一致。
void RandomSkinnedAgainstCorners() {
    std::mt19937 random(20261201u);
    std::uniform_real_distribution<float> unit(-1.0f, 1.0f), scale(0.2f, 3.0f), angle(-3.14159f, 3.14159f);
    for (int round = 0; round < 20000; ++round) {
        const auto t = ScaledRotated(scale(random), scale(random), scale(random), angle(random), unit(random) * 150.0f,
            unit(random) * 150.0f, unit(random) * 500.0f);
        float g[12];
        for (int i = 0; i < 9; ++i) g[i] = unit(random) * 2.0f;
        for (int i = 9; i < 12; ++i) g[i] = unit(random) * 50.0f;
        CasterBox box;
        for (int i = 0; i < 3; ++i) { box.center[i] = unit(random) * 5.0f; box.half[i] = scale(random) * 4.0f; }
        box.valid = true;
        float lo[3] = {std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
        float hi[3] = {-lo[0], -lo[1], -lo[2]};
        Require(UniteSkinnedGroupBox(lo, hi, t.m, g, box), "finite random group");
        float cornerLo[3] = {1e30f, 1e30f, 1e30f}, cornerHi[3] = {-1e30f, -1e30f, -1e30f};
        for (int corner = 0; corner < 8; ++corner) {
            float p[3], local[3];
            for (int i = 0; i < 3; ++i) p[i] = box.center[i] + ((corner >> i) & 1 ? box.half[i] : -box.half[i]);
            for (int k = 0; k < 3; ++k) local[k] = g[k] * p[0] + g[3 + k] * p[1] + g[6 + k] * p[2] + g[9 + k];
            for (int j = 0; j < 3; ++j) {
                const float w = t.m[4 * j] * local[0] + t.m[4 * j + 1] * local[1] + t.m[4 * j + 2] * local[2] + t.m[4 * j + 3];
                cornerLo[j] = std::min(cornerLo[j], w); cornerHi[j] = std::max(cornerHi[j], w);
            }
        }
        // 容差按参与运算的量级取（相消时结果小、舍入误差仍按大项计）。
        float localBound[3];
        for (int k = 0; k < 3; ++k) {
            localBound[k] = std::abs(g[9 + k]);
            for (int i = 0; i < 3; ++i) localBound[k] += std::abs(g[3 * i + k]) * (std::abs(box.center[i]) + box.half[i]);
        }
        for (int j = 0; j < 3; ++j) {
            float bound = std::abs(t.m[4 * j + 3]);
            for (int k = 0; k < 3; ++k) bound += std::abs(t.m[4 * j + k]) * localBound[k];
            const float tolerance = 1e-5f * (1.0f + bound);
            Require(std::abs(lo[j] - cornerLo[j]) <= tolerance && std::abs(hi[j] - cornerHi[j]) <= tolerance,
                "skinned range matches the corners (round " + std::to_string(round) + ")");
        }
    }
    std::cout << "random skinned: 20000 group boxes agree with their corners\n";
}

// 随机仿射光矩阵（旋转、缩放、剪切、平移）与随机实例变换：c ± e 与 8 个角变换后的最小/最大值一致，
// 且“在外”的判定只在余量带内与逐角判定不同。
void RandomAgainstCorners() {
    std::mt19937 random(20261130u);
    std::uniform_real_distribution<float> unit(-1.0f, 1.0f), scale(0.2f, 3.0f), angle(-3.14159f, 3.14159f);
    int culled = 0;
    for (int round = 0; round < 20000; ++round) {
        Mat4 light;
        for (int j = 0; j < 3; ++j) light[j] = Vec4(unit(random) * 0.01f, unit(random) * 0.01f, unit(random) * 0.002f, 0);
        light[3] = Vec4(unit(random) * 1.5f, unit(random) * 1.5f, 0.5f + unit(random), 1);
        // 一半轮次用倾斜物体的摆放变换，另一半是先缩放再转的变换。
        const auto t = round % 2 ? Placed({scale(random), scale(random), scale(random)}, angle(random), angle(random), angle(random),
                unit(random) * 150.0f, unit(random) * 150.0f, unit(random) * 500.0f)
            : ScaledRotated(scale(random), scale(random), scale(random), angle(random), unit(random) * 150.0f,
                unit(random) * 150.0f, unit(random) * 500.0f);
        // 再绕 x 转一下，让 3×3 不只在 xy 平面里旋转。
        Transform tilted = t;
        const float a = angle(random), c = std::cos(a), s = std::sin(a);
        for (int i = 0; i < 3; ++i) {
            const float r1 = t.m[4 + i], r2 = t.m[8 + i];
            tilted.m[4 + i] = c * r1 - s * r2;
            tilted.m[8 + i] = s * r1 + c * r2;
        }
        CasterBox box;
        for (int i = 0; i < 3; ++i) { box.center[i] = unit(random) * 5.0f; box.half[i] = scale(random) * 4.0f; }
        box.valid = true;
        float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
        for (int corner = 0; corner < 8; ++corner) {
            float p[3], w[3];
            for (int i = 0; i < 3; ++i) p[i] = box.center[i] + ((corner >> i) & 1 ? box.half[i] : -box.half[i]);
            for (int j = 0; j < 3; ++j)
                w[j] = tilted.m[4 * j] * p[0] + tilted.m[4 * j + 1] * p[1] + tilted.m[4 * j + 2] * p[2] + tilted.m[4 * j + 3];
            for (int k = 0; k < 3; ++k) {
                const float clip = w[0] * light[0][k] + w[1] * light[1][k] + w[2] * light[2][k] + light[3][k];
                lo[k] = std::min(lo[k], clip); hi[k] = std::max(hi[k], clip);
            }
        }
        const bool cornersOutside = lo[0] > 1 || hi[0] < -1 || lo[1] > 1 || hi[1] < -1 || lo[2] > 1;
        const bool clearlyOutside = lo[0] > 1.001f || hi[0] < -1.001f || lo[1] > 1.001f || hi[1] < -1.001f || lo[2] > 1.001f;
        const bool clearlyInside = !(lo[0] > 0.999f || hi[0] < -0.999f || lo[1] > 0.999f || hi[1] < -0.999f || lo[2] > 0.999f);
        const bool outside = CasterOutsideCascade(light, tilted.m, box);
        const auto test = TestCasterInCascade(light, tilted.m, box);
        Require(test.outside == outside, "combined test agrees (round " + std::to_string(round) + ")");
        if (!outside)
            Require(std::abs(test.nearest - lo[2]) <= 1e-4f * (1.0f + std::abs(lo[2])),
                "nearest clip depth matches the corners (round " + std::to_string(round) + ")");
        if (clearlyOutside) Require(outside, "box clearly outside by its corners is culled (round " + std::to_string(round) + ")");
        if (clearlyInside) Require(!outside, "box reaching inside by its corners is kept (round " + std::to_string(round) + ")");
        Require(!outside || cornersOutside, "culled box has every corner outside (round " + std::to_string(round) + ")");
        culled += outside;
    }
    Require(culled > 1000 && culled < 19000, "random cases cover both outcomes");
    std::cout << "random: " << culled << " of 20000 culled, all agree with the corners\n";
}

// 点光裁剪的外接球（核心按半径 <= 0 视为未知、总是画）。
void Spheres() {
    const auto box = UnitBox();
    const auto moved = CasterSphere(Translate(10, -20, 30).m, box);
    Require(moved.x == 10 && moved.y == -20 && moved.z == 30 && std::abs(moved.w - std::sqrt(3.0f)) < 1e-6f,
        "translated unit box sphere is its half diagonal");
    Require(CasterSphere(Translate(0, 0, 0).m, CasterBox{}).w == 0, "invalid box gives an unknown sphere");
    Transform broken = Translate(0, 0, 0);
    broken.m[3] = std::numeric_limits<float>::infinity();
    Require(CasterSphere(broken.m, box).w == 0, "non-finite transform gives an unknown sphere");
    std::mt19937 random(20261130u);
    std::uniform_real_distribution<float> unit(-1.0f, 1.0f), scale(0.2f, 4.0f), angle(-3.14159f, 3.14159f);
    for (int round = 0; round < 2000; ++round) {
        CasterBox sample;
        for (int i = 0; i < 3; ++i) { sample.center[i] = 50.0f * unit(random); sample.half[i] = 30.0f * std::abs(unit(random)); }
        sample.valid = true;
        const auto t = round % 2 ? Placed({scale(random), scale(random), scale(random)}, angle(random), angle(random), angle(random),
                500.0f * unit(random), 500.0f * unit(random), 200.0f * unit(random))
            : ScaledRotated(scale(random), scale(random), scale(random), angle(random),
                500.0f * unit(random), 500.0f * unit(random), 200.0f * unit(random));
        const auto sphere = CasterSphere(t.m, sample);
        for (int corner = 0; corner < 8; ++corner) {
            float p[3];
            for (int i = 0; i < 3; ++i) p[i] = sample.center[i] + ((corner >> i) & 1 ? sample.half[i] : -sample.half[i]);
            float world[3];
            for (int j = 0; j < 3; ++j) world[j] = t.m[4 * j] * p[0] + t.m[4 * j + 1] * p[1] + t.m[4 * j + 2] * p[2] + t.m[4 * j + 3];
            const float dx = world[0] - sphere.x, dy = world[1] - sphere.y, dz = world[2] - sphere.z;
            Require(std::sqrt(dx * dx + dy * dy + dz * dz) <= sphere.w * (1.0f + 1e-5f) + 1e-3f, "corner outside the caster sphere");
        }
    }
}

} // namespace

int main() {
    try {
        Basics();
        NonUniformScaleAndRotation();
        NonAffine();
        InvalidInputs();
        Boxes();
        SkinnedBoxes();
        SkinnedUnion();
        RandomAgainstCorners();
        RandomSkinnedAgainstCorners();
        Spheres();
        std::cout << "shadow caster cull: sides, far, near kept, straddling, margins, non-uniform rotation, non-affine, boxes, "
            "skinned group boxes and union, nearest depth, random corner checks and point caster spheres passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
}
