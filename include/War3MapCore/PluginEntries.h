#pragma once
// 插件三态：不存在（构建没带或插件包没装）、停用（带了，作者关掉入口）、启用。
// 入口（界面、Agent 工具和命令）只在启用时显示，看 PluginEntriesShown；
// 数据通路（脚本段、脚本段缓存的写入与插回）只看插件在不在，看 PluginPresent——停用的插件照常读取、保存、写出，
// 地图不会因为关掉插件丢掉插件的内容；插件不存在时才改用脚本段缓存。
// Core 里的查询，界面、MCP、脚本生成和渲染提示共用；不依赖 Qt。

#include "War3MapCore/Types.h"
#include "War3MapCore/Plugins/OfficialNativeParts.h"
#include "War3MapCore/Plugins/PluginContributions.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace War3Map::Plugins {

// 编辑器自身登记的内置贡献都归在 core 名下；warvk 是第一个官方插件，随编辑器以插件包装在 <安装根>/plugins/warvk。
inline constexpr std::string_view kCorePluginId = "core";
inline constexpr std::string_view kWarVKPluginId = "warvk";
// WarVK 的编辑器设置：插件设置 plugins/settings/warvk/<键> 里的键（清单 legacy.settingsKeys 写了各自的旧键）。
namespace WarVKSettings {
inline constexpr std::string_view kLiveLink = "liveLink";
inline constexpr std::string_view kLighting = "lighting";
inline constexpr std::string_view kSunShadows = "sunShadows";
inline constexpr std::string_view kShadowResolution = "shadowResolution";
} // namespace WarVKSettings
// 官方插件名单：编辑器发布方出的插件，以插件包装在安装目录，启动时登记。0.6.0 起正式版也带；自己编译的可能不带。
inline constexpr std::string_view kOfficialPluginIds[]{kWarVKPluginId};

// 启动时登记的已安装官方插件包（P3p）。由 Plugins::RegisterInstalledPluginPackages（Plugins/InstalledPluginPackages.h）
// 在编辑器、war3-map-mcp、war3-map-cli 建任何工具之前登记一次；之后只读，运行中不切换。
struct InstalledPluginFile {
    std::filesystem::path path;  // 完整路径
    std::string sha256;          // 安装清单里记的 SHA-256；开发构建（没有安装清单）为空，直接信任
    std::uint64_t bytes = 0;
};
struct InstalledRenderBackend {
    std::string id;  // 如 vulkan
    InstalledPluginFile dll;
};
// 包登记的 world.lighting 提供者 DLL（清单 contributes.lightingProviders，AudastraLightingV1.h）。
struct InstalledLightingProvider {
    std::string id;
    InstalledPluginFile dll;
};
// 包声明的地图设置：页标题、存放的成员（归档内路径）、描述文件的字节（扫描时已按 PluginMapSettings.h 校验）。
struct InstalledMapSettings {
    std::string title, member;
    std::shared_ptr<const std::vector<std::byte>> schema;
};
struct InstalledPluginPackage {
    std::string id, version;
    std::filesystem::path root;  // <安装根>/plugins/<id>
    std::vector<InstalledRenderBackend> renderBackends;
    std::vector<std::filesystem::path> skills;  // 包里 Skill 文件的完整路径
    std::optional<InstalledMapSettings> mapSettings;
    // 清单 legacy.settingsKeys：旧编辑器设置键 → 插件设置新键，启动时迁移一次（QtCommon/PluginEditorSettings.h）。
    std::vector<std::pair<std::string, std::string>> legacySettings;
    std::vector<AssetCheckDecl> assetChecks;  // 清单 contributes.assetChecks
    std::vector<PluginHookDecl> hooks;        // 清单 unsafe.hooks：编辑器按它登记官方插件的 hook，插件页照它列“底层改动”
    std::vector<InstalledNativeTool> nativeTools;  // 清单 contributes.nativeTools（扫描时已和 OfficialNativeToolNames 对上）
    // 包里每个文件：相对路径（“/”分隔、小写）→ 安装清单里的 SHA-256（开发构建没有安装清单，为空）。
    // 加载包里的 Lua 时拿快照逐个核对（PluginLoad.cpp）。
    std::vector<std::pair<std::string, std::string>> files;
    std::vector<InstalledLightingProvider> lightingProviders;
};
// 核对没过的包，按不在处理。visible：安装清单列了这个包却对不上（装坏了），启动时要让作者看见；
// 安装清单没列（例如拷进正式版的）只在插件页写原因。
struct InstalledPluginProblem {
    std::string id;
    std::filesystem::path root;
    std::vector<Diagnostic> diagnostics;
    bool visible = false;
};
struct InstalledPluginPackages {
    std::vector<InstalledPluginPackage> packages;
    std::vector<InstalledPluginProblem> problems;
};
// 产品代码在启动时登记一次；再调返回 false、不改。
bool CommitInstalledPluginPackages(InstalledPluginPackages registered);
[[nodiscard]] std::optional<InstalledPluginPackage> FindInstalledPluginPackage(std::string_view pluginId);
[[nodiscard]] InstalledPluginPackages RegisteredInstalledPluginPackages();
// 只给测试用：直接设登记结果，可重复设。须在建任何工具宿主之前设好（tests/PluginPackageFixture.h 有 RAII 包装）。
void SetInstalledPluginPackagesForTesting(InstalledPluginPackages registered);

