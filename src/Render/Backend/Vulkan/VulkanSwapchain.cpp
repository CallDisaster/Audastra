#include "VulkanScene.h"
#include "VulkanResult.h"
#include <algorithm>
#include <vector>

// 窗口输出：HWND 的 surface 与 FIFO 交换链。离屏目标照旧是绘制目标，每帧拷进交换链图像再呈现。
namespace War3Map::Render {
using Vk::FromVk;

HRESULT VulkanScene::CreateSurface(HWND window) {
    if (!surfaceExtensions_ || !swapchainExtension_)
        return Unsupported("显卡不满足 Vulkan 要求：窗口输出需要 VK_KHR_surface、VK_KHR_win32_surface 和 VK_KHR_swapchain");
    if (!vk_.vkGetPhysicalDeviceWin32PresentationSupportKHR(physical_, queueFamily_))
        return Unsupported("显卡不满足 Vulkan 要求：%s 的图形队列不能向窗口输出", adapterName_.data());
    VkWin32SurfaceCreateInfoKHR create{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    create.hinstance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(window, GWLP_HINSTANCE));
    create.hwnd = window;
    WAR3_VK_TRY(vk_.vkCreateWin32SurfaceKHR(instance_, &create, nullptr, &swap_.surface));
    VkBool32 supported = VK_FALSE;
    const auto result = vk_.vkGetPhysicalDeviceSurfaceSupportKHR(physical_, queueFamily_, swap_.surface, &supported);
    if (result != VK_SUCCESS || !supported) {
        DestroySurface();
        return result != VK_SUCCESS ? FromVk(result) : Unsupported("显卡不满足 Vulkan 要求：%s 的图形队列不能向这个窗口输出", adapterName_.data());
    }
    swap_.window = window;
    swap_.dirty = true;
    return S_OK;
}

HRESULT VulkanScene::RecreateSwapchain() {
    if (!swap_.surface) {
        // surface 丢失后按同一窗口重建。
        const auto window = swap_.window;
        swap_.window = nullptr;
        const auto hr = CreateSurface(window);
        if (FAILED(hr)) return hr;
    }
    const auto surfaceLost = [this] {
        const auto window = swap_.window;
        DestroySurface();
        swap_.window = window; swap_.dirty = true; // 下一帧按同一窗口重建 surface
        return S_FALSE;
    };
    // 先记下窗口客户区，再读 surface 能力：两次读取之间窗口变了大小时，记下的是旧尺寸，下一帧核对会再重建一次；
    // 反过来先读能力的话，会记下新尺寸、建出旧尺寸，之后一直停在旧尺寸。
    RECT client{};
    const bool haveClient = GetClientRect(swap_.window, &client) != 0;
    VkSurfaceCapabilitiesKHR capabilities{};
    auto result = vk_.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_, swap_.surface, &capabilities);
    if (result == VK_ERROR_SURFACE_LOST_KHR) return surfaceLost();
    if (result != VK_SUCCESS) return FromVk(result);
    VkExtent2D extent = capabilities.currentExtent;
    if (extent.width == UINT32_MAX) {
        extent = {std::clamp<std::uint32_t>(width_, capabilities.minImageExtent.width, capabilities.maxImageExtent.width),
            std::clamp<std::uint32_t>(height_, capabilities.minImageExtent.height, capabilities.maxImageExtent.height)};
    }
    if (extent.width == 0 || extent.height == 0) {
        // 窗口最小化：没有可呈现的区域，等它恢复后再建。
        DestroySwapchain();
        swap_.dirty = true;
        return S_FALSE;
    }
    if (!(capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT))
        return Unsupported("显卡不满足 Vulkan 要求：交换链图像不能作为拷贝目标");
    std::uint32_t formatCount = 0;
    WAR3_VK_TRY(vk_.vkGetPhysicalDeviceSurfaceFormatsKHR(physical_, swap_.surface, &formatCount, nullptr));
    std::vector<VkSurfaceFormatKHR> formats(formatCount);
    WAR3_VK_TRY(vk_.vkGetPhysicalDeviceSurfaceFormatsKHR(physical_, swap_.surface, &formatCount, formats.data()));
    formats.resize(formatCount);
    // 与 D3D11 的 R8G8B8A8_UNORM 交换链一样不做 sRGB 转换；离屏目标逐像素拷进去。
    VkSurfaceFormatKHR chosen{VK_FORMAT_UNDEFINED, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    for (const auto wanted : {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM}) {
        for (const auto& format : formats)
            if (format.format == wanted && format.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) { chosen = format; break; }
        if (chosen.format != VK_FORMAT_UNDEFINED) break;
    }
    if (chosen.format == VK_FORMAT_UNDEFINED) return Unsupported("显卡不满足 Vulkan 要求：窗口没有 8 位 UNORM 交换链格式");
    VkFormatProperties formatProperties{};
    vk_.vkGetPhysicalDeviceFormatProperties(physical_, chosen.format, &formatProperties);
    if (!(formatProperties.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT))
        return Unsupported("显卡不满足 Vulkan 要求：交换链格式不能作为 blit 目标");
    std::uint32_t imageCount = std::max(capabilities.minImageCount + 1, 2u);
    if (capabilities.maxImageCount != 0) imageCount = std::min(imageCount, capabilities.maxImageCount);
    VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (!(capabilities.supportedCompositeAlpha & alpha)) {
        for (const auto candidate : {VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR, VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
                VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR})
            if (capabilities.supportedCompositeAlpha & candidate) { alpha = candidate; break; }
    }
    VkSwapchainCreateInfoKHR create{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    create.surface = swap_.surface;
    create.minImageCount = imageCount;
    create.imageFormat = chosen.format;
    create.imageColorSpace = chosen.colorSpace;
    create.imageExtent = extent;
    create.imageArrayLayers = 1;
    create.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    create.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    create.preTransform = capabilities.currentTransform;
    create.compositeAlpha = alpha;
    create.presentMode = VK_PRESENT_MODE_FIFO_KHR; // 按显示器刷新呈现，所有实现都支持
    create.clipped = VK_TRUE;
    create.oldSwapchain = swap_.swapchain;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    result = vk_.vkCreateSwapchainKHR(device_, &create, nullptr, &swapchain);
    if (result == VK_ERROR_SURFACE_LOST_KHR) return surfaceLost();
    if (result != VK_SUCCESS) return FromVk(result);
    DestroySwapchain(); // 旧交换链在新的建好后才释放（oldSwapchain 交接）
    swap_.swapchain = swapchain;
    swap_.format = chosen.format;
    swap_.extent = extent;
    std::uint32_t count = 0;
    result = vk_.vkGetSwapchainImagesKHR(device_, swapchain, &count, nullptr);
    if (result == VK_SUCCESS) {
        swap_.images.resize(count);
        result = vk_.vkGetSwapchainImagesKHR(device_, swapchain, &count, swap_.images.data());
    }
    VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for (std::uint32_t i = 0; result == VK_SUCCESS && i < count; ++i) {
        VkSemaphore created = VK_NULL_HANDLE;
        result = vk_.vkCreateSemaphore(device_, &semaphore, nullptr, &created);
        if (result == VK_SUCCESS) swap_.presentable.push_back(created);
    }
    if (result != VK_SUCCESS) { DestroySwapchain(); return FromVk(result); }
    swap_.dirty = false;
    if (haveClient) {
        swap_.clientWidth = static_cast<std::uint32_t>(std::max<LONG>(client.right - client.left, 0));
        swap_.clientHeight = static_cast<std::uint32_t>(std::max<LONG>(client.bottom - client.top, 0));
    }
    Trace("swapchain %ux%u for window client %ux%u, target %ux%u",
        swap_.extent.width, swap_.extent.height, swap_.clientWidth, swap_.clientHeight, width_, height_);
    return S_OK;
}

void VulkanScene::DestroySwapchain() noexcept {
    if (!swap_.swapchain && swap_.presentable.empty()) return;
    // 交换链图像与“可呈现”信号量可能仍在呈现队列里：先让设备闲下来，在途帧也随之完成。
    if (device_) vk_.vkDeviceWaitIdle(device_);
    for (auto& frame : frames_)
        if (frame.submitted && vk_.vkResetFences(device_, 1, &frame.fence) == VK_SUCCESS) frame.submitted = false;
    for (auto semaphore : swap_.presentable) vk_.vkDestroySemaphore(device_, semaphore, nullptr);
    swap_.presentable.clear();
    swap_.images.clear();
    if (swap_.swapchain) vk_.vkDestroySwapchainKHR(device_, swap_.swapchain, nullptr);
    swap_.swapchain = VK_NULL_HANDLE;
    swap_.extent = {};
}

void VulkanScene::DestroySurface() noexcept {
    DestroySwapchain();
    if (swap_.surface && instance_ && vk_.vkDestroySurfaceKHR) vk_.vkDestroySurfaceKHR(instance_, swap_.surface, nullptr);
    swap_.surface = VK_NULL_HANDLE;
    swap_.window = nullptr;
    swap_.dirty = false;
}

} // namespace War3Map::Render
