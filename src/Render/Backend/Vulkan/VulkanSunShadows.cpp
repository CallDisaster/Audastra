#include "VulkanSunShadows.h"
#include "VulkanModels.h"
#include "VulkanPointLights.h"
#include "VulkanResult.h"
#include "../ModelSurfaceShading.h"

#include <DirectXMath.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

#include "SpvVSShadowTerrainGrid.h"
#include "SpvVSShadowModel.h"
#include "SpvVSShadowSkinnedModel.h"
#include "Spv_wlc_shadow_caster_frag.h"
#include "Spv_wlc_shadow_caster_point_frag.h"
#include "Spv_wlc_fullscreen_vert.h"
#include "Spv_wlc_sun_receiver_frag.h"

// 太阳阴影：阴影图、投射物与接收端管线，以及每帧的投射物 pass 与接收端 pass。
// 画法照 WarVK 光照核心 README 的“着色器（M1 第 2b 步）”：投射物每级一层、负高度视口、LESS_OR_EQUAL、深度夹紧、
// 不剔除、管线深度偏移；接收端在世界（含半透明物体）画完后、叠加线之前跑一遍全屏三角形。
// 点光（VulkanPointLights.cpp）共用这里的投射物布局、顶点着色器、管线缓存与接收端；本帧要加点光时接收端换用
// wlc_receiver.frag（太阳没画时太阳强度为 0，只加点光）。
namespace War3Map::Render {
using Vk::FromVk;
using Vk::ImageBarrier;
using Vk::kColorFormat;
using Vk::kDepthReadLayout;

namespace {
constexpr VkFormat kShadowFormat = VK_FORMAT_D32_SFLOAT;
constexpr std::uint32_t kDefaultResolution = 4096, kMinimumResolution = 512;
// 投射物描述符：0 Alpha 投射物的贴图（片元）；4 蒙皮网格常量；5 grid 常量；18..22 蒙皮存储缓冲；24 grid 顶点；25 基础层四边形。
constexpr std::uint32_t kCasterTexture = 0, kCasterMesh = 4, kCasterGrid = 5, kCasterGround = 24, kCasterQuads = 25;

VkImageMemoryBarrier2 WholeArray(VkImageMemoryBarrier2 barrier) noexcept {
    barrier.subresourceRange.layerCount = VK_REMAINING_ARRAY_LAYERS;
    return barrier;
}
} // namespace

void VulkanScene::ShadowCasterPass::Push(VulkanScene& scene, bool terrain, bool alphaTested, float alphaRef) const {
    war3_lighting::CasterDraw draw;
    draw.terrain = terrain; draw.alphaTested = alphaTested; draw.alphaRef = alphaRef;
    constexpr VkShaderStageFlags stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    if (point) {
        // 规划按请求的边长（与游戏一致），实际按减半后的边长画：片元着色器用面边长算面上的 NDC，要填实际值。
        auto push = war3_lighting::PackPointCasterPush(*point, light, face, draw);
        push.resolution = resolution;
        scene.vk_.vkCmdPushConstants(commands, scene.sunShadows_->pointCasterLayout, stages, 0, sizeof(push), &push);
        return;
    }
    const auto push = war3_lighting::PackCasterPush(*csm, cascade, resolution, draw);
    scene.vk_.vkCmdPushConstants(commands, scene.sunShadows_->casterLayout, stages, 0, sizeof(push), &push);
}

VkPipelineLayout VulkanScene::ShadowCasterPass::Layout(const VulkanScene& scene) const noexcept {
    return point ? scene.sunShadows_->pointCasterLayout : scene.sunShadows_->casterLayout;
}

void VulkanScene::SetSunShadows(const War3RenderSunShadowsV2& settings, std::uint64_t revision) {
    auto& shadows = *sunShadows_;
    if (shadows.revision == revision) return;
    shadows.settings = settings;
    shadows.revision = revision;
}

HRESULT VulkanScene::SunShadows::CreateObjects(VulkanScene& scene) {
    auto& vk = scene.vk_;
    const auto device = scene.device_;
    const VkShaderStageFlags vs = VK_SHADER_STAGE_VERTEX_BIT, fs = VK_SHADER_STAGE_FRAGMENT_BIT;
    std::vector<VkDescriptorSetLayoutBinding> caster{
        {kCasterTexture, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, fs, nullptr},
        {kCasterMesh, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, vs, nullptr},
        {kCasterGrid, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, vs, nullptr},
        {kCasterGround, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, vs, nullptr},
        {kCasterQuads, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, vs, nullptr}};
    if (scene.skinStorageSupported_)
        for (std::uint32_t binding = 18; binding <= 22; ++binding) caster.push_back({binding, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, vs, nullptr});
    VkDescriptorSetLayoutCreateInfo layout{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    layout.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    layout.bindingCount = static_cast<std::uint32_t>(caster.size());
    layout.pBindings = caster.data();
    WAR3_VK_TRY(vk.vkCreateDescriptorSetLayout(device, &layout, nullptr, &casterSetLayout));
    const VkPushConstantRange casterPush{vs | fs, 0, sizeof(war3_lighting::CasterPush)};
    VkPipelineLayoutCreateInfo pipelineLayout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pipelineLayout.setLayoutCount = 1;
    pipelineLayout.pSetLayouts = &casterSetLayout;
    pipelineLayout.pushConstantRangeCount = 1;
    pipelineLayout.pPushConstantRanges = &casterPush;
    WAR3_VK_TRY(vk.vkCreatePipelineLayout(device, &pipelineLayout, nullptr, &casterLayout));
    // 点光立方面：同一描述符布局，推常量 96 字节（前 80 字节与太阳的相同，顶点着色器照用）。
    const VkPushConstantRange pointPush{vs | fs, 0, sizeof(war3_lighting::PointCasterPush)};
    pipelineLayout.pPushConstantRanges = &pointPush;
    WAR3_VK_TRY(vk.vkCreatePipelineLayout(device, &pipelineLayout, nullptr, &pointCasterLayout));

    // 接收端（wlc_sun_receiver.frag）：0 UBO、1 世界颜色、2 世界深度、3 阴影图（不比较）、4 阴影图（比较）、5 地表遮罩。
    const VkDescriptorSetLayoutBinding receiver[]{
        {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, fs, nullptr},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, fs, nullptr},
        {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, fs, nullptr},
        {3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, fs, nullptr},
        {4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, fs, nullptr},
        {5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, fs, nullptr}};
    layout.bindingCount = static_cast<std::uint32_t>(std::size(receiver));
    layout.pBindings = receiver;
    WAR3_VK_TRY(vk.vkCreateDescriptorSetLayout(device, &layout, nullptr, &receiverSetLayout));
    const VkPushConstantRange receiverPush{fs, 0, sizeof(std::uint32_t)};
    pipelineLayout.pSetLayouts = &receiverSetLayout;
    pipelineLayout.pPushConstantRanges = &receiverPush;
    WAR3_VK_TRY(vk.vkCreatePipelineLayout(device, &pipelineLayout, nullptr, &receiverLayout));

    const auto module = [&](const VkShaderModuleCreateInfo& info, VkShaderModule& output) {
        return vk.vkCreateShaderModule(device, &info, nullptr, &output);
    };
    WAR3_VK_TRY(module(ShaderModuleInfo(kSpvVSShadowTerrainGrid), casterShaders[0]));
    WAR3_VK_TRY(module(ShaderModuleInfo(kSpvVSShadowModel), casterShaders[1]));
    WAR3_VK_TRY(module(ShaderModuleInfo(kSpvVSShadowSkinnedModel), casterShaders[2]));
    WAR3_VK_TRY(module(ShaderModuleInfo(kSpv_wlc_shadow_caster_frag), alphaShader));
    WAR3_VK_TRY(module(ShaderModuleInfo(kSpv_wlc_shadow_caster_point_frag), pointShader));
    WAR3_VK_TRY(module(ShaderModuleInfo(kSpv_wlc_fullscreen_vert), fullscreenShader));
    WAR3_VK_TRY(module(ShaderModuleInfo(kSpv_wlc_sun_receiver_frag), receiverShader));

    // 比较采样：D32 能线性过滤时用硬件线性比较（方式 1），否则最近点比较、着色器自己插值（方式 2）。
    VkFormatProperties format{};
    vk.vkGetPhysicalDeviceFormatProperties(scene.physical_, kShadowFormat, &format);
    const bool linear = (format.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0;
    compareMode = linear ? 1u : 2u;
    VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler.magFilter = sampler.minFilter = VK_FILTER_NEAREST;
    sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    WAR3_VK_TRY(vk.vkCreateSampler(device, &sampler, nullptr, &rawSampler));
    sampler.magFilter = sampler.minFilter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    sampler.compareEnable = VK_TRUE;
    sampler.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    WAR3_VK_TRY(vk.vkCreateSampler(device, &sampler, nullptr, &compareSampler));

    WAR3_VK_TRY(CreateReceiverPipeline(scene, receiverShader, receiverLayout, receiverPipeline));
    return S_OK;
}

VkResult VulkanScene::SunShadows::CreateReceiverPipeline(VulkanScene& scene, VkShaderModule fragment, VkPipelineLayout layout,
    VkPipeline& output) const {
    // 接收端管线：全屏三角形，无顶点输入、无深度，写颜色目标。
    // 特化常量：像素中心 0.5（原生 Vulkan）；第 0 行是 NDC y = +1（主画面顶点着色器翻转了 Y，与 D3D 相同）。
    struct Specialization { float pixelCenter; VkBool32 rowZeroTop; } constants{0.5f, VK_TRUE};
    const VkSpecializationMapEntry entries[]{{0, offsetof(Specialization, pixelCenter), sizeof(float)},
        {1, offsetof(Specialization, rowZeroTop), sizeof(VkBool32)}};
    const VkSpecializationInfo specialization{2, entries, sizeof(constants), &constants};
    std::array<VkPipelineShaderStageCreateInfo, 2> stages{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, fullscreenShader, "main", nullptr};
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fragment, "main",
        &specialization};
    VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState attachment{};
    attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = 1;
    blend.pAttachments = &attachment;
    const VkDynamicState dynamics[]{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = dynamics;
    VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachmentFormats = &kColorFormat;
    VkGraphicsPipelineCreateInfo create{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &rendering};
    create.stageCount = 2;
    create.pStages = stages.data();
    create.pVertexInputState = &input;
    create.pInputAssemblyState = &assembly;
    create.pViewportState = &viewport;
    create.pRasterizationState = &raster;
    create.pMultisampleState = &multisample;
    create.pDepthStencilState = &depth;
    create.pColorBlendState = &blend;
    create.pDynamicState = &dynamic;
    create.layout = layout;
    return scene.vk_.vkCreateGraphicsPipelines(scene.device_, VK_NULL_HANDLE, 1, &create, nullptr, &output);
}

VkPipeline VulkanScene::SunShadows::CasterPipeline(VulkanScene& scene, Caster caster, bool alphaTested, bool point) {
    const auto key = static_cast<std::uint32_t>(caster) | (alphaTested ? 0x10u : 0u) | (point ? 0x20u : 0u);
    if (const auto found = casterPipelines.find(key); found != casterPipelines.end()) return found->second;
    VkVertexInputBindingDescription bindings[2]{};
    std::array<VkVertexInputAttributeDescription, 12> attributes{};
    VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    if (caster != Caster::Terrain) {
        input.vertexAttributeDescriptionCount = ModelVertexInput(caster == Caster::Skin, bindings, attributes);
        input.vertexBindingDescriptionCount = 2;
        input.pVertexBindingDescriptions = bindings;
        input.pVertexAttributeDescriptions = attributes.data();
    }
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.depthClampEnable = VK_TRUE;
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.depthBiasEnable = point ? VK_FALSE : VK_TRUE; // 太阳：数值是动态状态，每级按阴影图边长设置；点光的深度由片元着色器写
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depth.depthTestEnable = depth.depthWriteEnable = VK_TRUE;
    depth.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    const VkDynamicState dynamics[]{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BIAS};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = point ? 2u : 3u;
    dynamic.pDynamicStates = dynamics;
    static constexpr const char* kEntries[]{"VSShadowTerrainGrid", "VSShadowModel", "VSShadowSkinnedModel"};
    std::array<VkPipelineShaderStageCreateInfo, 2> stages{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT,
        casterShaders[static_cast<std::size_t>(caster)], kEntries[static_cast<std::size_t>(caster)], nullptr};
    // 太阳：不透明投射物不挂片元着色器，保住提前深度测试；Alpha 测试的用 wlc_shadow_caster.frag。
    // 点光：每个投射物都用 wlc_shadow_caster_point.frag（写径向深度）。
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT,
        point ? pointShader : alphaShader, "main", nullptr};
    VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rendering.depthAttachmentFormat = kShadowFormat;
    VkGraphicsPipelineCreateInfo create{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &rendering};
    create.stageCount = alphaTested || point ? 2u : 1u;
    create.pStages = stages.data();
    create.pVertexInputState = &input;
    create.pInputAssemblyState = &assembly;
    create.pViewportState = &viewport;
    create.pRasterizationState = &raster;
    create.pMultisampleState = &multisample;
    create.pDepthStencilState = &depth;
    create.pColorBlendState = &blend;
    create.pDynamicState = &dynamic;
    create.layout = point ? pointCasterLayout : casterLayout;
    VkPipeline pipeline = VK_NULL_HANDLE;
    const auto result = scene.vk_.vkCreateGraphicsPipelines(scene.device_, VK_NULL_HANDLE, 1, &create, nullptr, &pipeline);
    if (result != VK_SUCCESS) throw FromVk(result);
    try { casterPipelines.emplace(key, pipeline); }
    catch (...) { scene.vk_.vkDestroyPipeline(scene.device_, pipeline, nullptr); throw; }
    return pipeline;
}

// 地表投射物：grid 基础层（悬崖由悬崖模型层投影）。过渡层、荒芜与基础层同格同高，不增加遮挡；水不投影。
// 点光的面也画它（片元着色器总在，0 号绑占位图）。
void VulkanScene::DrawTerrainShadowCaster(Frame& frame, ShadowCasterPass& pass) {
    const auto& grid = terrainGridGpu_;
    std::uint32_t baseIndices = 0;
    for (const auto& batch : grid.baseBatches) baseIndices = std::max(baseIndices, batch.firstIndex + batch.indexCount);
    if (!grid.enabled || !grid.baseIndices.buffer || !baseIndices) return;
    const auto pipeline = sunShadows_->CasterPipeline(*this, SunShadows::Caster::Terrain, false, pass.point != nullptr);
    if (!pipeline) return;
    const auto commands = frame.commands;
    vk_.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    const VkDescriptorBufferInfo constants{grid.constants.buffer, 0, sizeof(TerrainGridParameters)};
    const VkDescriptorBufferInfo ground{grid.ground.buffer, 0, VK_WHOLE_SIZE}, quads{grid.baseQuads.buffer, 0, VK_WHOLE_SIZE};
    const VkDescriptorImageInfo placeholder{modelSamplers_[0], dummyColor_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    std::array<VkWriteDescriptorSet, 4> writes{};
    const std::array<std::pair<std::uint32_t, const VkDescriptorBufferInfo*>, 3> buffers{{
        {kCasterGrid, &constants}, {kCasterGround, &ground}, {kCasterQuads, &quads}}};
    for (std::size_t i = 0; i < buffers.size(); ++i) {
        writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        writes[i].dstBinding = buffers[i].first; writes[i].descriptorCount = 1;
        writes[i].descriptorType = i == 0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[i].pBufferInfo = buffers[i].second;
    }
    std::uint32_t count = 3;
    if (pass.point) {
        auto& write = writes[count++];
        write = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstBinding = kCasterTexture; write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = &placeholder;
    }
    vk_.vkCmdPushDescriptorSetKHR(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pass.Layout(*this), 0, count, writes.data());
    pass.Push(*this, true, false, 0.0f);
    vk_.vkCmdBindIndexBuffer(commands, grid.baseIndices.buffer, 0, VK_INDEX_TYPE_UINT32);
    vk_.vkCmdDrawIndexed(commands, baseIndices, 1, 0, 0, 0);
    ++pass.draws;
}

HRESULT VulkanScene::SunShadows::CreateMap(VulkanScene& scene, std::uint32_t size, std::uint32_t count) {
    auto& vk = scene.vk_;
    const auto device = scene.device_;
    VkImageCreateInfo create{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    create.imageType = VK_IMAGE_TYPE_2D;
    create.format = kShadowFormat;
    create.extent = {size, size, 1};
    create.mipLevels = 1;
    create.arrayLayers = count;
    create.samples = VK_SAMPLE_COUNT_1_BIT;
    create.tiling = VK_IMAGE_TILING_OPTIMAL;
    create.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    create.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    create.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    auto result = vk.vkCreateImage(device, &create, nullptr, &map);
    if (result == VK_SUCCESS) {
        VkMemoryRequirements requirements{};
        vk.vkGetImageMemoryRequirements(device, map, &requirements);
        const auto type = scene.MemoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocate.allocationSize = requirements.size;
        allocate.memoryTypeIndex = type;
        result = type == UINT32_MAX ? VK_ERROR_OUT_OF_DEVICE_MEMORY : vk.vkAllocateMemory(device, &allocate, nullptr, &memory);
    }
    if (result == VK_SUCCESS) result = vk.vkBindImageMemory(device, map, memory, 0);
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = map;
    view.format = kShadowFormat;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    view.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, count};
    if (result == VK_SUCCESS) result = vk.vkCreateImageView(device, &view, nullptr, &arrayView);
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    for (std::uint32_t layer = 0; layer < count && result == VK_SUCCESS; ++layer) {
        view.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, layer, 1};
        result = vk.vkCreateImageView(device, &view, nullptr, &layerViews[layer]);
    }
    if (result != VK_SUCCESS) { DestroyMap(scene); return FromVk(result); }
    resolution = size; layers = count;
    return S_OK;
}

void VulkanScene::SunShadows::DestroyMap(VulkanScene& scene) noexcept {
    auto& vk = scene.vk_;
    for (auto& view : layerViews) if (view) { vk.vkDestroyImageView(scene.device_, view, nullptr); view = VK_NULL_HANDLE; }
    if (arrayView) { vk.vkDestroyImageView(scene.device_, arrayView, nullptr); arrayView = VK_NULL_HANDLE; }
    if (map) { vk.vkDestroyImage(scene.device_, map, nullptr); map = VK_NULL_HANDLE; }
    if (memory) { vk.vkFreeMemory(scene.device_, memory, nullptr); memory = VK_NULL_HANDLE; }
    resolution = layers = 0;
}

void VulkanScene::SunShadows::Destroy(VulkanScene& scene) noexcept {
    auto& vk = scene.vk_;
    const auto device = scene.device_;
    DestroyMap(scene);
    scene.Destroy(color);
    for (auto& [key, pipeline] : casterPipelines) vk.vkDestroyPipeline(device, pipeline, nullptr);
    casterPipelines.clear();
    if (receiverPipeline) vk.vkDestroyPipeline(device, receiverPipeline, nullptr);
    for (auto shader : casterShaders) if (shader) vk.vkDestroyShaderModule(device, shader, nullptr);
    for (auto shader : {alphaShader, pointShader, fullscreenShader, receiverShader}) if (shader) vk.vkDestroyShaderModule(device, shader, nullptr);
    for (auto sampler : {rawSampler, compareSampler}) if (sampler) vk.vkDestroySampler(device, sampler, nullptr);
    for (auto layout : {casterLayout, pointCasterLayout, receiverLayout}) if (layout) vk.vkDestroyPipelineLayout(device, layout, nullptr);
    for (auto layout : {casterSetLayout, receiverSetLayout}) if (layout) vk.vkDestroyDescriptorSetLayout(device, layout, nullptr);
    receiverPipeline = VK_NULL_HANDLE; casterShaders = {}; alphaShader = pointShader = fullscreenShader = receiverShader = VK_NULL_HANDLE;
    rawSampler = compareSampler = VK_NULL_HANDLE; casterLayout = pointCasterLayout = receiverLayout = VK_NULL_HANDLE;
    casterSetLayout = receiverSetLayout = VK_NULL_HANDLE; objects = false;
}

void VulkanScene::DestroySunShadows() noexcept {
    if (sunShadows_ && device_) sunShadows_->Destroy(*this);
}

// 太阳与点光共用的布局、着色器与采样器（第一次要画阴影或点光时建）。
HRESULT VulkanScene::EnsureShadowObjects() {
    auto& shadows = *sunShadows_;
    if (shadows.objects) return S_OK;
    const auto hr = shadows.CreateObjects(*this);
    if (FAILED(hr)) { shadows.Destroy(*this); return hr; }
    shadows.objects = true;
    shadows.supported = depthClamp_ && depthSampled_;
    return S_OK;
}

// 接收端读的世界颜色：主 pass 画完后从颜色目标拷过来，尺寸跟着视图。
HRESULT VulkanScene::EnsureReceiverColor() {
    auto& color = sunShadows_->color;
    if (color.image && color.width == width_ && color.height == height_) return S_OK;
    auto hr = WaitFrames();
    if (FAILED(hr)) return hr;
    Destroy(color);
    return CreateImage(width_, height_, 1, kColorFormat, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, color);
}

// 在 Draw 里等完本帧栅栏之后、录命令之前调用：按设置建阴影图（建不出来逐次减半）与接收端读的颜色副本。
HRESULT VulkanScene::PrepareSunShadowResources() try {
    auto& shadows = *sunShadows_;
    if (const auto hr = EnsureShadowObjects(); FAILED(hr)) return hr;
    if (!shadows.supported) return DXGI_ERROR_UNSUPPORTED;
    const auto wanted = shadows.settings.shadowResolution ? shadows.settings.shadowResolution : kDefaultResolution;
    const auto layers = shadows.settings.cascadeCount;
    if (shadows.requestedResolution != wanted || shadows.requestedLayers != layers) {
        auto hr = WaitFrames(); // 旧阴影图可能还被在途的帧读着
        if (FAILED(hr)) return hr;
        shadows.DestroyMap(*this);
        shadows.requestedResolution = wanted; shadows.requestedLayers = layers;
        for (auto size = wanted; size >= kMinimumResolution; size /= 2) {
            hr = shadows.CreateMap(*this, size, layers);
            if (SUCCEEDED(hr) || hr == DXGI_ERROR_DEVICE_REMOVED) break;
        }
        if (FAILED(hr)) return hr;
    }
    if (!shadows.map) return E_OUTOFMEMORY;
    return EnsureReceiverColor();
} catch (HRESULT hr) { return hr; }

bool VulkanScene::ComputeSunShadowCascades(const SceneCameraMatrices& camera, War3RenderSunShadowStatusV2& facts, bool ready) {
    auto& shadows = *sunShadows_;
    facts = {sizeof(facts)};
    facts.settingsRevision = shadows.revision;
    if (!shadows.Active()) return false;
    if (shadows.objects && !shadows.supported) { facts.flags |= WAR3_RENDER_SUN_SHADOWS_UNSUPPORTED; return false; }
    if (!ready) return false;
    const auto& settings = shadows.settings;
    war3_lighting::CsmCamera csmCamera;
    csmCamera.valid = true;
    csmCamera.view = ToMat4(camera.view); csmCamera.proj = ToMat4(camera.projection);
    csmCamera.invView = ToMat4(InverseMatrix(camera.view)); csmCamera.invProj = ToMat4(InverseMatrix(camera.projection));
    csmCamera.frameSerial = ++shadows.frameSerial;
    if (settings.groundHintValid) {
        shadows.csm.SetGroundHint(settings.groundHintZ, shadows.frameSerial);
        facts.flags |= WAR3_RENDER_SUN_SHADOWS_GROUND_HINT;
    }
    war3_lighting::CsmConfig config;
    config.cascadeCount = shadows.layers;
    config.shadowResolution = shadows.resolution;
    config.maxDistance = settings.maxDistance;
    const war3_lighting::Vec4 direction(settings.castDirection[0], settings.castDirection[1], settings.castDirection[2], 0.0f);
    shadows.data = shadows.csm.Compute(csmCamera, direction, config);
    return shadows.data.cascadeCount != 0;
}

void VulkanScene::DrawSunShadowCasters(Frame& frame, War3RenderSunShadowStatusV2& facts, ShadowCullStats& cull,
    std::uint32_t timestamps) {
    auto& shadows = *sunShadows_;
    const auto& settings = shadows.settings;
    const auto& data = shadows.data;
    // 只用于测量（不进默认路径）：AUDASTRA_SUN_SHADOW_SKIP=terrain / models / all 时不画该类投射物，画面会变。
    char skip[16]{};
    const auto skipLength = GetEnvironmentVariableA("AUDASTRA_SUN_SHADOW_SKIP", skip, sizeof(skip));
    const bool skipValid = skipLength > 0 && skipLength < sizeof(skip);
    const bool skipAll = skipValid && std::strcmp(skip, "all") == 0;
    const bool skipTerrain = skipAll || (skipValid && std::strcmp(skip, "terrain") == 0);
    const bool skipModels = skipAll || (skipValid && std::strcmp(skip, "models") == 0);

    const auto commands = frame.commands;
    if (timestamps != UINT32_MAX) vk_.vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, queries_, timestamps);
    // 整张阴影图转成深度附件，旧内容不要；上一帧的接收端在片元着色器里读过它。
    auto toAttachment = WholeArray(ImageBarrier(shadows.map, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
        VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
        VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT));
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.imageMemoryBarrierCount = 1;
    dependency.pImageMemoryBarriers = &toAttachment;
    vk_.vkCmdPipelineBarrier2(commands, &dependency);

