#pragma once
// 进程内共用的 VkInstance：所有 Vulkan 场景（世界视口、单位预览、资源预览、独立工具）用同一个实例，
// 第一次成功建立以后一直活到进程结束，不调用 vkDestroyInstance。原因见 VulkanSharedInstance.cpp。
#include "VulkanFunctions.h"

namespace War3Map::Render::Vk {

enum class SharedInstanceFailure {
    None,
    NoLoader,          // 系统里没有 vulkan-1.dll，或缺全局入口
    LoaderTooOld,      // 加载器低于 Vulkan 1.3
    NoDriver,          // 有加载器、没有可用驱动（VK_ERROR_INCOMPATIBLE_DRIVER）
    CreateFailed,      // vkCreateInstance 其他失败，代码在 result
};

struct SharedInstance {
    VkInstance instance = VK_NULL_HANDLE;
    bool surfaceExtensions = false; // 建实例时启用了 VK_KHR_surface + VK_KHR_win32_surface
    SharedInstanceFailure failure = SharedInstanceFailure::None;
    VkResult result = VK_SUCCESS;
};

// 第一次成功后一直返回同一个实例；失败不缓存，下一次调用会重试（例如装好驱动以后不必重启进程）。
// 可从多个渲染线程同时调用。
SharedInstance AcquireSharedInstance() noexcept;

} // namespace War3Map::Render::Vk
