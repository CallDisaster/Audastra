#pragma once
// 点光与立方阴影（RenderPluginPointLights.h）：WarVK 的点光，只有 Vulkan 后端有。
// 每帧按镜头位置给灯表排序（核心 RankPointLights）、规划立方阴影（PlanPointShadows）；投射物画进 D32 立方体数组，
// 世界画完后在太阳阴影的同一遍全屏接收端（wlc_receiver.frag）里加上点光。太阳阴影关着时接收端照样为点光跑。
#include "VulkanSunShadows.h"
#include "War3MapCore/RenderPluginPointLights.h"
#include "wlc_point.h"

#include <array>

namespace War3Map::Render {

struct VulkanScene::PointLights {
    // setPointLights 的灯表（已由插件校验）与其序号；set 为 false 时没有点光。
    War3RenderPointLightsV2 settings{};
    bool set = false;
    std::uint64_t revision = 0;

    // 本帧：核心设置、排序结果与立方阴影规划（规划始终按请求的边长，与游戏一致）。
    war3_lighting::PointShadowSettings core;
    war3_lighting::PointLightList list;
    war3_lighting::PointShadowPlan plan;
    bool drawn = false;          // 接收端本帧加点光（核心 PointLightsDrawn）
    std::uint32_t readyMask = 0; // 本帧六面都画好的投影灯（按规划序号）

    // 立方阴影图：D32_SFLOAT、6 × capacity 层（第 i 盏投影灯占 6i..6i+5 层）；每层一个渲染视图，一个立方体数组视图供接收端。
    // 建不出来时逐次减半（不低于 128），resolution 是实际边长；requested* 记上次按规划尝试的尺寸，失败后不每帧重试。
    VkImage map = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView cubeView = VK_NULL_HANDLE;
    std::array<VkImageView, war3_lighting::kMaxPointShadowLights * war3_lighting::kPointShadowFaces> faceViews{};
    std::uint32_t resolution = 0, capacity = 0;
    std::uint32_t requestedResolution = 0, requestedCapacity = 0;
    // 中性图：1×1、6 层、每次用前清为 1.0。没有立方阴影时当立方体数组绑（读作没有遮挡），
    // 太阳阴影没画时当二维数组绑到接收端的 3、4、5（太阳强度为 0，不会真的取样到它）。
    VkImage neutral = VK_NULL_HANDLE;
    VkDeviceMemory neutralMemory = VK_NULL_HANDLE;
    VkImageView neutralCube = VK_NULL_HANDLE, neutralArray = VK_NULL_HANDLE;

    // 接收端（wlc_receiver.frag）：0..5 与太阳接收端相同，6 灯块、7 立方阴影图、8 立方阴影块。
    VkDescriptorSetLayout receiverSetLayout = VK_NULL_HANDLE;
    VkPipelineLayout receiverLayout = VK_NULL_HANDLE;
    VkShaderModule receiverShader = VK_NULL_HANDLE;
    VkPipeline receiverPipeline = VK_NULL_HANDLE;
    bool objects = false; // 接收端布局、着色器、管线与中性图已建
    bool broken = false;  // 建这些对象失败过：不再每帧重试

    // 灯表开着（ENABLED）且至少一盏：要排序、要检查设备。
    [[nodiscard]] bool Wanted() const noexcept {
        return set && (settings.flags & WAR3_RENDER_POINT_LIGHTS_ENABLED) != 0 && settings.count != 0;
    }
    HRESULT CreateObjects(VulkanScene& scene);
    static VkResult CreateCubes(VulkanScene& scene, std::uint32_t size, std::uint32_t cubes, VkImage& image, VkDeviceMemory& memory);
    static VkResult CreateView(VulkanScene& scene, VkImage image, VkImageViewType type, std::uint32_t firstLayer, std::uint32_t layers,
        VkImageView& view);
    // 建 size² × 6·count 层的立方阴影图与视图；失败时什么都不留。
    HRESULT CreateMap(VulkanScene& scene, std::uint32_t size, std::uint32_t count);
    void DestroyMap(VulkanScene& scene) noexcept;
    void Destroy(VulkanScene& scene) noexcept;
};

} // namespace War3Map::Render
