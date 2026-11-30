#include "VulkanPointLights.h"
#include "VulkanModels.h"
#include "VulkanResult.h"
#include "../ModelSurfaceShading.h"

#include <algorithm>
#include <cstring>

#include "Spv_wlc_receiver_frag.h"

// 点光：灯表、立方阴影图、接收端管线，以及每帧的排序、规划与立方面投射物。
// 画法照 WarVK 光照核心的 wlc_point.h：每盏投影灯每面一层 D32（第 6i + f 层，面序 +X −X +Y −Y +Z −Z），清为 1.0，
// 视口 (0, 0, R, R) 不翻转，LESS_OR_EQUAL、深度夹紧、不剔除；每个投射物都用 wlc_shadow_caster_point.frag 写径向深度。
// 投射物与太阳阴影相同（透明层 192/255、混合层 4/255 的 Alpha 测试），不加远级联的阈值抬高。
namespace War3Map::Render {
using Vk::FromVk;
using Vk::ImageBarrier;
using Vk::kDepthReadLayout;

namespace {
constexpr VkFormat kCubeFormat = VK_FORMAT_D32_SFLOAT;
constexpr std::uint32_t kMinimumCubeResolution = 128;
} // namespace

void VulkanScene::SetPointLights(const War3RenderPointLightsV2* lights, std::uint64_t revision) {
    auto& points = *pointLights_;
    if (points.revision == revision) return;
    points.set = lights != nullptr;
    points.settings = lights ? *lights : War3RenderPointLightsV2{};
    points.revision = revision;
}

// D32 立方体数组：size² × 6·cubes 层，可作深度附件与取样。失败时什么都不留。
VkResult VulkanScene::PointLights::CreateCubes(VulkanScene& scene, std::uint32_t size, std::uint32_t cubes, VkImage& image,
    VkDeviceMemory& memory) {
    auto& vk = scene.vk_;
    const auto device = scene.device_;
    VkImageCreateInfo create{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    create.flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    create.imageType = VK_IMAGE_TYPE_2D;
    create.format = kCubeFormat;
    create.extent = {size, size, 1};
    create.mipLevels = 1;
    create.arrayLayers = cubes * war3_lighting::kPointShadowFaces;
    create.samples = VK_SAMPLE_COUNT_1_BIT;
    create.tiling = VK_IMAGE_TILING_OPTIMAL;
    create.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    create.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    create.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    auto result = vk.vkCreateImage(device, &create, nullptr, &image);
    if (result == VK_SUCCESS) {
        VkMemoryRequirements requirements{};
        vk.vkGetImageMemoryRequirements(device, image, &requirements);
        const auto type = scene.MemoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocate.allocationSize = requirements.size;
        allocate.memoryTypeIndex = type;
        result = type == UINT32_MAX ? VK_ERROR_OUT_OF_DEVICE_MEMORY : vk.vkAllocateMemory(device, &allocate, nullptr, &memory);
    }
    if (result == VK_SUCCESS) result = vk.vkBindImageMemory(device, image, memory, 0);
    if (result != VK_SUCCESS) {
        if (image) vk.vkDestroyImage(device, image, nullptr);
        if (memory) vk.vkFreeMemory(device, memory, nullptr);
        image = VK_NULL_HANDLE; memory = VK_NULL_HANDLE;
    }
    return result;
}

VkResult VulkanScene::PointLights::CreateView(VulkanScene& scene, VkImage image, VkImageViewType type, std::uint32_t firstLayer,
    std::uint32_t layers, VkImageView& view) {
    VkImageViewCreateInfo create{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    create.image = image;
    create.viewType = type;
    create.format = kCubeFormat;
    create.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, firstLayer, layers};
    return scene.vk_.vkCreateImageView(scene.device_, &create, nullptr, &view);
}

HRESULT VulkanScene::PointLights::CreateObjects(VulkanScene& scene) {
    auto& vk = scene.vk_;
    const auto device = scene.device_;
    const VkShaderStageFlags fs = VK_SHADER_STAGE_FRAGMENT_BIT;
    // 0 UBO、1 世界颜色、2 世界深度、3 阴影图（不比较）、4 阴影图（比较）、5 地表遮罩，与太阳接收端相同；
    // 6 灯块、7 立方阴影图、8 立方阴影块。
    const VkDescriptorSetLayoutBinding receiver[]{
        {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, fs, nullptr},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, fs, nullptr},
        {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, fs, nullptr},
        {3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, fs, nullptr},
        {4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, fs, nullptr},
        {5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, fs, nullptr},
        {6, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, fs, nullptr},
        {7, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, fs, nullptr},
        {8, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, fs, nullptr}};
    VkDescriptorSetLayoutCreateInfo layout{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    layout.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    layout.bindingCount = static_cast<std::uint32_t>(std::size(receiver));
    layout.pBindings = receiver;
    WAR3_VK_TRY(vk.vkCreateDescriptorSetLayout(device, &layout, nullptr, &receiverSetLayout));
    const VkPushConstantRange push{fs, 0, sizeof(std::uint32_t)};
    VkPipelineLayoutCreateInfo pipelineLayout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pipelineLayout.setLayoutCount = 1;
    pipelineLayout.pSetLayouts = &receiverSetLayout;
    pipelineLayout.pushConstantRangeCount = 1;
    pipelineLayout.pPushConstantRanges = &push;
    WAR3_VK_TRY(vk.vkCreatePipelineLayout(device, &pipelineLayout, nullptr, &receiverLayout));
    const auto module = ShaderModuleInfo(kSpv_wlc_receiver_frag);
    WAR3_VK_TRY(vk.vkCreateShaderModule(device, &module, nullptr, &receiverShader));
    WAR3_VK_TRY(scene.sunShadows_->CreateReceiverPipeline(scene, receiverShader, receiverLayout, receiverPipeline));
    // 中性图：1×1 的一个立方体（6 层）。
    WAR3_VK_TRY(CreateCubes(scene, 1, 1, neutral, neutralMemory));
    WAR3_VK_TRY(CreateView(scene, neutral, VK_IMAGE_VIEW_TYPE_CUBE_ARRAY, 0, war3_lighting::kPointShadowFaces, neutralCube));
    WAR3_VK_TRY(CreateView(scene, neutral, VK_IMAGE_VIEW_TYPE_2D_ARRAY, 0, war3_lighting::kPointShadowFaces, neutralArray));
    return S_OK;
}

HRESULT VulkanScene::PointLights::CreateMap(VulkanScene& scene, std::uint32_t size, std::uint32_t count) {
    auto result = CreateCubes(scene, size, count, map, memory);
    const auto layers = count * war3_lighting::kPointShadowFaces;
    if (result == VK_SUCCESS) result = CreateView(scene, map, VK_IMAGE_VIEW_TYPE_CUBE_ARRAY, 0, layers, cubeView);
    for (std::uint32_t layer = 0; layer < layers && result == VK_SUCCESS; ++layer)
        result = CreateView(scene, map, VK_IMAGE_VIEW_TYPE_2D, layer, 1, faceViews[layer]);
    if (result != VK_SUCCESS) { DestroyMap(scene); return FromVk(result); }
    resolution = size; capacity = count;
    return S_OK;
}

void VulkanScene::PointLights::DestroyMap(VulkanScene& scene) noexcept {
    auto& vk = scene.vk_;
    for (auto& view : faceViews) if (view) { vk.vkDestroyImageView(scene.device_, view, nullptr); view = VK_NULL_HANDLE; }
    if (cubeView) { vk.vkDestroyImageView(scene.device_, cubeView, nullptr); cubeView = VK_NULL_HANDLE; }
    if (map) { vk.vkDestroyImage(scene.device_, map, nullptr); map = VK_NULL_HANDLE; }
    if (memory) { vk.vkFreeMemory(scene.device_, memory, nullptr); memory = VK_NULL_HANDLE; }
    resolution = capacity = 0;
}

void VulkanScene::PointLights::Destroy(VulkanScene& scene) noexcept {
    auto& vk = scene.vk_;
    const auto device = scene.device_;
    DestroyMap(scene);
    for (auto view : {neutralCube, neutralArray}) if (view) vk.vkDestroyImageView(device, view, nullptr);
    if (neutral) vk.vkDestroyImage(device, neutral, nullptr);
    if (neutralMemory) vk.vkFreeMemory(device, neutralMemory, nullptr);
    if (receiverPipeline) vk.vkDestroyPipeline(device, receiverPipeline, nullptr);
    if (receiverShader) vk.vkDestroyShaderModule(device, receiverShader, nullptr);
    if (receiverLayout) vk.vkDestroyPipelineLayout(device, receiverLayout, nullptr);
    if (receiverSetLayout) vk.vkDestroyDescriptorSetLayout(device, receiverSetLayout, nullptr);
    neutralCube = neutralArray = VK_NULL_HANDLE; neutral = VK_NULL_HANDLE; neutralMemory = VK_NULL_HANDLE;
    receiverPipeline = VK_NULL_HANDLE; receiverShader = VK_NULL_HANDLE; receiverLayout = VK_NULL_HANDLE;
    receiverSetLayout = VK_NULL_HANDLE;
    requestedResolution = requestedCapacity = 0;
    objects = false;
}

void VulkanScene::DestroyPointLights() noexcept {
    if (pointLights_ && device_) pointLights_->Destroy(*this);
}

bool VulkanScene::PreparePointLights(const SceneCameraMatrices& camera, War3RenderPointLightStatusV2& facts) try {
    auto& points = *pointLights_;
    facts = {sizeof(facts)};
    facts.settingsRevision = points.revision;
    points.drawn = false;
    points.readyMask = 0;
    points.list = {};
    points.plan = {};
    if (!points.Wanted() || points.broken) return false;
    if (FAILED(EnsureShadowObjects())) return false;
    // 接收端要取样立方体数组与深度，投射物要深度夹紧；设备没有时一盏都不画，并如实报告。
    if (!imageCubeArray_ || !sunShadows_->supported) { facts.flags |= WAR3_RENDER_POINT_LIGHTS_UNSUPPORTED; return false; }
    if (!points.objects) {
        if (FAILED(points.CreateObjects(*this))) { points.Destroy(*this); points.broken = true; return false; }
        points.objects = true;
    }
    const auto& settings = points.settings;
    auto& core = points.core;
    core = {};
    core.pointLightsEnabled = true;
    core.pointShadowEnabled = (settings.flags & WAR3_RENDER_POINT_LIGHTS_SHADOWS) != 0;
    core.pointShadowMaxLights = settings.shadowMaxLights;
    core.pointShadowResolution = settings.shadowResolution;
    core.pointShadowBias = settings.shadowBias;
    std::array<war3_lighting::PointLight, war3_lighting::kMaxPointLights> lights{};
    const auto count = std::min<std::uint32_t>(settings.count, war3_lighting::kMaxPointLights);
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto& light = settings.lights[i];
        lights[i].position = war3_lighting::Vec4(light.position[0], light.position[1], light.position[2], light.range);
        lights[i].color = war3_lighting::Vec4(light.color[0], light.color[1], light.color[2], light.intensity);
        lights[i].shadowIntensity = light.shadowIntensity;
        lights[i].active = true;
    }
    // 镜头的世界位置：WarVK 取 inverse(view) 的平移行。
    const auto inverseView = ToMat4(InverseMatrix(camera.view));
    points.list = war3_lighting::RankPointLights(lights.data(), count, inverseView[3]);
    points.drawn = war3_lighting::PointLightsDrawn(core, points.list);
    if (!points.drawn) return false;
    if (FAILED(EnsureReceiverColor())) { points.drawn = false; return false; }
    points.plan = war3_lighting::PlanPointShadows(points.list, core);
    const auto& plan = points.plan;
    if (plan.lightCount && (points.requestedResolution != plan.resolution || points.requestedCapacity != plan.capacityLights)) {
        // 旧立方图可能还被在途的帧读着。规划仍按请求的边长；建不出来逐次减半，按实际边长画。
        if (FAILED(WaitFrames())) { points.drawn = false; return false; }
        points.DestroyMap(*this);
        points.requestedResolution = plan.resolution;
        points.requestedCapacity = plan.capacityLights;
        for (auto size = plan.resolution; size >= kMinimumCubeResolution; size /= 2) {
            const auto hr = points.CreateMap(*this, size, plan.capacityLights);
            if (SUCCEEDED(hr) || hr == DXGI_ERROR_DEVICE_REMOVED) break;
        }
    }
    return true;
} catch (HRESULT) {
    pointLights_->drawn = false;
    return false;
}

void VulkanScene::DrawPointShadowCasters(Frame& frame, War3RenderPointLightStatusV2& facts, ShadowCullStats& cull,
    std::uint32_t timestamps) {
    auto& points = *pointLights_;
    if (!points.drawn) return;
    const auto commands = frame.commands;
    facts.flags |= WAR3_RENDER_POINT_LIGHTS_DRAWN;
    facts.lightCount = points.list.count;

    // 中性图每次用前清为 1.0：上一帧的接收端在片元着色器里读过它。
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.imageMemoryBarrierCount = 1;
    const auto toAttachment = [](VkImage image) {
        auto barrier = ImageBarrier(image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
            VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
            VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
            VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
        barrier.subresourceRange.layerCount = VK_REMAINING_ARRAY_LAYERS;
        return barrier;
    };
    const auto toRead = [](VkImage image) {
        auto barrier = ImageBarrier(image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, kDepthReadLayout,
            VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
            VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        barrier.subresourceRange.layerCount = VK_REMAINING_ARRAY_LAYERS;
        return barrier;
    };
    const auto clearDepth = [&](VkImageView view, std::uint32_t size, std::uint32_t layers) {
        VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        depth.imageView = view;
        depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        depth.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        depth.clearValue.depthStencil = {1.0f, 0};
        VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
        rendering.renderArea = {{0, 0}, {size, size}};
        rendering.layerCount = layers;
        rendering.pDepthAttachment = &depth;
        vk_.vkCmdBeginRendering(commands, &rendering);
    };
    auto barrier = toAttachment(points.neutral);
    dependency.pImageMemoryBarriers = &barrier;
    vk_.vkCmdPipelineBarrier2(commands, &dependency);
    clearDepth(points.neutralArray, 1, war3_lighting::kPointShadowFaces);
    vk_.vkCmdEndRendering(commands);
    barrier = toRead(points.neutral);
    vk_.vkCmdPipelineBarrier2(commands, &dependency);

    const auto& plan = points.plan;
    if (!plan.lightCount) return;
    if (!points.map) { facts.flags |= WAR3_RENDER_POINT_LIGHTS_RESOLUTION_REDUCED; return; } // 一张立方图都建不出来

    if (timestamps != UINT32_MAX) vk_.vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, queries_, timestamps);
    barrier = toAttachment(points.map);
    vk_.vkCmdPipelineBarrier2(commands, &dependency);
    const auto size = points.resolution;
    const auto extent = static_cast<float>(size);
    for (std::uint32_t light = 0; light < plan.lightCount; ++light) {
        for (std::uint32_t face = 0; face < war3_lighting::kPointShadowFaces; ++face) {
            clearDepth(points.faceViews[light * war3_lighting::kPointShadowFaces + face], size, 1);
            const VkViewport viewport{0, 0, extent, extent, 0, 1}; // 不翻转（与级联的负高度视口不同）
            const VkRect2D scissor{{0, 0}, {size, size}};
            vk_.vkCmdSetViewport(commands, 0, 1, &viewport);
            vk_.vkCmdSetScissor(commands, 0, 1, &scissor);
            ShadowCasterPass pass{commands, nullptr, 0, size};
            pass.point = &plan;
            pass.light = light;
            pass.face = face;
            // 顺序与太阳相同：排序开着时先画模型（不透明在前、Alpha 测试在后，各自从近到远），地表最后画。
            if (!cull.sorted) DrawTerrainShadowCaster(frame, pass);
            DrawModelShadowCasters(frame, pass, cull.sorted);
            if (cull.sorted) DrawTerrainShadowCaster(frame, pass);
            vk_.vkCmdEndRendering(commands);
            facts.casterDrawCount += pass.draws;
            cull.pointDraws += pass.draws;
            cull.skinnedDraws += pass.skinnedDraws;
        }
    }
    barrier = toRead(points.map);
    vk_.vkCmdPipelineBarrier2(commands, &dependency);
    if (timestamps != UINT32_MAX) vk_.vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries_, timestamps + 1);

    points.readyMask = (1u << plan.lightCount) - 1u;
    facts.flags |= WAR3_RENDER_POINT_LIGHTS_SHADOW_DRAWN | (size < plan.resolution ? WAR3_RENDER_POINT_LIGHTS_RESOLUTION_REDUCED : 0u);
    facts.shadowLightCount = plan.lightCount;
    facts.shadowResolution = size;
}

} // namespace War3Map::Render
