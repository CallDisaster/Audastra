#pragma once
// Lua 脚本段处理函数的结果（官方插件包和第三方插件共用）：各锚点的行、问题、写之前要查的已写正文。
#include "War3MapCore/Script/ScriptSections.h"

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Script::detail {

struct SectionTextCheck {
    ScriptAnchor anchor = ScriptAnchor::Functions;
    std::string contains;
    Diagnostic diagnostic;
};

struct LuaSectionOutput {
    bool section = false;
    bool needsTerrainGround = false;
    std::size_t omittedObjects = 0;
    std::vector<Diagnostic> diagnostics;
    std::array<std::vector<std::string>, kScriptAnchorCount> lines;
    std::vector<SectionTextCheck> checks;
};

// 读处理函数的结果（JSON 文本）；读不懂的地方当作插件的错，返回原因。
[[nodiscard]] std::optional<std::string> ReadLuaSectionOutput(std::string_view pluginId, std::string_view text, LuaSectionOutput& out);

} // namespace War3Map::Script::detail
