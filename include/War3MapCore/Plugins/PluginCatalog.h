#pragma once
// 插件目录扫描：列出内置插件和插件目录里找到的插件，给出状态与原因。只读清单，不加载任何插件代码。

#include "War3MapCore/Plugins/PluginConsent.h"
#include "War3MapCore/Plugins/PluginManifest.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace War3Map::Plugins {

// 来源决定信任级别：随编辑器发布的插件可以声明 legacy、原生代码和渲染后端；用户目录里的只能用 Lua 和地图权限，
// 并且要用户确认；项目目录（<地图项目>\.audastra\plugins）里的只能是纯声明（渲染会话审定 A）。
enum class PluginLocation : std::uint8_t { Builtin, Installed, User, Project };

enum class PluginState : std::uint8_t {
    Active,        // 已启用（内置插件）
    NotLoaded,     // 已启用（第三方插件已确认），但本版本只检查、不加载外部插件的贡献
    Disabled,      // 用户未启用
    NeedsConsent,  // 用户启用过，但还没确认或确认之后插件变了（指纹、权限、目录）
    SafeMode,      // 安全模式下只加载内置插件
    AutoDisabled,  // 出错（崩溃、连续报错）后自动停用，等用户在插件页重新启用
    Incompatible,  // 接口或编辑器版本不匹配
    Invalid,       // 清单无效
    Duplicate,     // 与内置插件或先找到的插件同名
};

struct PluginRecord {
    std::string id, name, version, publisher;
    PluginLocation location = PluginLocation::Builtin;
    PluginState state = PluginState::Active;
    std::filesystem::path root;  // 内置插件为空
    std::string fingerprint;     // 用户目录、项目目录插件的目录指纹（PluginConsent.h）；其他来源为空
    std::optional<PluginManifest> manifest;
    std::vector<Diagnostic> diagnostics;  // 无效、不兼容、重名的原因
};

struct PluginCatalogOptions {
    // 按优先级排列：先找到的同名插件生效。
    std::vector<std::pair<PluginLocation, std::filesystem::path>> roots;
    PluginVersion editorVersion;
    bool safeMode = false;
    std::vector<std::string> enabled;         // 用户启用的安装目录、用户目录插件 id（plugins/enabled）
    std::vector<std::string> projectEnabled;  // 当前项目里启用的项目目录插件 id（plugins/project/<项目>/enabled）
    std::vector<PluginGrant> grants;          // 用户目录、项目目录插件的确认记录（plugins/grants/<id>）
    std::vector<std::string> autoDisabled;    // 出错后自动停用的插件 id
    PluginFolderLimits folderLimits;
    std::size_t maxPlugins = 256;
};

[[nodiscard]] std::string_view PluginLocationName(PluginLocation location);
[[nodiscard]] std::string_view PluginStateName(PluginState state);

// 编辑器自带的插件（core 与迁出前的 warvk）。
[[nodiscard]] std::vector<PluginRecord> BuiltinPluginRecords(const PluginVersion& editorVersion);
// 内置插件在前，外部插件按目录优先级和目录名排序；结果与目录枚举顺序无关。
[[nodiscard]] std::vector<PluginRecord> ScanPluginCatalog(const PluginCatalogOptions& options);

// 插件来源允许的内容：项目目录只许纯声明的 ownedMembers、mapSettings、settings、strings；用户目录只许 Lua、
// 地图权限（map.*），不许渲染后端；外部程序（runtimes.process）本版本都不支持。不允许时返回原因。
[[nodiscard]] std::vector<Diagnostic> CheckPluginLocation(const PluginManifest& manifest, PluginLocation location);

// 插件的编辑器级设置都放在 plugins/<id>/ 下；外部插件的启用列表在 plugins/enabled，
// 作者关掉入口的内置插件在 plugins/disabled（重启后生效，见 PluginEntries.h）。
inline constexpr std::string_view kEnabledPluginsSettingsKey = "plugins/enabled";
inline constexpr std::string_view kDisabledPluginsSettingsKey = "plugins/disabled";
[[nodiscard]] std::string PluginSettingsKey(std::string_view pluginId, std::string_view key);

} // namespace War3Map::Plugins
