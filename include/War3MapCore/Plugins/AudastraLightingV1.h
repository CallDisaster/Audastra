#pragma once
// world.lighting 提供者的二进制接口 V1（平台设计 §11.3）。一个官方插件包在清单 contributes.lightingProviders 里登记
// 一个 DLL，导出 AudastraGetLightingProviderV1；编辑器的世界页在 WarVK 光照这类“替换视口光照”的功能开着时，按镜头和
// 地图状态调 evaluate，把结果原样交给渲染后端（四个 V2 结构和近裁剪面）。规矩同渲染后端 V2：
// - 每个结构第一个字段是 structSize，由填写的一方写自己的大小；读的一方只读两边都有的部分。
// - 只传 C 类型和 UTF-8 文字；字符串和缓冲区由调用方持有。
// - 宿主只在界面线程上调用；evaluate 里只读，不碰 GPU，预算 2 ms。
// - 输出由宿主预填（environment = baseEnvironment，sunShadows/terrainLight 是宿主默认值），提供者只改认识的字段，
//   不整块覆盖，这样按旧头文件编的提供者不会清掉新加的尾部字段。

#include "War3MapCore/RenderPluginPointLights.h"
#include "War3MapCore/RenderPluginSunShadows.h"
#include "War3MapCore/RenderPluginTerrainLight.h"
#include "War3MapCore/RenderPluginV2.h"

#include <cstddef>
#include <cstdint>

#if defined(_WIN32)
#define AUDASTRA_LIGHTING_CALL __cdecl
#else
#define AUDASTRA_LIGHTING_CALL
#endif

inline constexpr std::uint32_t kAudastraLightingAbiV1 = 1;
inline constexpr char kAudastraGetLightingProviderV1[] = "AudastraGetLightingProviderV1";

// 日志与问题的级别。
enum AudastraLightingSeverityV1 : int { AUDASTRA_LIGHTING_INFO = 0, AUDASTRA_LIGHTING_WARNING = 1, AUDASTRA_LIGHTING_ERROR = 2 };

// 一盏光：朝向光源的单位方向（= D3DLIGHT9::Direction 取反），直射光（颜色 × 强度，可大于 1），环境光。
struct AudastraSceneLightV1 {
    std::uint32_t structSize;
    float towardLight[3];
    float diffuse[3];
    float ambient[3];
};

// sampleDayNight 的返回位。
inline constexpr std::uint32_t AUDASTRA_DAYNIGHT_UNIT = 1u;
inline constexpr std::uint32_t AUDASTRA_DAYNIGHT_TERRAIN = 2u;

// 宿主给提供者的函数表。context 调用时原样传回；pluginId 由宿主持有。
struct AudastraHostV1 {
    std::uint32_t structSize;
    std::uint32_t abi; // kAudastraLightingAbiV1
    const char* pluginId;
    void* context;
    void (AUDASTRA_LIGHTING_CALL* log)(void* context, int level, const char* text);
    // 右下角通知，来源 plugin:<id>。evaluate 里调用会被丢弃（写一条日志）。
    void (AUDASTRA_LIGHTING_CALL* notify)(void* context, int level, const char* title, const char* text);
    // 本插件设置 <key> 的 JSON 文字。返回需要的字节数（含结尾 0），没有这个键返回 0；buffer 不够时不写。
    std::size_t (AUDASTRA_LIGHTING_CALL* readSetting)(void* context, const char* key, char* buffer, std::size_t size);
    // 状态区（内存里，不存盘，换工程不清；和 Lua 的 audastra.state 是同一张表）。读法同 readSetting。
    std::size_t (AUDASTRA_LIGHTING_CALL* stateGet)(void* context, const char* key, char* buffer, std::size_t size);
    // 写成功返回 0。evaluate 里返回非 0（只读）。
    int (AUDASTRA_LIGHTING_CALL* stateSet)(void* context, const char* key, const char* jsonValue);
    // 状态区或本插件设置每被写一次加 1。
    std::uint64_t (AUDASTRA_LIGHTING_CALL* pluginRevision)(void* context);
    // 本插件自有成员的当前内容（待保存的优先，其次已打开的地图）。返回字节数，没有这个成员返回 0，读不了返回 SIZE_MAX；
    // buffer 不够时不写。
    std::size_t (AUDASTRA_LIGHTING_CALL* readOwnedMember)(void* context, const char* member, void* buffer, std::size_t size);
    // 地形视线求交（世界坐标，direction 为单位向量）。命中返回 1 并写 *hitZ；未命中或没有地形返回 0。
    int (AUDASTRA_LIGHTING_CALL* raycastTerrain)(void* context, const float origin[3], const float direction[3], float maxDistance,
        float* hitZ);
    // 地图的昼夜光，hours 0–24。返回 AUDASTRA_DAYNIGHT_* 位：有值的那一项才写。
    std::uint32_t (AUDASTRA_LIGHTING_CALL* sampleDayNight)(void* context, float hours, AudastraSceneLightV1* unit,
        AudastraSceneLightV1* terrain);
    // 只在 evaluate 里有效：报这一次的问题。code 以“大写插件 id_”开头，否则丢弃。
    void (AUDASTRA_LIGHTING_CALL* addDiagnostic)(void* context, int severity, const char* code, const char* text);
};

