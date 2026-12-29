#include "RuntimeProtocol.h"
#include "ModuleImport.h"
#include "RuntimeFiles.h"
#include "RuntimeLuaProbe.h"
#include "RuntimeNativeProviders.h"
#include "OwnLua/OwnedLuaSession.h"
#include "GameUi/GameUiModule.h"
#include "GameTest/BackgroundPlay.h"
#include "GameTest/CloakedWindow.h"
#include "GameTest/LanJoin.h"
#include "GameTest/MutedSound.h"
#include "GameTest/PlacedWindow.h"
#include "GameTest/SeparateGame.h"
#include "GameTest/WindowMode.h"
#include "War3MapCore/Runtime/LuaTestMailboxValidation.h"
#include <detours.h>
#include <algorithm>
#include <cstring>
#include <type_traits>

using namespace Audastra::Runtime32;
namespace {
SharedEvidence* evidence = nullptr;
using LoadLibraryAFunction = HMODULE (WINAPI*)(LPCSTR);
using LoadLibraryWFunction = HMODULE (WINAPI*)(LPCWSTR);
using LoadLibraryExAFunction = HMODULE (WINAPI*)(LPCSTR, HANDLE, DWORD);
using LoadLibraryExWFunction = HMODULE (WINAPI*)(LPCWSTR, HANDLE, DWORD);
LoadLibraryAFunction originalLoadLibraryA = nullptr;
LoadLibraryWFunction originalLoadLibraryW = nullptr;
LoadLibraryExAFunction originalLoadLibraryExA = nullptr;
LoadLibraryExWFunction originalLoadLibraryExW = nullptr;
LONG initializeStarted = 0;
LONG initializeThreadId = 0;

[[noreturn]] void Fail(const char* stage, DWORD error = GetLastError()) {
    if (evidence) {
        evidence->errorWin32 = error;
        strncpy_s(evidence->errorStage, stage, _TRUNCATE);
        InterlockedExchange(&evidence->failed, 1);
        MemoryBarrier();
    }
    // 只终止当前新建游戏，绝不枚举进程或弹系统错误框。
    TerminateProcess(GetCurrentProcess(), kRuntimeFailure);
    ExitProcess(kRuntimeFailure);
}
bool CallInitialize(FARPROC function) {
    __try { reinterpret_cast<void (WINAPI*)()>(function)(); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
template<std::size_t N>
void RecordFailure(char (&text)[N], std::string_view message) {
    if (!LuaMailboxUtf8(message)) message = "诊断文本不是有效 UTF-8。";
    const auto count = LuaMailboxUtf8Prefix(message, N - 1);
    std::memcpy(text, message.data(), count);
    text[count] = 0;
}
[[noreturn]] void ProviderFailure(std::string_view message) {
    RecordFailure(evidence->providerFailureText, message);
    Fail("external-provider-registration", ERROR_INVALID_DATA);
}
void InitializeOwnedRuntime(HMODULE game, OwnLua::NativeExtensionHooks extensions) {
    auto& owned = evidence->ownedLua;
    const auto record = [&owned](std::string_view message) {
        if (!LuaMailboxUtf8(message)) message = "自有 Lua 启动失败。";
        const auto count = LuaMailboxUtf8Prefix(message, sizeof(owned.failureText) - 1);
        std::memcpy(owned.failureText, message.data(), count); owned.failureText[count] = 0;
    };
    auto image = OwnLua::GameImage127::Open(game);
    if (!image.image) { record(image.error); Fail("owned-lua-game-identity", ERROR_BAD_EXE_FORMAT); }
    if (!owned.mailboxHandle || owned.hotReload < 0 || owned.hotReload > 1
        || owned.mapSha256[64] || owned.nonce[32]
        || !LuaMailboxHex(owned.mapSha256, 64) || !LuaMailboxHex(owned.nonce, 32))
        Fail("owned-lua-launch-identity", ERROR_INVALID_DATA);
    auto* mailbox = static_cast<LuaTestMailbox*>(MapViewOfFile(
        reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(owned.mailboxHandle)), FILE_MAP_ALL_ACCESS, 0, 0, sizeof(LuaTestMailbox)));
    if (!mailbox || !LuaMailboxHeader(*mailbox)) Fail("owned-lua-mailbox-view", ERROR_INVALID_DATA);
    OwnLua::OwnedLuaSessionConfig config;
    config.mapPath = owned.mapPath; config.mapSha256 = owned.mapSha256;
    config.nonce = owned.nonce; config.mailbox = mailbox; config.hotReload = owned.hotReload != 0;
    config.experimentalJapi = AUD_JAPI_BRIDGE_EXPERIMENTAL != 0;
    if (extensions.registerAll) extensions.failure = ProviderFailure;
    config.extensions = std::move(extensions);
    // 内置界面库：用同一份已核验的 Game.dll 映像解析入口，作为 audastraui 模块装进每个新 Host。
    config.japiModules = [](const OwnLua::GameImage127& image, audastra::japi::Host& host) {
        return GameUi::InstallGameUiModule127(host, image.Base(),
            [&image](GameUi::Address address, std::size_t bytes) { return image.Executable(address, bytes); });
    };
    OwnLua::OwnedLuaSessionEvents events;
    events.observe = [&owned](const OwnLua::OwnedLuaObservation& state) {
        owned.mainThreadId = state.threadId; owned.nativeCount = state.nativeCount;
        owned.modules = state.modules; owned.callbacks = state.callbacks; owned.polls = state.polls;
        owned.errors = state.errors;
        owned.nativeCalls = state.nativeCalls;
        InterlockedExchange(&owned.ready, state.ready ? 1 : 0);
    };
    events.fatal = [record](std::string_view message) {
        record(message);
        Fail("owned-lua-session-failed", ERROR_INVALID_DATA);
    };
    std::string error;
    if (!OwnLua::InstallOwnedLuaSession(std::move(image.image), std::move(config), std::move(events), error)) {
        record(error);
        UnmapViewOfFile(mailbox);
        Fail("owned-lua-session-install", ERROR_INVALID_DATA);
    }
    // 成功后映射与已安装会话由当前测试进程共同持有，不在 loader lock 下析构。
    InterlockedExchange(&owned.observerInstalled, 1);
}
// 装在内存里的 Game.dll，给要现找位置的几处看（GameLayout.h）。
struct MappedGame {
    explicit MappedGame(HMODULE game) : base(static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(game))) {
        const auto* bytes = reinterpret_cast<const std::byte*>(game);
        const auto* header = reinterpret_cast<const IMAGE_NT_HEADERS32*>(bytes + reinterpret_cast<const IMAGE_DOS_HEADER*>(bytes)->e_lfanew);
        image = {bytes, header->OptionalHeader.SizeOfImage};
    }
    std::span<const std::byte> image;
    std::uint32_t base = 0;
};
// 后台运行钩子与运行库模式无关：在 Game.dll 入口执行前装好，装不上就结束这次测试，不让游戏在后台停住。
void InstallBackgroundPlay(HMODULE game) {
    const MappedGame mapped(game);
    const auto pause = War3Map::Runtime::FindPauseGame(mapped.image, mapped.base);
    if (!pause) Fail("background-play-game-identity", ERROR_BAD_EXE_FORMAT);
    std::string error;
    if (!GameTest::InstallBackgroundPlay(game, *pause, error)) Fail("background-play-install", ERROR_INVALID_DATA);
    InterlockedExchange(&evidence->backgroundPlayInstalled, 1);
}
// 看不见的测试和别的魔兽并排开：作者自己的那个照常玩，设置和录像都不碰。编辑器启动前看过位置找得到，这里找不到就结束这次测试。
void InstallBesideOthers(HMODULE game) {
    const MappedGame mapped(game);
    const auto found = War3Map::Runtime::FindGameLayout(mapped.image, mapped.base);
    if (!found.layout) Fail("beside-others-game-identity", ERROR_BAD_EXE_FORMAT);
    std::string error;
    if (!GameTest::InstallBesideOthers(game, *found.layout, error)) Fail("beside-others-install", ERROR_INVALID_DATA);
    InterlockedExchange(&evidence->besideOthersInstalled, 1);
}
// 窗口隐身要在游戏建窗口之前装好；装不上就结束这次测试，不让窗口露在用户桌面上。
void InstallCloakedWindow() {
    std::string error;
    if (!GameTest::InstallCloakedWindow(&evidence->cloakedWindows,
        {&evidence->messageBoxes, evidence->messageBoxText, sizeof(evidence->messageBoxText)}, error)) Fail("cloak-window-install", ERROR_INVALID_DATA);
    InterlockedExchange(&evidence->cloakWindowInstalled, 1);
}
// 多开测试的一个窗口：少装一样都可能动到作者的设置、录像，或者停在主菜单，装不上就结束这个窗口。
// 不认版本：要接的几处现找，找得全才装（GameLayout.h）。
void InstallMatchWindow(HMODULE game) {
    const MappedGame mapped(game);
    const auto found = War3Map::Runtime::FindGameLayout(mapped.image, mapped.base);
    if (!found.layout) Fail("match-window-game-identity", ERROR_BAD_EXE_FORMAT);
    std::string error;
    if (!GameTest::InstallSeparateGame(game, *found.layout, {evidence->matchName, evidence->matchSilent != 0, evidence->matchSystemGraphics != 0}, error)) Fail("match-window-separate", ERROR_INVALID_DATA);
    if (!GameTest::InstallPlacedWindow({evidence->matchPlace, evidence->matchQuiet != 0, evidence->matchTitle}, error)) Fail("match-window-place", ERROR_INVALID_DATA);
    if (!GameTest::InstallLanJoin(game, *found.layout, {{evidence->matchAnnouncement, evidence->matchAnnouncementBytes}, &evidence->matchStage}, error))
        Fail("match-window-join", ERROR_INVALID_DATA);
    InterlockedExchange(&evidence->matchWindowInstalled, 1);
}
// 无边框窗口化与限制鼠标：后台线程等游戏主窗口出现后接管；起不来就结束这次测试，不让设置静默失效。
void InstallWindowMode() {
    GameTest::WindowModeOptions options;
    options.borderless = evidence->gameWindowMode == 1;
    options.cursorLock = evidence->cursorLock != 0;
    options.applied = &evidence->borderlessApplied;
    options.clips = &evidence->cursorClips;
    std::string error;
    if (!GameTest::StartWindowMode(options, error)) Fail("window-mode-install", ERROR_INVALID_DATA);
    if (options.borderless) InterlockedExchange(&evidence->borderlessWindowInstalled, 1);
    if (options.cursorLock) InterlockedExchange(&evidence->cursorLockInstalled, 1);
}
// 静音要在游戏初始化声音之前装好；装不上就结束这次测试，不让测试游戏出声。
void InstallMutedSound() {
    std::string error;
    if (!GameTest::InstallMutedSound(error)) Fail("mute-sound-install", ERROR_PROC_NOT_FOUND);
    InterlockedExchange(&evidence->muteSoundInstalled, 1);
}
struct LoadStages { const char* lease; const char* preloadSha; const char* load; const char* path; const char* loadedLease; const char* loadedSha; };
constexpr LoadStages kRuntimeStages{"runtime-file-lease", "runtime-preload-sha", "runtime-load-library",
    "runtime-module-path", "runtime-loaded-file-lease", "runtime-loaded-sha"};
constexpr LoadStages kLegacyPluginStages{"legacy-plugin-file-lease", "legacy-plugin-preload-sha", "legacy-plugin-load-library",
    "legacy-plugin-module-path", "legacy-plugin-loaded-file-lease", "legacy-plugin-loaded-sha"};
// 按启动器冻结的 SHA 装入一个模块：装前、装后各核一次，实际路径必须与计划一致。
HMODULE LoadVerifiedModule(ModuleEvidence& module, const std::filesystem::path& expected, const LoadStages& stages) {
    Handle input(OpenLockedFile(expected));
    if (input.value == INVALID_HANDLE_VALUE || !IsX86Image(input.value)) Fail(stages.lease, ERROR_BAD_EXE_FORMAT);
    const auto before = Sha256(input.value);
    if (before.empty() || before != module.expectedSha256) Fail(stages.preloadSha, ERROR_CRC);
    const auto loaded = LoadLibraryExW(expected.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!loaded) Fail(stages.load);
    const auto length = GetModuleFileNameW(loaded, module.path, static_cast<DWORD>(kPathCapacity));
    if (!length || length >= kPathCapacity || !EqualPath(module.path, expected.wstring())) Fail(stages.path, ERROR_INVALID_DATA);
    Handle actual(OpenLockedFile(module.path));
    if (actual.value == INVALID_HANDLE_VALUE) Fail(stages.loadedLease);
    const auto actualSha = Sha256(actual.value);
    if (actualSha.empty() || actualSha != module.expectedSha256) Fail(stages.loadedSha, ERROR_CRC);
    strcpy_s(module.actualSha256, actualSha.c_str());
    InterlockedExchange(&module.loaded, 1);
    return loaded;
}
// 旧平台插件在 DllMain 里自行挂钩，原平台由 Storm 导入的 VERSION 代理在 Game.dll 之前装入；这里取同一时机。
void LoadLegacyPlugins() {
    for (DWORD index = 0; index < evidence->legacyPluginCount; ++index) {
        auto& plugin = evidence->legacyPlugins[index].file;
        const std::filesystem::path expected(plugin.path);
        (void)LoadVerifiedModule(plugin, expected, kLegacyPluginStages);
    }
}
void InitializeRuntime() {
    if (!InstallLuaProbeWriteGuard(evidence)) Fail("lua-probe-write-guard-install", ERROR_ACCESS_DENIED);
    // 启动器按装入顺序写好每个模块的完整路径和 SHA；与原平台装载器相同，先全部装入，再逐个调用 Initialize。
    const auto count = (std::min)(evidence->runtimeModuleCount, static_cast<DWORD>(kRuntimeModuleLimit));
    if (!count) Fail("runtime-module-plan", ERROR_INVALID_DATA);
    std::array<HMODULE, kRuntimeModuleLimit> loadedModules{};
    for (DWORD index = 0; index < count; ++index) {
        auto& module = evidence->modules[index];
        const std::filesystem::path expected(std::wstring(module.path));
        const auto loaded = LoadVerifiedModule(module, expected, kRuntimeStages);
        if (index == evidence->runtimeLuaModule && !InstallLuaProbeObserver(loaded)) Fail("lua-probe-observer-install", ERROR_PROC_NOT_FOUND);
        loadedModules[index] = loaded;
    }
    for (DWORD index = 0; index < count; ++index) {
        auto& module = evidence->modules[index];
        const auto loaded = loadedModules[index];
        if (evidence->runtimeModuleInitialize[index]) {
            const auto initialize = GetProcAddress(loaded, "Initialize");
            if (!initialize) Fail("runtime-initialize-export", ERROR_PROC_NOT_FOUND);
            if (!CallInitialize(initialize)) Fail("runtime-initialize-exception", ERROR_EXCEPTION_IN_SERVICE);
            InterlockedExchange(&module.initializeCalled, 1);
        }
    }
    InterlockedExchange(&evidence->runtimeInitialized, 1);
}
template<class Character> bool RequestsGame(const Character* name) {
    if (!name) return false;
    const Character* basename = name;
    for (auto* current = name; *current; ++current) if (*current == static_cast<Character>('\\') || *current == static_cast<Character>('/')) basename = current + 1;
    if constexpr (std::is_same_v<Character, char>) return _stricmp(basename, "Game.dll") == 0;
    else return _wcsicmp(basename, L"Game.dll") == 0;
}
void ObserveModule(HMODULE loaded, bool requestedGame) {
    if (!loaded) { if (requestedGame) Fail("game-load-library"); return; }
    try {
        std::array<wchar_t, kPathCapacity> actualPath{};
        const auto length = GetModuleFileNameW(loaded, actualPath.data(), static_cast<DWORD>(actualPath.size()));
        if (!length || length >= actualPath.size()) { if (requestedGame) Fail("game-module-path", ERROR_INVALID_DATA); return; }
        const auto actual = std::filesystem::path(actualPath.data());
        // 以实际映射的模块识别；兼容Game.dll、相对路径、完整ANSI/Unicode路径。
        if (!EqualPath(actual.filename().wstring(), L"Game.dll")) return;
        auto& game = evidence->gameModule;
        if (!EqualPath(actualPath.data(), game.path)) Fail("game-module-path", ERROR_INVALID_DATA);
        if (InterlockedCompareExchange(&initializeStarted, 1, 0) != 0) {
            // 同线程插件初始化重入不能等待自己；其他线程必须等完整初始化。
            if (static_cast<DWORD>(InterlockedCompareExchange(&initializeThreadId, 0, 0)) == GetCurrentThreadId()) return;
            if (evidence->fixtureInitializeDelayMs > 0) InterlockedExchange(&evidence->fixtureConcurrentWaitObserved, 1);
            const auto start = GetTickCount64();
            while (!InterlockedCompareExchange(&evidence->runtimeInitialized, 0, 0)) {
                if (InterlockedCompareExchange(&evidence->failed, 0, 0)) Fail("runtime-concurrent-initialization-failed", evidence->errorWin32);
                if (GetTickCount64() - start >= 15000) Fail("runtime-concurrent-initialization-timeout", WAIT_TIMEOUT);
                Sleep(1);
            }
            return;
        }
        InterlockedExchange(&initializeThreadId, static_cast<LONG>(GetCurrentThreadId()));
        Handle file(OpenLockedFile(actual));
        if (file.value == INVALID_HANDLE_VALUE) Fail("game-loaded-file-lease");
        const auto sha = Sha256(file.value);
        if (sha.empty() || sha != game.expectedSha256) Fail("game-loaded-sha", ERROR_CRC);
        strcpy_s(game.actualSha256, sha.c_str());
        InterlockedExchange(&game.loaded, 1);
        InterlockedExchange(&evidence->gameObserved, 1);
        if (evidence->cloakWindow) InstallCloakedWindow();
        if (evidence->muteSound) InstallMutedSound();
        if (evidence->backgroundPlay) InstallBackgroundPlay(loaded);
        if (evidence->besideOthers) InstallBesideOthers(loaded);
        if (evidence->gameWindowMode == 1 || evidence->cursorLock) InstallWindowMode();
        if (evidence->matchWindow) InstallMatchWindow(loaded);
        if (evidence->runtimeMode == RuntimeMode::ExternalYdwe) {
            InitializeRuntime();
            return;
        }
        // 提供者和回调随本次进程持有，原生模式不替换 Lua 或 JAPI 入口。
        auto* providers = evidence->providerModuleCount ? new RuntimeNativeProviders(*evidence) : nullptr;
        if (evidence->runtimeMode == RuntimeMode::OwnedLua) {
            InitializeOwnedRuntime(loaded, providers ? providers->Hooks() : OwnLua::NativeExtensionHooks{});
        } else if (providers) {
            auto image = OwnLua::GameImage127::Open(loaded);
            const auto failObserver = [](std::string_view message, const char* stage) {
                RecordFailure(evidence->nativeObserverFailureText, message);
                Fail(stage, ERROR_INVALID_DATA);
            };
            if (!image.image) failObserver(image.error, "native-observer-game-identity");
            OwnLua::GameNativeHandlers handlers;
            handlers.failure = [failObserver](std::string_view message) { failObserver(message, "native-observer-failed"); };
            handlers.extensions = providers->Hooks();
            handlers.extensions.failure = ProviderFailure;
            std::string error;
            if (!OwnLua::InstallGameNativeObserver(std::move(image.image), std::move(handlers), error))
                failObserver(error, "native-observer-install");
        }
        if (providers) {
            const auto error = providers->Load();
            if (!error.empty()) {
                RecordFailure(evidence->providerFailureText, error);
                Fail("external-provider-load", ERROR_INVALID_DATA);
            }
        }
        InterlockedExchange(&evidence->runtimeInitialized, 1);
    } catch (...) { Fail("runtime-cpp-exception", ERROR_UNHANDLED_EXCEPTION); }
}
HMODULE WINAPI ObserveLoadLibraryA(LPCSTR name) {
    const auto loaded = originalLoadLibraryA(name);
    const auto error = GetLastError();
    ObserveModule(loaded, RequestsGame(name));
    SetLastError(error);
    return loaded;
}
HMODULE WINAPI ObserveLoadLibraryW(LPCWSTR name) {
    const auto loaded = originalLoadLibraryW(name);
    const auto error = GetLastError();
    ObserveModule(loaded, RequestsGame(name));
    SetLastError(error);
    return loaded;
}
HMODULE WINAPI ObserveLoadLibraryExA(LPCSTR name, HANDLE file, DWORD flags) {
    const auto loaded = originalLoadLibraryExA(name, file, flags);
    const auto error = GetLastError();
    if (!(flags & (DONT_RESOLVE_DLL_REFERENCES | LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE | LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE)))
        ObserveModule(loaded, RequestsGame(name));
    SetLastError(error);
    return loaded;
}
HMODULE WINAPI ObserveLoadLibraryExW(LPCWSTR name, HANDLE file, DWORD flags) {
    const auto loaded = originalLoadLibraryExW(name, file, flags);
    const auto error = GetLastError();
    if (!(flags & (DONT_RESOLVE_DLL_REFERENCES | LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE | LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE)))
        ObserveModule(loaded, RequestsGame(name));
    SetLastError(error);
    return loaded;
}
// war3.exe 用哪种装载函数不一定，导入了哪个就换哪个。
bool InstallImportHook() {
    const auto game = GetModuleHandleW(nullptr);
    const bool ansi = ReplaceImport(game, nullptr, "LoadLibraryA", &ObserveLoadLibraryA, originalLoadLibraryA);
    const bool wide = ReplaceImport(game, nullptr, "LoadLibraryW", &ObserveLoadLibraryW, originalLoadLibraryW);
    const bool extendedAnsi = ReplaceImport(game, nullptr, "LoadLibraryExA", &ObserveLoadLibraryExA, originalLoadLibraryExA);
    const bool extendedWide = ReplaceImport(game, nullptr, "LoadLibraryExW", &ObserveLoadLibraryExW, originalLoadLibraryExW);
    if (!ansi && !wide && !extendedAnsi && !extendedWide) return false;
    InterlockedExchange(&evidence->hookInstalled, 1);
    return true;
}
} // namespace

// Detours的导入表注入需要稳定ordinal 1；函数只作为装载锚点，不执行初始化。
extern "C" __declspec(dllexport) void AudastraBootstrapAnchor() {}

extern "C" BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
        if (DetourIsHelperProcess()) return TRUE;
        DetourRestoreAfterWith();
        evidence = OpenChannel();
        if (!evidence) return FALSE;
        if (!InstallImportHook()) {
            evidence->errorWin32 = GetLastError();
            strcpy_s(evidence->errorStage, "bootstrap-import-hook");
            InterlockedExchange(&evidence->failed, 1);
            return FALSE;
        }
        LoadLegacyPlugins();
    }
    return TRUE;
}
