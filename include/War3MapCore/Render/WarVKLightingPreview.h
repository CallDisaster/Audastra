#pragma once

#include "War3MapCore/Render/DayNightLighting.h"
#include "War3MapCore/RenderPluginV2.h"
#include "War3MapCore/Types.h"

#include "wlc_csm.h"
#include "wlc_receiver.h"
#include "wlc_sun.h"

#include <array>
#include <optional>
#include <span>
#include <string>
#include <vector>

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
// 环境光 = D3DRS_AMBIENT + sunAmbient。环境光覆盖开着时 D3DRS_AMBIENT 取覆盖色按 8 位量化后的值，否则取地图这一时刻
// 单位昼夜光的环境光（游戏里地形是否同样取它尚未核对）。mapUnitLight 为空时用默认中性光。颜色夹到插件接受的 0..16。
[[nodiscard]] War3RenderEnvironmentV2 WarVKPreviewEnvironment(const war3_lighting::WorldLighting& world,
    const SceneLight* mapUnitLight, const War3RenderEnvironmentV2& base);

} // namespace War3Map::Render
