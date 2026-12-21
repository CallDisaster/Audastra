#pragma once
// 编辑器或插件自有的地图成员：读取预算与诊断、是否影响脚本、是否作为脚本输入捕获、变更通知分派键。
// 编辑器读取、资源分类、保存前的重建判定与脚本生成都查这一张表，不再各写一份成员名。

#include "War3MapCore/Plugins/ContributionRegistry.h"
#include "War3MapCore/Plugins/PluginManifest.h"

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Plugins {

struct OwnedMember {
    std::string member;          // 归档内路径，保留登记时的写法
    std::size_t maxBytes = 0;
    std::string domain, code, label;  // 读取失败时的诊断
    // 有待保存的修改时必须真正重建脚本：受管初始化段只存在于生成的脚本里。
    bool affectsScript = false;
    // 脚本生成在同一个只读租约里和地图初始化输入一起捕获。
    bool scriptInput = false;
    // 资源变更通知的分派键；为空时按扩展名分类。
    std::string changeScope;
};

// 成员路径的比较键：ASCII 小写、正斜杠改成反斜杠。
[[nodiscard]] std::string OwnedMemberKey(std::string_view path);

class OwnedMemberRegistry {
public:
    using Entry = ContributionRegistry<OwnedMember>::Entry;

    // core 之外的插件只能登记 audastra\<插件 id>\ 下的成员，或清单 legacy.members 里列出的旧路径。
    // 同一个成员（不分大小写和斜杠）只能有一个所有者。
    [[nodiscard]] Status Add(std::string pluginId, std::string id, OwnedMember member,
        std::span<const std::string> legacyMembers = {});
    void RemovePlugin(std::string_view pluginId) { entries_.RemovePlugin(pluginId); }

    [[nodiscard]] const Entry* Find(std::string_view pluginId, std::string_view id) const { return entries_.Find(pluginId, id); }
    [[nodiscard]] const Entry* FindByMember(std::string_view path) const;
    [[nodiscard]] std::span<const Entry> Entries() const noexcept { return entries_.Ordered(); }
    [[nodiscard]] bool AffectsScript(std::string_view path) const;
    // 按登记顺序返回需要和初始化输入一起捕获的成员路径（登记时的写法）。
    [[nodiscard]] std::vector<std::string> ScriptInputMembers() const;
    // 给插件登记脚本段缓存成员（ScriptSectionCacheMember）；已登记过时直接成功。只由脚本段登记表调用。
    [[nodiscard]] Status AddScriptSectionCache(std::string_view pluginId);

private:
    ContributionRegistry<OwnedMember> entries_;
};

// 插件脚本段缓存：audastra\<插件 id>\script-sections.json。插件登记第一个脚本段时由脚本段登记表自动登记为
// 该插件的自有成员（不影响脚本、随脚本输入一起捕获）；插件不存在时编辑器按它插回生成过的段（Script/ScriptSectionCache.h）。
inline constexpr std::string_view kScriptSectionCacheOwnedId = "script-sections";
inline constexpr std::string_view kScriptSectionCacheFileName = "script-sections.json";
inline constexpr std::size_t kScriptSectionCacheMaxBytes = 4 * 1024 * 1024;
[[nodiscard]] std::string ScriptSectionCacheMember(std::string_view pluginId);
// 插件成员目录 audastra\<插件 id>\（带结尾的反斜杠）。
[[nodiscard]] std::string PluginMemberPrefix(std::string_view pluginId);
// 插件地图设置存放的成员（归档内路径）：写了 legacyMember 用它，否则是插件成员目录下的 member。
[[nodiscard]] std::string MapSettingsMemberPath(std::string_view pluginId, const MapSettingsDecl& decl);
inline constexpr std::string_view kMapSettingsOwnedId = "map-settings";
// 把插件清单声明的自有成员（ownedMembers、mapSettings 的成员）登记进表。同一插件已经登记过的成员
// （例如 warvk 在迁出前由编辑器代为登记的设置文件）跳过；被别的插件占了的报错，其余照常登记。
// runsSections：这个插件的脚本段这次会运行——段读的成员影响脚本、和脚本输入一起捕获。
[[nodiscard]] std::vector<Diagnostic> AddManifestOwnedMembers(OwnedMemberRegistry& registry, const PluginManifest& manifest,
    bool runsSections = false);

// 内置贡献的 id。
inline constexpr std::string_view kRuntimeSettingsOwnedId = "runtime-settings";
inline constexpr std::string_view kWarVKSettingsOwnedId = "settings";
inline constexpr std::string_view kWarVKMaterialsOwnedId = "materials";
inline constexpr std::string_view kWarVKSettingsChangeScope = "warvk.settings";
inline constexpr std::string_view kWarVKMaterialsChangeScope = "warvk.materials";
inline constexpr std::string_view kWarVKMaterialsMember = "WarVK\\materials.ini";
inline constexpr std::size_t kWarVKMaterialsMaxBytes = 1024 * 1024;

// 编辑器内置的自有成员（运行库设置；WarVK 设置与材质表在迁出前由内置的 warvk 登记），不含脚本段缓存成员。
// 完整的内置表要等内置脚本段登记完（会补登缓存成员），见 Plugins/BuiltinPlugins.h。
[[nodiscard]] OwnedMemberRegistry MakeBuiltinOwnedMembers();

} // namespace War3Map::Plugins
