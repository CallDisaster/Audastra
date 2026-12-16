#pragma once

#include "War3MapCore/Render/DayNightLighting.h"
#include "War3MapCore/RenderPluginPointLights.h"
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
#include <string_view>
#include <vector>

namespace War3Map::MapData { struct TerrainGridSnapshot; }

namespace War3Map::Render {

// 世界视口“WarVK 光照预览”：按 WarVK 的规则给地表（grid 格式 2）和模型打光。

// 预览时刻的默认值：命令没有把时钟定住时取 08:00（对战开局）。
inline constexpr float kWarVKPreviewDefaultHours = 8.0f;

// WarVK 点光（命令处理器 pointLight.* 与灯表的规则）。灯按创建顺序排；WarVK 的排序是稳定排序，同分时按这个顺序。
// 公开 id：create 成功才发号，从 1 开始、永不复用；其余命令用 d:<id> 引用。游戏里天气、局部雾、闪电的 create 共用
// 同一个计数器；预览只模拟点光的 create，所以宿主喂给预览的命令流里不放其他 create，引用一律用预览自己发的号。
inline constexpr std::size_t kWarVKPreviewMaxPointLights = 16;
inline constexpr std::uint32_t kWarVKPreviewPointShadowResolution = 1024;
inline constexpr float kWarVKPreviewPointShadowBias = 0.05f;

struct WarVKPreviewPointLight {
    std::uint32_t id = 0; // WarVK 分配的 id
    bool active = true;   // pointLight.setEnabled；关掉的灯留在表里但不画
    std::array<float, 3> position{};
    float range = 1;      // 存的是 max(1, 给定半径)
    std::array<float, 3> color{};
    float intensity = 0;
    float shadowIntensity = 0; // pointLight.setShadowEnabled：1 或 0
};

struct WarVKPreviewPointLights {
    // 两个全局开关与 WarVK 相同：pointLight.create 成功时打开点光；setShadowEnabled(d, b:1) 与
    // setShadowConfig（d:活着的灯;i:分辨率;r:偏移）成功时两个都打开，后者另设分辨率与偏移（不设为 1024、0.05）。
    // 没有命令能关回去。
    bool lightsEnabled = false;
    bool shadowEnabled = false;
    std::uint32_t shadowResolution = kWarVKPreviewPointShadowResolution;
    float shadowBias = kWarVKPreviewPointShadowBias;
    std::uint32_t shadowMaxLights = 1; // 没有命令能改
    std::vector<WarVKPreviewPointLight> lights; // 存活的灯，创建顺序，最多 16 盏
    std::uint32_t nextId = 1;
};

// 按顺序套用 warvk:v1 命令得到的光照输入，后写的覆盖先写的。每条命令的效果与 WarVK 的命令处理器相同，
// WarVK 会拒绝的参数同样不生效并记入 notes。只认光照相关的命令（sun.*、dayNight.*、lightingClock.*、
// lightingCycle.*、csm.*、pointLight.*），其余命令与预览无关，直接略过。
struct WarVKLightingInputs {
    war3_lighting::LightingSettings settings;
    // 命令把时钟定住（Held）时的时刻（0..24，24 记为 0）；没定住为空。
    std::optional<float> heldHours;
    // 第 2b 步（阴影）用：csm.setEnabled 的值（为空即未设置）、csm.setLayout 与 csm.setTuning 的字段。
    std::optional<bool> shadowsEnabled;
    war3_lighting::CsmConfig csm;
    war3_lighting::ReceiverShadowSettings receiver;
    WarVKPreviewPointLights pointLights;
    // 独立时钟一天的秒数（lightingClock.setDayDuration、dayNight.setSpeed 写）；预览按控件的时刻取光，不用它，只为和
    // WarVK 的状态一致（契约测试比较）。
    float dayLengthSeconds = 480.0f;
    std::vector<Diagnostic> notes;
};
[[nodiscard]] WarVKLightingInputs ApplyWarVKLightingCommands(std::span<const std::string> commands);

// 一条命令的结果：Applied 生效（含 isAlive 这类只查询的光照命令）；Rejected WarVK 会拒绝，记进 notes；
// Ignored 不是 warvk:v1 光照命令（别的模块的命令、别的版本），预览不管，WarVK 怎么处理与预览无关。
enum class WarVKPreviewCommandOutcome { Applied, Rejected, Ignored };
// 套用一条命令（ApplyWarVKLightingCommands 逐条调它）。线格式的规则与 WarVK 的命令处理器相同：整条最长 512 字节、
// 只许可见 ASCII、不许空段、参数最多 16 个；数字只认严格写法（整数没有前导 0、没有 +、没有 -0；实数要有整数部分、
// 小数点后要有数字、没有 +、不是十六进制，超出 float 范围算拒绝）。
WarVKPreviewCommandOutcome ApplyWarVKLightingCommand(WarVKLightingInputs& inputs, std::string_view command);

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

// 预览的点光灯表（RenderPluginPointLights.h）：活着且开着的灯按创建顺序，两个全局开关、立方阴影边长与偏移照抄。
// 插件对位置（1e7）、半径（1e6）、颜色与强度（1e4）有安全上限，WarVK 没有：超界或非有限的那一盏不交给插件，
// 在 notes 里记一条提醒（WARVK_PREVIEW_POINT_LIGHT_RANGE）点名是哪盏，其余照传。一盏灯都没放且没启用时为空。
[[nodiscard]] std::optional<War3RenderPointLightsV2> WarVKPreviewPointLightList(const WarVKPreviewPointLights& lights,
    std::vector<Diagnostic>* notes = nullptr);

// 游戏取阴影地面高度的 15 条视线穿过的屏幕点：视口里像素中心的 NDC，和 WarVK 选像素的写法逐位相同（float 运算，
// ix = int(X + fx·W) 夹在 0..W-1，ndc = (ix + 0.5 − X) / W · 2 − 1，y 向上），fx 取 0.30、0.40、0.50、0.60、0.70，
// fy 自上而下取 0.40、0.50、0.60，先行后列。宽高不为正时为空。契约期望值见 sdk/plugins/contracts/world.lighting/。
[[nodiscard]] std::vector<std::array<float, 2>> WarVKGroundProbeNdc(float x, float y, float width, float height);

// 这 15 条视线本身（世界坐标的起点 = 镜头位置、单位方向），按插件的镜头约定（与 ComputeSceneCamera 相同的 eye/target、
// Z 向上、RH 透视）由镜头参数直接算出。参数无效时为空。world.lighting 提供者用它和宿主的 raycastTerrain 求地面高度。
struct WarVKGroundProbeRay {
    std::array<double, 3> origin{};
    std::array<double, 3> direction{};
};
[[nodiscard]] std::vector<WarVKGroundProbeRay> WarVKGroundProbeRays(const War3RenderCameraV2& camera, double verticalFovRadians,
    double aspect, float viewportWidth, float viewportHeight);

// 级联斜投影用的地面高度：WarVKGroundProbeNdc 的 15 条视线与地形求交，命中的高度交给 WarVKShadowGroundMedian。
// 视线按插件的镜头约定（与 ComputeSceneCamera 相同的 eye/target、Z 向上、RH 透视）由镜头参数直接算出，跟随将要提交的
// 镜头而不是已完成的帧。verticalFovRadians、aspect 为实际交给插件的投影（游戏投影或默认 45° 与视口宽高比），
// viewportWidth/Height 是视口的像素大小（选像素用）。
[[nodiscard]] std::optional<float> WarVKShadowGroundHint(const MapData::TerrainGridSnapshot& terrain,
    const War3RenderCameraV2& camera, double verticalFovRadians, double aspect, float viewportWidth, float viewportHeight);

// 命中高度的中位数，与 WarVK 相同：至少 5 条，排序后取 heights[n/2]（偶数条取中间两条里较高的那条），否则为空。
[[nodiscard]] std::optional<float> WarVKShadowGroundMedian(std::vector<float> heights);

} // namespace War3Map::Render