struct AudastraLightingInputV1 {
    std::uint32_t structSize;
    std::uint32_t backendCaps;        // 当前后端支持的视口能力（WAR3_RENDER_VIEWPORT_CAP_*）
    std::uint64_t documentRevision;   // 地图数据修订号
    std::uint64_t pluginRevision;     // 本插件状态区和设置的修订号
    std::uint64_t hostDataRevision;   // 经 host 查得到的宿主数据（地形、昼夜光、自有成员）每变一次加 1
    War3RenderCameraV2 camera;        // 将要提交的镜头
    float verticalFovRadians;         // 宿主交给后端的投影的竖直视场
    std::uint32_t viewportWidth;      // 和投影配套的视口像素大小
    std::uint32_t viewportHeight;
    float aspect;                     // 投影的宽高比（游戏投影固定 16:9）；0 表示按视口宽高比
    War3RenderEnvironmentV2 baseEnvironment; // 宿主当前的场景环境（地图自带的雾、静态阴影等）
};

// validMask：哪几项有值；没有值的项用场景原有的光（相当于不替换）。
inline constexpr std::uint32_t AUDASTRA_LIGHTING_ENVIRONMENT = 1u;
inline constexpr std::uint32_t AUDASTRA_LIGHTING_SUN_SHADOWS = 2u;
inline constexpr std::uint32_t AUDASTRA_LIGHTING_TERRAIN_LIGHT = 4u;
inline constexpr std::uint32_t AUDASTRA_LIGHTING_POINT_LIGHTS = 8u;

struct AudastraLightingOutputV1 {
    std::uint32_t structSize;
    std::uint32_t validMask;
    War3RenderEnvironmentV2 environment;    // 宿主预填为 baseEnvironment
    War3RenderSunShadowsV2 sunShadows;      // 宿主预填默认值
    War3RenderTerrainLightV2 terrainLight;  // 宿主预填默认值
    const War3RenderPointLightsV2* pointLights; // 提供者持有，下次 evaluate 或 destroy 之前有效
    // 最小近裁剪面，0 表示不要求。宿主用编辑器自己的投影时，近裁剪面取它；按游戏投影显示时仍用游戏的近裁剪面。
    float minNearClip;
};

struct AudastraLightingProviderV1 {
    std::uint32_t structSize;
    std::uint32_t capabilities; // 保留，填 0
    void* (AUDASTRA_LIGHTING_CALL* create)(const AudastraHostV1* host);
    void (AUDASTRA_LIGHTING_CALL* destroy)(void* self);
    // 0 表示成功；非 0 时宿主这一帧用场景原有的光，提示一次。
    int (AUDASTRA_LIGHTING_CALL* evaluate)(void* self, const AudastraLightingInputV1* input, AudastraLightingOutputV1* output);
};

// DLL 导出：abi 不认识时返回空。返回的表在 DLL 卸载前有效。
// DLL 里按 extern "C" 导出（名字不修饰）。
typedef const AudastraLightingProviderV1* (AUDASTRA_LIGHTING_CALL* AudastraGetLightingProviderV1Fn)(std::uint32_t abi);
