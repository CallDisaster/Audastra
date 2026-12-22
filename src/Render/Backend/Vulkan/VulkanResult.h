#pragma once
// Vulkan 后端各源文件共用的小工具：结果码映射（两后端对同类失败给同一结果码，设备丢失即 DXGI_ERROR_DEVICE_REMOVED）、
// 目标格式、栅栏等待上限与图像屏障。
#include "VulkanFunctions.h"
#include <windows.h>
#include <dxgi.h>
#include <chrono>
#include <cstdint>

namespace War3Map::Render::Vk {

inline constexpr VkFormat kColorFormat = VK_FORMAT_R8G8B8A8_UNORM;
inline constexpr VkFormat kDepthFormat = VK_FORMAT_D32_SFLOAT;
// 主 pass 结束后深度停在这个布局：片元着色器可采样，也能继续作只读深度附件，给后面的全屏 pass 用。
inline constexpr VkImageLayout kDepthReadLayout = VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL;
inline constexpr auto kFenceWait = std::chrono::seconds(5);

[[nodiscard]] inline HRESULT FromVk(VkResult result) noexcept {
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

[[nodiscard]] inline std::uint64_t Nanoseconds(std::chrono::steady_clock::duration duration) noexcept {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count());
}

[[nodiscard]] inline VkImageMemoryBarrier2 ImageBarrier(VkImage image, VkImageAspectFlags aspect, VkImageLayout from,
    VkImageLayout to, VkPipelineStageFlags2 sourceStage, VkAccessFlags2 sourceAccess, VkPipelineStageFlags2 targetStage,
    VkAccessFlags2 targetAccess, std::uint32_t firstMip = 0, std::uint32_t mipCount = VK_REMAINING_MIP_LEVELS,
    std::uint32_t layerCount = 1) noexcept {
    VkImageMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    barrier.srcStageMask = sourceStage; barrier.srcAccessMask = sourceAccess;
    barrier.dstStageMask = targetStage; barrier.dstAccessMask = targetAccess;
    barrier.oldLayout = from; barrier.newLayout = to;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {aspect, firstMip, mipCount, 0, layerCount};
    return barrier;
}

} // namespace War3Map::Render::Vk

#define WAR3_VK_TRY(expression) do { const VkResult vkResult_ = (expression); \
    if (vkResult_ != VK_SUCCESS) return ::War3Map::Render::Vk::FromVk(vkResult_); } while (false)
