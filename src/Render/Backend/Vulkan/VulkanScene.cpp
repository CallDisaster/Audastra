#include "VulkanModels.h"
#include "War3MapCore/Render/TerrainTextureAtlas.h"
#include <DirectXMath.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <stdexcept>
#include "SpvVSMain.h"
#include "SpvPSMain.h"
#include "SpvVSTerrain.h"
#include "SpvVSTerrainGrid.h"
#include "SpvVSTerrainGridWater.h"
#include "SpvPSTerrain.h"
#include "SpvVSModel.h"
#include "SpvPSModel.h"
#include "SpvVSSkinnedModel.h"
#include "SpvVSParticle.h"
#include "SpvPSParticle.h"

namespace War3Map::Render {
namespace {
using namespace DirectX;
constexpr VkFormat kColorFormat = VK_FORMAT_R8G8B8A8_UNORM;
constexpr VkFormat kDepthFormat = VK_FORMAT_D32_SFLOAT;
constexpr VkDeviceSize kUniformRing = 4ull * 1024 * 1024;
constexpr auto kFenceWait = std::chrono::seconds(5);
// 着色器模块顺序与 VulkanScene::Vs / Ps 枚举对应。
enum ShaderIndex : std::size_t { kVSMain, kPSMain, kVSTerrain, kVSTerrainGrid, kVSTerrainGridWater, kPSTerrain, kVSModel, kPSModel, kVSSkinnedModel, kVSParticle, kPSParticle };
// 绑定号 = HLSL 寄存器号 + DXC 偏移（b+0、t+16、s+32），见 CMakeLists 的 SPIR-V 规则。
constexpr std::uint32_t kCamera = 0, kTerrainTexture = 1, kEnvironment = 3, kGridParameters = 5;
constexpr std::uint32_t kTerrainImage = 16, kShadowImage = 17, kGroundGrid = 24, kBaseQuads = 25, kWaterGrid = 26,
    kWaterQuads = 27, kTerrainSampler = 32, kModelSampler = 33, kShadowSampler = 34;

HRESULT FromVk(VkResult result) noexcept {
    switch (result) {
    case VK_SUCCESS: return S_OK;
    case VK_ERROR_OUT_OF_HOST_MEMORY: case VK_ERROR_OUT_OF_DEVICE_MEMORY: return E_OUTOFMEMORY;
    case VK_ERROR_DEVICE_LOST: return DXGI_ERROR_DEVICE_REMOVED;
    case VK_TIMEOUT: return HRESULT_FROM_WIN32(WAIT_TIMEOUT);
    case VK_ERROR_INITIALIZATION_FAILED: case VK_ERROR_INCOMPATIBLE_DRIVER: case VK_ERROR_FEATURE_NOT_PRESENT:
    case VK_ERROR_EXTENSION_NOT_PRESENT: case VK_ERROR_LAYER_NOT_PRESENT: return DXGI_ERROR_UNSUPPORTED;
    default: return E_FAIL;
    }
}
#define WAR3_VK_TRY(expression) do { const VkResult vkResult_ = (expression); \
    if (vkResult_ != VK_SUCCESS) return FromVk(vkResult_); } while (false)

// 设备不满足要求时说明原因：总写调试输出；WAR3_RENDER_VULKAN_TRACE=1 时也写 stderr，便于命令行工具里看。
HRESULT Unsupported(const char* reason) noexcept {
    char line[256]{};
    std::snprintf(line, sizeof(line), "war3-render-vulkan: unsupported: %s\n", reason);
    OutputDebugStringA(line);
    char flag[8]{};
    if (GetEnvironmentVariableA("WAR3_RENDER_VULKAN_TRACE", flag, sizeof(flag)) && flag[0] == '1') std::fputs(line, stderr);
    return DXGI_ERROR_UNSUPPORTED;
}

std::vector<std::uint32_t> Words(const unsigned char* bytes, std::size_t size) {
    std::vector<std::uint32_t> words((size + 3) / 4);
    std::memcpy(words.data(), bytes, size);
    return words;
}
std::uint64_t Nanoseconds(std::chrono::steady_clock::duration duration) noexcept {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count());
}
VkImageMemoryBarrier2 ImageBarrier(VkImage image, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to,
    VkPipelineStageFlags2 sourceStage, VkAccessFlags2 sourceAccess, VkPipelineStageFlags2 targetStage,
    VkAccessFlags2 targetAccess, std::uint32_t firstMip = 0, std::uint32_t mipCount = VK_REMAINING_MIP_LEVELS) noexcept {
    VkImageMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    barrier.srcStageMask = sourceStage; barrier.srcAccessMask = sourceAccess;
    barrier.dstStageMask = targetStage; barrier.dstAccessMask = targetAccess;
    barrier.oldLayout = from; barrier.newLayout = to;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {aspect, firstMip, mipCount, 0, 1};
    return barrier;
}
// LUID 的 8 字节与 DXGI 相同：低 32 位 LowPart、高 32 位 HighPart。
LUID ToLuid(std::uint64_t value) noexcept {
    LUID luid{};
    luid.LowPart = static_cast<DWORD>(value & 0xffffffffu);
    luid.HighPart = static_cast<LONG>(value >> 32);
    return luid;
}
bool SystemDefaultLuid(LUID& output) noexcept {
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
    DXGI_ADAPTER_DESC1 desc{};
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || FAILED(factory->EnumAdapters1(0, &adapter))
        || FAILED(adapter->GetDesc1(&desc))) return false;
    output = desc.AdapterLuid;
    return true;
}
} // namespace

std::uint32_t VulkanScene::MemoryType(std::uint32_t bits, VkMemoryPropertyFlags properties) const noexcept {
    for (std::uint32_t index = 0; index < memory_.memoryTypeCount; ++index)
        if ((bits & (1u << index)) && (memory_.memoryTypes[index].propertyFlags & properties) == properties) return index;
    return UINT32_MAX;
}

VulkanScene::VulkanScene() : models_(std::make_unique<ModelBatch>(*this)) {}

HRESULT VulkanScene::Initialize(bool warp, std::uint64_t adapterLuid) {
    if (warp) return Unsupported("no software Vulkan device (WARP requested)"); // Vulkan 没有 WARP 等价物；无显卡测试继续走 D3D11。
    if (!vk_.LoadGlobal()) return Unsupported("vulkan-1.dll not found in the system directory");
    std::uint32_t loaderVersion = 0;
    if (vk_.vkEnumerateInstanceVersion(&loaderVersion) != VK_SUCCESS || loaderVersion < VK_API_VERSION_1_3)
        return Unsupported("Vulkan loader older than 1.3");
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.pApplicationName = "Audastra";
    application.pEngineName = "Audastra world view";
    application.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo create{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    create.pApplicationInfo = &application;
    // 仅调试：WAR3_RENDER_VULKAN_VALIDATION=1 时打开 Khronos 校验层（需本机装有 SDK）。
    const char* validation = "VK_LAYER_KHRONOS_validation";
    char flag[8]{};
    if (GetEnvironmentVariableA("WAR3_RENDER_VULKAN_VALIDATION", flag, sizeof(flag)) && flag[0] == '1') {
        create.enabledLayerCount = 1;
        create.ppEnabledLayerNames = &validation;
    }
    WAR3_VK_TRY(vk_.vkCreateInstance(&create, nullptr, &instance_));
    if (!vk_.LoadInstance(instance_)) return Unsupported("instance functions missing");
    auto hr = CreateDevice(adapterLuid);
    if (FAILED(hr)) return hr;
    hr = CreateSharedObjects();
    if (FAILED(hr)) return hr;
    return SetEnvironment(DefaultEnvironment());
}

HRESULT VulkanScene::CreateDevice(std::uint64_t adapterLuid) {
    std::uint32_t count = 0;
    WAR3_VK_TRY(vk_.vkEnumeratePhysicalDevices(instance_, &count, nullptr));
    if (count == 0) return Unsupported("no Vulkan devices");
    std::vector<VkPhysicalDevice> devices(count);
    WAR3_VK_TRY(vk_.vkEnumeratePhysicalDevices(instance_, &count, devices.data()));
    const auto luidOf = [&](VkPhysicalDevice device, LUID& luid) {
        VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
        VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id};
        vk_.vkGetPhysicalDeviceProperties2(device, &properties);
        if (!id.deviceLUIDValid) return false;
        std::memcpy(&luid, id.deviceLUID, sizeof(luid));
        return true;
    };
    const auto find = [&](const LUID& wanted) -> VkPhysicalDevice {
        for (auto device : devices) {
            LUID luid{};
            if (luidOf(device, luid) && luid.LowPart == wanted.LowPart && luid.HighPart == wanted.HighPart) return device;
        }
        return VK_NULL_HANDLE;
    };
    if (adapterLuid != 0) {
        physical_ = find(ToLuid(adapterLuid));
        adapterFallback_ = physical_ == VK_NULL_HANDLE;
    }
    if (!physical_) {
        LUID system{};
        if (SystemDefaultLuid(system)) physical_ = find(system);
    }
    if (!physical_) {
        // DXGI 默认卡没有 Vulkan 驱动时（例如基本显示适配器），取第一块独立显卡，再退到第一块设备。
        for (auto device : devices) {
            VkPhysicalDeviceProperties properties{};
            vk_.vkGetPhysicalDeviceProperties(device, &properties);
            if (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) { physical_ = device; break; }
        }
        if (!physical_) physical_ = devices.front();
    }
    VkPhysicalDeviceProperties properties{};
    vk_.vkGetPhysicalDeviceProperties(physical_, &properties);
    if (properties.apiVersion < VK_API_VERSION_1_3) return Unsupported("device below Vulkan 1.3");
    apiVersion_ = properties.apiVersion;
    uniformAlignment_ = std::max<VkDeviceSize>(properties.limits.minUniformBufferOffsetAlignment, 16);
    timestampPeriod_ = properties.limits.timestampPeriod;
    {
        const auto length = std::min(std::strlen(properties.deviceName), adapterName_.size() - 1);
        std::copy_n(properties.deviceName, length, adapterName_.data());
    }
    VkPhysicalDeviceVulkan12Features features12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceVulkan13Features features13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &features12};
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &features13};
    vk_.vkGetPhysicalDeviceFeatures2(physical_, &features);
    // dx 布局的结构化缓冲（36 字节步长）需要 scalarBlockLayout。
    if (!features13.dynamicRendering || !features13.synchronization2 || !features12.scalarBlockLayout)
        return Unsupported("dynamicRendering, synchronization2 or scalarBlockLayout missing");
    // DXC targeting SPIR-V 1.6 lowers HLSL discard to OpDemoteToHelperInvocation.
    // Vulkan 1.3 requires support, but the device feature still has to be explicitly enabled.
    if (!features13.shaderDemoteToHelperInvocation) return Unsupported("Vulkan 1.3 shader demote missing");
    std::uint32_t extensionCount = 0;
    WAR3_VK_TRY(vk_.vkEnumerateDeviceExtensionProperties(physical_, nullptr, &extensionCount, nullptr));
    std::vector<VkExtensionProperties> extensions(extensionCount);
    WAR3_VK_TRY(vk_.vkEnumerateDeviceExtensionProperties(physical_, nullptr, &extensionCount, extensions.data()));
    const bool pushDescriptor = std::any_of(extensions.begin(), extensions.end(), [](const auto& extension) {
        return std::strcmp(extension.extensionName, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME) == 0;
    });
    if (!pushDescriptor) return Unsupported("VK_KHR_push_descriptor missing");
    std::uint32_t familyCount = 0;
    vk_.vkGetPhysicalDeviceQueueFamilyProperties(physical_, &familyCount, nullptr);
    std::vector<VkQueueFamilyProperties> families(familyCount);
    vk_.vkGetPhysicalDeviceQueueFamilyProperties(physical_, &familyCount, families.data());
    queueFamily_ = UINT32_MAX;
    for (std::uint32_t index = 0; index < familyCount; ++index)
        if (families[index].queueFlags & VK_QUEUE_GRAPHICS_BIT) { queueFamily_ = index; break; }
    if (queueFamily_ == UINT32_MAX) return Unsupported("no graphics queue");
    const auto validBits = families[queueFamily_].timestampValidBits;
    timestampMask_ = validBits >= 64 ? ~0ull : validBits == 0 ? 0 : ((1ull << validBits) - 1);

    VkPhysicalDeviceVulkan12Features enable12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    enable12.scalarBlockLayout = VK_TRUE;
    enable12.uniformBufferStandardLayout = features12.uniformBufferStandardLayout;
    VkPhysicalDeviceVulkan13Features enable13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &enable12};
    enable13.shaderDemoteToHelperInvocation = VK_TRUE;
    enable13.dynamicRendering = VK_TRUE;
    enable13.synchronization2 = VK_TRUE;
    VkPhysicalDeviceFeatures2 enable{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &enable13};
    enable.features.samplerAnisotropy = features.features.samplerAnisotropy;
    modelAnisotropy_ = features.features.samplerAnisotropy ? std::min(8.f, properties.limits.maxSamplerAnisotropy) : 0.f;
    depthBiasClamp_ = features.features.depthBiasClamp != 0;
    enable.features.depthBiasClamp = features.features.depthBiasClamp;
    skinStorageSupported_ = properties.limits.maxPerStageDescriptorStorageBuffers >= 5
        && properties.limits.maxDescriptorSetStorageBuffers >= 5;
    maxStorageRange_ = properties.limits.maxStorageBufferRange;
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueFamilyIndex = queueFamily_;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    const char* deviceExtensions[]{VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME};
    VkDeviceCreateInfo device{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &enable};
    device.queueCreateInfoCount = 1;
    device.pQueueCreateInfos = &queue;
    device.enabledExtensionCount = 1;
    device.ppEnabledExtensionNames = deviceExtensions;
    WAR3_VK_TRY(vk_.vkCreateDevice(physical_, &device, nullptr, &device_));
    if (!vk_.LoadDevice(device_)) return Unsupported("device functions missing");
    vk_.vkGetDeviceQueue(device_, queueFamily_, 0, &queue_);
    vk_.vkGetPhysicalDeviceMemoryProperties(physical_, &memory_);
    return S_OK;
}

