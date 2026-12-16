#pragma once
// 编辑器插件清单（plugin.json）：解析、校验、插件 id 与接口版本匹配。只读数据，不加载任何插件代码。

#include "War3MapCore/PluginEntries.h"
#include "War3MapCore/Plugins/PluginContributions.h"
#include "War3MapCore/Types.h"

#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace War3Map::Plugins {

inline constexpr std::uint32_t kManifestSchema = 1;
inline constexpr std::size_t kManifestMaxBytes = 256 * 1024;
inline constexpr std::string_view kManifestFileName = "plugin.json";
// kCorePluginId、kWarVKPluginId 见 PluginEntries.h（Core 的入口开关也要用）。

struct PluginVersion {
    std::uint32_t major = 0, minor = 0, patch = 0;
    auto operator<=>(const PluginVersion&) const = default;
};
// 接受 "1"、"1.2"、"1.2.3"；缺省部分为 0。
[[nodiscard]] std::optional<PluginVersion> ParsePluginVersion(std::string_view text);
[[nodiscard]] std::string FormatPluginVersion(const PluginVersion& version);
// 编辑器构建版本号开头的 主.次.修订 部分（预览版带后缀，如 0.5.15-pre）；认不出时为 0.0.0。
[[nodiscard]] PluginVersion EditorPluginVersion(std::string_view buildVersion);

// 编辑器提供的插件接口版本。小版本只加不删，大版本不兼容。
inline constexpr PluginVersion kPluginApiVersion{1, 0, 0};

// 版本范围：空格分隔的比较式全部满足才算匹配。比较式为 >= > <= < = 加版本，
// 或 ^版本（主版本相同且不低于该版本）；单写版本等同于 =。
struct VersionComparator {
    enum class Op : std::uint8_t { Eq, Ge, Gt, Le, Lt, Caret };
    Op op = Op::Eq;
    PluginVersion version;
};
struct VersionRange {
    std::vector<VersionComparator> all;
    std::string text;
};
[[nodiscard]] std::optional<VersionRange> ParseVersionRange(std::string_view text);
[[nodiscard]] bool Satisfies(const VersionRange& range, const PluginVersion& version);

// 插件 id 只用小写字母和数字：[a-z][a-z0-9]{1,31}。它同时是设置键、地图成员目录、命令、MCP 工具名
// 与环境变量的前缀，所以不能有连字符或下划线，也不能与编辑器已用的前缀重名。
[[nodiscard]] bool IsReservedPluginId(std::string_view id);
[[nodiscard]] Status ValidatePluginId(std::string_view id);

enum class PluginPermission : std::uint8_t { MapRead, MapEdit, MapSave, Process, Network, Native, GameEnv };
[[nodiscard]] std::optional<PluginPermission> ParsePluginPermission(std::string_view name);
[[nodiscard]] std::string_view PluginPermissionName(PluginPermission permission);

struct PluginRuntimeDecl {
    enum class Kind : std::uint8_t { Native, Lua, Process };
    Kind kind = Kind::Native;
    std::string entry;      // 相对插件根的 dll / lua / exe 路径
    std::string protocol;   // process：jsonrpc 或 mcp
    std::uint32_t abi = 0;  // native：宿主函数表的 ABI 版本
};

struct PluginDependency {
    std::string id;
    VersionRange api;
};

// 只有官方插件可用：沿用已发布的成员路径、MCP 工具名和设置键，不受 id 命名空间约束。
struct PluginLegacyNames {
    std::vector<std::string> members, mcpToolNames;
    // 旧的编辑器设置键 → 插件设置里的新键（plugins/settings/<id>/<新键>）：启动时把旧值迁移一次，之后只读新键。
    std::vector<std::pair<std::string, std::string>> settingsKeys;
    [[nodiscard]] bool Empty() const noexcept { return members.empty() && mcpToolNames.empty() && settingsKeys.empty(); }
};

// 危险层（平台设计 §8.2）：清单里先声明要挂的 hook，没声明的挂不上。
enum class PluginHookMode : std::uint8_t { Around, Before, After, Replace };
[[nodiscard]] std::string_view PluginHookModeName(PluginHookMode mode);
struct PluginHookDecl {
    std::string target;   // 服务 id，如 mapTest.prepare
    PluginHookMode mode = PluginHookMode::Around;
    std::string reason;   // 给作者看，出现在确认框和插件页
    int priority = 0;     // 同一处多个 hook：priority 大的在外层，相同时按插件 id
};
struct PluginUnsafeDecl {
    std::vector<PluginHookDecl> hooks;
    std::vector<PluginVersion> testedEditors;  // 作者测过的编辑器版本；当前版本不在里面时默认不启用
    std::vector<std::string> compatibleWith, conflictsWith;
};

struct PluginManifest {
    std::uint32_t schema = 0;
    std::string id, name, publisher, description;
    PluginVersion version;
    VersionRange api;
    std::optional<VersionRange> editor;
    std::vector<PluginDependency> dependencies;
    std::vector<PluginRuntimeDecl> runtimes;
    std::vector<PluginPermission> permissions;
    PluginLegacyNames legacy;
    // 替换层（§4.3）：要实现的服务 id；危险层（§8.2）：hook 声明。没有 unsafe 块时为空。
    std::vector<std::string> provides;
    std::optional<PluginUnsafeDecl> unsafe;
    // 解析、校验过的贡献点（接口 1.0 的键）；各注册表在插件加载时使用。
    PluginContributions contributes;
    std::string l10n, help;
};

// 解析并校验清单。不认识的顶层字段、类型不对、越界的路径（绝对路径或含 ..）都报错，
// 拼错的字段不会被静默忽略。不检查 legacy 是否允许，由目录扫描按插件来源决定。
[[nodiscard]] Result<PluginManifest> ParsePluginManifest(std::span<const std::byte> bytes);

} // namespace War3Map::Plugins