    const auto bias = war3_lighting::CasterPipelineDepthBias({}, shadows.resolution);
    const auto size = static_cast<float>(shadows.resolution);
    for (std::uint32_t cascade = 0; cascade < data.cascadeCount; ++cascade) {
        VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        depth.imageView = shadows.layerViews[cascade];
        depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        depth.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        depth.clearValue.depthStencil = {1.0f, 0};
        VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
        rendering.renderArea = {{0, 0}, {shadows.resolution, shadows.resolution}};
        rendering.layerCount = 1;
        rendering.pDepthAttachment = &depth;
        vk_.vkCmdBeginRendering(commands, &rendering);
        // 负高度视口（D3D 式翻转）：第 0 行是 NDC y = +1，接收端算阴影图坐标时按同一约定。
        const VkViewport viewport{0, size, size, -size, 0, 1};
        const VkRect2D scissor{{0, 0}, {shadows.resolution, shadows.resolution}};
        vk_.vkCmdSetViewport(commands, 0, 1, &viewport);
        vk_.vkCmdSetScissor(commands, 0, 1, &scissor);
        vk_.vkCmdSetDepthBias(commands, bias.enabled ? bias.constant : 0.0f, bias.enabled && depthBiasClamp_ ? bias.clamp : 0.0f,
            bias.enabled ? bias.slope : 0.0f);
        ShadowCasterPass pass{commands, &data, cascade, shadows.resolution};
        const auto drawTerrain = [&] { DrawTerrainShadowCaster(frame, pass); };
        // 顺序（深度结果是所有片元的最小值，与顺序无关）：排序开着时先画模型（不透明在前、Alpha 测试在后，各自从近到远），
        // 地表最后画，被模型挡住的地表片元在提前深度测试里丢掉；AUDASTRA_SUN_SHADOW_SORT=0 时照旧先画地表。
        if (!skipTerrain && !cull.sorted) drawTerrain();
        if (!skipModels) DrawModelShadowCasters(frame, pass, cull.sorted);
        if (!skipTerrain && cull.sorted) drawTerrain();
        vk_.vkCmdEndRendering(commands);
        facts.casterDrawCount += pass.draws;
        facts.splitFar[cascade] = data.cascades[cascade].splitFar;
        if (cascade < cull.draws.size()) cull.draws[cascade] = pass.draws;
        cull.skinnedDraws += pass.skinnedDraws;
    }
    // 阴影图转为片元着色器可读（接收端在本帧稍后读）。
    auto toRead = WholeArray(ImageBarrier(shadows.map, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
        kDepthReadLayout, VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
        VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT));
    dependency.pImageMemoryBarriers = &toRead;
    vk_.vkCmdPipelineBarrier2(commands, &dependency);
    if (timestamps != UINT32_MAX) vk_.vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries_, timestamps + 1);

    facts.flags |= WAR3_RENDER_SUN_SHADOWS_DRAWN | (shadows.compareMode == 1 ? WAR3_RENDER_SUN_SHADOWS_LINEAR_COMPARE : 0u)
        | (data.oblique ? WAR3_RENDER_SUN_SHADOWS_OBLIQUE : 0u);
    facts.shadowResolution = shadows.resolution;
    facts.cascadeCount = data.cascadeCount;
    facts.compareMode = shadows.compareMode;
    facts.shadowStrength = settings.shadowStrength;
    facts.obliqueZ0 = data.oblique ? data.obliqueZ0 : 0.0f;
    for (std::size_t i = 0; i < 3; ++i) facts.lightDirection[i] = data.lightDirection[i];
}

