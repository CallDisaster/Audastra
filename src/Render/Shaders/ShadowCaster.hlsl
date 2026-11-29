// 太阳阴影的投射物顶点着色器（只有 Vulkan 编译，不翻转 Y）：地表 grid 基础层、静态模型、蒙皮模型。
// 世界位置用与主画面同一组函数求出，再乘本级联的 lightViewProj。输出约定与 WarVK 光照核心的
// wlc_shadow_caster.frag 相同：location 0 贴图坐标（Alpha 测试用）、location 1 变换前的模型空间位置（哈希 Alpha 用）。
// 阴影图用负高度视口画（第 0 行是 NDC y = +1），接收端按同一约定取样，所以这里不加 -fvk-invert-y。
#include "SkinModel.hlsl"
#include "../WarVKLighting/shaders/wlc_shadow_caster_interface.h"

// 推常量与 wlc_shadow_caster.glsl 的 push_block 逐字节相同（80 字节，lightViewProj 为 D3D 行向量矩阵）。
struct ShadowCasterPush {
    row_major float4x4 lightViewProj;
    uint flags;
    float alphaRef;
    float terrainDepthBias;
    uint reserved;
};
[[vk::push_constant]] ShadowCasterPush casterPush;

struct ShadowCasterOutput {
    float4 position : SV_POSITION;
    [[vk::location(0)]] float2 uv : TEXCOORD0;
    [[vk::location(1)]] float3 surface : TEXCOORD1;
};

// 世界位置 → 本级联的裁剪坐标。地表投射物沿光线往远处推 terrainDepthBias，照搬 WarVK 光照核心
// wlc_shadow_caster_bias.glsl 的 applyTerrainDepthBias（出自 WarVK war3_shadow_caster_vert.vert）：
// 不在这里夹紧，大三角形一个顶点被夹会让整片深度倾斜；管线逐片元夹紧深度。
float4 ShadowCasterClip(float3 world) {
    float4 clip = mul(float4(world, 1.0), casterPush.lightViewProj);
    if ((casterPush.flags & WAR3_SHADOW_CASTER_FLAG_STAGE1_TERRAIN) != 0u && casterPush.terrainDepthBias > 0.0 && clip.w > 0.0)
        clip.z += casterPush.terrainDepthBias * clip.w;
    return clip;
}

// 主画面丢弃整个网格（GEOA 为 0、动态材质层 alpha 为 0）时，投射物整片移到视口外，同样不投影。
static const float4 kShadowCasterHidden = float4(2.0, 2.0, 0.5, 1.0);

ShadowCasterOutput VSShadowTerrainGrid(uint vertexId : SV_VertexID) {
    TerrainGridGround ground = terrainGroundGrid[TerrainGridBaseIndex(vertexId)];
    ShadowCasterOutput output;
    output.position = ShadowCasterClip(float3(ground.x, ground.y, ground.groundZ));
    output.uv = float2(0.0, 0.0);
    output.surface = float3(ground.x, ground.y, ground.groundZ);
    return output;
}

ShadowCasterOutput VSShadowModel(ModelInput input) {
    ShadowCasterOutput output;
    output.position = ShadowCasterClip(ModelWorldPosition(input.position, input.row0, input.row1, input.row2));
    output.uv = input.uv;
    output.surface = input.position;
    return output;
}

ShadowCasterOutput VSShadowSkinnedModel(SkinInput input) {
    ShadowCasterOutput output;
    float3 local = SkinGroupPosition(SkinGroupOf(input), input.position);
    output.position = ShadowCasterClip(ModelWorldPosition(local, input.row0, input.row1, input.row2));
    output.uv = hasDynamicMaterialStates != 0 ? SkinMaterialUv(input) : input.uv;
    output.surface = input.position;
    if (SkinOpacity(input) <= 0.0 || (hasDynamicMaterialAlphas != 0 && SkinLayerAlpha(input) == 0.0))
        output.position = kShadowCasterHidden;
    return output;
}
