#pragma once
// 太阳阴影（RenderPluginSunShadows.h）：WarVK 的级联阴影，只有 Vulkan 后端有。
// 每帧先把投射物画进 D32 阴影图数组（每级一层），世界画完后用 WarVK 光照核心的全屏接收端乘上阴影。
#include "VulkanScene.h"
#include "wlc_caster.h"
#include "wlc_csm.h"
#include "wlc_receiver.h"

#include <array>
#include <map>

namespace War3Map::Render {

// 1.27a 模型层的 Alpha 测试（D3DRS_ALPHAREF，GREATEREQUAL）：透明层 192，混合层 4；开着 Alpha 测试的层都投影。
constexpr float kTransparentAlphaRef = 192.0f / 255.0f;
constexpr float kBlendAlphaRef = 4.0f / 255.0f;

// 一级投射物的绘制：命令缓冲、本级级联与阴影图边长；draws 累计本级发出的 draw 次数。
struct VulkanScene::ShadowCasterPass {
    VkCommandBuffer commands = VK_NULL_HANDLE;
    const war3_lighting::CsmData* csm = nullptr;
    std::uint32_t cascade = 0, resolution = 0;
    std::uint32_t draws = 0, skinnedDraws = 0;
    // 排序开着时每级分两遍画模型：先不透明（没有 Alpha 测试）的，再 Alpha 测试的；All = 一遍全画。
    enum class Phase : std::uint8_t { All, Opaque, AlphaTested };
    Phase phase = Phase::All;
    // 本次 draw 的推常量（80 字节，wlc_shadow_caster.glsl 的 push_block），按投射物种类打包后推送。
    void Push(VulkanScene& scene, bool terrain, bool alphaTested, float alphaRef) const;
};

// 逐级联裁剪的本帧数字：只写进测试输出与探针日志（LogShadowCull），不进 ABI。
struct VulkanScene::ShadowCullStats {
    bool enabled = false;
    bool sorted = false;                 // 每级按光空间从近到远排序（AUDASTRA_SUN_SHADOW_SORT=0 时关，只在裁剪开着时有）
    std::uint32_t affineMask = 0;
    std::array<std::uint32_t, 4> considered{}, passed{}, draws{};
    std::uint32_t skinnedInstances = 0, skinnedDraws = 0;
    std::uint32_t skinnedBoxes = 0;      // 本帧求了世界盒子的蒙皮实例（可见且模型可裁）
    std::uint64_t skinnedGroups = 0;     // 这些实例合计的组数（平均组数 = skinnedGroups / skinnedBoxes）
    std::uint32_t uncullableBatches = 0; // 缺盒子或实例副本、姿态版本对不上、实例段越界的批次
    long long microseconds = 0;          // 求盒子、判定与拷贝的 CPU 时间
    long long groupMicroseconds = 0;     // 其中求蒙皮实例世界盒子的时间
    long long sortNanoseconds = 0;       // 其中排序的时间
};

struct VulkanScene::SunShadows {
    enum class Caster : std::uint8_t { Terrain, Model, Skin };

    War3RenderSunShadowsV2 settings{sizeof(War3RenderSunShadowsV2)};
    std::uint64_t revision = 0;
    war3_lighting::CsmCalculator csm;
    std::uint64_t frameSerial = 0;
    war3_lighting::CsmData data;

    // 阴影图：D32_SFLOAT 二维数组，层数 = 级数；每层一个渲染用视图，另一个数组视图供接收端取样。
    VkImage map = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView arrayView = VK_NULL_HANDLE;
    std::array<VkImageView, 4> layerViews{};
    std::uint32_t resolution = 0, layers = 0;
    std::uint32_t requestedResolution = 0, requestedLayers = 0; // 上次按设置尝试建的尺寸，失败后不每帧重试
    // 接收端读的世界颜色：主 pass 画完后从颜色目标拷过来（接收端写回颜色目标，不能同时读）。
    Image color;

    VkSampler rawSampler = VK_NULL_HANDLE, compareSampler = VK_NULL_HANDLE;
    std::uint32_t compareMode = 2; // 1 = 线性比较，2 = 先比较 2×2 再插值
    VkDescriptorSetLayout casterSetLayout = VK_NULL_HANDLE, receiverSetLayout = VK_NULL_HANDLE;
    VkPipelineLayout casterLayout = VK_NULL_HANDLE, receiverLayout = VK_NULL_HANDLE;
    std::array<VkShaderModule, 3> casterShaders{}; // Terrain、Model、Skin
    VkShaderModule alphaShader = VK_NULL_HANDLE, fullscreenShader = VK_NULL_HANDLE, receiverShader = VK_NULL_HANDLE;
    std::map<std::uint32_t, VkPipeline> casterPipelines;
    VkPipeline receiverPipeline = VK_NULL_HANDLE;
    bool objects = false;     // 布局、着色器与采样器已建
    bool supported = false;   // 设备能画（深度夹紧、深度采样）

    [[nodiscard]] bool Active() const noexcept { return settings.enabled != 0; }
    VkPipeline CasterPipeline(VulkanScene& scene, Caster caster, bool alphaTested);
    HRESULT CreateObjects(VulkanScene& scene);
    // 建 resolution² × layers 的阴影图与视图；失败时什么都不留。
    HRESULT CreateMap(VulkanScene& scene, std::uint32_t resolution, std::uint32_t layers);
    void DestroyMap(VulkanScene& scene) noexcept;
    void Destroy(VulkanScene& scene) noexcept;
};

} // namespace War3Map::Render
