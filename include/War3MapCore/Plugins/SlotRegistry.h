#pragma once
// 语义贡献点（插槽）登记表：编辑器界面上“可以往里加东西的位置”，用含义命名（menus.file、contextMenus.triggers.node），
// 不带控件名。每个插槽有一条契约（类型、分组、上下文字段、契约版本），贡献按 分组 → order → 插件 id → 贡献 id 排，
// 与登记先后无关。内置模块自己的菜单项也登记在这里（插件 id 为 core），和以后的第三方贡献走同一条路。
// 这里只有清单；Qt 控件由 QtPlugins 里的宿主按清单建。不依赖 Qt。

#include "War3MapCore/Plugins/ContributionRegistry.h"
#include "War3MapCore/Types.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Plugins {

enum class SlotKind : std::uint8_t {
    Menu,         // 顶栏的下拉菜单
    ContextMenu,  // 右键菜单
    Toolbar,      // 模块页头的按钮条
    Panel,        // 停靠面板
    Entry,        // 宿主指定位置上的单个入口（设置表单里的一行、地图设置的一个分组等）
};

[[nodiscard]] std::string_view SlotKindName(SlotKind kind);

struct SlotRecord {
    std::string id;
    // 契约版本，三段数字。
    std::string contract;
    SlotKind kind = SlotKind::Menu;
    // 定义这个插槽的一方：core，或开放扩展点的插件 id。
    std::string owner = "core";
    // 分组，按显示顺序。菜单类插槽在两个都有显示项的相邻分组之间画一条分隔线；贡献必须写明落在哪个分组。
    // 没有分组的插槽（面板、单个入口）留空。
    std::vector<std::string> groups;
    // 传给贡献的上下文字段名。只有稳定 id 和修订号，不传指针和控件。
    std::vector<std::string> context;
    // 这一版是否允许第三方插件往里贡献。
    bool open = false;
};

struct SlotItem {
    // 落在插槽的哪个分组；插槽没有分组时留空。
    std::string group;
    // 组内顺序（登记时写的原值）。
    int order = 0;
    std::string title;
    // 宿主建出的控件或动作的 objectName，导出和测试据此核对。
    std::string objectName;
    // 绑定的命令 id；不走命令表的项留空。
    std::string command;
    // 显示条件（声明式）。空表示总是显示。
    std::string when;
};

class SlotRegistry {
public:
    using Items = ContributionRegistry<SlotItem>;
    struct Slot {
        SlotRecord record;
        Items items;
    };

    // 组内顺序的取值范围：[-kOrderLimit, kOrderLimit]。
    static constexpr int kOrderLimit = 99'999;

    [[nodiscard]] Status Define(SlotRecord record);
    [[nodiscard]] Status Contribute(std::string_view slot, std::string pluginId, std::string id, SlotItem item);
    // 停用插件时整体移除它的贡献（它定义的插槽留着，里面别人的贡献不动）。
    void RemovePlugin(std::string_view pluginId);

    [[nodiscard]] const Slot* Find(std::string_view id) const;
    // 一个插槽里的贡献，按显示顺序。插槽不存在时为空。
    [[nodiscard]] std::span<const Items::Entry> Ordered(std::string_view slot) const;
    // 全部插槽，按 id 排序。
    [[nodiscard]] std::span<const Slot> Slots() const noexcept { return slots_; }
    [[nodiscard]] std::size_t Size() const noexcept { return slots_.size(); }
    // 每次定义插槽或增删贡献加一。
    [[nodiscard]] std::uint64_t Revision() const noexcept { return revision_; }

private:
    [[nodiscard]] Slot* FindMutable(std::string_view id);

    std::vector<Slot> slots_;
    std::uint64_t revision_ = 0;
};

// 插槽 id：用点分段，至少两段，每段以小写字母开头，只含字母、数字和下划线。
[[nodiscard]] bool IsValidSlotId(std::string_view id);

// 只读导出（--dump-slots）：全部插槽和里面的贡献，顺序稳定。
[[nodiscard]] std::string SlotRegistryJson(const SlotRegistry& registry);

} // namespace War3Map::Plugins
