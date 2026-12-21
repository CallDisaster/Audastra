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

// 世界页的工具条和停靠面板已经是按清单摆的插槽，有分组；其余四个位置仍是单个入口，没有分组。
std::vector<std::string> LegacyGroups(UiSlot slot) {
    switch (slot) {
    case UiSlot::WorldToolbar:
        return Names({SlotGroup::kBarWorldTools, SlotGroup::kBarWorldView, SlotGroup::kBarWorldExtensions,
            SlotGroup::kBarWorldAnimation, SlotGroup::kBarWorldPanels});
    case UiSlot::WorldDock: return Names({SlotGroup::kPanelLeft, SlotGroup::kPanelRight});
    default: return {};
    }
}

// 内置插件的入口落在哪个分组：工具条上是留给插件的那一组，面板默认停在右侧。
std::string_view LegacyItemGroup(UiSlot slot) {
    switch (slot) {
    case UiSlot::WorldToolbar: return SlotGroup::kBarWorldExtensions;
    case UiSlot::WorldDock: return SlotGroup::kPanelRight;
    default: return {};
    }
}

} // namespace

bool IsOpenSlot(std::string_view id) noexcept {
    for (const auto open : {SlotId::kMenuPlugins, SlotId::kContextObjectsItem, SlotId::kContextObjectsTree, SlotId::kContextObjectsField,
             SlotId::kContextAssetsItem, SlotId::kContextTriggersTree, SlotId::kContextTriggersNode, SlotId::kContextTriggersBlueprint,
             SlotId::kPanelsShell, SlotId::kToolbarTriggers, SlotId::kToolbarObjects, SlotId::kToolbarGameUi, SlotId::kToolbarAssets,
             SlotId::kToolbarCampaign, SlotId::kToolbarEntities})
        if (id == open) return true;
    // 世界页的停靠面板（host = world）和工具条。
    return id == UiSlotName(UiSlot::WorldDock) || id == UiSlotName(UiSlot::WorldToolbar);
}

namespace {

// 契约版本：0.7.1 对插件开放的页头按钮条（多了 plugins 分组和上下文字段）和两个右键菜单升了次版本，其余没有变过。
std::string_view ContractOf(std::string_view id) {
    for (const auto widened : {SlotId::kContextObjectsField, SlotId::kContextTriggersBlueprint, SlotId::kToolbarTriggers,
             SlotId::kToolbarObjects, SlotId::kToolbarGameUi, SlotId::kToolbarAssets, SlotId::kToolbarCampaign, SlotId::kToolbarEntities})
        if (id == widened) return "1.1.0";
    return id == UiSlotName(UiSlot::WorldToolbar) ? "1.1.0" : "1.0.0";
}

} // namespace