// 作者关掉入口的内置插件（设置 plugins/disabled 与启动参数 --disable-plugin）。
// 启动时、建任何界面和工具之前设一次；core 关不掉，传了也忽略。重复项合并，与顺序无关。
void SetDisabledPluginEntries(std::vector<std::string> pluginIds);
[[nodiscard]] std::vector<std::string> DisabledPluginEntries();
[[nodiscard]] bool PluginEntriesDisabledByUser(std::string_view pluginId);
// 本次运行因安全模式或崩溃后自动停用而关掉入口的内置插件：不写设置，下次启动按插件状态账本重新判断。
// 与 SetDisabledPluginEntries 一起在启动时设一次；core 关不掉。数据通路照常（PluginPresent 不变）。
void SetSuspendedPluginEntries(std::vector<std::string> pluginIds);
[[nodiscard]] bool PluginEntriesSuspended(std::string_view pluginId);
// 插件目录扫描找到的插件 id（不论启用、确认与否，不含重名和清单无效的）。启动和每次重新扫描后设一次；
// 只用于提示“去插件页启用”还是“先装上”（PluginAbsentAdvice 的 installed），不影响数据通路。
void SetScannedPlugins(std::vector<std::string> pluginIds);
[[nodiscard]] bool PluginScanned(std::string_view pluginId);
// 这个插件在不在本次运行里：core 总在；官方插件看启动时有没有登记到核对通过的插件包；第三方插件本版本不加载。
[[nodiscard]] bool PluginEntriesBuilt(std::string_view pluginId) noexcept;
// 本构建带入口，作者没关，本次运行也没挂起。
[[nodiscard]] bool PluginEntriesShown(std::string_view pluginId);

enum class PluginPresence : std::uint8_t {
    Absent,    // 插件包没装，或装坏了（核对没过）
    Disabled,  // 带了，作者关掉了入口；数据通路照常
    Enabled,
};
[[nodiscard]] PluginPresence PluginPresenceOf(std::string_view pluginId);
// 插件在不在（停用也算在）：数据通路只看它。官方插件包按登记；第三方插件按运行时登记的名单（加载成功的才算）。
[[nodiscard]] bool PluginPresent(std::string_view pluginId) noexcept;
// 第三方插件加载完成后由插件运行时登记一次（替换上一次的名单）；它们自己的地图成员这才可以改。
void SetLoadedThirdPartyPlugins(std::vector<std::string> pluginIds);

// 资源检查的插件提醒（清单 contributes.assetChecks）：官方插件包装着且入口显示时算；第三方插件按运行时登记（加载成功的）。
struct PluginAssetCheck {
    std::string pluginId;
    AssetCheckDecl check;
};
void SetLoadedPluginAssetChecks(std::vector<PluginAssetCheck> checks);
// 资源检查碰到 condition 时调用：每条登记的规则出一条提醒，来源 plugin:<id>/Assets，message 里的 {path} 换成 path。
[[nodiscard]] std::vector<Diagnostic> PluginAssetCheckFindings(std::string_view condition, std::string_view path);

// 官方插件：编辑器发布方出的插件（名单在 PluginEntries.cpp，目前只有 warvk）。正式版可能不带。
[[nodiscard]] bool IsOfficialPlugin(std::string_view pluginId) noexcept;
// 给作者看的提示里怎么称呼插件：官方插件叫它的名字（插件“WarVK”）；其他插件叫“插件“<id>””。
// 0.6.0 以前正式版不带官方插件，这里叫“预览版插件”；0.6.0 起随包带，按名字称呼。
// 诊断来源仍写 plugin:<id>/…，Agent 和错误报告照常按 id 认。
[[nodiscard]] std::string PluginMention(std::string_view pluginId);
// 插件不在、这次保存因此被拒时，作者照着做的那句话：官方插件把随编辑器发布的插件包放回去，或在带着它的编辑器里保存一次；
// 装了没启用的去 设置 → 插件 启用
// （或更新到兼容的版本）；没装的装上它，或在装着它的编辑器里保存一次。
[[nodiscard]] std::string PluginAbsentAdvice(std::string_view pluginId, bool installed);
// 插件不在、按缓存插回的段可能过时（保存照常）时，怎么更新它：同样按情况说。
[[nodiscard]] std::string PluginRefreshAdvice(std::string_view pluginId, bool installed);

} // namespace War3Map::Plugins
