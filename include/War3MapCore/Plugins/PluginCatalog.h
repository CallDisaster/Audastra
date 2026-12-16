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
    // 安全模式第一级“停用底层改动”（平台设计 §8.4）：第三方的危险层、替换层插件不加载，标准层照常。
    bool safeModeUnsafe = false;
    // 作者在插件页对“没测过这一版编辑器”的危险层插件点过“仍然尝试”的 id（plugins/tryUntested，只由内核写）。
    std::vector<std::string> tryUntested;
    std::vector<std::string> enabled;         // 用户启用的安装目录、用户目录插件 id（plugins/enabled）
    std::vector<std::string> projectEnabled;  // 当前项目里启用的项目目录插件 id（plugins/project/<项目>/enabled）
    std::vector<PluginGrant> grants;          // 用户目录、项目目录插件的确认记录（plugins/grants/<id>）
    std::vector<std::string> autoDisabled;    // 出错后自动停用的插件 id
    PluginFolderLimits folderLimits;
    std::size_t maxPlugins = 256;
};

// 危险层：清单有 unsafe 块。替换层：provides 不为空。两者都在安全模式第一级停用。
[[nodiscard]] bool UsesUnsafeLayer(const PluginManifest& manifest) noexcept;
[[nodiscard]] bool ChangesEditorInternals(const PluginManifest& manifest) noexcept;
// 危险层插件声明测过的编辑器版本里有没有当前版本（只比主.次.修订）。
[[nodiscard]] bool TestedOnEditor(const PluginManifest& manifest, const PluginVersion& editorVersion);
inline constexpr std::string_view kTryUntestedPluginsSettingsKey = "plugins/tryUntested";

[[nodiscard]] std::string_view PluginLocationName(PluginLocation location);
[[nodiscard]] std::string_view PluginStateName(PluginState state);

// 编辑器自带的插件：只有 core。官方插件包（warvk）由启动时的登记得到（InstalledPluginPackages.h）。
[[nodiscard]] std::vector<PluginRecord> BuiltinPluginRecords(const PluginVersion& editorVersion);
// 编辑器发布方的插件：core，或安装目录里的官方插件包。不用确认，入口用 plugins/disabled 开关，安全模式只关入口。
[[nodiscard]] bool IsFirstPartyRecord(const PluginRecord& record) noexcept;
// 内置插件在前，外部插件按目录优先级和目录名排序；结果与目录枚举顺序无关。
[[nodiscard]] std::vector<PluginRecord> ScanPluginCatalog(const PluginCatalogOptions& options);

// 插件来源允许的内容：项目目录只许纯声明的 ownedMembers、mapSettings、settings、strings；用户目录只许 Lua、
// 地图权限（map.*），不许渲染后端；外部程序（runtimes.process）本版本都不支持。不允许时返回原因。
[[nodiscard]] std::vector<Diagnostic> CheckPluginLocation(const PluginManifest& manifest, PluginLocation location);

// 外部插件的启用列表在 plugins/enabled，作者关掉入口的内置插件在 plugins/disabled（重启后生效，见 PluginEntries.h）。
// 插件自己的编辑器级设置在 plugins/settings/<id>/ 下，键只能经 PluginSettingsKey（PluginConsent.h）拼。
inline constexpr std::string_view kEnabledPluginsSettingsKey = "plugins/enabled";
inline constexpr std::string_view kDisabledPluginsSettingsKey = "plugins/disabled";

} // namespace War3Map::Plugins
