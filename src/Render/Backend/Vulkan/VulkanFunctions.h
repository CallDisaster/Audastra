#pragma once
// Vulkan 函数表：运行时从 vulkan-1.dll 取入口，DLL 本身不静态依赖 Vulkan 加载器。
// 本机没有 Vulkan 时 Load 失败，插件照常报告错误，编辑器退回 D3D11。
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#ifndef VK_USE_PLATFORM_WIN32_KHR
#define VK_USE_PLATFORM_WIN32_KHR
#endif
#include <vulkan/vulkan.h>

namespace War3Map::Render::Vk {

#define WAR3_VK_GLOBAL_FUNCTIONS(X) \
    X(vkCreateInstance) \
    X(vkEnumerateInstanceVersion) \
    X(vkEnumerateInstanceExtensionProperties)

#define WAR3_VK_INSTANCE_FUNCTIONS(X) \
    X(vkDestroyInstance) \
    X(vkEnumeratePhysicalDevices) \
    X(vkGetPhysicalDeviceProperties) \
    X(vkGetPhysicalDeviceProperties2) \
    X(vkGetPhysicalDeviceFeatures2) \
    X(vkGetPhysicalDeviceQueueFamilyProperties) \
    X(vkGetPhysicalDeviceMemoryProperties) \
    X(vkGetPhysicalDeviceFormatProperties) \
    X(vkEnumerateDeviceExtensionProperties) \
    X(vkCreateDevice) \
    X(vkGetDeviceProcAddr)

#define WAR3_VK_DEVICE_FUNCTIONS(X) \
    X(vkDestroyDevice) \
    X(vkGetDeviceQueue) \
    X(vkDeviceWaitIdle) \
    X(vkQueueSubmit) \
    X(vkCreateCommandPool) \
    X(vkDestroyCommandPool) \
    X(vkResetCommandPool) \
    X(vkAllocateCommandBuffers) \
    X(vkBeginCommandBuffer) \
    X(vkEndCommandBuffer) \
    X(vkCreateFence) \
    X(vkDestroyFence) \
    X(vkWaitForFences) \
    X(vkResetFences) \
    X(vkGetFenceStatus) \
    X(vkCreateBuffer) \
    X(vkDestroyBuffer) \
    X(vkGetBufferMemoryRequirements) \
    X(vkBindBufferMemory) \
    X(vkCreateImage) \
    X(vkDestroyImage) \
    X(vkGetImageMemoryRequirements) \
    X(vkBindImageMemory) \
    X(vkCreateImageView) \
    X(vkDestroyImageView) \
    X(vkAllocateMemory) \
    X(vkFreeMemory) \
    X(vkMapMemory) \
    X(vkUnmapMemory) \
    X(vkFlushMappedMemoryRanges) \
    X(vkInvalidateMappedMemoryRanges) \
    X(vkCreateSampler) \
    X(vkDestroySampler) \
    X(vkCreateShaderModule) \
    X(vkDestroyShaderModule) \
    X(vkCreateDescriptorSetLayout) \
    X(vkDestroyDescriptorSetLayout) \
    X(vkCreatePipelineLayout) \
    X(vkDestroyPipelineLayout) \
    X(vkCreateGraphicsPipelines) \
    X(vkDestroyPipeline) \
    X(vkCreateQueryPool) \
    X(vkDestroyQueryPool) \
    X(vkGetQueryPoolResults) \
    X(vkCmdResetQueryPool) \
    X(vkCmdWriteTimestamp) \
    X(vkCmdPipelineBarrier2) \
    X(vkCmdCopyBuffer) \
    X(vkCmdCopyBufferToImage) \
    X(vkCmdCopyImageToBuffer) \
    X(vkCmdCopyImage) \
    X(vkCmdBlitImage) \
    X(vkCmdBeginRendering) \
    X(vkCmdEndRendering) \
    X(vkCmdBindPipeline) \
    X(vkCmdSetViewport) \
    X(vkCmdSetScissor) \
    X(vkCmdSetDepthBias) \
    X(vkCmdPushConstants) \
    X(vkCmdBindVertexBuffers) \
    X(vkCmdBindIndexBuffer) \
    X(vkCmdDraw) \
    X(vkCmdDrawIndexed) \
    X(vkCmdClearAttachments) \
    X(vkCreateSemaphore) \
    X(vkDestroySemaphore) \
    X(vkCmdPushDescriptorSetKHR)

// 窗口输出用的入口：实例扩展 VK_KHR_surface + VK_KHR_win32_surface、设备扩展 VK_KHR_swapchain。
// 缺这些扩展时离屏绘制照常可用，只有挂窗口时报告不支持。
#define WAR3_VK_SURFACE_FUNCTIONS(X) \
    X(vkDestroySurfaceKHR) \
    X(vkCreateWin32SurfaceKHR) \
    X(vkGetPhysicalDeviceWin32PresentationSupportKHR) \
    X(vkGetPhysicalDeviceSurfaceSupportKHR) \
    X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) \
    X(vkGetPhysicalDeviceSurfaceFormatsKHR)

#define WAR3_VK_SWAPCHAIN_FUNCTIONS(X) \
    X(vkCreateSwapchainKHR) \
    X(vkDestroySwapchainKHR) \
    X(vkGetSwapchainImagesKHR) \
    X(vkAcquireNextImageKHR) \
    X(vkQueuePresentKHR)

struct Functions {
    void* library = nullptr;
    PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = nullptr;
#define WAR3_VK_MEMBER(name) PFN_##name name = nullptr;
    WAR3_VK_GLOBAL_FUNCTIONS(WAR3_VK_MEMBER)
    WAR3_VK_INSTANCE_FUNCTIONS(WAR3_VK_MEMBER)
    WAR3_VK_DEVICE_FUNCTIONS(WAR3_VK_MEMBER)
    WAR3_VK_SURFACE_FUNCTIONS(WAR3_VK_MEMBER)
    WAR3_VK_SWAPCHAIN_FUNCTIONS(WAR3_VK_MEMBER)
#undef WAR3_VK_MEMBER

    // 只加载 vulkan-1.dll 与全局入口；失败时返回 false，不抛出。
    bool LoadGlobal() noexcept;
    bool LoadInstance(VkInstance instance) noexcept;
    bool LoadDevice(VkDevice device) noexcept;
    // 可选扩展的入口：只在对应扩展已启用时调用；缺任何一个返回 false 并把这一组全部置空。
    bool LoadSurface(VkInstance instance) noexcept;
    bool LoadSwapchain(VkDevice device) noexcept;
    void Unload() noexcept;
};

} // namespace War3Map::Render::Vk
