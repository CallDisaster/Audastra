#pragma once
// 插件往编辑器界面加的入口：放在哪个位置、叫什么、控件 objectName。只登记清单，控件仍由该位置的宿主按
// （插件 id, 入口 id）建；插件入口不显示（PluginEntries.h）时宿主不建。清单供只读导出（--dump-ui-contributions）
// 和测试核对“登记了的都建出来、没登记的不建”。
// 迁出前的 WarVK 界面仍编在编辑器里，由这里登记的入口打开；外部插件本版本不能登记界面入口。

#include "War3MapCore/PluginEntries.h"
#include "War3MapCore/Plugins/ContributionRegistry.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace War3Map::Plugins {

enum class UiSlot : std::uint8_t {
    MapTestSettings,       // 设置 → 地图测试与备份：表单里的一行
    WorldEffectsSettings,  // 设置 → 世界特效：表单里的一行
    MapSettingsSection,    // 地图设置：左侧一个分组及其页面
    WorldDock,             // 世界页：一个停靠面板
    WorldToolbar,          // 世界页：工具条上的一组控件
    ObjectFieldAction,     // 物编：字段表上方的操作
};

struct UiContribution {
    UiSlot slot = UiSlot::MapTestSettings;
    std::string title;
    // 宿主建出的控件（停靠面板、分组页面、工具条第一个控件）的 objectName，测试和导出据此核对。
    std::string objectName;
};

[[nodiscard]] std::string_view UiSlotName(UiSlot slot);

// 内置插件登记的界面入口，按 order → 插件 id → 入口 id 排列。只列登记，不看入口是否显示。
[[nodiscard]] const ContributionRegistry<UiContribution>& BuiltinUiContributions();

// 宿主建入口前问这一句：登记过、位置对得上、且插件入口显示时为真；返回登记项，宿主用它的标题和 objectName。
[[nodiscard]] const ContributionRegistry<UiContribution>::Entry* ShownUiContribution(
    UiSlot slot, std::string_view pluginId, std::string_view id);

// WarVK 的界面入口 id。
namespace WarVKUi {
inline constexpr std::string_view kLiveLink = "liveLink";
inline constexpr std::string_view kRenderBackend = "renderBackend";
inline constexpr std::string_view kMapSettings = "mapSettings";
inline constexpr std::string_view kMaterialDock = "materialDock";
inline constexpr std::string_view kPointLightDock = "pointLightDock";
inline constexpr std::string_view kLightingToolbar = "lightingToolbar";
inline constexpr std::string_view kFarDoodad = "farDoodad";
} // namespace WarVKUi

} // namespace War3Map::Plugins
