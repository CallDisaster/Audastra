#pragma once
// 插件的受限 Lua 宿主：每个插件一个 Lua 状态，在界面线程上用。入口是清单 runtimes 里 lua 的 entry（通常 lua/main.lua）。
// 代码只从加载时交进来的文件读：第三方插件是用户确认时的目录快照，官方插件包是核对过安装清单的文件；不碰磁盘，
// require 只认入口所在目录下的 .lua。插件用到的编辑器功能都经 PluginLuaServices 回调（界面层或测试提供），这里不依赖 Qt。
// 预算：每次调用有指令数和墙钟上限，整个状态有内存上限；模式匹配在 C 里也计步，元表不能带 __gc（LuaSandbox.h）。
//
// 插件在 main.lua 里经全局表 audastra 登记操作（operators）、面板（panels）和事件订阅（events），只能在加载时登记；
// main.lua 返回的表放清单里声明的处理函数（commands、mcpTools 的 handler）。值在宿主和插件之间一律用 JSON 文本交换：
// Lua 表转 JSON 时键排序，1..n 连续的整数键是数组，空表是对象；JSON 的 null 在 Lua 里是 audastra.null。

#include "War3MapCore/Plugins/PluginManifest.h"
#include "War3MapCore/Plugins/PluginState.h"
#include "War3MapCore/Types.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Plugins {

struct PluginLuaLimits {
    std::size_t memoryBytes = 64ull * 1024 * 1024;     // 每个状态
    std::uint64_t loadInstructions = 100'000'000;      // 跑 main.lua（含 require）
    std::chrono::milliseconds loadTimeout{5000};
    std::uint64_t callInstructions = 20'000'000;       // 每次调用（操作、画面板、处理函数、一次事件分发）
    std::chrono::milliseconds callTimeout{2000};
    std::size_t valueBytes = 4ull * 1024 * 1024;       // 一次交换的 JSON 文本
    std::size_t logBytesPerCall = 64 * 1024;           // 每次调用写进插件日志的字节
    std::size_t retainedFileBytes = 16ull * 1024 * 1024; // 加载后留给 require 和 audastra.plugin.read 的文本文件
};

enum class PluginLogLevel : std::uint8_t { Info, Warning, Error };
[[nodiscard]] std::string_view PluginLogLevelName(PluginLogLevel level);

// 插件调编辑器的入口。都在调用 PluginLuaHost 的线程上同步执行。没给的回调，插件调到时得到“本环境不提供”。
struct PluginLuaServices {
    // 编辑器工具（与内置助手、MCP 同一个执行器）。宿主已经按插件权限筛过；参数和结果都是 JSON 对象文本。
    std::function<Result<std::string>(std::string_view tool, std::string_view argumentsJson)> callTool;
    std::function<void(PluginLogLevel level, std::string_view text)> log;
    std::function<void(PluginLogLevel level, std::string_view title, std::string_view text)> notify;
    // 插件自己的设置：键已经由 PluginSettingsKey 拼成 plugins/settings/<id>/… 的完整键；值是 JSON 文本，没有时为空。
    std::function<std::optional<std::string>(std::string_view fullKey)> settingGet;
    std::function<Status(std::string_view fullKey, std::string_view valueJson)> settingSet;
    // 当前选择，JSON 对象文本。
    std::function<std::string()> selection;
    // 插件自己的地图设置（清单 contributes.mapSettings）：值是规范 JSON 对象文本。没声明 mapSettings 时不给。
    // 写入由宿主核对权限（map.edit）和场合（只在操作和插件 Agent 工具里），一次一条地图设置撤销。
    std::function<Result<std::string>()> mapSettingsGet;
    std::function<Status(std::string_view valueJson)> mapSettingsSet;
    // 待保存的地图成员的字节（没有这个成员时为空）。只有保存检查给，其他场合插件调到时直接报错。
    std::function<Result<std::optional<std::string>>(std::string_view member)> saveRead;
    // 换掉这个插件画在世界页里的全部标记；参数是标记列表的 JSON（见 WorldMarkers.h）。
    std::function<Status(std::string_view markersJson)> worldMarkersSet;
    // audastra.state 用的表；不给时是编辑器里这个插件的那张（PluginState.h）。
    std::shared_ptr<PluginStateTable> state;
};

// 操作出现在哪：菜单、右键菜单或按钮条的插槽 id（SlotRegistry），分组和组内顺序。宿主再核对插槽存在、对第三方开放。
struct PluginPlacement {
    std::string slot, group;
    int order = 0;
};

