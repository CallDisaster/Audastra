#pragma once
// 插件装载可靠性（P3 设计稿 §8）：宿主调插件前的线程局部调用记录、崩溃归属、插件状态账本
// （崩溃、自动停用、启动标记）与本会话的连续出错计数。Core 只给数据和规则；账本文件放哪、
// 进程是否还活着由宿主给。不依赖 Qt。

#include "War3MapCore/Types.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Plugins {

// 宿主每次调插件（Lua 调用、渲染后端加载和建渲染器）时在栈上放一个：记下（插件 id，贡献点，贡献 id），
// 出作用域清掉；可以嵌套，内层结束后恢复外层。记录放在对象自己的定长缓冲里，崩溃过滤器读取时不分配内存；
// 超长的部分截断。core 的调用不用记。
class PluginCallScope {
public:
    PluginCallScope(std::string_view pluginId, std::string_view contribution, std::string_view contributionId) noexcept;
    ~PluginCallScope();
    PluginCallScope(const PluginCallScope&) = delete;
    PluginCallScope& operator=(const PluginCallScope&) = delete;

    struct Record {
        char pluginId[40]{};
        char contribution[40]{};
        char contributionId[72]{};
    };

private:
    Record record_;
    const Record* previous_ = nullptr;
};

struct PluginCall {
    std::string pluginId, contribution, contributionId;
};
// 本线程正在进行的插件调用；没有时为空。
[[nodiscard]] std::optional<PluginCall> CurrentPluginCall();
// 本进程最后一次开始的插件调用（错误报告“插件”一节用）；还没调过插件时为空。
[[nodiscard]] std::optional<PluginCall> LastPluginCall();

// 模块文件在某个插件目录根下的 <id>\bin\ 里时返回 id（不分大小写；id 须合法、不是保留 id）。
[[nodiscard]] std::optional<std::string> PluginOfModulePath(const std::filesystem::path& module,
    std::span<const std::filesystem::path> roots);

struct PluginCrash {
    std::string pluginId, contribution, contributionId;
    // "call"：本线程的调用记录；"module"：异常地址所在模块在插件目录里；
    // "stack"：异常地址不在插件模块里（如显卡驱动、System32 的 vulkan-1.dll），崩溃线程的调用栈经过登记的模块
    std::string source;
    std::string location;  // 异常地址：模块文件名+偏移
    std::string code;      // 异常代码，如 0xC0000005
    std::string at;        // 本地时间 YYYY-MM-DDTHH:MM:SS
};
// 已知用途的插件模块（启动时由插件包登记得到，如渲染后端 DLL）：崩溃按模块归属时带上它的贡献点。
struct PluginModuleTag {
    std::filesystem::path module;
    std::string pluginId, contribution, contributionId;
};
// 崩溃过滤器里用：先看本线程的调用记录，再看异常地址所在模块是不是在插件目录的 <id>\bin\ 下
// （模块在 tagged 里时贡献点取自登记）；都不是时，看崩溃线程的调用栈 stack 有没有经过 tagged 里的模块。
// 渲染后端在自己建的线程上建设备、每帧绘制、改尺寸，驱动里的崩溃只能这样归到后端；栈归属只认登记过的模块。
// 归不到插件（或只归到 core）时为空。code 与 at 由调用方填。
[[nodiscard]] std::optional<PluginCrash> AttributePluginCrash(const void* address,
    std::span<const std::filesystem::path> roots, std::span<const PluginModuleTag> tagged = {},
    std::span<const void* const> stack = {});
// 从异常现场（context 是 EXCEPTION_POINTERS::ContextRecord）展开崩溃线程的调用栈，写返回地址到 frames，
// 第一项是异常地址。只在 x64 上展开；读到坏栈就停，返回已取到的个数。崩溃过滤器里调用，不分配内存。
[[nodiscard]] std::size_t CaptureCrashStack(const void* context, std::span<const void*> frames) noexcept;
// 地址所在模块的文件名+偏移；找不到模块时为“未知模块”。
[[nodiscard]] std::string ModuleLocation(const void* address);
// 账本里的时间：本地时间 YYYY-MM-DDTHH:MM:SS。
[[nodiscard]] std::string PluginLedgerTimestamp();

struct PluginAutoDisabled {
    std::string pluginId;
    std::string reason;  // "crash"：崩溃归到它；"errors"：同一会话连续出错
    std::string detail;  // 给作者看的原因（崩溃位置或最后一次出错）
    std::string at;
};

// 渲染后端（renderBackends）里的崩溃：不停用整个插件，下次启动视口改用 D3D11（P3p，渲染会话审定第 1 条）。
inline constexpr std::string_view kRenderBackendsContribution = "renderBackends";
struct PluginRenderFallback {
    std::string pluginId, backendId;
    std::string detail;  // 崩溃位置
    std::string at;
};

// 一次已开始、还没到主窗口就绪的启动。created 是进程创建时间（Windows FILETIME），防进程号复用。
struct PluginStartupMarker {
    std::uint32_t pid = 0;
    std::uint64_t created = 0;
    std::vector<std::string> thirdParty;  // 这次启动时启用的第三方插件；安全模式下为空
    // 其中改动编辑器底层的（危险层、替换层）。安全模式第一级下为空，unsafeOff 为 true。
    std::vector<std::string> unsafeThirdParty;
    bool unsafeOff = false;
};

