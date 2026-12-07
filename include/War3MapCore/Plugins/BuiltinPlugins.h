#pragma once
// 编辑器内置插件的贡献表：自有成员和脚本段在同一处组装。插件登记脚本段时，脚本段登记表会给它补登
// 脚本段缓存成员（audastra\<插件 id>\script-sections.json），所以自有成员表要等内置脚本段登记完才算完整。
// 实现在 ScriptBuild（内置脚本段在那里）；表组装好后不可修改。
// 内置脚本段登记表见 Script/ScriptSections.h 的 BuiltinScriptSections()，与这里是同一次组装。

#include "War3MapCore/Plugins/OwnedMembers.h"

#include <string_view>

namespace War3Map::Plugins {

[[nodiscard]] const OwnedMemberRegistry& BuiltinOwnedMembers();
// 内置条目，必须存在；找不到属于程序错误。
[[nodiscard]] const OwnedMember& BuiltinOwnedMember(std::string_view pluginId, std::string_view id);

} // namespace War3Map::Plugins
