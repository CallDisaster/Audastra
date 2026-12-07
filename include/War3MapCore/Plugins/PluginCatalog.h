#pragma once
// 插件目录扫描：列出内置插件和插件目录里找到的插件，给出状态与原因。只读清单，不加载任何插件代码。

#include "War3MapCore/Plugins/PluginManifest.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace War3Map::Plugins {

// 来源决定信任级别：随编辑器发布的插件可以声明 legacy，用户目录里的不行。
enum class PluginLocation : std::uint8_t { Builtin, Installed, User };

enum class PluginState : std::uint8_t {
    Active,        // 已启用（内置插件）
    NotLoaded,     // 清单有效，但本版本只列出外部插件、不加载
    Disabled,      // 用户未启用
    SafeMode,      // 安全模式下只加载内置插件
    Incompatible,  // 接口或编辑器版本不匹配
    Invalid,       // 清单无效
    Duplicate,     // 与内置插件或先找到的插件同名
};

struct PluginRecord {
    std::string id, name, version, publisher;
    PluginLocation location = PluginLocation::Builtin;
    PluginState state = PluginState::Active;
    std::filesystem::path root;  // 内置插件为空
    std::optional<PluginManifest> manifest;
    std::vector<Diagnostic> diagnostics;  // 无效、不兼容、重名的原因
};

struct PluginCatalogOptions {
    // 按优先级排列：先找到的同名插件生效。
    std::vector<std::pair<PluginLocation, std::filesystem::path>> roots;
    PluginVersion editorVersion;
    bool safeMode = false;
    std::vector<std::string> enabled;  // 用户启用的外部插件 id
    std::size_t maxPlugins = 256;
};

[[nodiscard]] std::string_view PluginLocationName(PluginLocation location);
[[nodiscard]] std::string_view PluginStateName(PluginState state);

// 编辑器自带的插件（core 与迁出前的 warvk）。
[[nodiscard]] std::vector<PluginRecord> BuiltinPluginRecords(const PluginVersion& editorVersion);
// 内置插件在前，外部插件按目录优先级和目录名排序；结果与目录枚举顺序无关。
[[nodiscard]] std::vector<PluginRecord> ScanPluginCatalog(const PluginCatalogOptions& options);

// 插件的编辑器级设置都放在 plugins/<id>/ 下；外部插件的启用列表在 plugins/enabled，
// 作者关掉入口的内置插件在 plugins/disabled（重启后生效，见 PluginEntries.h）。
inline constexpr std::string_view kEnabledPluginsSettingsKey = "plugins/enabled";
inline constexpr std::string_view kDisabledPluginsSettingsKey = "plugins/disabled";
[[nodiscard]] std::string PluginSettingsKey(std::string_view pluginId, std::string_view key);

} // namespace War3Map::Plugins
