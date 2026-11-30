#pragma once
// 太阳阴影的逐级联裁剪判定（Vulkan 插件与它的单元测试共用）。
// 模型空间轴对齐盒子（中心 cm、半边长 h）经实例 3×4 变换 T（世界 = T·[p,1]，与 ModelWorldPosition 相同）
// 与本级 lightViewProj L（行向量：裁剪 = [世界,1]·L）后，裁剪空间第 k 轴的中心与外接半宽是
//   c_k = (T·[cm,1])·L 的第 k 个分量，e_k = Σ_i h_i·|M_ik|，M_ik = Σ_j T[j][i]·L[j][k]，
// 对任何仿射 L 都精确。整个盒子在 x 或 y 的任一侧之外、或在远端（z > 1）之外时，本级不必画它：
// 前者不产生片元；后者经深度夹紧写 1.0，与清除值相同。近端之外不裁，深度夹紧后它们照常投影。
// 蒙皮实例：每个顶点只受所属组的组矩阵 G 变换，所以每组的绑定姿态盒子经 T·G 后的世界范围取并集，
// 就是该实例在世界空间的保守盒子（变换取单位阵再按上式判定）。
#include "War3MapCore/RenderPluginV2.h"
#include "wlc_math.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <span>
#include <utility>
#include <vector>

