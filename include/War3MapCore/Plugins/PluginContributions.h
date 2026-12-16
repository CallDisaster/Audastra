#pragma once
// 插件清单 contributes 的解析结果（schema 1，接口 1.0）。只是数据：P3a 只解析、校验并在插件页列出，
// 各注册表在插件真正加载时才使用（声明式贡献与 Lua 贡献从 P3b 起生效）。

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Plugins {

// 危险层（平台设计 §8.2）：清单里先声明要挂的 hook，没声明的挂不上。
enum class PluginHookMode : std::uint8_t { Around, Before, After, Replace };
[[nodiscard]] std::string_view PluginHookModeName(PluginHookMode mode);
struct PluginHookDecl {
    std::string target;   // 服务 id，如 mapTest.prepare
    PluginHookMode mode = PluginHookMode::Around;
    std::string reason;   // 给作者看，出现在确认框和插件页
    int priority = 0;     // 同一处多个 hook：priority 大的在外层，相同时按插件 id
    // Lua 插件实现这个 hook 的处理函数（main.lua 返回表里的函数名）。官方插件的原生 hook 不写。
    std::string handler;
};

enum class PluginPermission : std::uint8_t;

// 插件自己的地图成员，路径相对 audastra\<插件 id>\。
struct OwnedMemberDecl {
    enum class Format : std::uint8_t { Opaque, Json, Ini };
    std::string id, path;
    std::size_t maxBytes = 0;
    Format format = Format::Opaque;
};
struct SettingsDecl { std::string schema; };                 // 编辑器级设置的 schema（插件目录内）
// 地图级设置：schema、存放的自有成员（插件成员目录内的相对路径）、页标题。
// legacyMember：沿用已发布地图格式的旧成员（归档内完整路径，如 audastra\warvk.ini），只给安装目录插件，
// 而且要列在清单 legacy.members 里；写了它就不用 member。
struct MapSettingsDecl { std::string schema, member, title, legacyMember; };
struct CommandDecl { std::string id, title, handler; };       // 命令面板里的 id 为 <插件 id>.<id>
struct McpToolDecl {
    std::string name, description, inputSchema, handler;  // name 以 <插件 id>_ 开头
    PluginPermission tier{};                              // 只能是 MapRead（query）或 MapEdit（edit）
};
struct SaveValidatorDecl { std::string id, handler; };
struct ScriptSectionDecl {
    std::string id, handler;
    std::vector<std::string> inputs;  // 自有成员的相对路径，或 Script::kTerrainGroundInput；至少一个自有成员
};
struct UiLibraryDecl { std::string id, path; };
struct FileDecl { std::string path; };                       // strings、skills
struct RenderBackendDecl { std::string id, dll, abi; };     // 只限安装目录；abi 目前只有 War3RenderV2
// world.lighting 提供者（平台设计 §11.3，AudastraLightingV1.h）：只限安装目录；abi 目前只有 AudastraLightingV1。
struct LightingProviderDecl { std::string id, dll, abi; };
// 资源检查的插件提醒：编辑器的资源检查碰到 condition 时，另出一条这个插件的提醒（只是数据，不跑插件代码）。
// condition 取宿主的固定词表；code 以大写的插件 id 加下划线开头；message 里的 {path} 换成资源路径。
inline constexpr std::string_view kAssetConditionGeosetOverGameLimit = "model.geosetOverGameLimit";
struct AssetCheckDecl {
    std::string condition, code, message;
    bool warning = false;  // 默认 Info
};

struct PluginContributions {
    std::vector<OwnedMemberDecl> ownedMembers;
    std::vector<SettingsDecl> settings;        // 0 或 1 项
    std::vector<MapSettingsDecl> mapSettings;  // 0 或 1 项
    std::vector<CommandDecl> commands;
    std::vector<McpToolDecl> mcpTools;
    std::vector<SaveValidatorDecl> saveValidators;
    std::vector<ScriptSectionDecl> scriptSections;
    std::vector<UiLibraryDecl> uiLibraries;
    std::vector<FileDecl> strings, skills;
    std::vector<RenderBackendDecl> renderBackends;
    std::vector<AssetCheckDecl> assetChecks;
    // 官方插件包的原生 Agent 工具：每项是包里一个描述文件（OfficialNativeParts.h 的 InstalledNativeTool），只限安装目录。
    std::vector<FileDecl> nativeTools;
    std::vector<LightingProviderDecl> lightingProviders;

    [[nodiscard]] bool Empty() const noexcept;
    // 需要 Lua 处理函数的贡献：命令、MCP 工具、保存检查、脚本段。
    [[nodiscard]] bool NeedsLua() const noexcept;
    // 清单里出现过的贡献键（按清单 schema 的固定顺序），插件页与项目目录插件的限制检查用。
    [[nodiscard]] std::vector<std::string> Keys() const;
};

} // namespace War3Map::Plugins
