#pragma once
// 摆控件的插槽（模块页头的按钮条、停靠面板）：登记和摆放。
// 位置的主人照原样建好自己的控件，逐个 Add：清单进登记表（Plugins::SlotRegistry），控件留在这里；
// 最后 Fill 按清单的显示顺序把它们一个个交回主人去摆。内置项和插件的项走同一遍 Fill：
// 登记表里别的来源的项（内置插件的入口）由主人建好控件后用 Bind 配上，没配上的这一遍不摆。
// 标题、分隔线、弹性空白不是贡献项，主人在 enter 回调里自己放。

#include "War3MapCore/Plugins/SlotRegistry.h"

#include <QPointer>
#include <QWidget>

#include <functional>
#include <initializer_list>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace War3Map::QtPlugins {

class SlotLayout final {
public:
    // 轮到一个控件时调用：主人把它放进自己的布局。
    using Place = std::function<void(QWidget* widget)>;
    // 轮到一项“要现做的事”（比如建一个停靠面板）时调用。
    using Step = std::function<void()>;
    // 摆到一个新分组的第一项之前调用：主人在这里放组间的分隔线、弹性空白。没有项的分组不调用。
    using Enter = std::function<void(std::string_view group)>;

    SlotLayout(Plugins::SlotRegistry& registry, std::string_view slot) : registry_(registry), slot_(slot) {}
    SlotLayout(const SlotLayout&) = delete;
    SlotLayout& operator=(const SlotLayout&) = delete;

    // 之后 Add 的项落在这个分组，组内顺序从头排起（10、20、30……）。
    SlotLayout& Group(std::string_view group);

    // 登记一个内置控件（来源 core）。清单里的标题取按钮此刻的文字，objectName 取控件的；command 是它绑定的命令 id。
    // 登记不上（id 重复、分组名不对）是代码写错了，直接中止。
    template <class Widget>
    Widget* Add(std::string id, Widget* widget, std::string_view command = {}) {
        AddWidget(std::move(id), widget, command);
        return widget;
    }
    // 登记一项内置的“要现做的事”。describe 里写标题和 objectName，供导出核对。
    void AddStep(std::string id, Plugins::SlotItem describe, Step step);

    // 给登记表里已有的一项配上控件（按给出的先后摆）或要做的事。那一项不在这个插槽里时返回 false，什么都不配。
    bool Bind(std::string_view pluginId, std::string_view id, std::initializer_list<QWidget*> widgets);
    bool BindStep(std::string_view pluginId, std::string_view id, Step step);

    // 按清单的显示顺序摆一遍，返回摆了几项。控件已经销毁的项跳过。
    int Fill(const Place& place, const Enter& enter = {}) const;

private:
    struct Binding {
        std::vector<QPointer<QWidget>> widgets;
        Step step;
    };
    using Key = std::pair<std::string, std::string>; // 插件 id、贡献 id

    void AddWidget(std::string id, QWidget* widget, std::string_view command);
    void Contribute(std::string id, Plugins::SlotItem item, Binding binding);
    bool BindExisting(std::string_view pluginId, std::string_view id, Binding binding);

    Plugins::SlotRegistry& registry_;
    std::string slot_;
    std::string group_;
    int next_ = 10;
    std::map<Key, Binding, std::less<>> bindings_;
};

} // namespace War3Map::QtPlugins
