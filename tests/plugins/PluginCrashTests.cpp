// 崩溃归属（P3 设计稿 §8、§12.1 第 5 条）：子进程装上编辑器的崩溃捕获，在临时插件目录 plugins/crashtest/bin/
// 里的测试 DLL 中崩溃（按模块路径归属），或在插件调用记录期间于宿主代码里崩溃（按调用记录归属）；
// 父进程核对插件状态账本，以及下次启动时目录扫描给出的 AutoDisabled。
#include "ErrorReportEnvironment.h"
#include "War3MapCore/Hash.h"
#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/PluginEntries.h"
#include "War3MapCore/Plugins/InstalledPluginPackages.h"
#include "War3MapCore/Plugins/PluginCatalog.h"
#include "War3MapCore/Plugins/PluginReliability.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace War3Map;
using namespace War3Map::Plugins;
namespace fs = std::filesystem;

constexpr DWORD kChildExitCode = 77;

void Require(bool condition, std::string_view reason) {
    if (!condition) throw std::runtime_error(std::string(reason));
}

std::vector<std::byte> Bytes(std::string_view text) {
    const auto* first = reinterpret_cast<const std::byte*>(text.data());
    return {first, first + text.size()};
}

class TempDirectory final {
public:
    TempDirectory() {
        static std::atomic<unsigned> sequence{0};
        path_ = fs::temp_directory_path() / ("Audastra-plugin-crash-" + std::to_string(GetCurrentProcessId()) + "-"
            + std::to_string(GetTickCount64()) + "-" + std::to_string(sequence.fetch_add(1)));
        Require(fs::create_directories(path_), "create private test directory");
    }
    ~TempDirectory() {
        std::error_code error;
        fs::remove_all(path_, error);
    }
    TempDirectory(const TempDirectory&) = delete;
    TempDirectory& operator=(const TempDirectory&) = delete;
    [[nodiscard]] const fs::path& Path() const noexcept { return path_; }

private:
    fs::path path_;
};

fs::path SelfPath() {
    wchar_t path[1024]{};
    const auto length = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    Require(length > 0 && length < std::size(path), "own executable path");
    return path;
}

std::wstring Quoted(const std::wstring& text) { return L"\"" + text + L"\""; }

std::string Lower(std::string text) {
    for (auto& c : text) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    return text;
}

// 宿主代码里让 ntdll 读无效地址：异常地址落在 System32 的模块里（模拟驱动、vulkan-1.dll 里的崩溃）。
__declspec(noinline) int CrashInSystemModule() {
    using InitUnicodeString = void(WINAPI*)(void* target, const wchar_t* source);
    const auto init = reinterpret_cast<InitUnicodeString>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlInitUnicodeString"));
    if (!init) return -1;
    unsigned char target[16]{};
    volatile std::uintptr_t bad = 0x10;
    init(target, reinterpret_cast<const wchar_t*>(bad));
    volatile int after = target[0];
    return after;
}

int CallFixture(const fs::path& dll, const char* name) {
    const HMODULE module = LoadLibraryExW(dll.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!module) return 2;
    const auto function = reinterpret_cast<int (*)()>(GetProcAddress(module, name));
    if (!function) return 2;
    return function();
}

