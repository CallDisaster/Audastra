#pragma once

#include "War3MapCore/Render/DayNightLighting.h"
#include "War3MapCore/RenderPluginSunShadows.h"
#include "War3MapCore/RenderPluginTerrainLight.h"
#include "War3MapCore/RenderPluginV2.h"
#include "War3MapCore/Types.h"

#include "wlc_csm.h"
#include "wlc_receiver.h"
#include "wlc_sun.h"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace War3Map::MapData { struct TerrainGridSnapshot; }

namespace War3Map::Render {

// 世界视口“WarVK 光照预览”：按 WarVK 的规则给地表（grid 格式 2）和模型打光。

// 预览时刻的默认值：命令没有把时钟定住时取 08:00（对战开局）。
inline constexpr float kWarVKPreviewDefaultHours = 8.0f;

// 按顺序套用 warvk:v1 命令得到的光照输入，后写的覆盖先写的。每条命令的效果与 WarVK 的命令处理器相同，
// WarVK 会拒绝的参数同样不生效并记入 notes。只认光照相关的命令（sun.*、dayNight.*、lightingClock.*、
// lightingCycle.*、csm.*），其余命令与预览无关，直接略过。
struct WarVKLightingInputs {
    war3_lighting::LightingSettings settings;
    // 命令把时钟定住（Held）时的时刻（0..24，24 记为 0）；没定住为空。
    std::optional<float> heldHours;
    // 第 2b 步（阴影）用：csm.setEnabled 的值（为空即未设置）、csm.setLayout 与 csm.setTuning 的字段。
    std::optional<bool> shadowsEnabled;
    war3_lighting::CsmConfig csm;
    war3_lighting::ReceiverShadowSettings receiver;
    std::vector<Diagnostic> notes;
};
[[nodiscard]] WarVKLightingInputs ApplyWarVKLightingCommands(std::span<const std::string> commands);

// 预览时刻：命令定住的时刻优先，否则 08:00。
[[nodiscard]] float WarVKPreviewDefaultHours(const WarVKLightingInputs& inputs) noexcept;

// 一帧的光（WarVK 光照核心）：time01 = 时刻 / 24，不论时钟模式都直接用它。
[[nodiscard]] war3_lighting::FrameLight ResolveWarVKPreviewLight(const WarVKLightingInputs& inputs, float hours);

// 预览的场景光照，地表格式 2 与模型共用；雾与静态阴影照抄 base。
// - 太阳替换光 0（sunMode 2）：光向 = −sunDirection，直射光 = sunColor；
// - 太阳关闭（sunMode 1）：没有直射光，只剩环境光；
// - 太阳方向或颜色无效（sunMode 0，游戏用自己的光 0）：光向与直射光取地图这一时刻的单位昼夜光。
// 环境光 = D3DRS_AMBIENT + 光 0 的环境光（与 1.27a 固定管线相同）：
// - D3DRS_AMBIENT：1.27a 自己从不设，为 0；环境光覆盖开着时 WarVK 换成覆盖色，取其 8 位量化后的值；
// - 光 0 的环境光：sunMode 2 时是 sunAmbient（地表与模型相同）；否则是游戏自己的光 0，即地图这一时刻的单位昼夜环境光。
// 这是模型的光；sunMode 不是 2 时地表另有自己的光，见 WarVKPreviewTerrainLight。
// mapUnitLight 为空时用默认中性光。颜色夹到插件接受的 0..16。
[[nodiscard]] War3RenderEnvironmentV2 WarVKPreviewEnvironment(const war3_lighting::WorldLighting& world,
    const SceneLight* mapUnitLight, const War3RenderEnvironmentV2& base);

// 预览的地表光（RenderPluginTerrainLight.h，只作用于格式 2 地表）。1.27a 画地表时另设一次光 0，取地形昼夜光：
// - sunMode 2：WarVK 把两遍的光 0 都换成太阳，地表与模型相同，返回空（地表用 WarVKPreviewEnvironment 的光）；
// - sunMode 1：直射为 0，环境光 = D3DRS_AMBIENT + 地形昼夜环境光；
// - sunMode 0：光向、直射与环境光取地形昼夜光，环境光再加 D3DRS_AMBIENT。
// mapTerrainLight 为空或光向朝下时用与格式 1 烘焙地表相同的默认中性光（TerrainLightingFrom）。颜色夹到 0..16。
[[nodiscard]] std::optional<War3RenderTerrainLightV2> WarVKPreviewTerrainLight(const war3_lighting::WorldLighting& world,
    const SceneLight* mapTerrainLight);

// 预览这一刻的太阳阴影设置（RenderPluginSunShadows.h）：
// - 投影光向、强度与色调取自这一刻的太阳周期，接收端的备用光向取自打光设置里的太阳方向；
// - 级数、距离取自 csm.setLayout，接收端偏移与级联过渡取自 csm.setTuning；
// - csm.setEnabled 关掉时 enabled=0，插件不画（WarVK 同样不画）；
// - groundHint 是镜头视线中部的地面高度（WarVKShadowGroundHint），为空则不给；debugMode 0..3 照 WarVK 的阴影调试模式。
[[nodiscard]] War3RenderSunShadowsV2 WarVKPreviewSunShadows(const WarVKLightingInputs& inputs,
    const war3_lighting::FrameLight& light, std::optional<float> groundHint, std::uint32_t debugMode = 0);

// 级联斜投影用的地面高度：屏幕 x 取 0.30、0.40、0.50、0.60、0.70，y 自上而下取 0.40、0.50、0.60，共 15 条视线与地形
// 求交，命中的高度交给 WarVKShadowGroundMedian。视线按插件的镜头约定（与 ComputeSceneCamera 相同的
// eye/target、Z 向上、RH 透视）由镜头参数直接算出，跟随将要提交的镜头而不是已完成的帧。
// verticalFovRadians、aspect 为实际交给插件的投影（游戏投影或默认 45° 与视口宽高比）。
[[nodiscard]] std::optional<float> WarVKShadowGroundHint(const MapData::TerrainGridSnapshot& terrain,
    const War3RenderCameraV2& camera, double verticalFovRadians, double aspect);

// 命中高度的中位数，与 WarVK 相同：至少 5 条，排序后取 heights[n/2]（偶数条取中间两条里较高的那条），否则为空。
[[nodiscard]] std::optional<float> WarVKShadowGroundMedian(std::vector<float> heights);

} // namespace War3Map::Render
