#pragma once

#include "War3MapCore/Render/TerrainGroundMesh.h"
#include "War3MapCore/Render/TerrainMaterials.h"

namespace War3Map::Render {

// UI/MiscData.txt [Water] 的 MinDepth、DeepLevel、MaxDepth；读不到时用 1.27a 的值。
struct TerrainWaterDepths {
    float minimum = 10, deep = 64, maximum = 72;
};

using TerrainWaterRampTable = std::array<std::array<std::uint8_t, 4>, 256>;

// 1.27a 按水深取色的 256 级色带（与 Game.dll 逐级相同，含截断）：minimum..deep 从浅水最小色到最大色，
// deep..maximum 从深水最小色到最大色。水面顶点的级 = trunc(clamp((水深-minimum)/(maximum-minimum)) * 255)。
// 深度须满足 minimum < deep < maximum，否则改用默认深度。
[[nodiscard]] TerrainWaterRampTable TerrainWaterRamp(const WaterMaterialDefinition& definition, const TerrainWaterDepths& depths = {});

// 一个地形集的水面动画：Water.slk 的全部帧与原有各级，供渲染插件的动态水面（RenderPluginTerrainWater.h）使用。
struct TerrainWaterAnimation {
    std::uint32_t cells = 1;      // 一张贴图铺 cells×cells 格
    std::uint32_t frameCount = 0, mipCount = 0;
    double framesPerSecond = 0;   // texRate
    std::int32_t frameOffset = 0; // texOffset
    bool lighting = false;        // Water.slk lighting：水面乘地表的光
    std::array<float, 3> light{1, 1, 1}; // 地表光已烘焙进顶点色时，宿主乘进色带的光（法线恒朝上）；lighting 为 false 时不用
    TerrainWaterDepths depths;
    TerrainWaterRampTable ramp{}; // 已乘地图的水面颜色
    std::vector<Image::DecodedImage> levels; // frame * mipCount + level；各帧同一级尺寸相同
    std::string firstFramePath;
    [[nodiscard]] std::size_t RgbaByteCount() const noexcept {
        std::size_t bytes = 0;
        for (const auto& level : levels) bytes += level.rgba.size();
        return bytes;
    }
};

// 读取全部帧。任一帧缺失、损坏或与首帧尺寸不同时失败（调用方退回静态水面）；超过插件上限的大贴图从较小的级开始用。
// tint 是地图设置的水面颜色（SetWaterBaseColor，RGBA）。
[[nodiscard]] Result<TerrainWaterAnimation> LoadTerrainWaterAnimation(const WaterMaterialDefinition& definition,
    const Resources::ResourceResolver& resolver, const TerrainWaterDepths& depths = {},
    const std::array<std::uint8_t, 4>& tint = {255, 255, 255, 255}, const TerrainMaterialLimits& limits = {});

// seconds 时刻显示的帧，与 1.27a 相同：trunc(frac(t / (帧数/texRate)) * 帧数) + texOffset，对帧数取余；不在帧间混合。
[[nodiscard]] std::uint32_t TerrainWaterFrameAt(const TerrainWaterAnimation& water, double seconds) noexcept;

// 法线朝上的水面受到的地形光（与地表顶点色烘焙同一组光）；光照关闭时为 1。
[[nodiscard]] std::array<float, 3> TerrainWaterLight(const TerrainLighting& lighting) noexcept;

} // namespace War3Map::Render
