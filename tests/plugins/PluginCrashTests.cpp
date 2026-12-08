// 崩溃归属（P3 设计稿 §8、§12.1 第 5 条）：子进程装上编辑器的崩溃捕获，在临时插件目录 plugins/crashtest/bin/
// 里的测试 DLL 中崩溃（按模块路径归属），或在插件调用记录期间于宿主代码里崩溃（按调用记录归属）；
// 父进程核对插件状态账本，以及下次启动时目录扫描给出的 AutoDisabled。
#include "ErrorReportEnvironment.h"
#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/Plugins/PluginCatalog.h"
#include "War3MapCore/Plugins/PluginReliability.h"

#include <windows.h>

#include <atomic>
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

// 子进程：崩溃后由崩溃捕获写转储、归属并记账本，再交给先装的过滤器结束进程（不弹系统错误框）。
int RunChild(std::wstring_view mode, const fs::path& ledger, const fs::path& root, const fs::path& dumps, const fs::path& dll) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    SetUnhandledExceptionFilter([](EXCEPTION_POINTERS*) -> LONG {
        TerminateProcess(GetCurrentProcess(), kChildExitCode);
        return EXCEPTION_EXECUTE_HANDLER;
    });
    QtFeedback::InstallCrashCapture(dumps);
    QtFeedback::ConfigureCrashPluginAttribution(ledger, {root});
    if (mode == L"module") {
        const HMODULE module = LoadLibraryExW(dll.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!module) return 2;
        const auto crash = reinterpret_cast<void (*)()>(GetProcAddress(module, "AudastraCrashTestCrash"));
        if (!crash) return 2;
        crash();
    } else if (mode == L"call") {
        const PluginCallScope call("demoa", "luaCalls", "tick");
        volatile int* pointer = nullptr;
        *pointer = 1;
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
}
} // namespace

int wmain(int argc, wchar_t* argv[]) {
    if (argc == 7 && std::wstring_view(argv[1]) == L"--child") return RunChild(argv[2], argv[3], argv[4], argv[5], argv[6]);
    try {
        Require(argc == 2, "usage: war3-plugin-crash-tests <crash test plugin dll>");
        TestCrashAttribution(argv[1]);
    } catch (const std::exception& failure) {
        std::cerr << "FAIL: " << failure.what() << '\n';
        return 1;
    }
    std::cout << "plugin crash tests passed\n";
    return 0;
}