namespace War3Map::Render {

struct CasterBox {
    float center[3] = {}, half[3] = {};
    bool valid = false; // 没有几何、索引越界或含非有限值：不裁
};

// 只留出浮点取整的余量（CPU 与 GPU 的运算顺序不同）：x/y 超出 1 + 1e-4、远端超出 1 + 1e-5 才算在外。
// 像素中心离边缘半个纹素（4096 时约 2.4e-4），这个余量不会多画像素，只防边界上的误裁。
constexpr float kCasterCullMarginSide = 1.0e-4f;
constexpr float kCasterCullMarginFar = 1.0e-5f;
constexpr float kCasterIdentityTransform[12]{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};

// 本级矩阵须为仿射（第 4 列为 0,0,0,1，正交与斜投影剪切都满足）才能这样判定。
[[nodiscard]] inline bool AffineCasterLight(const war3_lighting::Mat4& light) noexcept {
    return light[0].w == 0.0f && light[1].w == 0.0f && light[2].w == 0.0f && light[3].w == 1.0f;
}

namespace caster_cull_detail {
struct Bounds {
    float lo[3] = {std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
    float hi[3] = {-std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max()};
    bool any = false;
    bool Add(const War3RenderModelVertexV2& v) noexcept {
        const float p[3] = {v.x, v.y, v.z};
        for (int i = 0; i < 3; ++i) if (!std::isfinite(p[i])) return false;
        for (int i = 0; i < 3; ++i) { lo[i] = std::min(lo[i], p[i]); hi[i] = std::max(hi[i], p[i]); }
        any = true;
        return true;
    }
    [[nodiscard]] CasterBox Box() const noexcept {
        CasterBox box;
        if (!any) return box;
        for (int i = 0; i < 3; ++i) { box.center[i] = 0.5f * (lo[i] + hi[i]); box.half[i] = 0.5f * (hi[i] - lo[i]); }
        box.valid = true;
        return box;
    }
};
} // namespace caster_cull_detail

// 静态模型：每个模型一个盒子，位置 = vertices[baseVertex + indices[firstIndex + k]]，取该模型全部网格。
[[nodiscard]] inline std::vector<CasterBox> BuildCasterBoxes(std::span<const War3RenderModelVertexV2> vertices,
    std::span<const std::uint16_t> indices, std::span<const War3RenderModelMeshV2> meshes,
    std::span<const War3RenderModelV2> models) {
    std::vector<CasterBox> boxes(models.size());
    for (std::size_t m = 0; m < models.size(); ++m) {
        caster_cull_detail::Bounds bounds;
        bool broken = false;
        const auto& model = models[m];
        if (std::uint64_t(model.firstMesh) + model.meshCount > meshes.size()) continue;
        for (std::uint32_t j = 0; j < model.meshCount && !broken; ++j) {
            const auto& mesh = meshes[model.firstMesh + j];
            if (std::uint64_t(mesh.firstIndex) + mesh.indexCount > indices.size()) { broken = true; break; }
            for (std::uint32_t k = 0; k < mesh.indexCount; ++k) {
                const auto vertex = std::uint64_t(mesh.baseVertex) + indices[mesh.firstIndex + k];
                if (vertex >= vertices.size() || !bounds.Add(vertices[vertex])) { broken = true; break; }
            }
        }
        if (!broken) boxes[m] = bounds.Box();
    }
    return boxes;
}

// 蒙皮模型：每个模型 groupCount 个组盒子（组序号 = 网格的 firstGroup + 顶点的局部组号，相对模型的组起点）。
// 没有顶点的组盒子无效，判定时跳过；数据越界的模型整体不可裁。
struct SkinnedCasterBoxes {
    std::vector<std::uint32_t> modelFirst, modelGroups; // 每个模型：第一个盒子的序号与组数
    std::vector<std::uint8_t> modelCullable;
    std::vector<CasterBox> boxes;
};

// 接着 out 已有的模型数往后建到 models.size()。追加场景时 vertices/indices/vertexGroups 只是后缀，
// 网格的 baseVertex/firstIndex 是全局序号，vertexBase/indexBase 是前缀长度；读不到的数据使模型不可裁。
inline void AppendSkinnedCasterBoxes(SkinnedCasterBoxes& out, std::span<const War3RenderModelVertexV2> vertices,
    std::span<const std::uint16_t> indices, std::span<const std::uint32_t> vertexGroups,
    std::span<const War3RenderModelMeshV2> meshes, std::span<const std::pair<std::uint32_t, std::uint32_t>> meshGroups,
    std::span<const War3RenderModelV2> models, std::span<const std::uint32_t> modelGroupCounts,
    std::uint32_t vertexBase, std::uint32_t indexBase) {
    for (std::size_t m = out.modelFirst.size(); m < models.size(); ++m) {
        const auto groups = m < modelGroupCounts.size() ? modelGroupCounts[m] : 0u;
        const auto first = static_cast<std::uint32_t>(out.boxes.size());
        out.modelFirst.push_back(first);
        out.modelGroups.push_back(groups);
        std::vector<caster_cull_detail::Bounds> bounds(groups);
        bool ok = m < modelGroupCounts.size();
        const auto& model = models[m];
        if (std::uint64_t(model.firstMesh) + model.meshCount > meshes.size()
            || std::uint64_t(model.firstMesh) + model.meshCount > meshGroups.size()) ok = false;
        for (std::uint32_t j = 0; ok && j < model.meshCount; ++j) {
            const auto& mesh = meshes[model.firstMesh + j];
            const auto [groupFirst, groupCount] = meshGroups[model.firstMesh + j];
            if (std::uint64_t(groupFirst) + groupCount > groups || mesh.firstIndex < indexBase
                || std::uint64_t(mesh.firstIndex - indexBase) + mesh.indexCount > indices.size()) { ok = false; break; }
            for (std::uint32_t k = 0; k < mesh.indexCount; ++k) {
                const auto vertex = std::uint64_t(mesh.baseVertex) + indices[mesh.firstIndex - indexBase + k];
                if (vertex < vertexBase || vertex - vertexBase >= vertices.size() || vertex - vertexBase >= vertexGroups.size()) {
                    ok = false; break;
                }
                const auto local = vertexGroups[vertex - vertexBase];
                if (local >= groupCount || !bounds[groupFirst + local].Add(vertices[vertex - vertexBase])) { ok = false; break; }
            }
        }
        bool any = false;
        out.boxes.resize(first + std::size_t(groups));
        for (std::uint32_t g = 0; g < groups; ++g) {
            out.boxes[first + g] = bounds[g].Box();
            any = any || out.boxes[first + g].valid;
        }
        out.modelCullable.push_back(ok && any ? 1 : 0);
    }
}

// 组盒子经组矩阵 G（列式 3×4：x、y、z 列与平移，与 SkinGroupPosition 相同）、再经实例 T 后的世界范围，并入 lo/hi。
// 结果含非有限值时返回 false（该实例不裁）。
[[nodiscard]] inline bool UniteSkinnedGroupBox(float (&lo)[3], float (&hi)[3], const float* instance, const float* group,
    const CasterBox& box) noexcept {
    float local[3];
    for (int k = 0; k < 3; ++k)
        local[k] = group[k] * box.center[0] + group[3 + k] * box.center[1] + group[6 + k] * box.center[2] + group[9 + k];
    for (int j = 0; j < 3; ++j) {
        const float centre = instance[4 * j] * local[0] + instance[4 * j + 1] * local[1] + instance[4 * j + 2] * local[2]
            + instance[4 * j + 3];
        float e = 0.0f;
        for (int i = 0; i < 3; ++i) {
            const float a = instance[4 * j] * group[3 * i] + instance[4 * j + 1] * group[3 * i + 1]
                + instance[4 * j + 2] * group[3 * i + 2];
            e += box.half[i] * std::abs(a);
        }
        const float low = centre - e, high = centre + e;
        if (!std::isfinite(low) || !std::isfinite(high)) return false;
        lo[j] = std::min(lo[j], low);
        hi[j] = std::max(hi[j], high);
    }
    return true;
}

[[nodiscard]] inline CasterBox WorldCasterBox(const float (&lo)[3], const float (&hi)[3]) noexcept {
    CasterBox box;
    for (int i = 0; i < 3; ++i) {
        if (!(lo[i] <= hi[i])) return box;
        box.center[i] = 0.5f * (lo[i] + hi[i]);
        box.half[i] = 0.5f * (hi[i] - lo[i]);
    }
    box.valid = true;
    return box;
}

// transform：实例的行主序 3×4（War3RenderModelInstanceV2::transform；世界盒子用 kCasterIdentityTransform）。
// outside = 整个盒子在本级之外，可以不画；不在外时 nearest 是盒子最近（最小）的裁剪 z，供每级按光空间从近到远排序
// （盒子无效或结果非有限时为 +inf，排在最后）。
struct CasterCascadeTest {
    bool outside = false;
    float nearest = std::numeric_limits<float>::infinity();
};

[[nodiscard]] inline CasterCascadeTest TestCasterInCascade(const war3_lighting::Mat4& light, const float* transform,
    const CasterBox& box) noexcept {
    CasterCascadeTest result;
    if (!box.valid) return result;
    float world[3];
    for (int j = 0; j < 3; ++j)
        world[j] = transform[4 * j] * box.center[0] + transform[4 * j + 1] * box.center[1]
            + transform[4 * j + 2] * box.center[2] + transform[4 * j + 3];
    for (int k = 0; k < 3; ++k) {
        const float c = world[0] * light[0][k] + world[1] * light[1][k] + world[2] * light[2][k] + light[3][k];
        float e = 0.0f;
        for (int i = 0; i < 3; ++i) {
            const float m = transform[i] * light[0][k] + transform[4 + i] * light[1][k] + transform[8 + i] * light[2][k];
            e += box.half[i] * std::abs(m);
        }
        // NaN 不满足任何比较，按“不在外”处理。
        if (k < 2) {
            if (c - e > 1.0f + kCasterCullMarginSide || c + e < -1.0f - kCasterCullMarginSide) { result.outside = true; return result; }
        } else {
            if (c - e > 1.0f + kCasterCullMarginFar) { result.outside = true; return result; } // 远端；z 的近端不裁
            if (std::isfinite(c - e)) result.nearest = c - e;
        }
    }
    return result;
}

// 点光裁剪的外接球（核心 PointCasterInRange / PointCasterOnFace 的 center 与 radius）：盒子经实例变换后的世界轴对齐盒子的
// 中心与半对角线。它比变换后的盒子本身大，只会多画。盒子无效或结果非有限时半径为 0，核心按未知处理（总是画）。
[[nodiscard]] inline war3_lighting::Vec4 CasterSphere(const float* transform, const CasterBox& box) noexcept {
    war3_lighting::Vec4 sphere(0.0f, 0.0f, 0.0f, 0.0f);
    if (!box.valid) return sphere;
    float centre[3], half[3];
    for (int j = 0; j < 3; ++j) {
        centre[j] = transform[4 * j] * box.center[0] + transform[4 * j + 1] * box.center[1]
            + transform[4 * j + 2] * box.center[2] + transform[4 * j + 3];
        half[j] = box.half[0] * std::abs(transform[4 * j]) + box.half[1] * std::abs(transform[4 * j + 1])
            + box.half[2] * std::abs(transform[4 * j + 2]);
    }
    const float radius = std::sqrt(half[0] * half[0] + half[1] * half[1] + half[2] * half[2]);
    if (!std::isfinite(centre[0]) || !std::isfinite(centre[1]) || !std::isfinite(centre[2]) || !std::isfinite(radius)) return sphere;
    return war3_lighting::Vec4(centre[0], centre[1], centre[2], radius);
}
[[nodiscard]] inline bool CasterOutsideCascade(const war3_lighting::Mat4& light, const float* transform,
    const CasterBox& box) noexcept {
    return TestCasterInCascade(light, transform, box).outside;
}

} // namespace War3Map::Render
