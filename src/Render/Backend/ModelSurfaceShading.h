#pragma once
// 两个渲染后端共用：Scene.hlsl 的 ModelLayer 常量布局、表面材质参数填法，以及场景与天空层的镜头矩阵。
// 各后端只负责把五张图绑到 t12..t16、把常量写进 b2，算法只在这里一份。
#include "War3MapCore/RenderPluginSurfaceMaterial.h"
#include "War3MapCore/RenderPluginV2.h"
#include "War3MapCore/RenderPluginViewportLighting.h"
#include <DirectXMath.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace War3Map::Render {

// 与 Scene.hlsl 的 ModelLayer 常量布局一致；后半是表面材质，surface=0 时着色器走旧路径。
struct ModelLayerConstants {
    float alpha; std::uint32_t filterMode, flags, textured;
    std::uint32_t surface = 0, hasNormal = 0, hasOrm = 0; float normalScale = 1;
    float normalYSign = -1, roughness = 1, metallic = 0, occlusion = 1;
    float specular = 1, eye[3]{};
    std::uint32_t hasDetailNormal = 0, hasDetailOrm = 0; float detailRepeat = 0, detailStrength = 0;
    float detailMean[2]{1, 1};
    std::uint32_t hasDetailAlbedo = 0; float detailAlbedoMean = 1;
};
static_assert(sizeof(ModelLayerConstants) == 96);

// 表面材质的五张图：法线、ORM、细节法线、细节 ORM、细节颜色（t12..t16 的顺序）。
constexpr std::size_t kModelSurfaceTextures = 5;
using ModelSurfaceTextureIndices = std::array<std::uint32_t, kModelSurfaceTextures>;

// 只给不透明与透明测试层、且受光照的层着色；混合/叠加/调制层与无光照层照旧。
[[nodiscard]] inline bool SurfaceShadesLayer(const War3RenderModelLayerV2& layer) noexcept {
    return layer.filterMode <= 1 && (layer.flags & WAR3_RENDER_MODEL_UNSHADED) == 0;
}

[[nodiscard]] inline ModelSurfaceTextureIndices SurfaceTextureIndices(const War3RenderModelSurfaceV2& surface) noexcept {
    return {surface.normalTexture, surface.ormTexture, surface.detailNormalTexture, surface.detailOrmTexture,
        surface.detailAlbedoTexture};
}

// present[i] 为第 i 张图实际绑上；一张都没有时不改常量（该层照旧着色）。
inline void FillSurfaceConstants(const War3RenderModelSurfaceV2& surface,
    const std::array<bool, kModelSurfaceTextures>& present, const float (&eye)[3], ModelLayerConstants& values) noexcept {
    if (std::none_of(present.begin(), present.end(), [](bool bound) { return bound; })) return;
    values.surface = 1; values.hasNormal = present[0] ? 1u : 0u; values.hasOrm = present[1] ? 1u : 0u;
    values.normalScale = surface.normalScale; values.normalYSign = surface.normalYSign;
    values.roughness = surface.roughness; values.metallic = surface.metallic;
    values.occlusion = surface.occlusion; values.specular = surface.specular;
    std::copy(std::begin(eye), std::end(eye), values.eye);
    values.hasDetailNormal = present[2] ? 1u : 0u; values.hasDetailOrm = present[3] ? 1u : 0u;
    values.detailRepeat = 1.0f / surface.detailScale; values.detailStrength = surface.detailStrength;
    values.detailMean[0] = surface.detailOrmMean[0]; values.detailMean[1] = surface.detailOrmMean[1];
    values.hasDetailAlbedo = present[4] ? 1u : 0u; values.detailAlbedoMean = surface.detailAlbedoMean;
}

// 场景镜头：行主序视图投影矩阵（与 Scene.hlsl 的 row_major 一致）、天空层矩阵（以镜头为原点，同一朝向和投影）
// 与镜头的世界位置。两后端用同一份 DirectXMath 运算，矩阵逐位相同。
// view、projection 是 scene 的两个因子（太阳阴影的级联与接收端用），scene = view × projection 与原先同一次乘法。
struct SceneCameraMatrices {
    DirectX::XMFLOAT4X4 scene, sky, view, projection;
    float eye[3];
};
// projection 为 setCameraProjection 设定的投影；空或 DEFAULT 为旧投影（竖直 45°、按目标宽高比、near 1、far 1e6）。
// 天空层用同一视场与宽高比，但保留旧 near/far：天空模型远大于游戏 far，画完又清深度，深度精度无关紧要。
[[nodiscard]] inline SceneCameraMatrices ComputeSceneCamera(const War3RenderCameraV2& camera,
    std::uint32_t width, std::uint32_t height, const War3RenderCameraProjectionV2* projection = nullptr) noexcept {
    using namespace DirectX;
    const auto target = XMVectorSet(camera.targetX, camera.targetY, camera.targetZ, 1);
    const auto eye = XMVectorAdd(target, XMVectorSet(camera.distance * std::cos(camera.pitchRadians) * std::cos(camera.yawRadians),
        camera.distance * std::cos(camera.pitchRadians) * std::sin(camera.yawRadians), camera.distance * std::sin(camera.pitchRadians), 0));
    const auto up = XMVectorSet(0, 0, 1, 0);
    const bool custom = projection && projection->mode == WAR3_RENDER_PROJECTION_PERSPECTIVE;
    const float fov = custom ? projection->verticalFovRadians : XM_PIDIV4;
    const float aspect = custom && projection->aspect > 0 ? projection->aspect
        : static_cast<float>(width) / static_cast<float>(height);
    const auto sceneProjection = custom ? XMMatrixPerspectiveFovRH(fov, aspect, projection->nearZ, projection->farZ)
        : XMMatrixPerspectiveFovRH(fov, aspect, 1.0f, 1000000.0f);
    const auto skyProjection = XMMatrixPerspectiveFovRH(fov, aspect, 1.0f, 1000000.0f);
    SceneCameraMatrices result{};
    const auto view = XMMatrixLookAtRH(eye, target, up);
    XMStoreFloat4x4(&result.scene, view * sceneProjection);
    XMStoreFloat4x4(&result.view, view);
    XMStoreFloat4x4(&result.projection, sceneProjection);
    XMStoreFloat4x4(&result.sky, XMMatrixLookAtRH(XMVectorZero(), XMVectorSubtract(target, eye), up) * skyProjection);
    result.eye[0] = XMVectorGetX(eye); result.eye[1] = XMVectorGetY(eye); result.eye[2] = XMVectorGetZ(eye);
    return result;
}

} // namespace War3Map::Render