HRESULT VulkanScene::CreateSharedObjects() {
    std::array<VkDescriptorSetLayoutBinding, 14> bindings{};
    const auto set = [&](std::size_t slot, std::uint32_t binding, VkDescriptorType type) {
        bindings[slot] = {binding, type, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    };
    set(0, kCamera, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
    set(1, kTerrainTexture, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
    set(2, 2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER); // ModelLayer，V1 起使用
    set(3, kEnvironment, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
    set(4, kGridParameters, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
    set(5, kTerrainImage, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE);
    set(6, kShadowImage, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE);
    set(7, kGroundGrid, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    set(8, kBaseQuads, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    set(9, kWaterGrid, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    set(10, kWaterQuads, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    set(11, kTerrainSampler, VK_DESCRIPTOR_TYPE_SAMPLER);
    set(12, kModelSampler, VK_DESCRIPTOR_TYPE_SAMPLER);
    set(13, kShadowSampler, VK_DESCRIPTOR_TYPE_SAMPLER);
    VkDescriptorSetLayoutCreateInfo layout{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    layout.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    layout.bindingCount = static_cast<std::uint32_t>(bindings.size());
    layout.pBindings = bindings.data();
    WAR3_VK_TRY(vk_.vkCreateDescriptorSetLayout(device_, &layout, nullptr, &setLayout_));
    VkPipelineLayoutCreateInfo pipelineLayout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pipelineLayout.setLayoutCount = 1;
    pipelineLayout.pSetLayouts = &setLayout_;
    WAR3_VK_TRY(vk_.vkCreatePipelineLayout(device_, &pipelineLayout, nullptr, &pipelineLayout_));

    // Separate layout: terrain fetch buffers and skin buffers never share a shader.
    const VkShaderStageFlags vs = VK_SHADER_STAGE_VERTEX_BIT, ps = VK_SHADER_STAGE_FRAGMENT_BIT;
    const VkDescriptorSetLayoutBinding modelBindings[]{
        {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, vs, nullptr},
        {2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, vs | ps, nullptr},
        {3, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, vs | ps, nullptr},
        {4, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, vs, nullptr},
        {16, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, ps, nullptr},
        {33, VK_DESCRIPTOR_TYPE_SAMPLER, 1, ps, nullptr},
        {18, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, vs, nullptr},
        {19, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, vs, nullptr},
        {20, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, vs, nullptr},
        {21, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, vs, nullptr},
        {22, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, vs, nullptr}
    };
    layout.bindingCount = skinStorageSupported_ ? static_cast<UINT>(std::size(modelBindings)) : 6u;
    layout.pBindings = modelBindings;
    WAR3_VK_TRY(vk_.vkCreateDescriptorSetLayout(device_, &layout, nullptr, &modelSetLayout_));
    pipelineLayout.pSetLayouts = &modelSetLayout_;
    WAR3_VK_TRY(vk_.vkCreatePipelineLayout(device_, &pipelineLayout, nullptr, &modelPipelineLayout_));

    const std::array<std::pair<const unsigned char*, std::size_t>, 11> sources{{
        {kSpvVSMain, sizeof(kSpvVSMain)}, {kSpvPSMain, sizeof(kSpvPSMain)}, {kSpvVSTerrain, sizeof(kSpvVSTerrain)},
        {kSpvVSTerrainGrid, sizeof(kSpvVSTerrainGrid)}, {kSpvVSTerrainGridWater, sizeof(kSpvVSTerrainGridWater)},
        {kSpvPSTerrain, sizeof(kSpvPSTerrain)},
        {kSpvVSModel, sizeof(kSpvVSModel)},
        {kSpvPSModel, sizeof(kSpvPSModel)},
        {kSpvVSSkinnedModel, sizeof(kSpvVSSkinnedModel)},
        {kSpvVSParticle, sizeof(kSpvVSParticle)},
        {kSpvPSParticle, sizeof(kSpvPSParticle)}}};
    for (std::size_t index = 0; index < sources.size(); ++index) {
        const auto words = Words(sources[index].first, sources[index].second);
        VkShaderModuleCreateInfo module{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        module.codeSize = sources[index].second;
        module.pCode = words.data();
        WAR3_VK_TRY(vk_.vkCreateShaderModule(device_, &module, nullptr, &shaders_[index]));
    }

    VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
    sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST; // 与 D3D11 MIN_MAG_LINEAR_MIP_POINT 一致；PS 自行两级插值
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler.maxLod = VK_LOD_CLAMP_NONE;
    WAR3_VK_TRY(vk_.vkCreateSampler(device_, &sampler, nullptr, &terrainSampler_));
    sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    sampler.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK; // 阴影图外无阴影
    WAR3_VK_TRY(vk_.vkCreateSampler(device_, &sampler, nullptr, &shadowSampler_));
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    sampler.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    WAR3_VK_TRY(vk_.vkCreateSampler(device_, &sampler, nullptr, &particleSampler_));
    sampler.anisotropyEnable = modelAnisotropy_ > 1.f;
    sampler.maxAnisotropy = std::max(1.f, modelAnisotropy_);
    for (UINT flags = 0; flags < modelSamplers_.size(); ++flags) {
        sampler.addressModeU = (flags & 1) ? VK_SAMPLER_ADDRESS_MODE_REPEAT : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sampler.addressModeV = (flags & 2) ? VK_SAMPLER_ADDRESS_MODE_REPEAT : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        WAR3_VK_TRY(vk_.vkCreateSampler(device_, &sampler, nullptr, &modelSamplers_[flags]));
    }

    for (auto& frame : frames_) {
        VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        pool.queueFamilyIndex = queueFamily_;
        WAR3_VK_TRY(vk_.vkCreateCommandPool(device_, &pool, nullptr, &frame.pool));
        VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        allocate.commandPool = frame.pool;
        allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocate.commandBufferCount = 1;
        WAR3_VK_TRY(vk_.vkAllocateCommandBuffers(device_, &allocate, &frame.commands));
        VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        WAR3_VK_TRY(vk_.vkCreateFence(device_, &fence, nullptr, &frame.fence));
        auto hr = CreateBuffer(kUniformRing, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, frame.uniforms);
        if (FAILED(hr)) return hr;
    }
    {
        VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        pool.queueFamilyIndex = queueFamily_;
        WAR3_VK_TRY(vk_.vkCreateCommandPool(device_, &pool, nullptr, &uploadPool_));
        VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        allocate.commandPool = uploadPool_;
        allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocate.commandBufferCount = 1;
        WAR3_VK_TRY(vk_.vkAllocateCommandBuffers(device_, &allocate, &uploadCommands_));
        VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        WAR3_VK_TRY(vk_.vkCreateFence(device_, &fence, nullptr, &uploadFence_));
    }
    if (timestampMask_ != 0) {
        VkQueryPoolCreateInfo pool{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        pool.queryType = VK_QUERY_TYPE_TIMESTAMP;
        pool.queryCount = static_cast<std::uint32_t>(gpuTimers_.size() * 2);
        // 建不出来时如实报告“无 GPU 时间”，不影响绘制。
        if (vk_.vkCreateQueryPool(device_, &pool, nullptr, &queries_) != VK_SUCCESS) queries_ = VK_NULL_HANDLE;
    }

    VkCommandBuffer commands = VK_NULL_HANDLE;
    auto hr = BeginUpload(commands);
    if (FAILED(hr)) return hr;
    const std::uint32_t zero = 0;
    hr = CreateR8Texture(reinterpret_cast<const std::uint8_t*>(&zero), 1, 1, dummyShadow_);
    if (SUCCEEDED(hr)) {
        TextureRgba transparent;
        transparent.mips.push_back({1, 1, std::vector<std::uint8_t>(4, 0)});
        hr = CreateTexture(transparent, true, dummyColor_);
    }
    if (SUCCEEDED(hr)) {
        const std::array<std::uint8_t, 256> zeros{};
        hr = CreateDeviceBuffer(zeros.data(), zeros.size(), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, dummyStorage_);
    }
    if (SUCCEEDED(hr)) {
        // 无场景时的参考网格，与 D3D11 后端相同。
        std::vector<War3RenderVertexV2> grid;
        for (int index = -16; index <= 16; ++index) {
            const float position = static_cast<float>(index) * 128.0f;
            const float color = index == 0 ? 0.5f : 0.24f;
            grid.push_back({position, -2048, 0, 0.18f, color, 0.30f});
            grid.push_back({position, 2048, 0, 0.18f, color, 0.30f});
            grid.push_back({-2048, position, 0, color, 0.22f, 0.24f});
            grid.push_back({2048, position, 0, color, 0.22f, 0.24f});
        }
        gridCount_ = static_cast<UINT>(grid.size());
        hr = CreateDeviceBuffer(grid.data(), grid.size() * sizeof(grid[0]), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, grid_);
    }
    const auto finished = FinishUpload();
    return FAILED(hr) ? hr : finished;
}

HRESULT VulkanScene::CreateBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags properties,
    Buffer& output) {
    Buffer buffer;
    buffer.size = size;
    VkBufferCreateInfo create{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    create.size = size;
    create.usage = usage;
    create.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    WAR3_VK_TRY(vk_.vkCreateBuffer(device_, &create, nullptr, &buffer.buffer));
    VkMemoryRequirements requirements{};
    vk_.vkGetBufferMemoryRequirements(device_, buffer.buffer, &requirements);
    auto type = MemoryType(requirements.memoryTypeBits, properties);
    if (type == UINT32_MAX) { Destroy(buffer); return E_OUTOFMEMORY; }
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = requirements.size;
    allocate.memoryTypeIndex = type;
    auto result = vk_.vkAllocateMemory(device_, &allocate, nullptr, &buffer.memory);
    if (result == VK_SUCCESS) result = vk_.vkBindBufferMemory(device_, buffer.buffer, buffer.memory, 0);
    if (result == VK_SUCCESS && (properties & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
        result = vk_.vkMapMemory(device_, buffer.memory, 0, VK_WHOLE_SIZE, 0, &buffer.mapped);
    if (result != VK_SUCCESS) { Destroy(buffer); return FromVk(result); }
    output = buffer;
    return S_OK;
}

// 设备本地缓冲：数据经暂存缓冲在当前上传批次里拷入（须在 BeginUpload/FinishUpload 之间调用）。
HRESULT VulkanScene::CreateDeviceBuffer(const void* data, VkDeviceSize size, VkBufferUsageFlags usage, Buffer& output) {
    if (size == 0) { output = {}; return S_OK; }
    Buffer staging, buffer;
    auto hr = CreateBuffer(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, staging);
    if (FAILED(hr)) return hr;
    std::memcpy(staging.mapped, data, static_cast<std::size_t>(size));
    hr = CreateBuffer(size, usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, buffer);
    if (FAILED(hr)) { Destroy(staging); return hr; }
    try { uploadStaging_.push_back(staging); } catch (...) { Destroy(staging); Destroy(buffer); return E_OUTOFMEMORY; }
    const VkBufferCopy region{0, 0, size};
    vk_.vkCmdCopyBuffer(uploadCommands_, staging.buffer, buffer.buffer, 1, &region);
    output = buffer;
    return S_OK;
}

HRESULT VulkanScene::CreateImage(std::uint32_t width, std::uint32_t height, std::uint32_t mips, VkFormat format,
    VkImageUsageFlags usage, Image& output) {
    Image image;
    image.width = width; image.height = height; image.mips = mips; image.format = format;
    VkImageCreateInfo create{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    create.imageType = VK_IMAGE_TYPE_2D;
    create.format = format;
    create.extent = {width, height, 1};
    create.mipLevels = mips;
    create.arrayLayers = 1;
    create.samples = VK_SAMPLE_COUNT_1_BIT;
    create.tiling = VK_IMAGE_TILING_OPTIMAL;
    create.usage = usage;
    create.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    create.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    WAR3_VK_TRY(vk_.vkCreateImage(device_, &create, nullptr, &image.image));
    VkMemoryRequirements requirements{};
    vk_.vkGetImageMemoryRequirements(device_, image.image, &requirements);
    const auto type = MemoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (type == UINT32_MAX) { Destroy(image); return E_OUTOFMEMORY; }
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = requirements.size;
    allocate.memoryTypeIndex = type;
    auto result = vk_.vkAllocateMemory(device_, &allocate, nullptr, &image.memory);
    if (result == VK_SUCCESS) result = vk_.vkBindImageMemory(device_, image.image, image.memory, 0);
    if (result == VK_SUCCESS) {
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = image.image;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = format;
        const auto aspect = format == kDepthFormat ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
        view.subresourceRange = {static_cast<VkImageAspectFlags>(aspect), 0, mips, 0, 1};
        result = vk_.vkCreateImageView(device_, &view, nullptr, &image.view);
    }
    if (result != VK_SUCCESS) { Destroy(image); return FromVk(result); }
    output = image;
    return S_OK;
}

// 已给多级时原样上传；只给 mip0 时生成完整链（与 D3D11 的 GenerateMips 对应）。须在上传批次内调用。
HRESULT VulkanScene::CreateTexture(const TextureRgba& source, bool exactMips, Image& output) {
    if (source.mips.empty()) return E_INVALIDARG;
    const auto& top = source.mips.front();
    const bool generate = !exactMips && source.mips.size() == 1 && !(top.width == 1 && top.height == 1);
    if (exactMips && source.mips.size() > 12) return E_INVALIDARG;
    std::uint32_t levels = static_cast<std::uint32_t>(source.mips.size());
    if (generate) {
        levels = 1;
        for (auto size = std::max(top.width, top.height); size > 1; size >>= 1) ++levels;
    }
    // 每级 16 字节对齐放进同一个暂存缓冲。
    std::vector<VkDeviceSize> offsets;
    VkDeviceSize total = 0;
    const std::size_t uploaded = generate ? 1 : source.mips.size();
    for (std::size_t level = 0; level < uploaded; ++level) {
        offsets.push_back(total);
        total += (source.mips[level].rgba.size() + 15) & ~VkDeviceSize(15);
    }
    if (!top.width || !top.height) return E_INVALIDARG;
    std::vector<VkBufferImageCopy> regions;
    regions.reserve(uploaded);
    UINT w = top.width, h = top.height;
    for (const auto& mip : source.mips) {
        if (mip.width != w || mip.height != h || mip.rgba.size() / 4 != std::uint64_t(w) * h
            || mip.rgba.size() % 4) return E_INVALIDARG;
        if (w == 1 && h == 1 && &mip != &source.mips.back()) return E_INVALIDARG;
        w = std::max(1u, w / 2); h = std::max(1u, h / 2);
    }
    Buffer staging;
    auto hr = CreateBuffer(std::max<VkDeviceSize>(total, 16), VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, staging);
    if (FAILED(hr)) return hr;
    for (std::size_t level = 0; level < uploaded; ++level)
        std::memcpy(static_cast<std::uint8_t*>(staging.mapped) + offsets[level], source.mips[level].rgba.data(),
            source.mips[level].rgba.size());
    Image image;
    hr = CreateImage(top.width, top.height, levels, kColorFormat, VK_IMAGE_USAGE_SAMPLED_BIT
        | VK_IMAGE_USAGE_TRANSFER_DST_BIT | (generate ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0), image);
    if (FAILED(hr)) { Destroy(staging); return hr; }
    try { uploadStaging_.push_back(staging); } catch (...) { Destroy(staging); Destroy(image); return E_OUTOFMEMORY; }
    auto toTransfer = ImageBarrier(image.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_TRANSFER_BIT,
        VK_ACCESS_2_TRANSFER_WRITE_BIT);
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.imageMemoryBarrierCount = 1;
    dependency.pImageMemoryBarriers = &toTransfer;
    vk_.vkCmdPipelineBarrier2(uploadCommands_, &dependency);
    for (std::size_t level = 0; level < uploaded; ++level) {
        VkBufferImageCopy region{};
        region.bufferOffset = offsets[level];
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, static_cast<std::uint32_t>(level), 0, 1};
        region.imageExtent = {source.mips[level].width, source.mips[level].height, 1};
        regions.push_back(region);
    }
    vk_.vkCmdCopyBufferToImage(uploadCommands_, staging.buffer, image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        static_cast<std::uint32_t>(regions.size()), regions.data());
    if (generate) {
        std::int32_t width = static_cast<std::int32_t>(top.width), height = static_cast<std::int32_t>(top.height);
        for (std::uint32_t level = 1; level < levels; ++level) {
            auto toSource = ImageBarrier(image.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, level - 1, 1);
            dependency.pImageMemoryBarriers = &toSource;
            vk_.vkCmdPipelineBarrier2(uploadCommands_, &dependency);
            const std::int32_t nextWidth = std::max(1, width / 2), nextHeight = std::max(1, height / 2);
            VkImageBlit blit{};
            blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level - 1, 0, 1};
            blit.srcOffsets[1] = {width, height, 1};
            blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1};
            blit.dstOffsets[1] = {nextWidth, nextHeight, 1};
            vk_.vkCmdBlitImage(uploadCommands_, image.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image.image,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
            width = nextWidth; height = nextHeight;
        }
        std::array<VkImageMemoryBarrier2, 2> finish{
            ImageBarrier(image.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
                VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, 0, levels - 1),
            ImageBarrier(image.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, levels - 1, 1)};
        dependency.imageMemoryBarrierCount = 2;
        dependency.pImageMemoryBarriers = finish.data();
        vk_.vkCmdPipelineBarrier2(uploadCommands_, &dependency);
    } else {
        auto toShader = ImageBarrier(image.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
            VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        dependency.pImageMemoryBarriers = &toShader;
        vk_.vkCmdPipelineBarrier2(uploadCommands_, &dependency);
    }
    output = image;
    return S_OK;
}

HRESULT VulkanScene::CreateR8Texture(const std::uint8_t* pixels, std::uint32_t width, std::uint32_t height, Image& output) {
    const VkDeviceSize bytes = VkDeviceSize(width) * height;
    Buffer staging;
    auto hr = CreateBuffer(std::max<VkDeviceSize>(bytes, 4), VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, staging);
    if (FAILED(hr)) return hr;
    std::memcpy(staging.mapped, pixels, static_cast<std::size_t>(bytes));
    Image image;
    hr = CreateImage(width, height, 1, VK_FORMAT_R8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, image);
    if (FAILED(hr)) { Destroy(staging); return hr; }
    try { uploadStaging_.push_back(staging); } catch (...) { Destroy(staging); Destroy(image); return E_OUTOFMEMORY; }
    auto barrier = ImageBarrier(image.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_TRANSFER_BIT,
        VK_ACCESS_2_TRANSFER_WRITE_BIT);
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.imageMemoryBarrierCount = 1;
    dependency.pImageMemoryBarriers = &barrier;
    vk_.vkCmdPipelineBarrier2(uploadCommands_, &dependency);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {width, height, 1};
    vk_.vkCmdCopyBufferToImage(uploadCommands_, staging.buffer, image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    barrier = ImageBarrier(image.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    vk_.vkCmdPipelineBarrier2(uploadCommands_, &dependency);
    output = image;
    return S_OK;
}

void VulkanScene::Destroy(Buffer& buffer) noexcept {
    if (device_) {
        if (buffer.mapped) vk_.vkUnmapMemory(device_, buffer.memory);
        if (buffer.buffer) vk_.vkDestroyBuffer(device_, buffer.buffer, nullptr);
        if (buffer.memory) vk_.vkFreeMemory(device_, buffer.memory, nullptr);
    }
    buffer = {};
}
void VulkanScene::Destroy(Image& image) noexcept {
    if (device_) {
        if (image.view) vk_.vkDestroyImageView(device_, image.view, nullptr);
        if (image.image) vk_.vkDestroyImage(device_, image.image, nullptr);
        if (image.memory) vk_.vkFreeMemory(device_, image.memory, nullptr);
    }
    image = {};
}
void VulkanScene::Destroy(TerrainGridGpu& grid) noexcept {
    for (auto* buffer : {&grid.ground, &grid.water, &grid.baseQuads, &grid.waterQuads, &grid.baseIndices,
        &grid.blightIndices, &grid.waterIndices, &grid.constants}) Destroy(*buffer);
    grid = {};
}

HRESULT VulkanScene::BeginUpload(VkCommandBuffer& commands) {
    WAR3_VK_TRY(vk_.vkResetCommandPool(device_, uploadPool_, 0));
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    WAR3_VK_TRY(vk_.vkBeginCommandBuffer(uploadCommands_, &begin));
    commands = uploadCommands_;
    return S_OK;
}

// 提交本批上传并等它完成；之后释放全部暂存缓冲。失败时同样释放暂存，资源由调用方丢弃。
HRESULT VulkanScene::FinishUpload() {
    VkMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT; barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT; barrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT;
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.memoryBarrierCount = 1; dep.pMemoryBarriers = &barrier;
    vk_.vkCmdPipelineBarrier2(uploadCommands_, &dep);
    auto result = vk_.vkEndCommandBuffer(uploadCommands_);
    if (result == VK_SUCCESS) {
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &uploadCommands_;
        result = vk_.vkResetFences(device_, 1, &uploadFence_);
        if (result == VK_SUCCESS) result = vk_.vkQueueSubmit(queue_, 1, &submit, uploadFence_);
        if (result == VK_SUCCESS) {
            result = vk_.vkWaitForFences(device_, 1, &uploadFence_, VK_TRUE, UINT64_MAX);
            if (result != VK_SUCCESS && result != VK_ERROR_DEVICE_LOST) vk_.vkDeviceWaitIdle(device_);
        }
    }
    for (auto& staging : uploadStaging_) Destroy(staging);
    uploadStaging_.clear();
    return FromVk(result);
}

// 替换资源前等在途帧做完（D3D11 由驱动代管；Vulkan 要自己保证 GPU 不再读旧资源）。
HRESULT VulkanScene::WaitFrames() noexcept {
    for (auto& frame : frames_) {
        if (!frame.submitted) continue;
        const auto result = vk_.vkWaitForFences(device_, 1, &frame.fence, VK_TRUE,
            static_cast<std::uint64_t>(std::chrono::nanoseconds(kFenceWait).count()));
        if (result != VK_SUCCESS) return FromVk(result);
        WAR3_VK_TRY(vk_.vkResetFences(device_, 1, &frame.fence));
        frame.submitted = false;
    }
    return S_OK;
}

VkPipeline VulkanScene::Pipeline(const PipelineKey& key) {
    if (key.vs == Vs::Skin && !skinStorageSupported_) throw HRESULT(DXGI_ERROR_UNSUPPORTED);
    const auto packed = key.Packed();
    if (const auto found = pipelines_.find(packed); found != pipelines_.end()) return found->second;
    VkVertexInputBindingDescription vertexBindings[]{{0, 0, VK_VERTEX_INPUT_RATE_VERTEX}, {1, 0, VK_VERTEX_INPUT_RATE_INSTANCE}};
    auto& binding = vertexBindings[0];
    std::array<VkVertexInputAttributeDescription, 12> attributes{};
    VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    if (key.vs == Vs::Main) {
        binding.stride = sizeof(War3RenderVertexV2);
        attributes[0] = {0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0};
        attributes[1] = {1, 0, VK_FORMAT_R32G32B32_SFLOAT, 12};
        input.vertexAttributeDescriptionCount = 2;
    } else if (key.vs == Vs::Terrain) {
        binding.stride = sizeof(War3RenderTerrainVertexV2);
        attributes[0] = {0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0};
        attributes[1] = {1, 0, VK_FORMAT_R32G32B32_SFLOAT, 12};
        attributes[2] = {2, 0, VK_FORMAT_R32G32_SFLOAT, 24};
        input.vertexAttributeDescriptionCount = 3;
    } else if (key.vs == Vs::Model || key.vs == Vs::Skin) {
        const bool skin = key.vs == Vs::Skin;
        binding.stride = skin ? sizeof(War3RenderSkinnedModelVertexV2) : sizeof(War3RenderModelVertexV2);
        vertexBindings[1].stride = skin ? sizeof(ModelBatch::Instance) : sizeof(War3RenderModelInstanceV2);
        UINT loc = 0;
        const auto add = [&](UINT slot, VkFormat format, UINT offset) {
            attributes[loc] = {loc, slot, format, offset}; ++loc;
        };
        add(0, VK_FORMAT_R32G32B32_SFLOAT, 0); add(0, VK_FORMAT_R32G32B32_SFLOAT, 12);
        add(0, VK_FORMAT_R32G32_SFLOAT, 24);
        if (skin) add(0, VK_FORMAT_R32_UINT, 32);
        for (UINT row = 0; row < 3; ++row) add(1, VK_FORMAT_R32G32B32A32_SFLOAT, 4 + row * 16);
        add(1, VK_FORMAT_R32G32B32_SFLOAT, 52);
        if (skin) for (UINT field = 0; field < 4; ++field) add(1, VK_FORMAT_R32_UINT, 64 + field * 4);
        input.vertexAttributeDescriptionCount = loc;
    } else if (key.vs == Vs::Particle) {
        binding.stride = sizeof(War3RenderParticleVertexV2);
        attributes[0] = {0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0};
        attributes[1] = {1, 0, VK_FORMAT_R32G32_SFLOAT, 12};
        attributes[2] = {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 20};
        input.vertexAttributeDescriptionCount = 3;
    }
    if (input.vertexAttributeDescriptionCount) {
        input.vertexBindingDescriptionCount = vertexBindings[1].stride ? 2u : 1u;
        input.pVertexBindingDescriptions = &binding;
        input.pVertexAttributeDescriptions = attributes.data();
    }
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = key.lines ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = key.cullMode;
    raster.frontFace = key.frontFace;
    raster.lineWidth = 1.0f;
    if (key.decal) {
        if (!depthBiasClamp_) throw HRESULT(DXGI_ERROR_UNSUPPORTED);
        raster.depthBiasEnable = VK_TRUE;
        raster.depthBiasConstantFactor = -1.f; raster.depthBiasSlopeFactor = -.25f; raster.depthBiasClamp = -1e-7f;
    }
    VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    switch (key.depth) {
    case Depth::DefaultLess: depth.depthTestEnable = depth.depthWriteEnable = VK_TRUE; depth.depthCompareOp = VK_COMPARE_OP_LESS; break;
    case Depth::LessEqualWrite: depth.depthTestEnable = depth.depthWriteEnable = VK_TRUE; depth.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL; break;
    case Depth::LessEqualRead: depth.depthTestEnable = VK_TRUE; depth.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL; break;
    case Depth::Off: depth.depthCompareOp = VK_COMPARE_OP_ALWAYS; break;
    }
    VkPipelineColorBlendAttachmentState attachment{};
    attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT
        | VK_COLOR_COMPONENT_A_BIT;
    if (key.blend) {
        // 地表过渡层：颜色按 alpha 混合，目标 alpha 保持（截图约定 alpha=255）。
        attachment.blendEnable = VK_TRUE;
        attachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        if (key.filter == 3 || key.filter == 4) attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
        if (key.filter == 5 || key.filter == 6) {
            attachment.srcColorBlendFactor = key.filter == 5 ? VK_BLEND_FACTOR_ZERO : VK_BLEND_FACTOR_DST_COLOR;
            attachment.dstColorBlendFactor = VK_BLEND_FACTOR_SRC_COLOR;
        }
        attachment.colorBlendOp = VK_BLEND_OP_ADD;
        attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        attachment.alphaBlendOp = VK_BLEND_OP_ADD;
    }
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = 1;
    blend.pAttachments = &attachment;
    const VkDynamicState dynamics[]{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = dynamics;
    const std::array<std::size_t, 7> vertexShaders{kVSMain, kVSTerrain, kVSTerrainGrid, kVSTerrainGridWater, kVSModel, kVSSkinnedModel, kVSParticle};
    const std::array<const char*, 7> vertexNames{"VSMain", "VSTerrain", "VSTerrainGrid", "VSTerrainGridWater", "VSModel", "VSSkinnedModel", "VSParticle"};
    const std::array<std::size_t, 4> pixelShaders{kPSMain, kPSTerrain, kPSModel, kPSParticle};
    const std::array<const char*, 4> pixelNames{"PSMain", "PSTerrain", "PSModel", "PSParticle"};
    std::array<VkPipelineShaderStageCreateInfo, 2> stages{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT,
        shaders_[vertexShaders[std::size_t(key.vs)]], vertexNames[std::size_t(key.vs)], nullptr};
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT,
        shaders_[pixelShaders[std::size_t(key.ps)]], pixelNames[std::size_t(key.ps)], nullptr};
    VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachmentFormats = &kColorFormat;
    rendering.depthAttachmentFormat = kDepthFormat;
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
    create.layout = key.vs >= Vs::Model ? modelPipelineLayout_ : pipelineLayout_;
    VkPipeline pipeline = VK_NULL_HANDLE;
    const auto result = vk_.vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &create, nullptr, &pipeline);
    if (result != VK_SUCCESS) throw FromVk(result);
    try { pipelines_.emplace(packed, pipeline); }
    catch (...) { vk_.vkDestroyPipeline(device_, pipeline, nullptr); throw; }
    return pipeline;
}

VkDescriptorBufferInfo VulkanScene::Uniform(Frame& frame, const void* data, VkDeviceSize size) {
    auto cursor = (frame.uniformOffset + uniformAlignment_ - 1) / uniformAlignment_ * uniformAlignment_;
    if (cursor % kUniformRing + size > kUniformRing) cursor += kUniformRing - cursor % kUniformRing;
    const auto page = static_cast<std::size_t>(cursor / kUniformRing);
    if (page > frame.extraUniforms.size()) {
        frame.extraUniforms.emplace_back();
        const auto hr = CreateBuffer(kUniformRing, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, frame.extraUniforms.back());
        if (FAILED(hr)) { frame.extraUniforms.pop_back(); throw hr; }
    }
    auto& buffer = page ? frame.extraUniforms[page - 1] : frame.uniforms;
    const auto offset = cursor % kUniformRing;
    std::memcpy(static_cast<std::uint8_t*>(buffer.mapped) + offset, data, static_cast<std::size_t>(size));
    frame.uniformOffset = cursor + size;
    return {buffer.buffer, offset, size};
}

void VulkanScene::PushBindings(Frame& frame, VkCommandBuffer commands, const Bindings& bindings) {
    static const TextureParameters kNoTexture{};
    static const TerrainGridParameters kNoGrid{};
    const auto textureInfo = Uniform(frame, bindings.textureParameters ? bindings.textureParameters : &kNoTexture,
        sizeof(TextureParameters));
    const VkDescriptorBufferInfo gridInfo = bindings.gridConstants
        ? VkDescriptorBufferInfo{bindings.gridConstants->buffer, 0, sizeof(TerrainGridParameters)}
        : Uniform(frame, &kNoGrid, sizeof(TerrainGridParameters));
    const auto storage = [&](const Buffer* buffer) {
        const auto* chosen = buffer && buffer->buffer ? buffer : &dummyStorage_;
        return VkDescriptorBufferInfo{chosen->buffer, 0, VK_WHOLE_SIZE};
    };
    const std::array<VkDescriptorBufferInfo, 4> storages{storage(bindings.ground), storage(bindings.baseQuads),
        storage(bindings.water), storage(bindings.waterQuads)};
    const VkDescriptorImageInfo terrainImage{VK_NULL_HANDLE,
        (bindings.terrainTexture && bindings.terrainTexture->view ? bindings.terrainTexture : &dummyColor_)->view,
        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    const VkDescriptorImageInfo shadowImage{VK_NULL_HANDLE, (shadow_.view ? shadow_ : dummyShadow_).view,
        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    const VkDescriptorImageInfo samplers[]{{terrainSampler_, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED},
        {modelSamplers_[3], VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED}, {shadowSampler_, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED}};
    std::array<VkWriteDescriptorSet, 13> writes{};
    std::size_t count = 0;
    const auto buffer = [&](std::uint32_t binding, VkDescriptorType type, const VkDescriptorBufferInfo* info) {
        auto& write = writes[count++];
        write = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstBinding = binding; write.descriptorCount = 1; write.descriptorType = type; write.pBufferInfo = info;
    };
    const auto image = [&](std::uint32_t binding, VkDescriptorType type, const VkDescriptorImageInfo* info) {
        auto& write = writes[count++];
        write = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstBinding = binding; write.descriptorCount = 1; write.descriptorType = type; write.pImageInfo = info;
    };
    buffer(kCamera, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, &frame.camera);
    buffer(kTerrainTexture, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, &textureInfo);
    buffer(kEnvironment, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, &frame.environment);
    buffer(kGridParameters, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, &gridInfo);
    image(kTerrainImage, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &terrainImage);
    image(kShadowImage, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &shadowImage);
    buffer(kGroundGrid, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &storages[0]);
    buffer(kBaseQuads, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &storages[1]);
    buffer(kWaterGrid, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &storages[2]);
    buffer(kWaterQuads, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &storages[3]);
    image(kTerrainSampler, VK_DESCRIPTOR_TYPE_SAMPLER, &samplers[0]);
    image(kModelSampler, VK_DESCRIPTOR_TYPE_SAMPLER, &samplers[1]);
    image(kShadowSampler, VK_DESCRIPTOR_TYPE_SAMPLER, &samplers[2]);
    vk_.vkCmdPushDescriptorSetKHR(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_, 0,
        static_cast<std::uint32_t>(count), writes.data());
}

HRESULT VulkanScene::SetTarget(HWND window, UINT width, UINT height) {
    if (window) return E_NOTIMPL; // 窗口交换链在 V2 接入。
    if (width == 0 || height == 0) return E_INVALIDARG;
    if (width == width_ && height == height_ && target_.image) return S_OK;
    auto hr = WaitFrames();
    if (FAILED(hr)) return hr;
    Destroy(target_); Destroy(depth_); Destroy(readback_);
    width_ = height_ = 0;
    hr = CreateImage(width, height, 1, kColorFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, target_);
    if (SUCCEEDED(hr)) hr = CreateImage(width, height, 1, kDepthFormat, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, depth_);
    if (SUCCEEDED(hr)) hr = CreateBuffer(VkDeviceSize(width) * height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, readback_);
    if (FAILED(hr)) { Destroy(target_); Destroy(depth_); Destroy(readback_); return hr; }
    width_ = width; height_ = height;
    return S_OK;
}

HRESULT VulkanScene::SetMesh(const Mesh& mesh) try {
    // 输入检查与 D3D11Scene::SetMesh 逐条相同，两后端对同一输入给出同一结果码。
    constexpr std::uint64_t workingLimit = 128ull * 1024 * 1024;
    if (mesh.terrainGrid) {
        const bool empty = mesh.groundGrid.empty();
        const auto gridVertices = std::uint64_t(mesh.gridWidth) * mesh.gridHeight;
        const auto tileCount = mesh.gridWidth > 0 && mesh.gridHeight > 0
            ? std::uint64_t(mesh.gridWidth - 1) * (mesh.gridHeight - 1) : 0;
        if (!mesh.terrain || !mesh.vertices.empty() || mesh.blightFirstBatch != 0 || mesh.gridGroundTextureCount > 16
            || (empty ? (mesh.gridWidth != 0 || mesh.gridHeight != 0)
                : (mesh.gridWidth < 2 || mesh.gridHeight < 2 || mesh.gridWidth > 2049 || mesh.gridHeight > 2049
                    || tileCount > 262144 || gridVertices != mesh.groundGrid.size()))) return E_INVALIDARG;
        const bool water = !mesh.gridWaterQuads.empty(), blight = !mesh.blightBatches.empty();
        if (mesh.groundGrid.size() + mesh.waterGrid.size() + mesh.terrainVertices.size() > 1048576
            || mesh.baseQuads.size() > 262144 || mesh.gridWaterQuads.size() > 262144
            || mesh.baseIndices.size() != mesh.baseQuads.size() * 6
            || mesh.gridWaterIndices.size() != mesh.gridWaterQuads.size() * 6
            || (water ? mesh.waterGrid.size() != mesh.groundGrid.size() : !mesh.waterGrid.empty())
            || blight != !mesh.blightIndices.empty()
            || mesh.blightBatches.size() > WAR3_RENDER_TERRAIN_BLIGHT_MAX_BATCHES
            || mesh.textures.size() != mesh.gridGroundTextureCount + (blight ? 1u : 0u) + (water ? 1u : 0u)
            || mesh.indices.size() + mesh.baseIndices.size() + mesh.blightIndices.size() + mesh.gridWaterIndices.size() > 6291456
            || mesh.batches.size() + mesh.baseBatches.size() + mesh.blightBatches.size() + (water ? 1u : 0u) > 4096)
            return E_INVALIDARG;
        if (empty && (!mesh.terrainVertices.empty() || !mesh.indices.empty() || !mesh.batches.empty()
            || !mesh.baseQuads.empty() || !mesh.baseBatches.empty() || blight || water || !mesh.textures.empty())) return E_INVALIDARG;
        const auto validIndices = [](const auto& indices, std::size_t count) {
            return std::all_of(indices.begin(), indices.end(), [count](auto index) { return index < count; });
        };
        if (!validIndices(mesh.indices, mesh.terrainVertices.size())
            || !validIndices(mesh.baseIndices, mesh.baseQuads.size() * 4)
            || !validIndices(mesh.blightIndices, mesh.baseQuads.size() * 4)
            || !validIndices(mesh.gridWaterIndices, mesh.gridWaterQuads.size() * 4)) return E_INVALIDARG;
        for (const auto& quad : mesh.baseQuads) if (quad.sourceTile >= tileCount) return E_INVALIDARG;
        for (const auto& quad : mesh.gridWaterQuads)
            if (quad.sourceTile >= tileCount || quad.alphaLevel > 15) return E_INVALIDARG;
        const auto validBatches = [&](const auto& batches, std::size_t count, bool transition) {
            std::size_t next = 0;
            for (const auto& batch : batches) {
                const auto texture = batch.textureIndex;
                const auto slot = texture & ~WAR3_RENDER_TERRAIN_ALPHA_BLEND;
                if (batch.firstIndex != next || batch.indexCount == 0 || batch.indexCount > count - next
                    || (texture != WAR3_RENDER_HEIGHT_COLOR_TEXTURE
                        && (slot >= mesh.gridGroundTextureCount || (!transition && texture != slot)))
                    || (transition && (texture == WAR3_RENDER_HEIGHT_COLOR_TEXTURE
                        || (texture & WAR3_RENDER_TERRAIN_ALPHA_BLEND) == 0))) return false;
                next += batch.indexCount;
            }
            return next == count;
        };
        if (!validBatches(mesh.baseBatches, mesh.baseIndices.size(), false)
            || !validBatches(mesh.batches, mesh.indices.size(), true)) return E_INVALIDARG;
        std::size_t nextBlight = 0;
        for (const auto& batch : mesh.blightBatches) {
            if (batch.firstIndex != nextBlight || batch.indexCount == 0
                || batch.indexCount > mesh.blightIndices.size() - nextBlight) return E_INVALIDARG;
            nextBlight += batch.indexCount;
        }
        if (nextBlight != mesh.blightIndices.size()) return E_INVALIDARG;
        std::uint64_t rgbaBytes = 0;
        for (std::size_t index = 0; index < mesh.textures.size(); ++index) {
            const auto& texture = mesh.textures[index];
            if (texture.mips.empty() || texture.mips.size() > 12 || texture.maxSampleMip >= texture.mips.size()
                || (texture.atlasColumns != 4 && texture.atlasColumns != 8) || texture.atlasRows != 4) return E_INVALIDARG;
            const auto& top = texture.mips.front();
            if (top.width == 0 || top.height == 0 || top.width > 2048 || top.height > 2048) return E_INVALIDARG;
            std::uint64_t chainBytes = 0;
            for (std::size_t level = 0; level < texture.mips.size(); ++level) {
                const auto& mip = texture.mips[level];
                if (mip.width != std::max(1u, top.width >> level) || mip.height != std::max(1u, top.height >> level)
                    || mip.rgba.size() != std::uint64_t(mip.width) * mip.height * 4 || mip.rgba.size() > 16ull * 1024 * 1024)
                    return E_INVALIDARG;
                chainBytes += mip.rgba.size();
            }
            rgbaBytes += chainBytes;
            if (chainBytes > 24ull * 1024 * 1024 || rgbaBytes > 64ull * 1024 * 1024) return E_INVALIDARG;
            if (index == mesh.gridGroundTextureCount && blight && texture.atlasColumns != 8) return E_INVALIDARG;
            if (water && index + 1 == mesh.textures.size()
                && (top.width != 128 || top.height != 128 || texture.mips.size() != 1
                    || texture.maxSampleMip != 0 || texture.atlasColumns != 4)) return E_INVALIDARG;
        }
    }
    const bool bounded = mesh.terrainGrid || !mesh.blightBatches.empty();
    const auto ownedBytes = TerrainOwnedCapacityBytes(mesh);
    if (bounded && (ownedBytes > workingLimit
        || TerrainGridUploadMetadataBytes(mesh) > workingLimit - ownedBytes)) return E_INVALIDARG;
    if (mesh.blightBatches.size() > WAR3_RENDER_TERRAIN_BLIGHT_MAX_BATCHES) return E_INVALIDARG;

    // 全部资源先建到局部所有者；任一步失败都不替换现有场景。
    struct Pending {
        VulkanScene& owner;
        Buffer vertices, indices;
        TerrainGridGpu grid;
        std::vector<Image> textures;
        bool keep = false;
        ~Pending() {
            if (keep) return;
            owner.Destroy(vertices); owner.Destroy(indices); owner.Destroy(grid);
            for (auto& texture : textures) owner.Destroy(texture);
        }
    } pending{*this};
    std::vector<TextureParameters> parameters;
    TerrainGridParameters gridParameters;
    War3RenderTerrainGridCaptureFactsV2 gridFacts{};
    pending.textures.reserve(mesh.textures.size());
    parameters.reserve(mesh.textures.size());
    VkCommandBuffer commands = VK_NULL_HANDLE;
    auto hr = BeginUpload(commands);
    if (FAILED(hr)) return hr;
    for (const auto& source : mesh.textures) {
        Image image;
        hr = CreateTexture(source, mesh.terrainGrid, image);
        if (FAILED(hr)) break;
        pending.textures.push_back(image);
        parameters.push_back({static_cast<float>(source.mips.front().width), static_cast<float>(source.mips.front().height),
            static_cast<float>(source.atlasColumns), static_cast<float>(source.atlasRows),
            static_cast<float>(source.maxSampleMip), 0, 0, source.maxSampleMip > 0 ? 4.0f : 1.0f});
    }
    if (SUCCEEDED(hr) && mesh.terrainGrid) {
        auto& grid = pending.grid;
        grid.enabled = true;
        grid.baseBatches = mesh.baseBatches;
        gridFacts.structSize = sizeof(gridFacts);
        gridFacts.gridFormat = WAR3_RENDER_TERRAIN_GRID_FETCH_V1;
        grid.groundTextureCount = mesh.gridGroundTextureCount;
        grid.waterIndexCount = static_cast<UINT>(mesh.gridWaterIndices.size());
        gridParameters.width = mesh.gridWidth; gridParameters.height = mesh.gridHeight;
        if (!mesh.gridWaterQuads.empty()) {
            const auto& texture = mesh.textures.back();
            for (std::uint32_t level = 0; level < 16 && SUCCEEDED(hr); ++level) {
                const auto uv = ResolveTerrainAtlasCellUv(texture.mips.front().width, texture.mips.front().height,
                    texture.atlasColumns, texture.atlasRows, level % 4, level / 4);
                if (!uv) hr = E_INVALIDARG;
                else gridParameters.waterCellUv[level] = {uv->left, uv->right, uv->top, uv->bottom};
            }
        }
        const auto storage = [&](const auto& input, Buffer& output) {
            return input.empty() ? S_OK : CreateDeviceBuffer(input.data(), input.size() * sizeof(input[0]),
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, output);
        };
        const auto index = [&](const auto& input, Buffer& output) {
            return input.empty() ? S_OK : CreateDeviceBuffer(input.data(), input.size() * sizeof(input[0]),
                VK_BUFFER_USAGE_INDEX_BUFFER_BIT, output);
        };
        if (SUCCEEDED(hr)) hr = storage(mesh.groundGrid, grid.ground);
        if (SUCCEEDED(hr)) hr = storage(mesh.waterGrid, grid.water);
        if (SUCCEEDED(hr)) hr = storage(mesh.baseQuads, grid.baseQuads);
        if (SUCCEEDED(hr)) hr = storage(mesh.gridWaterQuads, grid.waterQuads);
        if (SUCCEEDED(hr)) hr = index(mesh.baseIndices, grid.baseIndices);
        if (SUCCEEDED(hr)) hr = index(mesh.blightIndices, grid.blightIndices);
        if (SUCCEEDED(hr)) hr = index(mesh.gridWaterIndices, grid.waterIndices);
        if (SUCCEEDED(hr)) hr = CreateDeviceBuffer(&gridParameters, sizeof(gridParameters), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
            grid.constants);
        gridFacts.gridVertexCount = static_cast<UINT>(mesh.groundGrid.size());
        gridFacts.baseQuadCount = static_cast<UINT>(mesh.baseQuads.size());
        gridFacts.transitionVertexCount = static_cast<UINT>(mesh.terrainVertices.size());
        gridFacts.blightIndexCount = static_cast<UINT>(mesh.blightIndices.size());
        gridFacts.blightBatchCount = static_cast<UINT>(mesh.blightBatches.size());
        gridFacts.waterQuadCount = static_cast<UINT>(mesh.gridWaterQuads.size());
        gridFacts.groundTextureCount = mesh.gridGroundTextureCount;
        gridFacts.passBits = (mesh.blightBatches.empty() ? 0u : WAR3_RENDER_TERRAIN_GRID_HAS_BLIGHT)
            | (mesh.gridWaterQuads.empty() ? 0u : WAR3_RENDER_TERRAIN_GRID_HAS_WATER);
    }
    if (SUCCEEDED(hr) && !mesh.indices.empty()) {
        const auto* data = mesh.terrain ? static_cast<const void*>(mesh.terrainVertices.data()) : mesh.vertices.data();
        const auto bytes = mesh.terrain ? mesh.terrainVertices.size() * sizeof(War3RenderTerrainVertexV2)
            : mesh.vertices.size() * sizeof(War3RenderVertexV2);
        hr = CreateDeviceBuffer(data, bytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, pending.vertices);
        if (SUCCEEDED(hr)) hr = CreateDeviceBuffer(mesh.indices.data(), mesh.indices.size() * sizeof(std::uint32_t),
            VK_BUFFER_USAGE_INDEX_BUFFER_BIT, pending.indices);
    }
    const auto uploaded = FinishUpload();
    if (FAILED(hr)) return hr;
    if (FAILED(uploaded)) return uploaded;
    auto batches = mesh.batches;
    auto blightBatches = mesh.blightBatches;
    hr = WaitFrames();
    if (FAILED(hr)) return hr;
    // 以上全部成功后才替换；旧资源此时已无在途帧引用。
    Destroy(vertices_); Destroy(indices_); Destroy(terrainGridGpu_);
    for (auto& texture : textures_) Destroy(texture);
    vertices_ = pending.vertices; indices_ = pending.indices;
    terrainGridGpu_ = std::move(pending.grid);
    textures_.swap(pending.textures);
    pending.keep = true;
    textureParameters_.swap(parameters);
    batches_.swap(batches);
    blightBatches_.swap(blightBatches);
    blightFirstBatch_ = mesh.blightFirstBatch;
    terrain_ = mesh.terrain;
    terrainGridFacts_ = gridFacts;
    indexCount_ = static_cast<UINT>(mesh.indices.size());
    return S_OK;
} catch (const std::bad_alloc&) {
    return E_OUTOFMEMORY;
} catch (const std::length_error&) {
    return E_INVALIDARG;
}

HRESULT VulkanScene::SetEnvironment(const Environment& environment) try {
    const auto& v = environment.values;
    Image shadow;
    if (v.shadowWidth != 0) {
        if (environment.shadow.size() < std::size_t(v.shadowWidth) * v.shadowHeight) return E_INVALIDARG;
        VkCommandBuffer commands = VK_NULL_HANDLE;
        auto hr = BeginUpload(commands);
        if (FAILED(hr)) return hr;
        hr = CreateR8Texture(environment.shadow.data(), v.shadowWidth, v.shadowHeight, shadow);
        const auto uploaded = FinishUpload();
        if (FAILED(hr) || FAILED(uploaded)) { Destroy(shadow); return FAILED(hr) ? hr : uploaded; }
    }
    EnvironmentConstants constants{};
    const auto length = std::sqrt(v.towardLight[0] * v.towardLight[0] + v.towardLight[1] * v.towardLight[1]
        + v.towardLight[2] * v.towardLight[2]);
    for (int i = 0; i < 3; ++i) {
        constants.towardLight[i] = v.towardLight[i] / length;
        constants.diffuse[i] = v.lightColor[i];
        constants.ambient[i] = v.ambientColor[i];
        constants.fogColor[i] = v.fogColor[i];
    }
    constants.fogMode = static_cast<float>(v.fogMode);
    constants.fogStart = v.fogStart; constants.fogEnd = v.fogEnd; constants.fogDensity = v.fogDensity;
    if (shadow.view) {
        constants.shadowOrigin[0] = v.shadowOriginX; constants.shadowOrigin[1] = v.shadowOriginY;
        constants.shadowScale[0] = 1.0f / (static_cast<float>(v.shadowWidth) * v.shadowCellSize);
        constants.shadowScale[1] = 1.0f / (static_cast<float>(v.shadowHeight) * v.shadowCellSize);
        constants.shadowDarkness = v.shadowDarkness;
    }
    const auto hr = WaitFrames();
    if (FAILED(hr)) { Destroy(shadow); return hr; }
    Destroy(shadow_);
    shadow_ = shadow;
    environment_ = constants; // 常量每帧写入常量环，不需要单独的 GPU 缓冲
    return S_OK;
} catch (const std::bad_alloc&) {
    return E_OUTOFMEMORY;
}

HRESULT VulkanScene::SetOverlay(const std::vector<War3RenderVertexV2>& vertices) {
    auto hr = WaitFrames();
    if (FAILED(hr)) return hr;
    Destroy(overlay_); overlayCount_ = 0;
    if (vertices.empty()) return S_OK;
    VkCommandBuffer commands = VK_NULL_HANDLE;
    hr = BeginUpload(commands);
    if (FAILED(hr)) return hr;
    Buffer buffer;
    hr = CreateDeviceBuffer(vertices.data(), vertices.size() * sizeof(War3RenderVertexV2), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, buffer);
    const auto uploaded = FinishUpload();
    if (FAILED(hr) || FAILED(uploaded)) { Destroy(buffer); return FAILED(hr) ? hr : uploaded; }
    overlay_ = buffer;
    overlayCount_ = static_cast<UINT>(vertices.size());
    return S_OK;
}

void VulkanScene::DrawTerrainBatches(Frame& frame, VkCommandBuffer commands, bool translucent) {
    if (batches_.empty() || !vertices_.buffer || !indices_.buffer) return;
    const VkDeviceSize offset = 0;
    vk_.vkCmdBindVertexBuffers(commands, 0, 1, &vertices_.buffer, &offset);
    vk_.vkCmdBindIndexBuffer(commands, indices_.buffer, 0, VK_INDEX_TYPE_UINT32);
    for (std::size_t batchIndex = 0; batchIndex < batches_.size(); ++batchIndex) {
        const auto& batch = batches_[batchIndex];
        const bool textured = batch.textureIndex != WAR3_RENDER_HEIGHT_COLOR_TEXTURE;
        const bool isTranslucent = textured && (batch.textureIndex & WAR3_RENDER_TERRAIN_TRANSLUCENT) != 0;
        if (isTranslucent != translucent) continue;
        const auto slot = batch.textureIndex & ~(WAR3_RENDER_TERRAIN_ALPHA_BLEND | WAR3_RENDER_TERRAIN_TRANSLUCENT);
        TextureParameters textureParameters{};
        if (textured) {
            textureParameters = textureParameters_[slot];
            textureParameters.alphaBlend = 1.0f;
            textureParameters.isTranslucent = isTranslucent ? 1.0f : 0.0f;
            if (isTranslucent) textureParameters.tapLimit = 1.0f; // 水面等透明批次保留原精确路径。
            if (!terrainGridGpu_.enabled && batchIndex >= blightFirstBatch_
                && batchIndex - blightFirstBatch_ < blightBatches_.size()) {
                const auto& uv = blightBatches_[batchIndex - blightFirstBatch_];
                textureParameters.uvLeft = uv.uvLeft; textureParameters.uvRight = uv.uvRight;
                textureParameters.uvTop = uv.uvTop; textureParameters.uvBottom = uv.uvBottom;
                textureParameters.uvOverride = 1;
            }
        }
        const auto pipeline = Pipeline({Vs::Terrain, textured ? Ps::Terrain : Ps::Main, false, textured,
            translucent ? Depth::LessEqualRead : Depth::LessEqualWrite});
        if (!pipeline) continue;
        vk_.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        Bindings bindings;
        bindings.textureParameters = &textureParameters;
        bindings.terrainTexture = textured ? &textures_[slot] : nullptr;
        PushBindings(frame, commands, bindings);
        vk_.vkCmdDrawIndexed(commands, batch.indexCount, 1, batch.firstIndex, 0, 0);
    }
}

void VulkanScene::DrawTerrainGrid(Frame& frame, VkCommandBuffer commands, bool translucent) {
    auto& grid = terrainGridGpu_;
    const auto draw = [&](bool water, UINT texture, const War3RenderTerrainBlightBatchV2* uv,
        std::uint32_t indexCount, std::uint32_t firstIndex) {
        const bool textured = texture != WAR3_RENDER_HEIGHT_COLOR_TEXTURE;
        TextureParameters parameters{};
        if (textured) {
            parameters = textureParameters_[texture];
            parameters.alphaBlend = 1.0f;
            parameters.isTranslucent = water ? 1.0f : 0.0f;
            if (water) parameters.tapLimit = 1;
            if (uv) {
                parameters.uvLeft = uv->uvLeft; parameters.uvRight = uv->uvRight;
                parameters.uvTop = uv->uvTop; parameters.uvBottom = uv->uvBottom;
                parameters.uvOverride = 1;
            }
        } else parameters.uvOverride = -1; // base VS 用 CPU 最终 fallback 颜色
        const auto pipeline = Pipeline({water ? Vs::TerrainGridWater : Vs::TerrainGrid, textured ? Ps::Terrain : Ps::Main,
            false, textured, water ? Depth::LessEqualRead : Depth::LessEqualWrite});
        if (!pipeline) return;
        vk_.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        Bindings bindings;
        bindings.textureParameters = &parameters;
        bindings.terrainTexture = textured ? &textures_[texture] : nullptr;
        bindings.ground = &grid.ground; bindings.baseQuads = &grid.baseQuads;
        if (water) { bindings.water = &grid.water; bindings.waterQuads = &grid.waterQuads; }
        bindings.gridConstants = &grid.constants;
        PushBindings(frame, commands, bindings);
        vk_.vkCmdDrawIndexed(commands, indexCount, 1, firstIndex, 0, 0);
    };
    if (translucent) {
        if (grid.waterIndexCount != 0 && grid.waterIndices.buffer) {
            vk_.vkCmdBindIndexBuffer(commands, grid.waterIndices.buffer, 0, VK_INDEX_TYPE_UINT32);
            const auto texture = grid.groundTextureCount + (blightBatches_.empty() ? 0u : 1u);
            // 保留原 sourceTile 顺序一次画完，不按 alphaLevel 重排。
            draw(true, texture, nullptr, grid.waterIndexCount, 0);
        }
        return;
    }
    if (grid.baseIndices.buffer) {
        vk_.vkCmdBindIndexBuffer(commands, grid.baseIndices.buffer, 0, VK_INDEX_TYPE_UINT32);
        for (const auto& batch : grid.baseBatches) draw(false, batch.textureIndex, nullptr, batch.indexCount, batch.firstIndex);
    }
    DrawTerrainBatches(frame, commands, false); // 过渡层仍是 32 字节顶点
    if (!blightBatches_.empty() && grid.blightIndices.buffer) {
        vk_.vkCmdBindIndexBuffer(commands, grid.blightIndices.buffer, 0, VK_INDEX_TYPE_UINT32);
        for (const auto& batch : blightBatches_)
            draw(false, grid.groundTextureCount, &batch, batch.indexCount, batch.firstIndex);
    }
}

HRESULT VulkanScene::Draw(const War3RenderCameraV2& camera, std::vector<std::uint8_t>* capture,
    const std::atomic<bool>& closing, float (&viewProjection)[16], DrawTimings* timings) try {
    using Clock = std::chrono::steady_clock;
    if (!device_ || !target_.image) return E_FAIL;
    const auto drawStart = Clock::now();
    DrawTimings measured;
    auto& frame = frames_[frameIndex_];
    if (frame.submitted) {
        const auto deadline = Clock::now() + kFenceWait;
        for (;;) {
            if (closing.load()) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
            const auto result = vk_.vkWaitForFences(device_, 1, &frame.fence, VK_TRUE, 1000000);
            if (result == VK_SUCCESS) break;
            if (result != VK_TIMEOUT) return FromVk(result);
            if (Clock::now() >= deadline) return HRESULT_FROM_WIN32(WAIT_TIMEOUT);
        }
        WAR3_VK_TRY(vk_.vkResetFences(device_, 1, &frame.fence));
        frame.submitted = false;
    }
    WAR3_VK_TRY(vk_.vkResetCommandPool(device_, frame.pool, 0));
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    const auto commands = frame.commands;
    WAR3_VK_TRY(vk_.vkBeginCommandBuffer(commands, &begin));

    // 相机矩阵与 D3D11 后端逐位相同（同一 DirectXMath 运算）。
    const auto target = XMVectorSet(camera.targetX, camera.targetY, camera.targetZ, 1);
    const auto eye = XMVectorAdd(target, XMVectorSet(camera.distance * std::cos(camera.pitchRadians) * std::cos(camera.yawRadians),
        camera.distance * std::cos(camera.pitchRadians) * std::sin(camera.yawRadians), camera.distance * std::sin(camera.pitchRadians), 0));
    XMFLOAT4X4 matrix;
    XMStoreFloat4x4(&matrix, XMMatrixLookAtRH(eye, target, XMVectorSet(0, 0, 1, 0)) *
        XMMatrixPerspectiveFovRH(XM_PIDIV4, static_cast<float>(width_) / static_cast<float>(height_), 1.0f, 1000000.0f));
    std::memcpy(viewProjection, &matrix, sizeof(matrix));
    frame.uniformOffset = 0;
    frame.camera = Uniform(frame, &matrix, sizeof(matrix));
    frame.environment = Uniform(frame, &environment_, sizeof(environment_));

    GpuTimer* gpu = nullptr;
    std::uint32_t slot = 0;
    if (queries_ && !gpuTimers_[nextGpuTimer_].serial) {
        slot = static_cast<std::uint32_t>(nextGpuTimer_);
        gpu = &gpuTimers_[nextGpuTimer_];
        // Publish the query slot only after a successful submission.
        vk_.vkCmdResetQueryPool(commands, queries_, slot * 2, 2);
        vk_.vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, queries_, slot * 2);
    }
    std::array<VkImageMemoryBarrier2, 2> toRender{
        ImageBarrier(target_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT, 0,
            VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT),
        ImageBarrier(depth_.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
            VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT, 0,
            VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
            VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT)};
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.imageMemoryBarrierCount = 2;
    dependency.pImageMemoryBarriers = toRender.data();
    vk_.vkCmdPipelineBarrier2(commands, &dependency);

    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = target_.view;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.clearValue.color = {{0.045f, 0.060f, 0.075f, 1.0f}};
    VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    depth.imageView = depth_.view;
    depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    depth.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    depth.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depth.clearValue.depthStencil = {1.0f, 0};
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea = {{0, 0}, {width_, height_}};
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &color;
    rendering.pDepthAttachment = &depth;
    vk_.vkCmdBeginRendering(commands, &rendering);
    const VkViewport viewport{0, 0, static_cast<float>(width_), static_cast<float>(height_), 0, 1};
    const VkRect2D scissor{{0, 0}, {width_, height_}};
    vk_.vkCmdSetViewport(commands, 0, 1, &viewport);
    vk_.vkCmdSetScissor(commands, 0, 1, &scissor);

    // 顺序与 D3D11Scene::Draw 相同：base→transition→blight→贴花与不透明模型、粒子、附加层→水只读 depth→透明层→叠加线。
    const bool terrain = terrain_ && (indexCount_ != 0 || terrainGridGpu_.enabled);
    const VkDeviceSize zero = 0;
    if (terrainGridGpu_.enabled) {
        DrawTerrainGrid(frame, commands, false);
    } else if (indexCount_) {
        if (terrain) DrawTerrainBatches(frame, commands, false);
        else if (const auto pipeline = Pipeline({Vs::Main, Ps::Main, false, false, Depth::DefaultLess})) {
            vk_.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            PushBindings(frame, commands, Bindings{});
            vk_.vkCmdBindVertexBuffers(commands, 0, 1, &vertices_.buffer, &zero);
            vk_.vkCmdBindIndexBuffer(commands, indices_.buffer, 0, VK_INDEX_TYPE_UINT32);
            vk_.vkCmdDrawIndexed(commands, indexCount_, 1, 0, 0, 0);
        }
    } else if (const auto pipeline = Pipeline({Vs::Main, Ps::Main, true, false, Depth::DefaultLess})) {
        vk_.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        PushBindings(frame, commands, Bindings{});
        vk_.vkCmdBindVertexBuffers(commands, 0, 1, &grid_.buffer, &zero);
        vk_.vkCmdDraw(commands, gridCount_, 1, 0, 0);
    }
    DrawLayers(frame, true, true);
    models_->Draw(frame, false); models_->DrawParticles(frame, false); DrawLayers(frame, false, false);
    if (terrainGridGpu_.enabled) DrawTerrainGrid(frame, commands, true);
    else if (terrain) DrawTerrainBatches(frame, commands, true);
    models_->Draw(frame, true); models_->DrawParticles(frame, true); DrawLayers(frame, true, false);
    if (overlayCount_ != 0) {
        // 编辑叠加线：顶点色、无雾、不测深度，始终可见。
        if (const auto pipeline = Pipeline({Vs::Main, Ps::Main, true, false, Depth::Off})) {
            vk_.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            PushBindings(frame, commands, Bindings{});
            vk_.vkCmdBindVertexBuffers(commands, 0, 1, &overlay_.buffer, &zero);
            vk_.vkCmdDraw(commands, overlayCount_, 1, 0, 0);
        }
    }
    vk_.vkCmdEndRendering(commands);
    if (gpu) {
        vk_.vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries_, slot * 2 + 1);

    }
    if (capture) {
        auto toCopy = ImageBarrier(target_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
        dependency.imageMemoryBarrierCount = 1;
        dependency.pImageMemoryBarriers = &toCopy;
        vk_.vkCmdPipelineBarrier2(commands, &dependency);
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {width_, height_, 1};
        vk_.vkCmdCopyImageToBuffer(commands, target_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback_.buffer, 1, &region);
        VkBufferMemoryBarrier2 toHost{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
        toHost.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT; toHost.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        toHost.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT; toHost.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
        toHost.srcQueueFamilyIndex = toHost.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toHost.buffer = readback_.buffer; toHost.size = VK_WHOLE_SIZE;
        VkDependencyInfo hostDependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        hostDependency.bufferMemoryBarrierCount = 1;
        hostDependency.pBufferMemoryBarriers = &toHost;
        vk_.vkCmdPipelineBarrier2(commands, &hostDependency);
    }
    WAR3_VK_TRY(vk_.vkEndCommandBuffer(commands));
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &commands;
    WAR3_VK_TRY(vk_.vkQueueSubmit(queue_, 1, &submit, frame.fence));
    if (gpu) {
        measured.gpuSerial = gpu->serial = ++gpuSerial_;
        nextGpuTimer_ = (nextGpuTimer_ + 1) % gpuTimers_.size();
    }
    frame.submitted = true;
    frameIndex_ = (frameIndex_ + 1) % static_cast<std::uint32_t>(frames_.size());
    measured.drawCpuNs = Nanoseconds(Clock::now() - drawStart);
    if (capture) {
        const auto readbackStart = Clock::now();
        const auto deadline = readbackStart + kFenceWait;
        for (;;) {
            if (closing.load()) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
            const auto result = vk_.vkWaitForFences(device_, 1, &frame.fence, VK_TRUE, 1000000);
            if (result == VK_SUCCESS) break;
            if (result != VK_TIMEOUT) return FromVk(result);
            if (Clock::now() >= deadline) return HRESULT_FROM_WIN32(WAIT_TIMEOUT);
        }
        capture->resize(static_cast<std::size_t>(width_) * height_ * 4);
        std::memcpy(capture->data(), readback_.mapped, capture->size());
        measured.readbackCpuNs = Nanoseconds(Clock::now() - readbackStart);
    }
    const auto completed = Clock::now();
    measured.presentResult = S_OK; // 离屏目标没有 Present；与 D3D11 离屏路径一样报告设备状态正常
    measured.completedSteadyNs = Nanoseconds(completed.time_since_epoch());
    if (timings) *timings = measured;
    return S_OK;
} catch (HRESULT hr) { return hr; }
catch (const std::bad_alloc&) { return E_OUTOFMEMORY; }

void VulkanScene::PollGpuTimings(std::vector<GpuTiming>& output) {
    if (!queries_) return;
    // 从最旧的在途查询开始，按提交顺序取；遇到未完成的即停，不等待 GPU。
    for (std::size_t k = 0; k < gpuTimers_.size(); ++k) {
        const auto index = (nextGpuTimer_ + k) % gpuTimers_.size();
        auto& timer = gpuTimers_[index];
        if (!timer.serial) continue;
        std::array<std::uint64_t, 4> values{};
        const auto result = vk_.vkGetQueryPoolResults(device_, queries_, static_cast<std::uint32_t>(index * 2), 2,
            sizeof(values), values.data(), sizeof(std::uint64_t) * 2, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
        if (result == VK_NOT_READY || (result == VK_SUCCESS && (!values[1] || !values[3]))) break;
        GpuTiming timing;
        timing.serial = timer.serial;
        if (result == VK_SUCCESS) {
            const auto begin = values[0] & timestampMask_, end = values[2] & timestampMask_;
            if (end >= begin) {
                timing.nanoseconds = static_cast<std::uint64_t>(static_cast<long double>(end - begin) * timestampPeriod_);
                timing.available = true;
            }
        }
        output.push_back(timing);
        timer.serial = 0;
    }
}

bool VulkanScene::GpuTimingsPending() const noexcept {
    return std::any_of(gpuTimers_.begin(), gpuTimers_.end(), [](const auto& timer) { return timer.serial != 0; });
}

VulkanScene::~VulkanScene() {
    if (device_) {
        vk_.vkDeviceWaitIdle(device_);
        for (auto& [key, pipeline] : pipelines_) vk_.vkDestroyPipeline(device_, pipeline, nullptr);
        pipelines_.clear();
        layers_ = {}; models_.reset();
        Destroy(vertices_); Destroy(indices_); Destroy(terrainGridGpu_);
        for (auto& texture : textures_) Destroy(texture);
        Destroy(shadow_); Destroy(overlay_); Destroy(grid_);
        Destroy(target_); Destroy(depth_); Destroy(readback_);
        Destroy(dummyColor_); Destroy(dummyShadow_); Destroy(dummyStorage_);
        for (auto& staging : uploadStaging_) Destroy(staging);
        for (auto& frame : frames_) {
            Destroy(frame.uniforms);
            for (auto& extra : frame.extraUniforms) Destroy(extra);
            if (frame.fence) vk_.vkDestroyFence(device_, frame.fence, nullptr);
            if (frame.pool) vk_.vkDestroyCommandPool(device_, frame.pool, nullptr);
        }
        if (uploadFence_) vk_.vkDestroyFence(device_, uploadFence_, nullptr);
        if (uploadPool_) vk_.vkDestroyCommandPool(device_, uploadPool_, nullptr);
        if (queries_) vk_.vkDestroyQueryPool(device_, queries_, nullptr);
        for (auto sampler : {terrainSampler_, shadowSampler_, particleSampler_}) if (sampler) vk_.vkDestroySampler(device_, sampler, nullptr);
        for (auto sampler : modelSamplers_) if (sampler) vk_.vkDestroySampler(device_, sampler, nullptr);
        if (modelPipelineLayout_) vk_.vkDestroyPipelineLayout(device_, modelPipelineLayout_, nullptr);
        if (modelSetLayout_) vk_.vkDestroyDescriptorSetLayout(device_, modelSetLayout_, nullptr);
        for (auto shader : shaders_) if (shader) vk_.vkDestroyShaderModule(device_, shader, nullptr);
        if (pipelineLayout_) vk_.vkDestroyPipelineLayout(device_, pipelineLayout_, nullptr);
        if (setLayout_) vk_.vkDestroyDescriptorSetLayout(device_, setLayout_, nullptr);
        vk_.vkDestroyDevice(device_, nullptr);
        device_ = VK_NULL_HANDLE;
    }
    if (instance_) vk_.vkDestroyInstance(instance_, nullptr);
    vk_.Unload();
}

} // namespace War3Map::Render
