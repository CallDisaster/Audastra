#pragma once
// 保存时处理插件脚本段缓存（Script/ScriptSectionCache.h）：
// - 插件在：把这次生成给出的缓存并进最终成员；
// - 插件不在、图里又没有它的缓存：这次生成的脚本缺它的段，只有最后沿用原脚本时才允许保存。

#include "War3MapCore/MapArchiveSession.h"
#include "War3MapCore/Script/MapScriptBuild.h"
#include "War3MapCore/Types.h"

#include <span>
#include <string>
#include <vector>

namespace War3Map::Services {

// 把缓存写入并进最终成员：同名的待保存版本由这次生成的结果取代；与源归档字节相同时不写；
// 要删且源归档里有它时记为删除。
void MergeScriptSectionCaches(const MapArchiveSession& archive, std::vector<MemberReplacement>& replacements,
    std::vector<std::string>& removals, std::span<const Script::ScriptSectionCacheWrite> caches);

// 缺段的插件：沿用了原脚本时返回空（允许保存）；否则每个插件一条拒绝保存的错误（PLUGIN_SCRIPT_SECTION_UNAVAILABLE，归到插件名下），
// 按情况写怎么办（PluginAbsentAdvice）。缺段的插件都在登记表里，也就是装着、只是没有在用。
[[nodiscard]] std::vector<Diagnostic> MissingScriptSectionDiagnostics(std::span<const std::string> plugins, bool scriptPreserved);

} // namespace War3Map::Services
