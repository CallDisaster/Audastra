// 内置插件的界面入口登记。标题与 objectName 是宿主建控件时用的同一份，不在宿主里另写。
#include "War3MapCore/Plugins/UiContributions.h"

#include <stdexcept>

namespace War3Map::Plugins {
namespace {
ContributionRegistry<UiContribution> BuildBuiltin() {
    ContributionRegistry<UiContribution> registry;
    const auto add = [&registry](std::string_view pluginId, std::string_view id, int order, UiSlot slot,
                         std::string title, std::string objectName) {
        const auto status = registry.Add(std::string(pluginId), std::string(id), order,
            UiContribution{slot, std::move(title), std::move(objectName)});
        // 内置清单写错是编辑器自身的错误，启动即暴露，不带着残缺清单运行。
        if (!status.Succeeded()) throw std::logic_error(status.diagnostics.front().message);
    };
    add(kWarVKPluginId, WarVKUi::kLiveLink, 100, UiSlot::MapTestSettings, "测试时 WarVK 联动", "mapTestWarVKLiveLink");
    add(kWarVKPluginId, WarVKUi::kRenderBackend, 100, UiSlot::WorldEffectsSettings, "渲染后端", "worldRenderBackend");
    add(kWarVKPluginId, WarVKUi::kMapSettings, 100, UiSlot::MapSettingsSection, "WarVK", "mapWarVKPage");
    add(kWarVKPluginId, WarVKUi::kMaterialDock, 100, UiSlot::WorldDock, "材质", "worldMaterialDock");
    add(kWarVKPluginId, WarVKUi::kPointLightDock, 110, UiSlot::WorldDock, "点光", "worldPointLightDock");
    add(kWarVKPluginId, WarVKUi::kLightingToolbar, 100, UiSlot::WorldToolbar, "WarVK 光照", "worldWarVKLighting");
    add(kWarVKPluginId, WarVKUi::kFarDoodad, 100, UiSlot::ObjectFieldAction, "远景", "objectWarVKFar");
    return registry;
}
} // namespace

std::string_view UiSlotName(UiSlot slot) {
    switch (slot) {
    case UiSlot::MapTestSettings: return "settings.map_test";
    case UiSlot::WorldEffectsSettings: return "settings.world_effects";
    case UiSlot::MapSettingsSection: return "map_settings.section";
    case UiSlot::WorldDock: return "world.dock";
    case UiSlot::WorldToolbar: return "world.toolbar";
    case UiSlot::ObjectFieldAction: return "objects.field_action";
    }
    return {};
}

const ContributionRegistry<UiContribution>& BuiltinUiContributions() {
    static const auto registry = BuildBuiltin();
    return registry;
}

const ContributionRegistry<UiContribution>::Entry* ShownUiContribution(
    UiSlot slot, std::string_view pluginId, std::string_view id) {
    const auto* entry = BuiltinUiContributions().Find(pluginId, id);
    if (!entry || entry->item.slot != slot || !PluginEntriesShown(pluginId)) return nullptr;
    return entry;
}

} // namespace War3Map::Plugins