// 子进程：崩溃后由崩溃捕获写转储、归属并记账本，再交给先装的过滤器结束进程（不弹系统错误框）。
int RunChild(std::wstring_view mode, const fs::path& ledger, const fs::path& root, const fs::path& dumps, const fs::path& dll) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    SetUnhandledExceptionFilter([](EXCEPTION_POINTERS*) -> LONG {
        TerminateProcess(GetCurrentProcess(), kChildExitCode);
        return EXCEPTION_EXECUTE_HANDLER;
    });
    QtFeedback::InstallCrashCapture(dumps);
    // render*：dll 是官方插件包登记的渲染后端（plugins/warvk/bin/ 下），和编辑器启动时一样登记给崩溃过滤器。
    const bool render = mode.starts_with(L"render");
    std::vector<PluginModuleTag> modules;
    if (render) modules.push_back({dll, "warvk", std::string(kRenderBackendsContribution), "vulkan"});
    QtFeedback::ConfigureCrashPluginAttribution(ledger, {root}, std::move(modules));
    if (mode == L"module" || mode == L"render") {
        const HMODULE module = LoadLibraryExW(dll.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!module) return 2;
        const auto crash = reinterpret_cast<void (*)()>(GetProcAddress(module, "AudastraCrashTestCrash"));
        if (!crash) return 2;
        crash();
    } else if (mode == L"call") {
        const PluginCallScope call("demoa", "luaCalls", "tick");
        volatile int* pointer = nullptr;
        *pointer = 1;
    } else if (mode == L"rendercall") {
        // 加载或建渲染器时（视口包了调用记录）在宿主代码里崩溃。
        const PluginCallScope call("warvk", kRenderBackendsContribution, "vulkan");
        volatile int* pointer = nullptr;
        *pointer = 1;
    } else if (mode == L"rendersystem") {
        // 调用记录是后端，异常地址在任何插件模块之外（System32 的模块里）。
        const PluginCallScope call("warvk", kRenderBackendsContribution, "vulkan");
        (void)CrashInSystemModule();
    } else if (mode == L"renderstack") {
        // 没有调用记录：宿主线程进到后端，后端再调系统模块时崩溃（视口每帧提交、改尺寸等调用）。
        (void)CallFixture(dll, "AudastraCrashTestCrashInSystem");
    } else if (mode == L"renderthread" || mode == L"thread") {
        // 后端自己建的线程（渲染线程）在系统模块里崩溃。thread：同样的 DLL 但没登记为渲染后端。
        (void)CallFixture(dll, "AudastraCrashTestCrashOnOwnThread");
    }
    return 3;
}

DWORD RunChildProcess(std::wstring_view mode, const fs::path& ledger, const fs::path& root, const fs::path& dumps, const fs::path& dll) {
    std::wstring command = Quoted(SelfPath().wstring()) + L" --child " + std::wstring(mode) + L" " + Quoted(ledger.wstring()) + L" "
        + Quoted(root.wstring()) + L" " + Quoted(dumps.wstring()) + L" " + Quoted(dll.wstring());
    STARTUPINFOW startup{sizeof(STARTUPINFOW)};
    PROCESS_INFORMATION process{};
    Require(CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process) != FALSE,
        "start the crash child");
    const auto waited = WaitForSingleObject(process.hProcess, 60000);
    DWORD exitCode = 0;
    GetExitCodeProcess(process.hProcess, &exitCode);
    if (waited != WAIT_OBJECT_0) TerminateProcess(process.hProcess, 1);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    Require(waited == WAIT_OBJECT_0, "crash child finished in time");
    return exitCode;
}

PluginLedger ReadLedger(const fs::path& path) {
    auto ledger = ReadPluginLedger(path);
    Require(ledger.Succeeded() && ledger.value, "ledger readable");
    return std::move(*ledger.value);
}

