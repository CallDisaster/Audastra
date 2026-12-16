#pragma once
// 第三方 Lua 插件加载前的最后一道核对（P3b a–c）：从磁盘读一次插件目录快照，指纹要和目录扫描时、用户确认时的一致；
// 清单从快照里的 plugin.json 重新解析，id、权限、来源限制再核一遍。核对通过后只交出快照里的字节，加载不再读磁盘。

#include "War3MapCore/Plugins/PluginCatalog.h"
#include "War3MapCore/Plugins/PluginConsent.h"
#include "War3MapCore/Plugins/PluginLuaHost.h"
#include "War3MapCore/PluginEntries.h"
#include "War3MapCore/Types.h"

namespace War3Map::Plugins {

struct PreparedPlugin {
    PluginManifest manifest;
    PluginFiles files;
    std::string fingerprint;
};

// record 是目录扫描的结果（IsLoadableLuaPlugin 为真），grant 是用户确认时的授权（官方插件包不用，传空）。
// 官方插件包另核对快照里的文件和启动时登记的一致（PLUGIN_LOAD_CHANGED）：多文件、少文件、SHA-256 对不上（有安装清单时）。
// 失败原因：PLUGIN_LOAD_STATE、PLUGIN_LOAD_SNAPSHOT（读不了或超上限）、PLUGIN_LOAD_CHANGED（确认之后目录变了）、
// PLUGIN_LOAD_MANIFEST（快照里的清单读不出或和扫描时不同）、PLUGIN_LOAD_GRANT（授权对不上）。
[[nodiscard]] Result<PreparedPlugin> PreparePluginLoad(const PluginRecord& record, const PluginGrant* grant,
    const PluginFolderLimits& limits = {});

// 官方插件包的 Lua 文件：读一次包目录快照，和启动时登记的文件逐个核对（PLUGIN_LOAD_CHANGED），清单要有 Lua 入口。
// 插件运行时（界面入口）和数据通路的无界面宿主（OfficialLua.h）都走这里。
[[nodiscard]] Result<PreparedPlugin> PrepareInstalledPluginLua(const InstalledPluginPackage& package, const PluginFolderLimits& limits = {});

// 记录是不是要在这次启动加载的 Lua 插件：用户目录里已确认的第三方插件；或者声明了 Lua 入口的官方插件包
// （R5，不用确认，文件和启动时登记的安装清单逐个核对）。
[[nodiscard]] bool IsLoadableLuaPlugin(const PluginRecord& record) noexcept;
// 只跑数据通路：官方插件包的入口没开（作者关了、安全模式、崩溃后挂起）时照样加载 Lua，脚本段和状态区照常，
// 但不登记操作、面板、菜单、Agent 工具和 hook（P1b：停用只关入口，数据通路照常）。
[[nodiscard]] bool PluginLuaDataOnly(const PluginRecord& record) noexcept;

} // namespace War3Map::Plugins