// 插件状态账本 <AppData>/plugin-state/ledger.json。
struct PluginLedger {
    std::vector<PluginCrash> crashes;              // 归到插件的崩溃，旧的在前，最多 kMaxLedgerCrashes 条
    std::vector<PluginAutoDisabled> autoDisabled;  // 按插件 id 排序，每个插件一条
    std::vector<PluginRenderFallback> renderFallbacks;  // 还没处理的渲染后端崩溃；没有时不写进文件
    std::vector<PluginStartupMarker> startups;
    int earlyExits = 0;                     // 启用了第三方插件、在主窗口就绪前结束的连续启动次数
    std::vector<std::string> earlyExitPlugins;  // 最近一次这样的启动里启用的第三方插件
    // 最近一次这样的启动里开着的危险层、替换层插件（那次已在第一级安全模式下时为空）。
    std::vector<std::string> earlyExitUnsafePlugins;
};
inline constexpr std::size_t kMaxLedgerCrashes = 32;
inline constexpr std::size_t kMaxLedgerBytes = 1024 * 1024;
inline constexpr int kSafeModeEarlyExits = 2;

[[nodiscard]] Result<PluginLedger> ParsePluginLedger(std::span<const std::byte> bytes);
[[nodiscard]] std::string SerializePluginLedger(const PluginLedger& ledger);
// 文件不在时是空账本；读坏或格式不对时失败（调用方按空账本处理并写日志，不能因此拦启动）。
[[nodiscard]] Result<PluginLedger> ReadPluginLedger(const std::filesystem::path& path);
// 先写同目录临时文件再替换；目录不在时建目录。
[[nodiscard]] Status WritePluginLedger(const std::filesystem::path& path, const PluginLedger& ledger);
// 读、改、写一次；读失败时从空账本开始，不把坏账本当成拦路的理由。
[[nodiscard]] Status UpdatePluginLedger(const std::filesystem::path& path, const std::function<void(PluginLedger&)>& change);

// 追加崩溃（只留最近 kMaxLedgerCrashes 条），插件进自动停用；渲染后端里的崩溃改记 renderFallbacks，不停用插件。
void RecordPluginCrash(PluginLedger& ledger, const PluginCrash& crash);
// 启动时取走还没处理的渲染后端崩溃（账本里清掉）。
[[nodiscard]] std::vector<PluginRenderFallback> TakePluginRenderFallbacks(PluginLedger& ledger);
// 同一会话连续出错后停用：进自动停用（已有记录时保留最早的原因）。
void RecordPluginErrors(PluginLedger& ledger, std::string_view pluginId, std::string_view detail, std::string_view at);
// 作者重新启用：去掉自动停用记录。返回原来有没有。
bool ClearPluginAutoDisabled(PluginLedger& ledger, std::string_view pluginId);
[[nodiscard]] const PluginAutoDisabled* FindPluginAutoDisabled(const PluginLedger& ledger, std::string_view pluginId);
[[nodiscard]] std::vector<std::string> AutoDisabledPluginIds(const PluginLedger& ledger);

struct PluginStartupDecision {
    bool safeMode = false;              // 本次自动进安全模式（第二级：第三方一律不加载）
    // 本次自动进第一级“停用底层改动”：第三方的危险层、替换层不加载。第一级下的那次启动也在就绪前结束时，
    // 下一次直接进第二级。
    bool safeModeUnsafe = false;
    std::vector<std::string> plugins;   // 原因里列出的第三方插件
};
// 启动时（只在会显示主窗口的运行里）：旧标记的进程已经不在（alive 返回 false）就算一次提前结束——
// 那次启用了第三方插件则连续次数加一，否则清零；连续 kSafeModeEarlyExits 次并且这次也启用了第三方插件，
// 本次自动进安全模式，计数清零（安全模式这次不再算）。最后记下本次的标记（安全模式下不带第三方插件）。
// 还活着的旧标记是别的实例，原样保留。
[[nodiscard]] PluginStartupDecision BeginPluginStartup(PluginLedger& ledger, PluginStartupMarker self, bool safeModeRequested,
    const std::function<bool(std::uint32_t pid, std::uint64_t created)>& alive);
// 主窗口就绪（ready）：去掉本次标记、连续次数清零。就绪前正常退出（参数错、探针结束）：只去掉标记，不算提前结束。
void FinishPluginStartup(PluginLedger& ledger, std::uint32_t pid, std::uint64_t created, bool ready);

// 本会话里每个插件连续出错（Lua 报错、超时、超预算）的次数；成功一次清零。到 kPluginErrorStreakLimit 次时
// Failed 返回 true，插件本会话停用（宿主据此记账本，下次启动是 AutoDisabled）。不加锁，宿主自己串行调用。
inline constexpr int kPluginErrorStreakLimit = 3;
class PluginErrorStreak {
public:
    bool Failed(std::string_view pluginId);
    void Succeeded(std::string_view pluginId);
    [[nodiscard]] bool SessionDisabled(std::string_view pluginId) const;
    [[nodiscard]] std::vector<std::string> SessionDisabledIds() const;

private:
    std::map<std::string, int, std::less<>> counts_;
    std::set<std::string, std::less<>> disabled_;
};

} // namespace War3Map::Plugins