void VulkanScene::DrawShadowReceiver(Frame& frame, const SceneCameraMatrices& camera, bool sun, std::uint32_t timestamps) {
    auto& shadows = *sunShadows_;
    auto& points = *pointLights_;
    const auto& settings = shadows.settings;
    const auto commands = frame.commands;
    // 世界颜色拷进副本（接收端写回颜色目标，不能边读边写）；深度转只读供接收端取样。
    std::array<VkImageMemoryBarrier2, 3> toCopy{
        ImageBarrier(target_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
            VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT),
        ImageBarrier(shadows.color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT),
        ImageBarrier(depth_.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, kDepthReadLayout,
            VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
            VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
            VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
            VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT)};
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.imageMemoryBarrierCount = static_cast<std::uint32_t>(toCopy.size());
    dependency.pImageMemoryBarriers = toCopy.data();
    vk_.vkCmdPipelineBarrier2(commands, &dependency);
    VkImageCopy region{};
    region.srcSubresource = region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.extent = {width_, height_, 1};
    vk_.vkCmdCopyImage(commands, target_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, shadows.color.image,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    std::array<VkImageMemoryBarrier2, 2> toShade{
        ImageBarrier(shadows.color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT),
        ImageBarrier(target_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_PIPELINE_STAGE_2_COPY_BIT, 0, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT)};
    dependency.imageMemoryBarrierCount = static_cast<std::uint32_t>(toShade.size());
    dependency.pImageMemoryBarriers = toShade.data();
    vk_.vkCmdPipelineBarrier2(commands, &dependency);

    // 接收端 UBO：与给级联的是同一组 D3D 行矩阵；视口是整个视图，深度清为 1.0（D32F）。TAA 与水面关。
    // 太阳没画时不给级联、强度为 0（只加点光）；点光的法线从深度重建，所以投影必须是真实投影。
    war3_lighting::ReceiverFrame receiver;
    receiver.view = ToMat4(camera.view);
    receiver.proj = ToMat4(camera.projection);
    receiver.viewProj = ToMat4(camera.scene);
    receiver.invViewProj = ToMat4(InverseMatrix(camera.scene));
    receiver.viewportWidth = static_cast<float>(width_);
    receiver.viewportHeight = static_cast<float>(height_);
    war3_lighting::ReceiverShadowSettings receiverSettings;
    // WarVK 1.31.02 起游戏默认 PCF（玩家设置 Shadows.Pcss 默认 0），预览跟游戏默认一致；PCSS 着色路径保留，只是不开。
    // 光照核心的 ReceiverShadowSettings 默认值仍是 pcssEnabled=true（与 WarVK 仓库的副本一致），所以在这里显式关。
    receiverSettings.pcssEnabled = false;
    if (sun) {
        receiver.csm = &shadows.data;
        receiver.shadowResolution = shadows.resolution;
        receiver.shadowStrength = settings.shadowStrength;
        receiver.shadowTint = war3_lighting::Vec4(settings.shadowTint[0], settings.shadowTint[1], settings.shadowTint[2], 0.0f);
        receiver.sunDirection = shadows.data.cascadeCount ? shadows.data.lightDirection
            : war3_lighting::Vec4(settings.fallbackDirection[0], settings.fallbackDirection[1], settings.fallbackDirection[2], 0.0f);
        receiverSettings.receiverBias = settings.receiverBias;
        receiverSettings.cascadeBlendRange = settings.cascadeBlendRange;
        receiverSettings.debugMode = settings.debugMode;
    }
    receiver.pointLights = points.drawn;
    receiver.farClearRaw = 1.0f;
    receiver.farClearKnown = true;
    const auto uniform = war3_lighting::PackReceiverUniform(receiver, receiverSettings, war3_lighting::WorldPcss{});
    const auto uniformInfo = Uniform(frame, &uniform, sizeof(uniform));

    if (timestamps != UINT32_MAX) vk_.vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, queries_, timestamps);
    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = target_.view;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea = {{0, 0}, {width_, height_}};
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &color;
    vk_.vkCmdBeginRendering(commands, &rendering);
    const VkViewport viewport{0, 0, static_cast<float>(width_), static_cast<float>(height_), 0, 1};
    const VkRect2D scissor{{0, 0}, {width_, height_}};
    vk_.vkCmdSetViewport(commands, 0, 1, &viewport);
    vk_.vkCmdSetScissor(commands, 0, 1, &scissor);
    const auto layout = points.drawn ? points.receiverLayout : shadows.receiverLayout;
    vk_.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, points.drawn ? points.receiverPipeline : shadows.receiverPipeline);
    // 太阳没画时阴影图不可读（可能从未画过），3、4、5 绑中性图（强度为 0，不会取样到）。
    const auto sunMap = sun ? shadows.arrayView : points.neutralArray;
    const VkDescriptorImageInfo images[]{
        {shadows.rawSampler, shadows.color.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {shadows.rawSampler, depth_.view, kDepthReadLayout},
        {shadows.rawSampler, sunMap, kDepthReadLayout},
        {shadows.compareSampler, sunMap, kDepthReadLayout},
        {shadows.rawSampler, sunMap, kDepthReadLayout}, // 地表遮罩关着（u_viewportZ.z = 0），随便绑一张二维数组图
        // 7：立方阴影图（NEAREST、CLAMP_TO_EDGE、不比较）；本帧没画立方阴影时绑中性立方体数组（读作没有遮挡）。
        {shadows.rawSampler, points.readyMask ? points.cubeView : points.neutralCube, kDepthReadLayout}};
    std::array<VkWriteDescriptorSet, 9> writes{};
    VkDescriptorBufferInfo lightInfo{}, pointShadowInfo{};
    std::uint32_t writeCount = 6;
    if (points.drawn) {
        // 6 灯块（784 字节）、8 立方阴影块（160 字节），由核心打包；没画好的投影灯在块里读作不投影。
        const auto lightBlock = war3_lighting::PackPointLightUniform(points.list, receiver.view, points.core);
        const auto pointShadowBlock = war3_lighting::PackPointShadowUniform(points.plan, points.core, points.readyMask);
        lightInfo = Uniform(frame, &lightBlock, sizeof(lightBlock));
        pointShadowInfo = Uniform(frame, &pointShadowBlock, sizeof(pointShadowBlock));
        writeCount = 9;
    }
    for (std::uint32_t binding = 0; binding < writeCount; ++binding) {
        auto& write = writes[binding];
        write = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstBinding = binding; write.descriptorCount = 1;
        const bool buffer = binding == 0 || binding == 6 || binding == 8;
        write.descriptorType = buffer ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        if (binding == 0) write.pBufferInfo = &uniformInfo;
        else if (binding == 6) write.pBufferInfo = &lightInfo;
        else if (binding == 8) write.pBufferInfo = &pointShadowInfo;
        else write.pImageInfo = &images[binding == 7 ? 5 : binding - 1];
    }
    vk_.vkCmdPushDescriptorSetKHR(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, writeCount, writes.data());
    vk_.vkCmdPushConstants(commands, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(shadows.compareMode), &shadows.compareMode);
    vk_.vkCmdDraw(commands, 3, 1, 0, 0);
    vk_.vkCmdEndRendering(commands);
    if (timestamps != UINT32_MAX) vk_.vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries_, timestamps + 1);
}

} // namespace War3Map::Render