// 先在世界页点选、再执行的操作（操作的 pick）：执行时编辑器切到世界页等作者点，点到的东西放进 ctx.pick。
struct PluginPick {
    std::vector<std::string> kinds;  // point、units、doodads、regions、cameras
    std::string hint;                // 提示里的“在地图中选择……”；空的用种类的名字
    bool keep = false;               // 执行成功后继续等下一次点选，直到按 Esc 或换工具
};

struct PluginOperator {
    std::string id;  // 插件内 id；命令面板里是 <插件 id>.<id>
    std::string title, description, shortcut;
    std::vector<PluginPlacement> placements;
    bool hasPoll = false;
    std::optional<PluginPick> pick;
    // 清单 contributes.commands 声明的命令：执行时调 main.lua 返回表里的这个函数；用 operators.register 登记的为空。
    std::string handler;
};

// 清单 mcpTools 的一项，参数 schema 已从插件目录读出并核对过是 JSON 对象。
struct PluginAgentTool {
    std::string name, description, handler;
    std::string inputSchema;  // JSON 对象的文本
    bool edit = false;        // 清单 permission 为 edit
};

struct PluginPanel {
    std::string id, title;
    std::string host = "shell";  // shell、world、triggers、objects
    std::string side = "right";  // left、right、bottom
    // 这些事件发生后重画；执行完本插件的操作、改了本插件的设置也重画。
    std::vector<std::string> redrawOn;
};

using PluginFiles = std::map<std::string, std::vector<std::byte>, std::less<>>;

struct PluginLuaLoad {
    PluginManifest manifest;
    PluginFiles files;  // 相对插件根，“/”分隔
    PluginLuaLimits limits;
    PluginLuaServices services;
};

class PluginLuaHost {
public:
    PluginLuaHost(const PluginLuaHost&) = delete;
    PluginLuaHost& operator=(const PluginLuaHost&) = delete;
    ~PluginLuaHost();

    // 建状态、跑入口。失败时给出原因（PLUGIN_LUA_*），不留半个状态。
    [[nodiscard]] static Result<std::unique_ptr<PluginLuaHost>> Load(PluginLuaLoad load);

    [[nodiscard]] const std::string& Id() const noexcept;
    [[nodiscard]] const PluginManifest& Manifest() const noexcept;
    [[nodiscard]] std::span<const PluginOperator> Operators() const noexcept;
    [[nodiscard]] std::span<const PluginPanel> Panels() const noexcept;
    [[nodiscard]] std::span<const PluginAgentTool> AgentTools() const noexcept;
    // 订阅了的事件 id，排序去重。
    [[nodiscard]] std::span<const std::string> Events() const noexcept;
    [[nodiscard]] bool HasHandler(std::string_view name) const;

    // 没有 poll 的操作总是可用；poll 出错按不可用算，错误写进插件日志并在结果里给出。
    [[nodiscard]] Result<bool> PollOperator(std::string_view id, std::string_view contextJson);
    // 结果是 execute 返回值的 JSON 文本（没有返回值是 null）。
    [[nodiscard]] Result<std::string> ExecuteOperator(std::string_view id, std::string_view contextJson);
    // 结果是面板布局的 JSON 文本（根节点 {kind:"column", items:[…]}，控件词表见 SDK 文档）。
    [[nodiscard]] Result<std::string> DrawPanel(std::string_view id, std::string_view contextJson);
    [[nodiscard]] Result<std::string> CallHandler(std::string_view name, std::string_view argumentsJson);
    // 按订阅先后逐个调用，一个出错不影响别的；返回出错的诊断。插件正在执行（比如它调的工具又发出事件）时先排队，
    // 外层调用结束后再送，一次最多送 64 个。
    std::vector<Diagnostic> DispatchEvent(std::string_view event, std::string_view payloadJson);

    [[nodiscard]] bool Busy() const noexcept;
    [[nodiscard]] std::size_t MemoryUsed() const noexcept;
    [[nodiscard]] std::size_t MemoryPeak() const noexcept;
    [[nodiscard]] std::size_t RetainedFileBytes() const noexcept;
    // 清单 contributes.settings 的设置页布局（PluginSettingsSchema::layoutJson）；没有设置描述时为空。
    [[nodiscard]] std::string_view SettingsLayout() const noexcept;
    // 设置描述里某个键的默认值（JSON 文本）；没写设置描述或没有这个键时为空。
    [[nodiscard]] const std::string* SettingDefault(std::string_view key) const noexcept;

    struct State;  // 内部状态，只在 PluginLuaHost.cpp 里定义

private:
    explicit PluginLuaHost(std::unique_ptr<State> state);
    std::unique_ptr<State> state_;
};

} // namespace War3Map::Plugins
