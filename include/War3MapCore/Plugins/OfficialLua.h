#pragma once
// 官方插件包的数据通路 Lua（R5）：脚本段、测试联动、map_warvk_get 这些不经界面的调用。编辑器、CLI、独立 MCP 共用一套：
// 每个线程按插件 id 留一个无界面的受限宿主（同一套预算和看门狗、同一份包文件，加载前快照和启动登记逐个核对，
// PluginLoad.h），不登记操作、面板、菜单、Agent 工具和 hook，也不给编辑器工具、设置和通知。
// 调用出错（报错、超时、超内存）后丢掉这个宿主，下次重建。插件包没登记（没装、装坏）时返回
// PLUGIN_OFFICIAL_LUA_ABSENT，调用方按“插件不在”处理；包登记了却加载不了时返回加载的原因。不依赖 Qt。

#include "War3MapCore/Plugins/PluginLuaHost.h"
#include "War3MapCore/Plugins/PluginManifest.h"
#include "War3MapCore/Types.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace War3Map::Plugins {

// 调包里 main.lua 返回的处理函数：参数、结果都是 JSON 文本。
[[nodiscard]] Result<std::string> CallOfficialLua(std::string_view pluginId, std::string_view handler, std::string_view inputJson);

// 本线程留着的这个插件的宿主当前用的和最多用过的 Lua 内存（字节）；还没建或刚丢掉时为空。测试记录用。
struct OfficialLuaMemory {
    std::size_t used = 0, peak = 0;
};
[[nodiscard]] std::optional<OfficialLuaMemory> OfficialLuaMemoryOf(std::string_view pluginId);

// 丢掉所有线程留着的宿主（各线程下次调用时重建）：插件包重新登记之后、测试之间。
void ResetOfficialLuaHosts() noexcept;

// 测试：不读磁盘，直接用给定的清单和文件（nullopt 清掉）。所有线程共用；会丢掉已有的宿主。
struct OfficialLuaPackage {
    PluginManifest manifest;
    PluginFiles files;
};
void SetOfficialLuaPackageForTesting(std::string_view pluginId, std::optional<OfficialLuaPackage> package);

} // namespace War3Map::Plugins