void TestCrashAttribution(const fs::path& fixtureDll) {
    TempDirectory directory;
    const auto root = directory.Path() / "plugins";
    const auto bin = root / "crashtest" / "bin";
    fs::create_directories(bin);
    const auto dll = bin / "crashtest.dll";
    fs::copy_file(fixtureDll, dll);
    Require(IO::WriteFileBytes(root / "crashtest" / "plugin.json",
        Bytes("{\"schema\":1,\"id\":\"crashtest\",\"name\":\"Crash test\",\"version\":\"1.0.0\",\"api\":\"^1.0\"}")).Succeeded(),
        "write the fixture manifest");
    const auto dumps = directory.Path() / "dumps";
    fs::create_directories(dumps);

    // 在进程内先核对模块归属（不崩溃）。
    {
        const HMODULE module = LoadLibraryExW(dll.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        Require(module != nullptr, "load the fixture plugin");
        const auto answer = reinterpret_cast<int (*)()>(GetProcAddress(module, "AudastraCrashTestAnswer"));
        Require(answer && answer() == 42, "fixture export works");
        const std::vector<fs::path> roots{root};
        const auto crash = AttributePluginCrash(reinterpret_cast<const void*>(answer), roots);
        Require(crash && crash->pluginId == "crashtest" && crash->source == "module"
                && crash->location.find("crashtest.dll+0x") != std::string::npos, "address in the plugin bin folder belongs to it");
        FreeLibrary(module);
    }

    // 子进程在插件 DLL 里崩溃：账本记下崩溃，插件进自动停用；下次启动目录扫描给 AutoDisabled。
    const auto ledgerPath = directory.Path() / "plugin-state" / "ledger.json";
    Require(RunChildProcess(L"module", ledgerPath, root, dumps, dll) == kChildExitCode, "child crashed through the capture chain");
    auto ledger = ReadLedger(ledgerPath);
    Require(ledger.crashes.size() == 1 && ledger.crashes[0].pluginId == "crashtest" && ledger.crashes[0].source == "module"
            && ledger.crashes[0].code == "0xC0000005" && ledger.crashes[0].location.find("crashtest.dll+0x") != std::string::npos
            && !ledger.crashes[0].at.empty(), "crash in the plugin module recorded");
    Require(AutoDisabledPluginIds(ledger) == std::vector<std::string>{"crashtest"} && ledger.autoDisabled[0].reason == "crash",
        "crashing plugin auto-disabled");
    std::error_code error;
    Require(fs::directory_iterator(dumps, error) != fs::directory_iterator(), "crash dump written");

    PluginCatalogOptions options;
    options.roots.emplace_back(PluginLocation::Installed, root);
    options.enabled = {"crashtest"};
    const auto find = [](const std::vector<PluginRecord>& records) {
        for (const auto& record : records) if (record.id == "crashtest") return record.state;
        throw std::runtime_error("crashtest listed");
    };
    Require(find(ScanPluginCatalog(options)) == PluginState::NotLoaded, "enabled fixture without the ledger");
    options.autoDisabled = AutoDisabledPluginIds(ledger);
    Require(find(ScanPluginCatalog(options)) == PluginState::AutoDisabled, "next start: auto-disabled");

    // 子进程在插件调用期间于宿主代码里崩溃：按调用记录归属。第二次崩溃追加到同一账本。
    Require(RunChildProcess(L"call", ledgerPath, root, dumps, dll) == kChildExitCode, "child crashed during a plugin call");
    ledger = ReadLedger(ledgerPath);
    Require(ledger.crashes.size() == 2 && ledger.crashes[1].pluginId == "demoa" && ledger.crashes[1].source == "call"
            && ledger.crashes[1].contribution == "luaCalls" && ledger.crashes[1].contributionId == "tick"
            && ledger.crashes[1].location.find(".exe+0x") != std::string::npos, "crash during a plugin call recorded");
    Require(AutoDisabledPluginIds(ledger) == std::vector<std::string>{"crashtest", "demoa"}, "both plugins auto-disabled");

    // 插件自己的线程在系统模块里崩溃，但这个模块没登记（不是渲染后端）：按调用栈归属只认登记过的模块，账本不变。
    Require(RunChildProcess(L"thread", ledgerPath, root, dumps, dll) == kChildExitCode, "child crashed on the plugin's own thread");
    ledger = ReadLedger(ledgerPath);
    Require(ledger.crashes.size() == 2 && ledger.renderFallbacks.empty(), "untagged module on the stack is not attributed");
}

// 渲染后端（P3p，渲染会话审定第 1 条）：模块在 plugins/warvk/bin/ 下且登记为渲染后端时，崩溃只记“下次改用 D3D11”，
// 不停用 warvk（地图数据入口照常）；调用记录 renderBackends 期间的崩溃同样处理。异常地址在驱动或 System32 模块里时，
// 按调用记录或崩溃线程的调用栈（后端在自己的渲染线程上建设备、绘制、改尺寸）归到后端。账本往返后取走即清空。
void TestRenderBackendCrash(const fs::path& fixtureDll) {
    TempDirectory directory;
    const auto root = directory.Path() / "plugins";
    const auto bin = root / "warvk" / "bin";
    fs::create_directories(bin);
    const auto dll = bin / "war3-render-vulkan.dll";
    fs::copy_file(fixtureDll, dll);
    const auto dumps = directory.Path() / "dumps";
    fs::create_directories(dumps);

    // 进程内：登记了的模块带上贡献点，没登记时只按目录归到 warvk。
    {
        const HMODULE module = LoadLibraryExW(dll.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        Require(module != nullptr, "load the render backend fixture");
        const auto* address = reinterpret_cast<const void*>(GetProcAddress(module, "AudastraCrashTestAnswer"));
        const std::vector<fs::path> roots{root};
        const std::vector<PluginModuleTag> tagged{{dll, "warvk", std::string(kRenderBackendsContribution), "vulkan"}};
        const auto plain = AttributePluginCrash(address, roots);
        Require(plain && plain->pluginId == "warvk" && plain->contribution.empty(), "untagged module: plugin only");
        const auto crash = AttributePluginCrash(address, roots, tagged);
        Require(crash && crash->pluginId == "warvk" && crash->source == "module" && crash->contribution == kRenderBackendsContribution
                && crash->contributionId == "vulkan", "tagged module: render backend contribution");
        const std::vector<PluginModuleTag> otherPlugin{{dll, "demoa", std::string(kRenderBackendsContribution), "vulkan"}};
        const auto mismatch = AttributePluginCrash(address, roots, otherPlugin);
        Require(mismatch && mismatch->pluginId == "warvk" && mismatch->contribution.empty(), "tag of another plugin ignored");

        // 异常地址在插件模块之外（这里用测试程序自己的函数）：调用栈经过登记的后端模块时归到后端，来源 stack。
        const auto* outside = reinterpret_cast<const void*>(&CrashInSystemModule);
        const void* stack[] = {outside, address, outside};
        const auto viaStack = AttributePluginCrash(outside, roots, tagged, stack);
        Require(viaStack && viaStack->pluginId == "warvk" && viaStack->source == "stack"
                && viaStack->contribution == kRenderBackendsContribution && viaStack->contributionId == "vulkan"
                && Lower(viaStack->location).find(".exe+0x") != std::string::npos, "stack through the tagged backend");
        Require(!AttributePluginCrash(outside, roots, {}, stack), "stack attribution needs a registered module");
        const void* hostOnly[] = {outside, outside};
        Require(!AttributePluginCrash(outside, roots, tagged, hostOnly), "stack without the backend is not attributed");
        FreeLibrary(module);
    }

    // 从现场展开调用栈：第一帧是现场地址，之后能展开到调用者（本函数在测试程序里）。
    {
        CONTEXT context{};
        RtlCaptureContext(&context);
        const void* frames[64]{};
        const auto depth = CaptureCrashStack(&context, frames);
        HMODULE self = GetModuleHandleW(nullptr);
        std::size_t inSelf = 0;
        for (std::size_t i = 0; i < depth; ++i) {
            HMODULE owner = nullptr;
            if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                    static_cast<LPCWSTR>(frames[i]), &owner) && owner == self) ++inSelf;
        }
        Require(depth >= 3 && inSelf >= 2, "crash stack unwound from a context");
        Require(CaptureCrashStack(nullptr, frames) == 0, "no context, no stack");
    }

    const auto ledgerPath = directory.Path() / "plugin-state" / "ledger.json";
    Require(RunChildProcess(L"render", ledgerPath, root, dumps, dll) == kChildExitCode, "child crashed in the render backend");
    auto ledger = ReadLedger(ledgerPath);
    Require(ledger.crashes.size() == 1 && ledger.crashes[0].pluginId == "warvk" && ledger.crashes[0].source == "module"
            && ledger.crashes[0].contribution == kRenderBackendsContribution && ledger.crashes[0].contributionId == "vulkan"
            && ledger.crashes[0].location.find("war3-render-vulkan.dll+0x") != std::string::npos, "render backend crash recorded");
    Require(ledger.autoDisabled.empty(), "render backend crash does not auto-disable warvk");
    Require(ledger.renderFallbacks.size() == 1 && ledger.renderFallbacks[0].pluginId == "warvk"
            && ledger.renderFallbacks[0].backendId == "vulkan" && ledger.renderFallbacks[0].detail.find("war3-render-vulkan.dll+0x") != std::string::npos
            && !ledger.renderFallbacks[0].at.empty(), "render fallback recorded");

    Require(RunChildProcess(L"rendercall", ledgerPath, root, dumps, dll) == kChildExitCode, "child crashed during a render backend call");
    ledger = ReadLedger(ledgerPath);
    Require(ledger.crashes.size() == 2 && ledger.crashes[1].source == "call" && ledger.autoDisabled.empty()
            && ledger.renderFallbacks.size() == 2 && ledger.renderFallbacks[1].pluginId == "warvk", "render call crash falls back too");

    // 驱动崩溃（渲染会话补充）：异常地址在 System32 的模块里，不在任何插件模块里，结果同样只是下次改用 D3D11。
    const auto driverLike = [&](std::wstring_view mode, std::string_view source, std::size_t index) {
        Require(RunChildProcess(mode, ledgerPath, root, dumps, dll) == kChildExitCode, "child crashed in a system module");
        ledger = ReadLedger(ledgerPath);
        const bool recorded = ledger.crashes.size() == index + 1 && ledger.crashes[index].pluginId == "warvk"
            && ledger.crashes[index].source == source && ledger.crashes[index].contribution == kRenderBackendsContribution
            && ledger.crashes[index].contributionId == "vulkan" && Lower(ledger.crashes[index].location).find("ntdll.dll+0x") != std::string::npos;
        Require(recorded, "driver-like crash attributed to the render backend");
        Require(ledger.autoDisabled.empty() && ledger.renderFallbacks.size() == index + 1
                && ledger.renderFallbacks[index].backendId == "vulkan", "driver-like crash only falls back to D3D11");
        // 错误报告和提示用的说明保留真实位置（ntdll），并写明归属方式。
        const auto detail = Lower(ledger.renderFallbacks[index].detail);
        Require(detail.find("ntdll.dll+0x") != std::string::npos && detail.find("source=" + std::string(source)) != std::string::npos,
            "fallback detail keeps the real faulting module and the attribution source");
    };
    driverLike(L"rendersystem", "call", 2);   // 调用记录是后端，异常地址在插件模块之外
    driverLike(L"renderstack", "stack", 3);   // 没有调用记录，宿主线程经后端进系统模块
    driverLike(L"renderthread", "stack", 4);  // 后端自己的线程（渲染线程）

    // 按调用栈归属只许退回、不许停用（渲染会话审定）：贡献点不是渲染后端时（以后登记的其他模块、第三方插件）也只记账。
    {
        PluginLedger stackOnly;
        RecordPluginCrash(stackOnly, {"demoa", "tools", "query", "stack", "ntdll.dll+0x10", "0xC0000005", "2026-12-08T00:00:00"});
        Require(stackOnly.crashes.size() == 1 && stackOnly.autoDisabled.empty() && stackOnly.renderFallbacks.empty(),
            "a stack-attributed crash never auto-disables a plugin");
        RecordPluginCrash(stackOnly, {"demoa", "tools", "query", "module", "demoa.dll+0x10", "0xC0000005", "2026-12-08T00:00:01"});
        Require(AutoDisabledPluginIds(stackOnly) == std::vector<std::string>{"demoa"}
                && stackOnly.autoDisabled[0].detail.find("source=module") != std::string::npos, "a module crash still does");
    }

    // 下次启动取走：账本里清掉，写回后不再有这一项。
    const auto taken = TakePluginRenderFallbacks(ledger);
    Require(taken.size() == 5 && ledger.renderFallbacks.empty(), "fallbacks taken once");
    Require(WritePluginLedger(ledgerPath, ledger).Succeeded(), "ledger written back");
    const auto text = IO::ReadFileBytes(ledgerPath);
    Require(text.Succeeded() && text.value
            && std::string(reinterpret_cast<const char*>(text.value->data()), text.value->size()).find("render_backend_fallbacks") == std::string::npos,
        "no fallback key once handled");
    Require(ReadLedger(ledgerPath).renderFallbacks.empty(), "fallbacks stay cleared");
}

