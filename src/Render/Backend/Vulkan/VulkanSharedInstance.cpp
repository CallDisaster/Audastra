#include "VulkanSharedInstance.h"
#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <vector>

// 为什么共用、为什么不销毁：
// Vulkan 加载器在进程里最后一个 VkInstance 销毁时卸掉显卡驱动（ICD，如 nvoglv64.dll），下次建实例再装回。
// 实测（测试机 Quadro P1000，驱动 32.0.15.5639）NVIDIA 驱动每卸载一次留下约 4 个 Event 句柄；若卸载前进程里
// 同时有过两个 VkDevice（世界视口和单位预览一起切后端），每次还多留约 40 MiB 私有内存。每个场景各建各毁实例时，
// 来回切换渲染后端就会越用越占。共用一个实例并让它活到进程结束，驱动只装一次、不再卸载：用过一次 Vulkan 以后
// 驱动常驻（私有内存一次性多约 100 MiB），之后切换与重启都不再增长。
// 不在 DllMain 分离或静态析构里调用 vkDestroyInstance：那时持有加载器锁、驱动线程可能已停，容易卡死；
// 实例交给进程退出时由系统回收。
// 建好以后把本插件 DLL 钉住：编辑器在加载/初始化失败路径会 FreeLibrary 插件；若共享实例建好、设备随后失败，
// 不钉住时这里的静态状态随 DLL 卸掉而实例仍留在加载器里，下次装回 DLL 又会再建一个。
// 现在实例上没有挂任何指向本 DLL 的回调（没有 debug messenger，也没有 allocation callbacks）；以后要挂这类回调，
// 前提是本 DLL 已经钉住（上面这一步），否则 DLL 卸载后加载器会回调到已卸载的代码。
// WAR3_RENDER_VULKAN_VALIDATION 只在第一次成功建实例时读取：改了它要重启进程才生效。

namespace War3Map::Render::Vk {
namespace {

std::mutex sharedMutex;
bool sharedReady = false; // 只在成功时置位；失败时保持 false，下次调用重试
Functions sharedFunctions; // 自己持有一份 vulkan-1.dll 引用，永不释放
SharedInstance shared;

void PinThisModule() noexcept {
    HMODULE self = nullptr;
    (void)GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
        reinterpret_cast<LPCWSTR>(&PinThisModule), &self);
}

} // namespace

SharedInstance AcquireSharedInstance() noexcept {
    std::lock_guard lock(sharedMutex);
    if (sharedReady) return shared;
    SharedInstance attempt;
    if (!sharedFunctions.LoadGlobal()) {
        attempt.failure = SharedInstanceFailure::NoLoader;
        return attempt;
    }
    std::uint32_t loaderVersion = 0;
    if (sharedFunctions.vkEnumerateInstanceVersion(&loaderVersion) != VK_SUCCESS || loaderVersion < VK_API_VERSION_1_3) {
        attempt.failure = SharedInstanceFailure::LoaderTooOld;
        return attempt;
    }
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.pApplicationName = "Audastra";
    application.pEngineName = "Audastra world view";
    application.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo create{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    create.pApplicationInfo = &application;
    // 窗口输出要 VK_KHR_surface + VK_KHR_win32_surface；没有时只能离屏绘制，挂窗口时报告不支持。
    std::vector<VkExtensionProperties> extensions;
    try {
        std::uint32_t count = 0;
        if (sharedFunctions.vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr) == VK_SUCCESS) {
            extensions.resize(count);
            if (sharedFunctions.vkEnumerateInstanceExtensionProperties(nullptr, &count, extensions.data()) != VK_SUCCESS)
                extensions.clear();
            else extensions.resize(count);
        }
    } catch (...) {
        extensions.clear();
    }
    const auto hasExtension = [&](const char* name) {
        return std::any_of(extensions.begin(), extensions.end(),
            [name](const auto& extension) { return std::strcmp(extension.extensionName, name) == 0; });
    };
    const char* surfaceExtensions[]{VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
    attempt.surfaceExtensions = hasExtension(surfaceExtensions[0]) && hasExtension(surfaceExtensions[1]);
    if (attempt.surfaceExtensions) {
        create.enabledExtensionCount = 2;
        create.ppEnabledExtensionNames = surfaceExtensions;
    }
    // 仅调试：WAR3_RENDER_VULKAN_VALIDATION=1 时打开 Khronos 校验层（需本机装有 SDK）。只在第一次建实例时读取。
    const char* validation = "VK_LAYER_KHRONOS_validation";
    char flag[8]{};
    if (GetEnvironmentVariableA("WAR3_RENDER_VULKAN_VALIDATION", flag, sizeof(flag)) && flag[0] == '1') {
        create.enabledLayerCount = 1;
        create.ppEnabledLayerNames = &validation;
    }
    // 有 vulkan-1.dll 但一个驱动都没有（或驱动全被排除）时，loader 在这里报 INCOMPATIBLE_DRIVER。
    attempt.result = sharedFunctions.vkCreateInstance(&create, nullptr, &attempt.instance);
    if (attempt.result != VK_SUCCESS) {
        attempt.instance = VK_NULL_HANDLE;
        attempt.failure = attempt.result == VK_ERROR_INCOMPATIBLE_DRIVER ? SharedInstanceFailure::NoDriver
            : SharedInstanceFailure::CreateFailed;
        return attempt;
    }
    PinThisModule();
    shared = attempt;
    sharedReady = true;
    return shared;
}

} // namespace War3Map::Render::Vk

// 诊断：本进程共用的 VkInstance 句柄（还没建成时为 0）。硬件测试用它核对多个场景拿到的是同一个实例。
extern "C" __declspec(dllexport) std::uint64_t War3RenderVulkan_SharedInstanceForDiagnostics() noexcept {
    std::lock_guard lock(War3Map::Render::Vk::sharedMutex);
    return War3Map::Render::Vk::sharedReady
        ? reinterpret_cast<std::uint64_t>(War3Map::Render::Vk::shared.instance) : 0;
}