Status DefineCoreSlots(SlotRegistry& registry) {
    const auto define = [&registry](std::string_view id, SlotKind kind, std::initializer_list<std::string_view> groups,
                            std::initializer_list<std::string_view> context = {}) {
        SlotRecord record;
        record.id = std::string(id);
        record.contract = std::string(ContractOf(id));
        record.kind = kind;
        record.groups = Names(groups);
        record.context = Names(context);
        record.open = IsOpenSlot(id);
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
    if (auto status = define(SlotId::kMenuPlugins, SlotKind::Menu, {SlotGroup::kPluginsMain}); !status.Succeeded()) return status;

    // 右键菜单。上下文只给稳定 id：对象类型（unit、item……）、rawcode、字段的四字节 id；
    // document_revision 是弹出时的文档修订（代次.修订号），拿着上下文晚一步做事的可以先核对文档有没有变。
    if (auto status = define(SlotId::kContextObjectsItem, SlotKind::ContextMenu,
            {SlotGroup::kObjectsReferences, SlotGroup::kObjectsCreate, SlotGroup::kObjectsDelete},
            {"object_type", "object_id", "custom", "document_revision"});
        !status.Succeeded()) return status;
    if (auto status = define(SlotId::kContextObjectsTree, SlotKind::ContextMenu,
            {SlotGroup::kObjectsReferences, SlotGroup::kObjectsCreate, SlotGroup::kObjectsDelete},
            {"object_type", "object_id", "custom", "selection_count", "document_revision"});
        !status.Succeeded()) return status;
    if (auto status = define(SlotId::kContextObjectsField, SlotKind::ContextMenu, {SlotGroup::kFieldClipboard, SlotGroup::kFieldEdit},
            {"object_type", "object_id", "field_id", "document_revision"});
        !status.Succeeded()) return status;

    // kind：file（点中资源）、folder（点中文件夹）、blank（空白处）；path 是资源在地图里的路径，folder 是所在或点中的文件夹。
    if (auto status = define(SlotId::kContextAssetsItem, SlotKind::ContextMenu,
            {SlotGroup::kAssetsFile, SlotGroup::kAssetsFolder, SlotGroup::kAssetsCreate},
            {"kind", "path", "folder", "document_revision"});
        !status.Succeeded()) return status;

    // 触发器。kind：blank（空白处）、category、trigger、selection（在多选的某一项上）。id 都是文档里的稳定 id。
    if (auto status = define(SlotId::kContextTriggersTree, SlotKind::ContextMenu,
            {SlotGroup::kTriggersNew, SlotGroup::kTriggersEdit, SlotGroup::kTriggersState, SlotGroup::kTriggersManage},
            {"kind", "trigger_id", "category_id", "selection_count", "document_revision"});
        !status.Succeeded()) return status;
    if (auto status = define(SlotId::kContextTriggersNode, SlotKind::ContextMenu,
            {SlotGroup::kNodeStructure, SlotGroup::kNodeStatement, SlotGroup::kNodeClipboard, SlotGroup::kNodeManage},
            {"trigger_id", "eca_id", "document_revision"});
        !status.Succeeded()) return status;
    if (auto status = define(SlotId::kContextTriggersBlueprint, SlotKind::ContextMenu,
            {SlotGroup::kBlueprintInsert, SlotGroup::kNodeStatement, SlotGroup::kNodeClipboard, SlotGroup::kNodeManage},
            {"trigger_id", "eca_id", "document_revision"});
        !status.Succeeded()) return status;

    // 模块页头的按钮条。分组对应条上用分隔线或弹性空白隔开的几段；控件由各模块自己建，按这里的清单摆。
    // 最后一组 plugins 留给插件的按钮，摆在内置按钮后面。
    if (auto status = define(SlotId::kToolbarTriggers, SlotKind::Toolbar,
            {SlotGroup::kBarTriggersStatement, SlotGroup::kBarTriggersEdit, SlotGroup::kBarTriggersLibrary, SlotGroup::kBarPlugins},
            {"trigger_id", "document_revision"});
        !status.Succeeded()) return status;
    if (auto status = define(SlotId::kToolbarTriggersExplorer, SlotKind::Toolbar, {SlotGroup::kBarExplorerNew});
        !status.Succeeded()) return status;
    if (auto status = define(SlotId::kToolbarObjects, SlotKind::Toolbar, {SlotGroup::kBarObjectsActions, SlotGroup::kBarPlugins},
            {"object_type", "object_id", "custom", "selection_count", "document_revision"});
        !status.Succeeded()) return status;
    if (auto status = define(SlotId::kToolbarGameUi, SlotKind::Toolbar,
            {SlotGroup::kBarGameUiPreview, SlotGroup::kBarGameUiView, SlotGroup::kBarGameUiAuthoring, SlotGroup::kBarGameUiLibrary,
                SlotGroup::kBarPlugins},
            {"document_revision"});
        !status.Succeeded()) return status;
    if (auto status = define(SlotId::kToolbarAssets, SlotKind::Toolbar, {SlotGroup::kBarAssetsActions, SlotGroup::kBarPlugins},
            {"folder", "document_revision"});
        !status.Succeeded()) return status;
    if (auto status = define(SlotId::kToolbarCampaign, SlotKind::Toolbar,
            {SlotGroup::kBarCampaignFile, SlotGroup::kBarCampaignShared, SlotGroup::kBarPlugins});
        !status.Succeeded()) return status;
    if (auto status = define(SlotId::kToolbarEntities, SlotKind::Toolbar, {SlotGroup::kBarEntitiesActions, SlotGroup::kBarPlugins},
            {"document_revision"});
        !status.Succeeded()) return status;
    // 外壳的停靠面板（诊断、修改、助手）。
    if (auto status = define(SlotId::kPanelsShell, SlotKind::Panel, {SlotGroup::kPanelBottom, SlotGroup::kPanelRight});
        !status.Succeeded()) return status;

    // 沿用旧名的 6 个界面入口位置。世界页的工具条和停靠面板按清单摆（内置的控件和面板也登记在里面）；
    // 其余四个的控件仍由各自的宿主按（插件 id, 入口 id）建，这里只让它们出现在同一张表里。
    for (const UiSlot slot : {UiSlot::MapTestSettings, UiSlot::WorldEffectsSettings, UiSlot::MapSettingsSection, UiSlot::WorldDock,
             UiSlot::WorldToolbar, UiSlot::ObjectFieldAction}) {
        SlotRecord record;
        record.id = std::string(UiSlotName(slot));
        record.contract = std::string(ContractOf(record.id));
        record.kind = LegacyKind(slot);
        record.groups = LegacyGroups(slot);
        if (slot == UiSlot::WorldToolbar) record.context = Names({"document_revision"});
        record.open = IsOpenSlot(record.id);
        if (auto status = registry.Define(std::move(record)); !status.Succeeded()) return status;
    }
    for (const auto& entry : BuiltinUiContributions().Ordered()) {
        SlotItem item;
        item.group = std::string(LegacyItemGroup(entry.item.slot));
        item.order = entry.order;
        item.title = entry.item.title;
        item.objectName = entry.item.objectName;
        if (auto status = registry.Contribute(UiSlotName(entry.item.slot), entry.pluginId, entry.id, std::move(item));
            !status.Succeeded()) return status;
    }
    return Status::Ok();
}

} // namespace War3Map::Plugins
