#pragma once
// 太阳阴影（RenderPluginSunShadows.h）：WarVK 的级联阴影，只有 Vulkan 后端有。
// 每帧先把投射物画进 D32 阴影图数组（每级一层），世界画完后用 WarVK 光照核心的全屏接收端乘上阴影。
#include "VulkanScene.h"
#include "wlc_caster.h"
#include "wlc_csm.h"
#include "wlc_point.h"
#include "wlc_receiver.h"

#include <DirectXMath.h>
#include <array>
#include <cstring>
#include <map>

namespace War3Map::Render {

// D3D 行向量矩阵原样换成核心的 Mat4（两者布局相同）。
[[nodiscard]] inline war3_lighting::Mat4 ToMat4(const DirectX::XMFLOAT4X4& matrix) noexcept {
    static_assert(sizeof(war3_lighting::Mat4) == sizeof(DirectX::XMFLOAT4X4), "D3D row-vector matrices");
    war3_lighting::Mat4 result;
    std::memcpy(&result, &matrix, sizeof(result));
    return result;
}
[[nodiscard]] inline DirectX::XMFLOAT4X4 InverseMatrix(const DirectX::XMFLOAT4X4& matrix) noexcept {
    DirectX::XMFLOAT4X4 result;
    DirectX::XMStoreFloat4x4(&result, DirectX::XMMatrixInverse(nullptr, DirectX::XMLoadFloat4x4(&matrix)));
    return result;
}
// 编进头文件的 SPIR-V（DXC 给字节数组，glslang 给 32 位字数组）。
template<class Word, std::size_t Count>
[[nodiscard]] VkShaderModuleCreateInfo ShaderModuleInfo(const Word (&code)[Count]) noexcept {
    static_assert(sizeof(Word) == 1 || sizeof(Word) == 4);
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = sizeof(code);
    info.pCode = reinterpret_cast<const std::uint32_t*>(code);
    return info;
}

// 1.27a 模型层的 Alpha 测试（D3DRS_ALPHAREF，GREATEREQUAL）：透明层 192，混合层 4；开着 Alpha 测试的层都投影。
constexpr float kTransparentAlphaRef = 192.0f / 255.0f;
constexpr float kBlendAlphaRef = 4.0f / 255.0f;

// 投射物的裁剪槽：太阳阴影第 0..3 级，点光第 i 盏投影灯的第 f 面为 kPointCasterSlot0 + 6i + f。
constexpr std::uint32_t kPointCasterSlot0 = 4;
constexpr std::uint32_t kCasterCullSlots = kPointCasterSlot0 + war3_lighting::kMaxPointShadowLights * war3_lighting::kPointShadowFaces;

// 一层投射物的绘制：命令缓冲、本级级联（或点光的灯与面）与阴影图边长；draws 累计本层发出的 draw 次数。
struct VulkanScene::ShadowCasterPass {
    VkCommandBuffer commands = VK_NULL_HANDLE;
    const war3_lighting::CsmData* csm = nullptr;
    std::uint32_t cascade = 0, resolution = 0;
    std::uint32_t draws = 0, skinnedDraws = 0;
    // 排序开着时每层分两遍画模型：先不透明（没有 Alpha 测试）的，再 Alpha 测试的；All = 一遍全画。
    enum class Phase : std::uint8_t { All, Opaque, AlphaTested };
    Phase phase = Phase::All;
    // 点光立方面（point 非空时）：本帧规划里第 light 盏投影灯的第 face 面；resolution 是实际面边长（减半后的）。
    const war3_lighting::PointShadowPlan* point = nullptr;
    std::uint32_t light = 0, face = 0;
    [[nodiscard]] std::uint32_t Slot() const noexcept {
        return point ? kPointCasterSlot0 + light * war3_lighting::kPointShadowFaces + face : cascade;
    }
    // 本次 draw 的推常量：太阳 80 字节（wlc_shadow_caster.glsl），点光 96 字节（wlc_shadow_caster_point.frag），
    // 按投射物种类打包后推送；点光的面边长填实际值。
    void Push(VulkanScene& scene, bool terrain, bool alphaTested, float alphaRef) const;
    [[nodiscard]] VkPipelineLayout Layout(const VulkanScene& scene) const noexcept;
};

// 逐级联裁剪的本帧数字：只写进测试输出与探针日志（LogShadowCull），不进 ABI。
struct VulkanScene::ShadowCullStats {
    bool enabled = false;
    bool sorted = false;                 // 每级按光空间从近到远排序（AUDASTRA_SUN_SHADOW_SORT=0 时关，只在裁剪开着时有）
    std::uint32_t affineMask = 0;
    std::array<std::uint32_t, 4> considered{}, passed{}, draws{};
    std::uint32_t pointConsidered = 0, pointPassed = 0, pointDraws = 0; // 点光各灯各面合计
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
    // 点光立方面的投射物（点光与太阳共用投射物的顶点着色器与描述符布局）：每个投射物都挂 wlc_shadow_caster_point.frag，
    // 推常量范围 96 字节。
    VkShaderModule pointShader = VK_NULL_HANDLE;
    VkPipelineLayout pointCasterLayout = VK_NULL_HANDLE;
    std::map<std::uint32_t, VkPipeline> casterPipelines;
    VkPipeline receiverPipeline = VK_NULL_HANDLE;
    bool objects = false;     // 布局、着色器与采样器已建
    bool supported = false;   // 设备能画（深度夹紧、深度采样）

    [[nodiscard]] bool Active() const noexcept { return settings.enabled != 0; }
    // point：点光立方面的管线（不翻转视口、没有管线深度偏移、片元着色器写径向深度）。
    VkPipeline CasterPipeline(VulkanScene& scene, Caster caster, bool alphaTested, bool point = false);
    HRESULT CreateObjects(VulkanScene& scene);
    // 全屏接收端管线（全屏三角形、无深度、写颜色目标）：太阳的与带点光的只差片元着色器与描述符布局。
    VkResult CreateReceiverPipeline(VulkanScene& scene, VkShaderModule fragment, VkPipelineLayout layout, VkPipeline& output) const;
    // 建 resolution² × layers 的阴影图与视图；失败时什么都不留。
    HRESULT CreateMap(VulkanScene& scene, std::uint32_t resolution, std::uint32_t layers);
    void DestroyMap(VulkanScene& scene) noexcept;
    void Destroy(VulkanScene& scene) noexcept;
};

} // namespace War3Map::Render
