#include "VulkanModels.h"
#include "VulkanResult.h"
#include "VulkanSharedInstance.h"
#include "VulkanPointLights.h"
#include "VulkanSunShadows.h"
#include "War3MapCore/Render/TerrainTextureAtlas.h"
#include <DirectXMath.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <stdexcept>
#include <string>
#include <utility>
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
#include "SpvVSTerrainGridUnlit.h"
#include "SpvVSTerrainUnlit.h"
#include "SpvVSTerrainGridWaterAnimated.h"
#include "SpvPSTerrainWater.h"

namespace War3Map::Render {
namespace {
using namespace DirectX;
using Vk::kColorFormat;
using Vk::kDepthFormat;
using Vk::kFenceWait;
using Vk::ImageBarrier;
constexpr VkDeviceSize kUniformRing = 4ull * 1024 * 1024;
// 着色器模块顺序与 VulkanScene::Vs / Ps 枚举对应。
enum ShaderIndex : std::size_t { kVSMain, kPSMain, kVSTerrain, kVSTerrainGrid, kVSTerrainGridWater, kPSTerrain, kVSModel, kPSModel,
    kVSSkinnedModel, kVSParticle, kPSParticle, kVSTerrainGridUnlit, kVSTerrainUnlit, kVSTerrainWater, kPSTerrainWater };
// 绑定号 = HLSL 寄存器号 + DXC 偏移（b+0、t+16、s+32），见 CMakeLists 的 SPIR-V 规则。
constexpr std::uint32_t kCamera = 0, kTerrainTexture = 1, kEnvironment = 3, kGridParameters = 5,
    kWaterParameters = 6;
constexpr std::uint32_t kTerrainImage = 16, kShadowImage = 17, kWaterFrames = 23, kGroundGrid = 24, kBaseQuads = 25, kWaterGrid = 26,
    kWaterQuads = 27, kTerrainSampler = 32, kModelSampler = 33, kShadowSampler = 34;

using Vk::FromVk;

std::vector<std::uint32_t> Words(const unsigned char* bytes, std::size_t size) {
    std::vector<std::uint32_t> words((size + 3) / 4);
    std::memcpy(words.data(), bytes, size);
    return words;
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

VulkanScene::VulkanScene() : models_(std::make_unique<ModelBatch>(*this)), sunShadows_(std::make_unique<SunShadows>()),
    pointLights_(std::make_unique<PointLights>()) {}

namespace {
// 作者看到的两类原因：没有能用的驱动；有驱动但设备缺东西（后面写明缺什么）。
constexpr char kNoDriver[] = "没有可用的 Vulkan 显卡驱动";
#define WAR3_VK_REQUIREMENT "显卡不满足 Vulkan 要求："
// snprintf 截断可能切在多字节字符中间：退回到最后一个完整字符之后。
void TrimUtf8Tail(char* text, std::size_t size) noexcept {
    auto length = std::strlen(text);
    if (length + 1 < size) return;
    std::size_t start = length;
    while (start > 0 && (static_cast<unsigned char>(text[start - 1]) & 0xC0) == 0x80) --start;
    if (start == 0) return;
    const auto lead = static_cast<unsigned char>(text[start - 1]);
    const std::size_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
    if (length - (start - 1) < need) text[start - 1] = '\0';
}
} // namespace

// 设备不满足要求时说明原因：记下供失败消息引用（插件状态栏），总写调试输出；WAR3_RENDER_VULKAN_TRACE=1 时也写 stderr。
HRESULT VulkanScene::Unsupported(const char* format, ...) noexcept {
    std::va_list arguments;
    va_start(arguments, format);
    std::vsnprintf(failureReason_.data(), failureReason_.size(), format, arguments);
    va_end(arguments);
    TrimUtf8Tail(failureReason_.data(), failureReason_.size());
    char line[320]{};
    std::snprintf(line, sizeof(line), "war3-render-vulkan: unsupported: %s\n", failureReason_.data());
    OutputDebugStringA(line);
    char flag[8]{};
    if (GetEnvironmentVariableA("WAR3_RENDER_VULKAN_TRACE", flag, sizeof(flag)) && flag[0] == '1') std::fputs(line, stderr);
    return DXGI_ERROR_UNSUPPORTED;
}

void VulkanScene::Trace(const char* format, ...) noexcept {
    char text[256]{};
    std::va_list arguments;
    va_start(arguments, format);
    std::vsnprintf(text, sizeof(text), format, arguments);
    va_end(arguments);
    char line[320]{};
    std::snprintf(line, sizeof(line), "war3-render-vulkan: %s\n", text);
    OutputDebugStringA(line);
    char flag[8]{};
    if (GetEnvironmentVariableA("WAR3_RENDER_VULKAN_TRACE", flag, sizeof(flag)) && flag[0] == '1') std::fputs(line, stderr);
}

HRESULT VulkanScene::Initialize(bool warp, std::uint64_t adapterLuid) {
    if (warp) return Unsupported("没有软件 Vulkan 设备（测试请求了 WARP）"); // Vulkan 没有 WARP 等价物；无显卡测试继续走 D3D11。
    if (!vk_.LoadGlobal()) return Unsupported("%s（系统里没有 vulkan-1.dll）", kNoDriver);
    // 实例进程内共用、活到进程结束（见 VulkanSharedInstance.cpp）；物理设备和按 LUID 选卡仍由本场景自己做。
    const auto shared = Vk::AcquireSharedInstance();
    switch (shared.failure) {
    case Vk::SharedInstanceFailure::None: break;
    case Vk::SharedInstanceFailure::NoLoader: return Unsupported("%s（系统里没有 vulkan-1.dll）", kNoDriver);
    case Vk::SharedInstanceFailure::LoaderTooOld: return Unsupported(WAR3_VK_REQUIREMENT "Vulkan 运行库低于 1.3");
    case Vk::SharedInstanceFailure::NoDriver: return Unsupported("%s", kNoDriver);
    case Vk::SharedInstanceFailure::CreateFailed: WAR3_VK_TRY(shared.result); return E_FAIL;
    }
    instance_ = shared.instance;
    surfaceExtensions_ = shared.surfaceExtensions;
    if (!vk_.LoadInstance(instance_)) return Unsupported(WAR3_VK_REQUIREMENT "Vulkan 运行库缺少实例函数");
    if (surfaceExtensions_ && !vk_.LoadSurface(instance_)) surfaceExtensions_ = false;
    auto hr = CreateDevice(adapterLuid);
    if (FAILED(hr)) return hr;
    hr = CreateSharedObjects();
    if (FAILED(hr)) return hr;
    return SetEnvironment(DefaultEnvironment());
}

HRESULT VulkanScene::CreateDevice(std::uint64_t adapterLuid) {
    std::uint32_t count = 0;
    WAR3_VK_TRY(vk_.vkEnumeratePhysicalDevices(instance_, &count, nullptr));
    if (count == 0) return Unsupported("%s", kNoDriver);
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
    {
        // 先记下设备名：下面的不满足原因与帧指标都写它。
        const auto length = std::min(strnlen(properties.deviceName, sizeof(properties.deviceName)), adapterName_.size() - 1);
        std::copy_n(properties.deviceName, length, adapterName_.data());
        adapterName_[length] = '\0';
    }
    const char* deviceName = adapterName_.data();
    if (properties.apiVersion < VK_API_VERSION_1_3)
        return Unsupported(WAR3_VK_REQUIREMENT "%s 只支持 Vulkan %u.%u（需要 1.3）", deviceName,
            VK_API_VERSION_MAJOR(properties.apiVersion), VK_API_VERSION_MINOR(properties.apiVersion));
    apiVersion_ = properties.apiVersion;
    uniformAlignment_ = std::max<VkDeviceSize>(properties.limits.minUniformBufferOffsetAlignment, 16);
    timestampPeriod_ = properties.limits.timestampPeriod;
    VkPhysicalDeviceVulkan12Features features12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceVulkan13Features features13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &features12};
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &features13};
    vk_.vkGetPhysicalDeviceFeatures2(physical_, &features);
    // dx 布局的结构化缓冲（36 字节步长）需要 scalarBlockLayout。
    // DXC targeting SPIR-V 1.6 lowers HLSL discard to OpDemoteToHelperInvocation.
    // Vulkan 1.3 requires support, but the device feature still has to be explicitly enabled.
    {
        std::string missing;
        for (const auto& [present, name] : {std::pair{features13.dynamicRendering, "dynamicRendering"},
                 std::pair{features13.synchronization2, "synchronization2"}, std::pair{features12.scalarBlockLayout, "scalarBlockLayout"},
                 std::pair{features13.shaderDemoteToHelperInvocation, "shaderDemoteToHelperInvocation"}})
            if (!present) missing += (missing.empty() ? "" : "、") + std::string(name);
        if (!missing.empty()) return Unsupported(WAR3_VK_REQUIREMENT "%s 缺少 %s", deviceName, missing.c_str());
    }
    std::uint32_t extensionCount = 0;
    WAR3_VK_TRY(vk_.vkEnumerateDeviceExtensionProperties(physical_, nullptr, &extensionCount, nullptr));
    std::vector<VkExtensionProperties> extensions(extensionCount);
    WAR3_VK_TRY(vk_.vkEnumerateDeviceExtensionProperties(physical_, nullptr, &extensionCount, extensions.data()));
    const bool pushDescriptor = std::any_of(extensions.begin(), extensions.end(), [](const auto& extension) {
        return std::strcmp(extension.extensionName, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME) == 0;
    });
    if (!pushDescriptor) return Unsupported(WAR3_VK_REQUIREMENT "%s 缺少 VK_KHR_push_descriptor", deviceName);
    {
        // 模型 draw 一次推 17 个描述符（相机、层、环境、网格常量、主图、采样器、表面材质 5 图 + 采样器、蒙皮 5 缓冲）。
        VkPhysicalDevicePushDescriptorPropertiesKHR push{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PUSH_DESCRIPTOR_PROPERTIES_KHR};
        VkPhysicalDeviceProperties2 pushProperties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &push};
        vk_.vkGetPhysicalDeviceProperties2(physical_, &pushProperties);
        if (push.maxPushDescriptors < 17)
            return Unsupported(WAR3_VK_REQUIREMENT "%s 的 maxPushDescriptors 只有 %u（需要 17）", deviceName, push.maxPushDescriptors);
    }
    swapchainExtension_ = surfaceExtensions_ && std::any_of(extensions.begin(), extensions.end(), [](const auto& extension) {
        return std::strcmp(extension.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0;
    });
    std::uint32_t familyCount = 0;
    vk_.vkGetPhysicalDeviceQueueFamilyProperties(physical_, &familyCount, nullptr);
    std::vector<VkQueueFamilyProperties> families(familyCount);
    vk_.vkGetPhysicalDeviceQueueFamilyProperties(physical_, &familyCount, families.data());
    queueFamily_ = UINT32_MAX;
    for (std::uint32_t index = 0; index < familyCount; ++index)
        if (families[index].queueFlags & VK_QUEUE_GRAPHICS_BIT) { queueFamily_ = index; break; }
    if (queueFamily_ == UINT32_MAX) return Unsupported(WAR3_VK_REQUIREMENT "%s 没有图形队列", deviceName);
    const auto validBits = families[queueFamily_].timestampValidBits;
    timestampMask_ = validBits >= 64 ? ~0ull : validBits == 0 ? 0 : ((1ull << validBits) - 1);

    VkPhysicalDeviceVulkan12Features enable12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    enable12.scalarBlockLayout = VK_TRUE;
    enable12.uniformBufferStandardLayout = features12.uniformBufferStandardLayout;
    // 深度目标用只含深度的布局（DEPTH_ATTACHMENT / DEPTH_READ_ONLY），支持时显式启用。
    enable12.separateDepthStencilLayouts = features12.separateDepthStencilLayouts;
    {
        VkFormatProperties depthFormat{};
        vk_.vkGetPhysicalDeviceFormatProperties(physical_, kDepthFormat, &depthFormat);
        depthSampled_ = (depthFormat.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0;
    }
    VkPhysicalDeviceVulkan13Features enable13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &enable12};
    enable13.shaderDemoteToHelperInvocation = VK_TRUE;
    enable13.dynamicRendering = VK_TRUE;
    enable13.synchronization2 = VK_TRUE;
    VkPhysicalDeviceFeatures2 enable{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &enable13};
    enable.features.samplerAnisotropy = features.features.samplerAnisotropy;
    modelAnisotropy_ = features.features.samplerAnisotropy ? std::min(8.f, properties.limits.maxSamplerAnisotropy) : 0.f;
    depthBiasClamp_ = features.features.depthBiasClamp != 0;
    enable.features.depthBiasClamp = features.features.depthBiasClamp;
    // 太阳阴影的投射物管线开深度夹紧（阴影图近处被裁掉的投射物仍要写深度）；设备没有时不画阴影。
    depthClamp_ = features.features.depthClamp != 0;
    enable.features.depthClamp = features.features.depthClamp;
    // 点光的立方阴影图按立方体数组取样；设备没有时不画点光（状态报 UNSUPPORTED）。
    imageCubeArray_ = features.features.imageCubeArray != 0;
    enable.features.imageCubeArray = features.features.imageCubeArray;
    skinStorageSupported_ = properties.limits.maxPerStageDescriptorStorageBuffers >= 5
        && properties.limits.maxDescriptorSetStorageBuffers >= 5;
    maxStorageRange_ = properties.limits.maxStorageBufferRange;
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueFamilyIndex = queueFamily_;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    const char* deviceExtensions[]{VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME, VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkDeviceCreateInfo device{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &enable};
    device.queueCreateInfoCount = 1;
    device.pQueueCreateInfos = &queue;
    device.enabledExtensionCount = swapchainExtension_ ? 2u : 1u;
    device.ppEnabledExtensionNames = deviceExtensions;
    WAR3_VK_TRY(vk_.vkCreateDevice(physical_, &device, nullptr, &device_));
    if (!vk_.LoadDevice(device_)) return Unsupported(WAR3_VK_REQUIREMENT "%s 的驱动缺少设备函数", deviceName);
    if (swapchainExtension_ && !vk_.LoadSwapchain(device_)) swapchainExtension_ = false;
    vk_.vkGetDeviceQueue(device_, queueFamily_, 0, &queue_);
    vk_.vkGetPhysicalDeviceMemoryProperties(physical_, &memory_);
    return S_OK;
}

HRESULT VulkanScene::CreateSharedObjects() {
    std::array<VkDescriptorSetLayoutBinding, 16> bindings{};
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
    set(14, kWaterParameters, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER); // 动态水面独用的两个
    set(15, kWaterFrames, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE);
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
    // 前 12 个所有设备都有；蒙皮的 5 个存储缓冲放最后，设备不支持时截掉。
    const VkDescriptorSetLayoutBinding modelBindings[]{
        {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, vs, nullptr},
        {2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, vs | ps, nullptr},
        {3, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, vs | ps, nullptr},
        {4, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, vs, nullptr},
        {16, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, ps, nullptr},
        {33, VK_DESCRIPTOR_TYPE_SAMPLER, 1, ps, nullptr},
        {kModelSurfaceImage, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, ps, nullptr},
        {kModelSurfaceImage + 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, ps, nullptr},
        {kModelSurfaceImage + 2, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, ps, nullptr},
        {kModelSurfaceImage + 3, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, ps, nullptr},
        {kModelSurfaceImage + 4, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, ps, nullptr},
        {kSurfaceDetailSampler, VK_DESCRIPTOR_TYPE_SAMPLER, 1, ps, nullptr},
        {18, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, vs, nullptr},
        {19, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, vs, nullptr},
        {20, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, vs, nullptr},
        {21, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, vs, nullptr},
        {22, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, vs, nullptr}
    };
    layout.bindingCount = skinStorageSupported_ ? static_cast<UINT>(std::size(modelBindings)) : 12u;
    layout.pBindings = modelBindings;
    WAR3_VK_TRY(vk_.vkCreateDescriptorSetLayout(device_, &layout, nullptr, &modelSetLayout_));
    pipelineLayout.pSetLayouts = &modelSetLayout_;
    WAR3_VK_TRY(vk_.vkCreatePipelineLayout(device_, &pipelineLayout, nullptr, &modelPipelineLayout_));

    const std::array<std::pair<const unsigned char*, std::size_t>, 15> sources{{
        {kSpvVSMain, sizeof(kSpvVSMain)}, {kSpvPSMain, sizeof(kSpvPSMain)}, {kSpvVSTerrain, sizeof(kSpvVSTerrain)},
        {kSpvVSTerrainGrid, sizeof(kSpvVSTerrainGrid)}, {kSpvVSTerrainGridWater, sizeof(kSpvVSTerrainGridWater)},
        {kSpvPSTerrain, sizeof(kSpvPSTerrain)},
        {kSpvVSModel, sizeof(kSpvVSModel)},
        {kSpvPSModel, sizeof(kSpvPSModel)},
        {kSpvVSSkinnedModel, sizeof(kSpvVSSkinnedModel)},
        {kSpvVSParticle, sizeof(kSpvVSParticle)},
        {kSpvPSParticle, sizeof(kSpvPSParticle)},
        {kSpvVSTerrainGridUnlit, sizeof(kSpvVSTerrainGridUnlit)},
        {kSpvVSTerrainUnlit, sizeof(kSpvVSTerrainUnlit)},
        {kSpvVSTerrainGridWaterAnimated, sizeof(kSpvVSTerrainGridWaterAnimated)},
        {kSpvPSTerrainWater, sizeof(kSpvPSTerrainWater)}}};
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
        if (swapchainExtension_) {
            VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            WAR3_VK_TRY(vk_.vkCreateSemaphore(device_, &semaphore, nullptr, &frame.acquired));
        }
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
        pool.queryCount = static_cast<std::uint32_t>(gpuTimers_.size() * kTimestampsPerTimer);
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
    VkImageUsageFlags usage, Image& output, std::uint32_t arrayLayers) {
    Image image;
    image.width = width; image.height = height; image.mips = mips; image.format = format;
    VkImageCreateInfo create{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    create.imageType = VK_IMAGE_TYPE_2D;
    create.format = format;
    create.extent = {width, height, 1};
    create.mipLevels = mips;
    create.arrayLayers = std::max(1u, arrayLayers);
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
        view.viewType = arrayLayers ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
        view.format = format;
        const auto aspect = format == kDepthFormat ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
        view.subresourceRange = {static_cast<VkImageAspectFlags>(aspect), 0, mips, 0, create.arrayLayers};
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

// 每帧一层，各级原样上传。
HRESULT VulkanScene::CreateTerrainWaterTexture(const TerrainWaterData& water, Image& output) {
    std::vector<VkBufferImageCopy> regions;
    regions.reserve(std::size_t(water.frameCount) * water.levels.size());
    for (std::uint32_t frame = 0; frame < water.frameCount; ++frame)
        for (std::uint32_t level = 0; level < water.levels.size(); ++level) {
            VkBufferImageCopy region{};
            region.bufferOffset = frame * water.frameBytes + water.levels[level].offset;
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, frame, 1};
            region.imageExtent = {water.levels[level].width, water.levels[level].height, 1};
            regions.push_back(region);
        }
    Buffer staging;
    auto hr = CreateBuffer(water.rgba.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, staging);
    if (FAILED(hr)) return hr;
    std::memcpy(staging.mapped, water.rgba.data(), water.rgba.size());
    Image image;
    hr = CreateImage(water.levels.front().width, water.levels.front().height, static_cast<std::uint32_t>(water.levels.size()),
        kColorFormat, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, image, water.frameCount);
    if (FAILED(hr)) { Destroy(staging); return hr; }
    try { uploadStaging_.push_back(staging); } catch (...) { Destroy(staging); Destroy(image); return E_OUTOFMEMORY; }
    auto barrier = ImageBarrier(image.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_TRANSFER_BIT,
        VK_ACCESS_2_TRANSFER_WRITE_BIT, 0, VK_REMAINING_MIP_LEVELS, water.frameCount);
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.imageMemoryBarrierCount = 1;
    dependency.pImageMemoryBarriers = &barrier;
    vk_.vkCmdPipelineBarrier2(uploadCommands_, &dependency);
    vk_.vkCmdCopyBufferToImage(uploadCommands_, staging.buffer, image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        static_cast<std::uint32_t>(regions.size()), regions.data());
    barrier = ImageBarrier(image.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, 0, VK_REMAINING_MIP_LEVELS,
        water.frameCount);
    vk_.vkCmdPipelineBarrier2(uploadCommands_, &dependency);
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

std::uint32_t VulkanScene::ModelVertexInput(bool skin, VkVertexInputBindingDescription (&bindings)[2],
    std::array<VkVertexInputAttributeDescription, 12>& attributes) {
    bindings[0] = {0, skin ? static_cast<std::uint32_t>(sizeof(War3RenderSkinnedModelVertexV2)) : static_cast<std::uint32_t>(sizeof(War3RenderModelVertexV2)),
        VK_VERTEX_INPUT_RATE_VERTEX};
    bindings[1] = {1, skin ? static_cast<std::uint32_t>(sizeof(ModelBatch::Instance)) : static_cast<std::uint32_t>(sizeof(War3RenderModelInstanceV2)),
        VK_VERTEX_INPUT_RATE_INSTANCE};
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
    return loc;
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
    } else if (key.vs == Vs::Terrain || key.vs == Vs::TerrainUnlit) {
        binding.stride = sizeof(War3RenderTerrainVertexV2);
        attributes[0] = {0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0};
        attributes[1] = {1, 0, VK_FORMAT_R32G32B32_SFLOAT, 12};
        attributes[2] = {2, 0, VK_FORMAT_R32G32_SFLOAT, 24};
        input.vertexAttributeDescriptionCount = 3;
    } else if (key.vs == Vs::Model || key.vs == Vs::Skin) {
        input.vertexAttributeDescriptionCount = ModelVertexInput(key.vs == Vs::Skin, vertexBindings, attributes);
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
    const std::array<std::size_t, 10> vertexShaders{kVSMain, kVSTerrain, kVSTerrainGrid, kVSTerrainGridWater, kVSModel, kVSSkinnedModel,
        kVSParticle, kVSTerrainGridUnlit, kVSTerrainUnlit, kVSTerrainWater};
    const std::array<const char*, 10> vertexNames{"VSMain", "VSTerrain", "VSTerrainGrid", "VSTerrainGridWater", "VSModel",
        "VSSkinnedModel", "VSParticle", "VSTerrainGridUnlit", "VSTerrainUnlit", "VSTerrainGridWaterAnimated"};
    const std::array<std::size_t, 5> pixelShaders{kPSMain, kPSTerrain, kPSModel, kPSParticle, kPSTerrainWater};
    const std::array<const char*, 5> pixelNames{"PSMain", "PSTerrain", "PSModel", "PSParticle", "PSTerrainWater"};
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
    // 模型、蒙皮与粒子用模型布局；其余（含排在枚举末尾的格式 2 地表）用共享布局，不能按枚举大小判断。
    const bool modelLayout = key.vs == Vs::Model || key.vs == Vs::Skin || key.vs == Vs::Particle;
    create.layout = modelLayout ? modelPipelineLayout_ : pipelineLayout_;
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
    std::array<VkWriteDescriptorSet, 15> writes{};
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
    VkDescriptorBufferInfo waterInfo{};
    VkDescriptorImageInfo waterImage{};
    if (bindings.waterConstants && bindings.waterFrames) {
        waterInfo = Uniform(frame, bindings.waterConstants, sizeof(TerrainWaterConstants));
        waterImage = {VK_NULL_HANDLE, bindings.waterFrames->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        buffer(kWaterParameters, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, &waterInfo);
        image(kWaterFrames, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &waterImage);
    }
    vk_.vkCmdPushDescriptorSetKHR(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_, 0,
        static_cast<std::uint32_t>(count), writes.data());
}

HRESULT VulkanScene::SetTarget(HWND window, UINT width, UINT height) {
    if (width == 0 || height == 0) return E_INVALIDARG;
    if (window != swap_.window) {
        // 换窗口或摘下窗口：旧交换链与 surface 跟着旧 HWND 一起释放。
        DestroySurface();
        if (window) {
            const auto hr = CreateSurface(window);
            if (FAILED(hr)) return hr;
        }
    }
    if (width != width_ || height != height_ || !target_.image) {
        auto hr = WaitFrames();
        if (FAILED(hr)) return hr;
        Destroy(target_); Destroy(depth_); Destroy(readback_);
        width_ = height_ = 0;
        hr = CreateImage(width, height, 1, kColorFormat,
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, target_);
        if (SUCCEEDED(hr)) hr = CreateImage(width, height, 1, kDepthFormat,
            VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | (depthSampled_ ? VK_IMAGE_USAGE_SAMPLED_BIT : 0), depth_);
        if (SUCCEEDED(hr)) hr = CreateBuffer(VkDeviceSize(width) * height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, readback_);
        if (FAILED(hr)) { Destroy(target_); Destroy(depth_); Destroy(readback_); return hr; }
        width_ = width; height_ = height;
        swap_.dirty = true;
    }
    if (swap_.window && (swap_.dirty || !swap_.swapchain)) {
        const auto hr = RecreateSwapchain();
        if (FAILED(hr)) return hr;
    }
    return S_OK;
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
    auto constants = MakeEnvironmentConstants(v, shadow.view != VK_NULL_HANDLE);
    SetTerrainLightConstants(constants, terrainLight_ ? &*terrainLight_ : nullptr); // 地表光跨 setEnvironment 保留
    const auto hr = WaitFrames();
    if (FAILED(hr)) { Destroy(shadow); return hr; }
    Destroy(shadow_);
    shadow_ = shadow;
    environment_ = constants; // 常量每帧写入常量环，不需要单独的 GPU 缓冲
    return S_OK;
} catch (const std::bad_alloc&) {
    return E_OUTOFMEMORY;
}

HRESULT VulkanScene::SetTerrainWater(const TerrainWaterData* water) try {
    TerrainWaterGpu next;
    if (water) {
        VkCommandBuffer commands = VK_NULL_HANDLE;
        auto hr = BeginUpload(commands);
        if (FAILED(hr)) return hr;
        hr = CreateTerrainWaterTexture(*water, next.frames);
        const auto uploaded = FinishUpload();
        if (FAILED(hr) || FAILED(uploaded)) { Destroy(next.frames); return FAILED(hr) ? hr : uploaded; }
        next.values = MakeTerrainWaterConstants(*water);
        next.frameCount = water->frameCount;
    }
    const auto hr = WaitFrames();
    if (FAILED(hr)) { Destroy(next.frames); return hr; }
    Destroy(terrainWater_.frames);
    terrainWater_ = next;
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

VulkanScene::~VulkanScene() {
    if (device_) {
        vk_.vkDeviceWaitIdle(device_);
        DestroyPointLights();
        DestroySunShadows();
        for (auto& [key, pipeline] : pipelines_) vk_.vkDestroyPipeline(device_, pipeline, nullptr);
        pipelines_.clear();
        layers_ = {}; models_.reset();
        Destroy(vertices_); Destroy(indices_); Destroy(terrainGridGpu_); Destroy(terrainWater_.frames);
        for (auto& texture : textures_) Destroy(texture);
        Destroy(shadow_); Destroy(overlay_); Destroy(grid_);
        DestroySwapchain(); // 交换链是设备的子对象，随设备先毁；窗口表面在下面不论有没有设备都毁
        Destroy(target_); Destroy(depth_); Destroy(readback_); Destroy(deferred_.readback);
        Destroy(dummyColor_); Destroy(dummyShadow_); Destroy(dummyStorage_);
        for (auto& staging : uploadStaging_) Destroy(staging);
        for (auto& frame : frames_) {
            Destroy(frame.uniforms);
            for (auto& extra : frame.extraUniforms) Destroy(extra);
            Destroy(frame.casterInstances);
            if (frame.fence) vk_.vkDestroyFence(device_, frame.fence, nullptr);
            if (frame.acquired) vk_.vkDestroySemaphore(device_, frame.acquired, nullptr);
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
    // 窗口表面是实例的子对象。实例进程内共用、不再随场景销毁，不会再把漏掉的表面一起带走：
    // 不论有没有建成设备都要在这里毁掉，否则每次重启永久漏一个。本场景没有别的实例级对象（没有 debug messenger）。
    DestroySurface();
    // 实例是进程内共用的，不在这里销毁（销毁会让加载器卸掉显卡驱动，驱动卸载会留下句柄和内存）。
    instance_ = VK_NULL_HANDLE;
    vk_.Unload();
}

} // namespace War3Map::Render
