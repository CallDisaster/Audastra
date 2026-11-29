#include "VulkanFunctions.h"
#include <windows.h>

namespace War3Map::Render::Vk {

bool Functions::LoadGlobal() noexcept {
    if (!library) {
        // 只从系统目录加载官方加载器，不从当前目录或编辑器目录拾取同名 DLL。
        library = LoadLibraryExW(L"vulkan-1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!library) return false;
    }
    vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        GetProcAddress(static_cast<HMODULE>(library), "vkGetInstanceProcAddr"));
    if (!vkGetInstanceProcAddr) return false;
#define WAR3_VK_LOAD(name) name = reinterpret_cast<PFN_##name>(vkGetInstanceProcAddr(nullptr, #name));
    WAR3_VK_GLOBAL_FUNCTIONS(WAR3_VK_LOAD)
#undef WAR3_VK_LOAD
    return vkCreateInstance && vkEnumerateInstanceVersion && vkEnumerateInstanceExtensionProperties;
}

bool Functions::LoadInstance(VkInstance instance) noexcept {
    bool complete = true;
#define WAR3_VK_LOAD(name) \
    name = reinterpret_cast<PFN_##name>(vkGetInstanceProcAddr(instance, #name)); \
    complete = complete && name != nullptr;
    WAR3_VK_INSTANCE_FUNCTIONS(WAR3_VK_LOAD)
#undef WAR3_VK_LOAD
    return complete;
}

bool Functions::LoadDevice(VkDevice device) noexcept {
    bool complete = true;
#define WAR3_VK_LOAD(name) \
    name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device, #name)); \
    complete = complete && name != nullptr;
    WAR3_VK_DEVICE_FUNCTIONS(WAR3_VK_LOAD)
#undef WAR3_VK_LOAD
    return complete;
}

bool Functions::LoadSurface(VkInstance instance) noexcept {
    bool complete = true;
#define WAR3_VK_LOAD(name) \
    name = reinterpret_cast<PFN_##name>(vkGetInstanceProcAddr(instance, #name)); \
    complete = complete && name != nullptr;
    WAR3_VK_SURFACE_FUNCTIONS(WAR3_VK_LOAD)
#undef WAR3_VK_LOAD
    if (!complete) {
#define WAR3_VK_CLEAR(name) name = nullptr;
        WAR3_VK_SURFACE_FUNCTIONS(WAR3_VK_CLEAR)
#undef WAR3_VK_CLEAR
    }
    return complete;
}

bool Functions::LoadSwapchain(VkDevice device) noexcept {
    bool complete = true;
#define WAR3_VK_LOAD(name) \
    name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device, #name)); \
    complete = complete && name != nullptr;
    WAR3_VK_SWAPCHAIN_FUNCTIONS(WAR3_VK_LOAD)
#undef WAR3_VK_LOAD
    if (!complete) {
#define WAR3_VK_CLEAR(name) name = nullptr;
        WAR3_VK_SWAPCHAIN_FUNCTIONS(WAR3_VK_CLEAR)
#undef WAR3_VK_CLEAR
    }
    return complete;
}

void Functions::Unload() noexcept {
    if (library) FreeLibrary(static_cast<HMODULE>(library));
    *this = Functions{};
}

} // namespace War3Map::Render::Vk
