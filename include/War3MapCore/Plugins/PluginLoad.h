#pragma once
// 第三方 Lua 插件加载前的最后一道核对（P3b a–c）：从磁盘读一次插件目录快照，指纹要和目录扫描时、用户确认时的一致；
// 清单从快照里的 plugin.json 重新解析，id、权限、来源限制再核一遍。核对通过后只交出快照里的字节，加载不再读磁盘。

#include "War3MapCore/Plugins/PluginCatalog.h"
#include "War3MapCore/Plugins/PluginConsent.h"
#include "War3MapCore/Plugins/PluginLuaHost.h"
#include "War3MapCore/Types.h"

namespace War3Map::Plugins {

struct PreparedPlugin {
    PluginManifest manifest;
    PluginFiles files;
    std::string fingerprint;
};

// record 是目录扫描的结果（状态须为 NotLoaded、来源为用户目录、清单声明了 Lua 入口），grant 是用户确认时的授权。
// 失败原因：PLUGIN_LOAD_STATE、PLUGIN_LOAD_SNAPSHOT（读不了或超上限）、PLUGIN_LOAD_CHANGED（确认之后目录变了）、
// PLUGIN_LOAD_MANIFEST（快照里的清单读不出或和扫描时不同）、PLUGIN_LOAD_GRANT（授权对不上）。
[[nodiscard]] Result<PreparedPlugin> PreparePluginLoad(const PluginRecord& record, const PluginGrant* grant,
    const PluginFolderLimits& limits = {});

// 记录是不是要在这次启动加载的第三方 Lua 插件（用户目录、已确认、声明了 Lua 入口）。
[[nodiscard]] bool IsLoadableLuaPlugin(const PluginRecord& record) noexcept;

} // namespace War3Map::Plugins
