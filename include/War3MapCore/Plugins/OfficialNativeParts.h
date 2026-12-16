#pragma once
// 官方插件还留在编辑器里的原生部分（允许清单）。插件化以后，编辑器里不该再有按插件名写的逻辑；暂时搬不走的
// 每一项都登记在这里、写明什么时候删，测试核对各处登记表和这张清单一致。不依赖 Qt。
//
// 原生 Agent 工具：官方插件包在 contributes.nativeTools 里列描述文件（名字、说明、参数），处理函数还是编辑器的
// 原生代码，按（插件 id，工具名）在这张清单里查。包里声明的和清单对不上（声明了没有实现、有实现没声明）时，
// 整个包按装坏处理（InstalledPluginPackages.cpp），不只少几个工具。

#include "War3MapCore/Types.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Plugins {

enum class OfficialNativePartKind : std::uint8_t {
    AgentTool,          // 包里描述、编辑器实现的 Agent 工具
    MapSettingsLogic,   // 地图设置页的原生补充逻辑（QtModules/MapSettings/MapSettingsLogic.h）
    ScriptSectionGlue,  // 脚本段的登记粘合：成员解析、校验、交给包里 Lua 的输入（ScriptBuild/MapWarVKInit.cpp）
    LiveLink,           // 测试联动：差异策略和游戏连接（Services/WarVKLiveLink、QtApp/WarVKLiveLink*）
    WorldUi,            // 世界页的原生界面（QtModules/World）
};
struct OfficialNativePart {
    std::string_view pluginId;
    OfficialNativePartKind kind;
    std::string_view name;
    std::string_view removal;  // 删除计划
};
[[nodiscard]] std::span<const OfficialNativePart> OfficialNativeParts();
// 某个插件由编辑器实现的 Agent 工具名（按清单顺序）。
[[nodiscard]] std::vector<std::string_view> OfficialNativeToolNames(std::string_view pluginId);

// 包里一个原生 Agent 工具的描述文件（tools/<name>.json）。properties、required 不含 project_identity、
// expected_revision、binding_token，这三项由工具宿主补上。
inline constexpr std::size_t kNativeToolFileMaxBytes = 64 * 1024;
struct InstalledNativeTool {
    std::string name, description;
    std::string permission;            // query、edit 或 external
    std::string properties;            // JSON 对象文本（inputSchema 的 properties）
    std::vector<std::string> required; // 都在 properties 里
};
// 严格读：只认 name、description、permission、properties、required 五个键。
[[nodiscard]] Result<InstalledNativeTool> ParseInstalledNativeTool(std::span<const std::byte> bytes);

} // namespace War3Map::Plugins
