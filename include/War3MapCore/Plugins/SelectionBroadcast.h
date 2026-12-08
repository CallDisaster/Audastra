#pragma once
// 选中广播：各模块把自己当前选中的东西（稳定标识）报到这一处，变了就经事件总线发 selection.changed。
// 以后插件的显示条件（selection.kind == 'unit'）、检查器里的附加小节、右键菜单的上下文都从这里读，
// 不用去认各模块的控件。这里只记“谁选中了什么”，不持有任何对象；不依赖 Qt。

#include "War3MapCore/Plugins/EventBus.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Plugins {

struct SelectionRecord {
    // 报告的模块 id：triggers、objects、assets、world、game-ui……
    std::string module;
    // 选中的是哪一类东西：trigger、category、statement、object、asset……；什么都没选时为空。
    std::string kind;
    // 所属的稳定 id（对象类型、语句所在的触发器……）；没有就空。
    std::string container;
    // 选中项的稳定 id。顺序由模块定，不表示先后；最多带 SelectionBroadcast::kMaxIds 个，多出来的只算进 count。
    std::vector<std::string> ids;
    // 一共选中了多少个；不填（0）按 ids 的个数算。
    std::uint64_t count = 0;

    [[nodiscard]] bool operator==(const SelectionRecord&) const = default;
};

class SelectionBroadcast {
public:
    // selection.changed 的字段：module、kind、container、ids、count。
    static constexpr std::string_view kChangedEvent = "selection.changed";
    // 一次广播最多带这么多个标识（世界页一次能框选几千个摆放）；要全部的去问那个模块自己的查询。
    static constexpr std::size_t kMaxIds = 256;

    explicit SelectionBroadcast(EventBus& events) : events_(events) {}
    SelectionBroadcast(const SelectionBroadcast&) = delete;
    SelectionBroadcast& operator=(const SelectionBroadcast&) = delete;

    // 在事件总线上定义 selection.changed。组装时调一次。
    [[nodiscard]] Status DefineEvents();

    // 模块报自己当前的选中。module 不能空；和这个模块上次报的一样就不广播。返回这次有没有广播。
    bool Report(SelectionRecord selection);

    // 某个模块最近一次报的选中；没报过返回空。
    [[nodiscard]] const SelectionRecord* Find(std::string_view module) const;
    // 全部模块最近一次报的选中，按模块 id 排序。
    [[nodiscard]] std::span<const SelectionRecord> All() const noexcept { return selections_; }
    // 每广播一次加一。
    [[nodiscard]] std::uint64_t Revision() const noexcept { return revision_; }

private:
    EventBus& events_;
    std::vector<SelectionRecord> selections_;
    std::uint64_t revision_ = 0;
};

} // namespace War3Map::Plugins