// 官方插件包的模块加载（P3p 第 G 条）：按安装清单核对大小和 SHA-256，核对期间文件不能写、删；加载后核对实际模块路径。
void TestInstalledModuleLoad(const fs::path& fixtureDll) {
    TempDirectory directory;
    const auto bin = directory.Path() / "plugins" / "warvk" / "bin";
    fs::create_directories(bin);
    const auto dll = bin / "war3-render-vulkan.dll";
    fs::copy_file(fixtureDll, dll);
    const auto sha = Sha256File(dll);
    Require(sha.Succeeded() && sha.value, "hash the fixture");
    const InstalledPluginFile file{dll, *sha.value, fs::file_size(dll)};

    bool writeRefused = false, deleteRefused = false, readAllowed = false;
    auto loaded = LoadInstalledPluginModule(file, [&] {
        const HANDLE writer = CreateFileW(dll.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        writeRefused = writer == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION;
        if (writer != INVALID_HANDLE_VALUE) CloseHandle(writer);
        deleteRefused = DeleteFileW(dll.c_str()) == FALSE;
        const HANDLE reader = CreateFileW(dll.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        readAllowed = reader != INVALID_HANDLE_VALUE;
        if (reader != INVALID_HANDLE_VALUE) CloseHandle(reader);
    });
    Require(loaded.Succeeded() && loaded.value && *loaded.value, "verified module loads");
    Require(writeRefused && deleteRefused && readAllowed, "file locked against writes and deletes while verified");
    const auto answer = reinterpret_cast<int (*)()>(GetProcAddress(static_cast<HMODULE>(*loaded.value), "AudastraCrashTestAnswer"));
    Require(answer && answer() == 42, "loaded module works");
    wchar_t path[1024]{};
    Require(GetModuleFileNameW(static_cast<HMODULE>(*loaded.value), path, static_cast<DWORD>(std::size(path))) > 0
            && fs::equivalent(fs::path(path), dll), "module loaded from the package path");
    ReleaseInstalledPluginModule(*loaded.value);

    const auto code = [](const Result<void*>& result) {
        return result.diagnostics.empty() ? std::string() : result.diagnostics.front().code;
    };
    // 安装清单里的 SHA-256 对不上、大小对不上：不加载。
    auto wrongSha = file;
    wrongSha.sha256 = std::string(64, '0');
    Require(code(LoadInstalledPluginModule(wrongSha)) == "PLUGIN_PACKAGE_INCOMPLETE", "wrong hash refused");
    auto wrongSize = file;
    wrongSize.bytes += 1;
    Require(code(LoadInstalledPluginModule(wrongSize)) == "PLUGIN_PACKAGE_INCOMPLETE", "wrong size refused");
    // 改一个字节（文件尾部），用原来的清单值：不加载，也没跑到加载。
    const auto changed = bin / "changed.dll";
    fs::copy_file(fixtureDll, changed);
    auto bytes = IO::ReadFileBytes(changed);
    Require(bytes.Succeeded() && bytes.value && !bytes.value->empty(), "read the copy");
    bytes.value->back() = static_cast<std::byte>(static_cast<unsigned>(bytes.value->back()) ^ 0x5Au);
    Require(IO::WriteFileBytes(changed, *bytes.value).Succeeded(), "change one byte");
    bool reached = false;
    Require(code(LoadInstalledPluginModule({changed, file.sha256, file.bytes}, [&] { reached = true; })) == "PLUGIN_PACKAGE_INCOMPLETE"
            && !reached, "one changed byte refused before loading");
    // 没有安装清单（开发构建）：不核对，直接加载。
    auto trusted = LoadInstalledPluginModule({dll, {}, 0});
    Require(trusted.Succeeded() && trusted.value && *trusted.value, "development build trusts the folder");
    ReleaseInstalledPluginModule(*trusted.value);
    Require(code(LoadInstalledPluginModule({bin / "missing.dll", {}, 0})) == "PLUGIN_MODULE_OPEN", "missing module reported");
}
} // namespace

int wmain(int argc, wchar_t* argv[]) {
    if (argc == 7 && std::wstring_view(argv[1]) == L"--child") return RunChild(argv[2], argv[3], argv[4], argv[5], argv[6]);
    try {
        Require(argc == 2, "usage: war3-plugin-crash-tests <crash test plugin dll>");
        TestCrashAttribution(argv[1]);
        TestRenderBackendCrash(argv[1]);
        TestInstalledModuleLoad(argv[1]);
    } catch (const std::exception& failure) {
        std::cerr << "FAIL: " << failure.what() << '\n';
        return 1;
    }
    std::cout << "plugin crash tests passed\n";
    return 0;
}
