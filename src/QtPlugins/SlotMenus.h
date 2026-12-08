#pragma once
// 按插槽清单建菜单：登记表（Plugins::SlotRegistry）里只有清单，这里把每一项和它的 QAction（或建 QAction 的函数）对上，
// 再按清单的显示顺序填进 QMenu。内置模块的菜单项和以后插件贡献的菜单项走的是同一个 Populate。
// 分组之间的分隔线由这里统一加：前后两组都有项加进了菜单才加一条，登记的一方不自己加分隔线。

#include "War3MapCore/Plugins/SlotRegistry.h"

#include <QVariantMap>

#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

class QAction;
class QMenu;

namespace War3Map::QtPlugins {

// 传给上下文项的数据：字段名 → 值。只放稳定 id、序号和修订号，不放指针和控件；字段名要在插槽契约的 context 里。
using SlotContext = QVariantMap;

class SlotMenus final {
public:
    // 弹出菜单时调用：往 menu 末尾加自己的项（普通项、勾选项、子菜单；可以不止一项）；
    // 这个上下文下不显示就什么都不加。和别的分组之间的分隔线由宿主加，自己不用管。
    using Build = std::function<void(QMenu& menu, const SlotContext& context)>;

    explicit SlotMenus(Plugins::SlotRegistry& registry) : registry_(registry) {}
    SlotMenus(const SlotMenus&) = delete;
    SlotMenus& operator=(const SlotMenus&) = delete;

    // 固定项：动作已经建好，所有权不变。清单里的标题和 objectName 取自动作；command 是它绑定的命令 id（没有就留空）。
    [[nodiscard]] Status AddAction(std::string_view slot, std::string_view group, int order, std::string id, QAction* action,
        std::string_view command = {}, std::string_view pluginId = "core");
    // 上下文项：每次弹出时现建。describe 里可以写标题、objectName、命令和显示条件，供导出核对。
    [[nodiscard]] Status AddBuilder(std::string_view slot, std::string_view group, int order, std::string id, Build build,
        Plugins::SlotItem describe = {}, std::string_view pluginId = "core");
    // 停用插件时移除它登记的项（清单和这里的对应一起移除）。
    void RemovePlugin(std::string_view pluginId);

    // 把插槽里的项按显示顺序加到 menu 末尾，返回加进去的动作数（不含宿主加的组间分隔线）。上下文项拿到 context。
    int Populate(QMenu& menu, std::string_view slot, const SlotContext& context = {}) const;
    // 插槽里的固定项，按显示顺序（页头按钮条自己决定怎么摆）。
    [[nodiscard]] std::vector<QAction*> Actions(std::string_view slot) const;

    [[nodiscard]] const Plugins::SlotRegistry& Registry() const noexcept { return registry_; }

private:
    struct Binding {
        QAction* action = nullptr;
        Build build;
    };
    using Key = std::tuple<std::string, std::string, std::string>; // 插槽、插件、贡献 id

    [[nodiscard]] Status Add(std::string_view slot, std::string_view pluginId, std::string id, Plugins::SlotItem item, Binding binding);

    Plugins::SlotRegistry& registry_;
    std::map<Key, Binding, std::less<>> bindings_;
};

} // namespace War3Map::QtPlugins
