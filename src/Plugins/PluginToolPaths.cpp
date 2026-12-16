#include "War3MapCore/Plugins/PluginToolPaths.h"

#include <array>

namespace War3Map::Plugins {

std::span<const PluginToolPathField> PluginToolPathFields() {
    static constexpr std::array<PluginToolPathField, 8> kFields{{
        {"editor_state", "map"},
        {"editor_state", "lua_source.path"},
        {"editor_state", "lua_source.folder_path"},
        {"imports_list", "imp_source_path"},
        {"imports_list", "rows[].archive_path"},
        {"imports_list", "rows[].raw_path"},
        {"imports_list", "rows[].raw_path_hex"},
        {"imports_list", "rows[].source_path"},
    }};
    return kFields;
}

} // namespace War3Map::Plugins
