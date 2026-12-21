#pragma once
// 按插槽清单建菜单：登记表（Plugins::SlotRegistry）里只有清单，这里把每一项和它的 QAction（或建 QAction 的函数）对上，
// 再按清单的显示顺序填进 QMenu。内置模块的菜单项和以后插件贡献的菜单项走的是同一个 Populate。
// 分组之间的分隔线由这里统一加：前后两组都有项加进了菜单才加一条，登记的一方不自己加分隔线。

#include "War3MapCore/Plugins/SlotRegistry.h"

#include <QPointer>
#include <QString>
#include <QVariantMap>

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

class QAction;
class QBoxLayout;
class QMenu;
class QPushButton;
class QWidget;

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
    // 页头按钮条上的按钮（插件用）：条的主人用 ShowButtons 把它们摆出来。点下去时 run 拿到这一页当时的上下文。
    struct Button {
        QString text, toolTip, objectName;
        std::function<void(const SlotContext& context)> run;
    };
    [[nodiscard]] Status AddButton(std::string_view slot, std::string_view group, int order, std::string id, Button button,
        Plugins::SlotItem describe, std::string_view pluginId);
    // previous：显示顺序里排在它前面的那个插件按钮，没有时为空。
    using PlaceButton = std::function<void(QPushButton* button, QPushButton* previous)>;
    // 把插槽里登记的按钮建成 owner 的子控件，逐个交给 place 摆放；以后登记和移除的随时跟上。
    // owner 销毁后自动停止。context 在点下去时调用。
    void ShowButtons(std::string_view slot, QWidget* owner, std::function<SlotContext()> context, PlaceButton place);
    // 常用的摆法：依次放在 layout 里 anchor 的后面。
    [[nodiscard]] static PlaceButton PlaceAfter(QBoxLayout* layout, QWidget* anchor);
    // 停用插件时移除它登记的项（清单和这里的对应一起移除）。
    void RemovePlugin(std::string_view pluginId);

    // 把插槽里的项按显示顺序加到 menu 末尾，返回加进去的动作数（不含宿主加的组间分隔线）。上下文项拿到 context。
    int Populate(QMenu& menu, std::string_view slot, const SlotContext& context = {}) const;
    // 插槽里的固定项，按显示顺序（页头按钮条自己决定怎么摆）。
    [[nodiscard]] std::vector<QAction*> Actions(std::string_view slot) const;

    [[nodiscard]] const Plugins::SlotRegistry& Registry() const noexcept { return registry_; }
    // 同一张登记表，给摆按钮条和面板的 SlotLayout 用（模块经这个宿主拿到登记表）。
    [[nodiscard]] Plugins::SlotRegistry& Slots() noexcept { return registry_; }

private:
    struct Binding {
        QAction* action = nullptr;
        Build build;
        std::shared_ptr<const Button> button;
    };
    // 一条按钮条：主人、怎么摆，以及已经建出来的按钮。
    struct ButtonBar {
        std::string slot;
        QPointer<QWidget> owner;
        std::function<SlotContext()> context;
        PlaceButton place;
        std::map<std::pair<std::string, std::string>, QPointer<QPushButton>> shown; // 插件、贡献 id
    };
    using Key = std::tuple<std::string, std::string, std::string>; // 插槽、插件、贡献 id

    [[nodiscard]] Status Add(std::string_view slot, std::string_view pluginId, std::string id, Plugins::SlotItem item, Binding binding);

    Plugins::SlotRegistry& registry_;
    std::map<Key, Binding, std::less<>> bindings_;
    std::vector<ButtonBar> bars_;
    void SyncButtons(ButtonBar& bar);
    void SyncBars();
};

// 右键菜单里“选中以后要做的事”。内置模块原来的写法是先 exec、再按返回的动作去做事；菜单项登记到插槽以后分散在各自的
// Build 里，用它保留同样的时序：Build 里 Bind，exec 返回后 Run。没有 Bind 过的动作（比如直接连了 triggered 的）不受影响。
class MenuRuns final {
public:
    QAction* Bind(QAction* action, std::function<void()> run);
    // 运行 chosen 登记的处理函数（没登记过就什么都不做），并清空。
    void Run(const QAction* chosen);
    void Clear() noexcept { runs_.clear(); }
    [[nodiscard]] bool Empty() const noexcept { return runs_.empty(); }
    // 登记过的动作和处理函数，按登记的先后。
    [[nodiscard]] const std::vector<std::pair<const QAction*, std::function<void()>>>& Bound() const noexcept { return runs_; }

private:
    std::vector<std::pair<const QAction*, std::function<void()>>> runs_;
};

// 模块拿插槽宿主的入口。组装处给每个模块注入同一个宿主；单独建模块时（模块自己的测试）没人注入，
// 就用自带的一份（同样定义了编辑器的全部插槽），模块的菜单照常能用。注入要在第一次取用之前。
class SlotMenusHandle final {
public:
    SlotMenusHandle();
    ~SlotMenusHandle();
    SlotMenusHandle(const SlotMenusHandle&) = delete;
    SlotMenusHandle& operator=(const SlotMenusHandle&) = delete;

    void Attach(SlotMenus* shared);
    [[nodiscard]] SlotMenus& Get();

private:
    struct Own;
    SlotMenus* shared_ = nullptr;
    std::unique_ptr<Own> own_;
};

} // namespace War3Map::QtPlugins
