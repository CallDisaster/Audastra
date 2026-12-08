#include "War3MapCore/Plugins/CoreSlots.h"

#include "War3MapCore/Plugins/UiContributions.h"

#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

namespace War3Map::Plugins {
namespace {

std::vector<std::string> Names(std::initializer_list<std::string_view> names) {
    std::vector<std::string> result;
    result.reserve(names.size());
    for (const std::string_view name : names) result.emplace_back(name);
    return result;
}

SlotKind LegacyKind(UiSlot slot) {
    switch (slot) {
    case UiSlot::WorldDock: return SlotKind::Panel;
    case UiSlot::WorldToolbar: return SlotKind::Toolbar;
    case UiSlot::MapTestSettings:
    case UiSlot::WorldEffectsSettings:
    case UiSlot::MapSettingsSection:
    case UiSlot::ObjectFieldAction: return SlotKind::Entry;
    }
    return SlotKind::Entry;
}

} // namespace

Status DefineCoreSlots(SlotRegistry& registry) {
    const auto define = [&registry](std::string_view id, SlotKind kind, std::initializer_list<std::string_view> groups,
                            std::initializer_list<std::string_view> context = {}) {
        SlotRecord record;
        record.id = std::string(id);
        record.contract = "1.0.0";
        record.kind = kind;
        record.groups = Names(groups);
        record.context = Names(context);
        return registry.Define(std::move(record));
    };

    // 顶栏菜单。分组对应菜单里用分隔线隔开的几段。
    if (auto status = define(SlotId::kMenuFile, SlotKind::Menu,
            {SlotGroup::kFileOpen, SlotGroup::kFileMap, SlotGroup::kFileProject, SlotGroup::kFileBuild});
        !status.Succeeded()) return status;
    if (auto status = define(SlotId::kMenuMap, SlotKind::Menu, {SlotGroup::kMapMain}); !status.Succeeded()) return status;
    if (auto status = define(SlotId::kMenuSettings, SlotKind::Menu,
            {SlotGroup::kSettingsApplication, SlotGroup::kSettingsPaths, SlotGroup::kSettingsAppearance, SlotGroup::kSettingsAbout});
        !status.Succeeded()) return status;
    if (auto status = define(SlotId::kMenuHelp, SlotKind::Menu, {SlotGroup::kHelpMain}); !status.Succeeded()) return status;

    // 右键菜单。上下文只给稳定 id：对象类型（unit、item……）、rawcode、字段的四字节 id。
    if (auto status = define(SlotId::kContextObjectsItem, SlotKind::ContextMenu,
            {SlotGroup::kObjectsReferences, SlotGroup::kObjectsCreate, SlotGroup::kObjectsDelete}, {"object_type", "object_id", "custom"});
        !status.Succeeded()) return status;
    if (auto status = define(SlotId::kContextObjectsTree, SlotKind::ContextMenu,
            {SlotGroup::kObjectsReferences, SlotGroup::kObjectsCreate, SlotGroup::kObjectsDelete},
            {"object_type", "object_id", "custom", "selection_count"});
        !status.Succeeded()) return status;
    if (auto status = define(SlotId::kContextObjectsField, SlotKind::ContextMenu, {SlotGroup::kFieldClipboard, SlotGroup::kFieldEdit},
            {"object_type", "object_id", "field_id"});
        !status.Succeeded()) return status;

    // kind：file（点中资源）、folder（点中文件夹）、blank（空白处）；path 是资源在地图里的路径，folder 是所在或点中的文件夹。
    if (auto status = define(SlotId::kContextAssetsItem, SlotKind::ContextMenu,
            {SlotGroup::kAssetsFile, SlotGroup::kAssetsFolder, SlotGroup::kAssetsCreate}, {"kind", "path", "folder"});
        !status.Succeeded()) return status;

    // 触发器。kind：blank（空白处）、category、trigger、selection（在多选的某一项上）。id 都是文档里的稳定 id。
    if (auto status = define(SlotId::kContextTriggersTree, SlotKind::ContextMenu,
            {SlotGroup::kTriggersNew, SlotGroup::kTriggersEdit, SlotGroup::kTriggersState, SlotGroup::kTriggersManage},
            {"kind", "trigger_id", "category_id", "selection_count"});
        !status.Succeeded()) return status;
    if (auto status = define(SlotId::kContextTriggersNode, SlotKind::ContextMenu,
            {SlotGroup::kNodeStructure, SlotGroup::kNodeStatement, SlotGroup::kNodeClipboard, SlotGroup::kNodeManage},
            {"trigger_id", "eca_id"});
        !status.Succeeded()) return status;
    if (auto status = define(SlotId::kContextTriggersBlueprint, SlotKind::ContextMenu,
            {SlotGroup::kBlueprintInsert, SlotGroup::kNodeStatement, SlotGroup::kNodeClipboard, SlotGroup::kNodeManage},
            {"trigger_id", "eca_id"});
        !status.Succeeded()) return status;

    // 沿用旧名的 6 个界面入口位置：控件仍由各自的宿主按（插件 id, 入口 id）建，这里只让它们出现在同一张表里。
    for (const UiSlot slot : {UiSlot::MapTestSettings, UiSlot::WorldEffectsSettings, UiSlot::MapSettingsSection, UiSlot::WorldDock,
             UiSlot::WorldToolbar, UiSlot::ObjectFieldAction}) {
        if (auto status = define(UiSlotName(slot), LegacyKind(slot), {}); !status.Succeeded()) return status;
    }
    for (const auto& entry : BuiltinUiContributions().Ordered()) {
        SlotItem item;
        item.order = entry.order;
        item.title = entry.item.title;
        item.objectName = entry.item.objectName;
        if (auto status = registry.Contribute(UiSlotName(entry.item.slot), entry.pluginId, entry.id, std::move(item));
            !status.Succeeded()) return status;
    }
    return Status::Ok();
}

} // namespace War3Map::Plugins
