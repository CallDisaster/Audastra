#pragma once

#include <windows.h>
#include <array>
#include <cstdint>
#include <cwchar>
#include <cstdlib>
#include <string>

namespace Audastra::Runtime32 {
inline constexpr std::uint32_t kMagic = 0x41555254;
inline constexpr std::uint32_t kVersion = 17;
inline constexpr DWORD kRuntimeFailure = 0xA001;
inline constexpr std::size_t kPathCapacity = 4096;
inline constexpr std::size_t kLuaProbePayloadCapacity = 512 * 1024;
inline constexpr std::size_t kLuaProbeSourceCapacity = 64 * 1024;
inline constexpr std::size_t kBlockedWriteCapacity = 32;
inline constexpr std::size_t kNonfatalBlockedPathCapacity = 4;
inline constexpr std::array<const wchar_t*, 6> kModules = {
    L"ydbase.dll", L"lua53.dll", L"ydwar3.dll", L"yd_loader.dll", L"yd_jass_api.dll", L"yd_lua_engine.dll"};
// PluginConfig：KKWE 等按 plugin\warcraft3\config.cfg 启用插件的运行库；装入清单由启动参数逐项给出。
enum class RuntimeLayout : std::uint32_t { Flat = 0, YdweTree = 1, PluginConfig = 2 };
// 一次测试最多装入的运行库模块数（PluginConfig 的 bin 依赖加启用的插件）。
inline constexpr std::size_t kRuntimeModuleLimit = 32;
inline constexpr DWORD kNoLuaModule = 0xffffffffu;
// Bare：不加载扩展运行库，只装测试钩子（如后台运行）。
enum class RuntimeMode : std::uint32_t { ExternalYdwe = 0, OwnedLua = 1, Bare = 2, ExternalProviders = 3 };
inline bool ValidMode(RuntimeMode mode) {
    return mode == RuntimeMode::ExternalYdwe || mode == RuntimeMode::OwnedLua || mode == RuntimeMode::Bare
        || mode == RuntimeMode::ExternalProviders;
}
inline bool ValidLayout(RuntimeLayout layout) {
    return layout == RuntimeLayout::Flat || layout == RuntimeLayout::YdweTree || layout == RuntimeLayout::PluginConfig;
}
// 老 YDWE 六件套：同一清单固定先加载 bin 的三个依赖，再加载 plugin/warcraft3 的三个插件。PluginConfig 不用此清单。
inline std::wstring ModuleRelativePath(RuntimeLayout layout, std::size_t index) {
    if ((layout != RuntimeLayout::Flat && layout != RuntimeLayout::YdweTree) || index >= kModules.size()) return {};
    if (layout == RuntimeLayout::YdweTree)
        return std::wstring(index < 3 ? L"bin\\" : L"plugin\\warcraft3\\") + kModules[index];
    return kModules[index];
}
// 仅新建游戏进程继承此匿名映射句柄；不使用具名IPC，不修改机器环境。
struct ModuleEvidence {
    wchar_t path[kPathCapacity]{};
    char expectedSha256[65]{};
    char actualSha256[65]{};
    LONG loaded = 0;
    LONG initializeCalled = 0;
};
struct BlockedWriteEvidence {
    wchar_t path[kPathCapacity]{};
    DWORD status = 0;
    LONG nonfatal = 0;
    LONG ready = 0;
};
inline constexpr std::size_t kProviderModuleLimit = 8;
inline constexpr std::size_t kProviderNativeLimit = 256;
// 旧平台插件（KKWE Dz）：没有入口导出，按原平台 VERSION 代理的时机在进程启动时装入。
inline constexpr std::size_t kLegacyPluginLimit = 2;
struct ProviderModuleEvidence {
    ModuleEvidence file;
    char entry[129]{};
    char providerId[129]{};
};
struct ProviderNativeEvidence {
    std::uint32_t moduleIndex = 0;
    char name[129]{};
    char signature[1025]{};
};
struct OwnedLuaEvidence {
    wchar_t mapPath[kPathCapacity]{};
    char mapSha256[65]{};
    char nonce[33]{};
    // Win32游戏只接受显式 HANDLE_LIST 继承的匿名邮箱，不根据名字或PID重开。
    std::uint32_t mailboxHandle = 0;
    LONG hotReload = 0;
    LONG observerInstalled = 0;
    LONG ready = 0;
    DWORD mainThreadId = 0;
    DWORD nativeCount = 0;
    DWORD modules = 0;
    DWORD callbacks = 0;
    DWORD polls = 0;
    DWORD errors = 0;
    std::uint64_t nativeCalls = 0;
    char failureText[4096]{};
};
struct SharedEvidence {
    std::uint32_t magic = kMagic;
    std::uint32_t version = kVersion;
    wchar_t runtimeRoot[kPathCapacity]{};
    RuntimeLayout runtimeLayout = RuntimeLayout::Flat;
    RuntimeMode runtimeMode = RuntimeMode::ExternalYdwe;
    OwnedLuaEvidence ownedLua{};
    LONG hookInstalled = 0;
    LONG gameObserved = 0;
    LONG runtimeInitialized = 0;
    LONG failed = 0;
    // 测试会话要求游戏失焦后照常运行；bootstrap 核对 1.27a 后安装钩子并置 Installed。
    LONG backgroundPlay = 0;
    LONG backgroundPlayInstalled = 0;
    // 和别的魔兽并排开：不占“已经开着一个”的位置，设置不写回注册表，录像不落盘。
    LONG besideOthers = 0;
    LONG besideOthersInstalled = 0;
    // 测试窗口隐身：留在用户桌面上照常绘制，但看不见、不进任务栏、不激活。
    LONG cloakWindow = 0;
    LONG cloakWindowInstalled = 0;
    LONG cloakedWindows = 0;
    // 隐身的测试里游戏弹出的提示框：没有显示，当场替它按了；次数和文字见 GameTest::QuietMessages。
    LONG messageBoxes = 0;
    char messageBoxText[2048]{};
    // 测试静音：1.27a 不认 -nosound，改由 bootstrap 让 Miles 打不开声卡。
    LONG muteSound = 0;
    LONG muteSoundInstalled = 0;
    // 作者看着的测试的显示设置：窗口方式（0 窗口化、1 无边框窗口化、2 全屏）与 OpenGL 由启动参数决定，这里只记录；
    // 无边框与限制鼠标由 bootstrap 接管游戏主窗口，Applied/Clips 计数实际生效的次数供回执核对。
    LONG gameWindowMode = 0;
    LONG openGl = 0;
    LONG borderlessWindowInstalled = 0;
    LONG borderlessApplied = 0;
    LONG cursorLock = 0;
    LONG cursorLockInstalled = 0;
    LONG cursorClips = 0;
    // 多开测试的一个窗口：和别的窗口分开、放好位置，自己走进编辑器开的那一局。内容见 War3Map::Runtime::MatchWindow。
    LONG matchWindow = 0;
    LONG matchWindowInstalled = 0;
    LONG matchStage = 0;
    LONG matchQuiet = 0;
    LONG matchSilent = 0;
    LONG matchSystemGraphics = 0;
    RECT matchPlace{};
    char matchName[16]{};
    wchar_t matchTitle[128]{};
    DWORD matchAnnouncementBytes = 0;
    char matchAnnouncement[600]{};
    DWORD errorWin32 = 0;
    char errorStage[96]{};
    char nativeObserverFailureText[4096]{};
    // 原创无窗口fixture只用于证明跨进程Initialize确实执行；生产插件不写此字段。
    LONG fixturePluginBits = 0;
    LONG fixtureInitializeDelayMs = 0;
    LONG fixtureConcurrentEntered = 0;
    LONG fixtureConcurrentPass = 0;
    LONG fixtureConcurrentWaitObserved = 0;
    ModuleEvidence gameModule{};
    // 按顺序装入的运行库模块（启动器写入完整路径与 SHA）；Initialize 标记的模块装入后立即调用其入口。
    std::array<ModuleEvidence, kRuntimeModuleLimit> modules{};
    DWORD runtimeModuleCount = 0;
    std::array<LONG, kRuntimeModuleLimit> runtimeModuleInitialize{};
    // Lua 核心（lua53.dll / luacore.dll）的序号；只在元数据探针打开时挂钩。
    DWORD runtimeLuaModule = kNoLuaModule;
    DWORD providerModuleCount = 0;
    DWORD providerNativeCount = 0;
    LONG providerRegistrationsVerified = 0;
    LONG providerVerifiedInitializations = 0;
    LONG providerObservedCount = 0;
    std::array<std::array<char, 129>, kProviderNativeLimit> providerObservedNames{};
    char providerFailureText[4096]{};
    std::array<ProviderModuleEvidence, kProviderModuleLimit> providerModules{};
    std::array<ProviderNativeEvidence, kProviderNativeLimit> providerNatives{};
    DWORD legacyPluginCount = 0;
    std::array<ProviderModuleEvidence, kLegacyPluginLimit> legacyPlugins{};
    // 自有元数据探针的匿名 IPC；默认关闭，普通 F9 不观察 Lua 或限制文件写出。
    LONG probeEnabled = 0;
    char probeNonce[33]{};
    DWORD probeSourceBytes = 0;
    char probeSource[kLuaProbeSourceCapacity]{};
    wchar_t probeWriteRoot[kPathCapacity]{};
    wchar_t probeLogPath[kPathCapacity]{};
    wchar_t probeDeniedPath[kPathCapacity]{};
    DWORD probeNonfatalBlockedPathCount = 0;
    std::array<std::array<wchar_t, kPathCapacity>, kNonfatalBlockedPathCapacity> probeNonfatalBlockedPaths{};
    LONG probeBlockedWriteCount = 0;
    LONG probeFatalWriteCount = 0;
    LONG probeBlockedWriteOverflow = 0;
    std::array<BlockedWriteEvidence, kBlockedWriteCapacity> probeBlockedWrites{};
    LONG probeWriteGuardInstalled = 0;
    LONG probeObserverInstalled = 0;
    LONG probeWriteDenied = 0;
    LONG probeLogRedirects = 0;
    LONG probeCaptureStarted = 0;
    LONG probeCaptured = 0;
    DWORD probePayloadBytes = 0;
    char probePayload[kLuaProbePayloadCapacity]{};
};
inline SharedEvidence* OpenChannel() {
    wchar_t text[32]{};
    const auto length = GetEnvironmentVariableW(L"AUDASTRA_TEST_CHANNEL", text, 32);
    if (length == 0 || length >= 32) return nullptr;
    wchar_t* end = nullptr;
    const auto value = wcstoul(text, &end, 10);
    if (!end || *end || value == 0) return nullptr;
    auto* shared = static_cast<SharedEvidence*>(MapViewOfFile(reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(value)), FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedEvidence)));
    if (shared && (shared->magic != kMagic || shared->version != kVersion || !ValidLayout(shared->runtimeLayout)
        || !ValidMode(shared->runtimeMode) || shared->providerModuleCount > kProviderModuleLimit
        || shared->providerNativeCount > kProviderNativeLimit || shared->legacyPluginCount > kLegacyPluginLimit)) {
        UnmapViewOfFile(shared); return nullptr;
    }
    return shared;
}
} // namespace Audastra::Runtime32
