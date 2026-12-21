#pragma once
// 由 tools/dev/plugin_api.py generate 从 sdk/plugins/api 的描述文件生成，不要手改。
// 描述文件里登记的服务、插槽、事件的 id 和契约版本，以及留在内核里的名字；测试拿它核对代码里实际登记的表。

#include <string_view>

namespace War3Map::Plugins::Api {

struct Contract {
    std::string_view id;
    std::string_view contract;
};

inline constexpr Contract kServices[] = {
    {"agent.tools", "1.0.0"},
    {"mapTest.prepare", "1.0.0"},
    {"project.document", "1.0.0"},
    {"project.undo", "1.0.0"},
    {"save.participants", "1.0.0"},
    {"script.sections", "1.0.0"},
    {"shell.commands", "1.0.0"},
    {"shell.contextMenus", "1.0.0"},
    {"shell.events", "1.0.0"},
    {"shell.menus", "1.0.0"},
    {"shell.modules", "1.0.0"},
    {"shell.notifications", "1.0.0"},
    {"shell.selection", "1.0.0"},
    {"shell.status", "1.0.0"},
    {"shell.toolbars", "1.0.0"},
    {"world.lighting", "1.0.0"},
    {"world.renderBackend", "2.0.0"},
};

inline constexpr Contract kSlots[] = {
    {"contextMenus.assets.item", "1.0.0"},
    {"contextMenus.objects.field", "1.1.0"},
    {"contextMenus.objects.item", "1.0.0"},
    {"contextMenus.objects.tree", "1.0.0"},
    {"contextMenus.triggers.blueprint", "1.1.0"},
    {"contextMenus.triggers.node", "1.0.0"},
    {"contextMenus.triggers.tree", "1.0.0"},
    {"map_settings.section", "1.0.0"},
    {"menus.file", "1.0.0"},
    {"menus.help", "1.0.0"},
    {"menus.map", "1.0.0"},
    {"menus.plugins", "1.0.0"},
    {"menus.settings", "1.0.0"},
    {"objects.field_action", "1.0.0"},
    {"panels.shell", "1.0.0"},
    {"settings.map_test", "1.0.0"},
    {"settings.world_effects", "1.0.0"},
    {"toolbars.assets", "1.1.0"},
    {"toolbars.campaign", "1.1.0"},
    {"toolbars.entities", "1.1.0"},
    {"toolbars.gameUi", "1.1.0"},
    {"toolbars.objects", "1.1.0"},
    {"toolbars.triggers", "1.1.0"},
    {"toolbars.triggers.explorer", "1.0.0"},
    {"world.dock", "1.0.0"},
    {"world.toolbar", "1.1.0"},
};

inline constexpr Contract kEvents[] = {
    {"history.changed", "1.0.0"},
    {"map.closed", "1.0.0"},
    {"map.opened", "1.0.0"},
    {"map.saved", "1.0.0"},
    {"map.saving", "1.0.0"},
    {"module.changed", "1.0.0"},
    {"selection.changed", "1.0.0"},
    {"test.finished", "1.0.0"},
    {"test.started", "1.0.0"},
    {"theme.changed", "1.0.0"},
};

inline constexpr std::string_view kReservedNamespaces[] = {
    "crash",
    "errorReport",
    "kernel",
    "plugins",
    "reliability",
    "safeMode",
    "signature",
    "update",
};

inline constexpr std::string_view kReservedIds[] = {
    "save.backup",
    "save.commit",
    "save.verify",
    "settings.protected",
    "shell.plugins",
};

// 第三方 Lua 插件能调用的工具和档位（tools.json）。不在这里的工具一律不对插件开放。
struct PluginTool {
    std::string_view name;
    std::string_view tier; // map.read 或 map.edit
};

inline constexpr PluginTool kPluginTools[] = {
    {"editor_check_trigger_graph", "map.read"},
    {"editor_edit_trigger_graph", "map.edit"},
    {"editor_query_minimap_markers", "map.read"},
    {"editor_query_trigger_graph", "map.read"},
    {"editor_state", "map.read"},
    {"entities_query", "map.read"},
    {"imports_get", "map.read"},
    {"imports_list", "map.read"},
    {"map_settings_get", "map.read"},
    {"map_settings_set", "map.edit"},
    {"objects_apply_text", "map.edit"},
    {"objects_create", "map.edit"},
    {"objects_delete", "map.edit"},
    {"objects_field_options", "map.read"},
    {"objects_get", "map.read"},
    {"objects_list", "map.read"},
    {"objects_set_fields", "map.edit"},
    {"objects_text", "map.read"},
    {"project_search", "map.read"},
    {"query_terrain_points", "map.read"},
    {"sounds_get", "map.read"},
    {"sounds_list", "map.read"},
    {"sounds_update", "map.edit"},
    {"strings_query", "map.read"},
    {"strings_set", "map.edit"},
    {"variables_create", "map.edit"},
    {"variables_delete", "map.edit"},
    {"variables_get", "map.read"},
    {"variables_list", "map.read"},
    {"variables_rename", "map.edit"},
    {"variables_update", "map.edit"},
};

} // namespace War3Map::Plugins::Api
