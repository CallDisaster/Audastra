#include "SlotMenus.h"

#include "War3MapCore/Plugins/CoreSlots.h"

#include <QAction>
#include <QBoxLayout>
#include <QMenu>
#include <QPushButton>

#include <utility>

namespace War3Map::QtPlugins {

Status SlotMenus::Add(std::string_view slot, std::string_view pluginId, std::string id, Plugins::SlotItem item, Binding binding) {
    Key key{std::string(slot), std::string(pluginId), id};
    auto status = registry_.Contribute(slot, std::string(pluginId), std::move(id), std::move(item));
    if (status.Succeeded()) bindings_.insert_or_assign(std::move(key), std::move(binding));
    return status;
}

Status SlotMenus::AddAction(std::string_view slot, std::string_view group, int order, std::string id, QAction* action,
    std::string_view command, std::string_view pluginId) {
    if (!action)
        return Status::Failure("Plugins", "SLOT_ITEM_ACTION_MISSING", "“" + id + "”没有给出动作。");
    Plugins::SlotItem item;
    item.group = std::string(group);
    item.order = order;
    item.title = action->text().toStdString();
    item.objectName = action->objectName().toStdString();
    item.command = std::string(command);
    return Add(slot, pluginId, std::move(id), std::move(item), Binding{action, {}, {}});
}

Status SlotMenus::AddBuilder(std::string_view slot, std::string_view group, int order, std::string id, Build build,
    Plugins::SlotItem describe, std::string_view pluginId) {
    if (!build)
        return Status::Failure("Plugins", "SLOT_ITEM_ACTION_MISSING", "“" + id + "”没有给出建菜单项的函数。");
    describe.group = std::string(group);
    describe.order = order;
    return Add(slot, pluginId, std::move(id), std::move(describe), Binding{nullptr, std::move(build), {}});
}

Status SlotMenus::AddButton(std::string_view slot, std::string_view group, int order, std::string id, Button button,
    Plugins::SlotItem describe, std::string_view pluginId) {
    if (!button.run)
        return Status::Failure("Plugins", "SLOT_ITEM_ACTION_MISSING", "“" + id + "”没有给出按钮要做的事。");
    describe.group = std::string(group);
    describe.order = order;
    Binding binding;
    binding.button = std::make_shared<const Button>(std::move(button));
    auto status = Add(slot, pluginId, std::move(id), std::move(describe), std::move(binding));
    if (status.Succeeded()) SyncBars();
    return status;
}

SlotMenus::PlaceButton SlotMenus::PlaceAfter(QBoxLayout* layout, QWidget* anchor) {
    return [layout, anchor](QPushButton* button, QPushButton* previous) {
        layout->insertWidget(layout->indexOf(previous ? previous : anchor) + 1, button);
    };
}

void SlotMenus::ShowButtons(std::string_view slot, QWidget* owner, std::function<SlotContext()> context, PlaceButton place) {
    bars_.push_back(ButtonBar{std::string(slot), owner, std::move(context), std::move(place), {}});
    SyncButtons(bars_.back());
}

void SlotMenus::SyncBars() {
    std::erase_if(bars_, [](const ButtonBar& bar) { return bar.owner.isNull(); });
    for (auto& bar : bars_) SyncButtons(bar);
}

void SlotMenus::SyncButtons(ButtonBar& bar) {
    if (bar.owner.isNull()) return;
    std::map<std::pair<std::string, std::string>, QPointer<QPushButton>> wanted;
    QPushButton* previous = nullptr;
    for (const auto& entry : registry_.Ordered(bar.slot)) {
        const auto found = bindings_.find(Key{bar.slot, entry.pluginId, entry.id});
        if (found == bindings_.end() || !found->second.button) continue;
        const std::pair key{entry.pluginId, entry.id};
        if (const auto shown = bar.shown.find(key); shown != bar.shown.end() && shown->second) {
            previous = shown->second;
            wanted.emplace(key, shown->second);
            continue;
        }
        const auto definition = found->second.button;
        auto* button = new QPushButton(definition->text, bar.owner);
        button->setObjectName(definition->objectName);
        if (!definition->toolTip.isEmpty()) button->setToolTip(definition->toolTip);
        QObject::connect(button, &QPushButton::clicked, button, [definition, context = bar.context] {
            definition->run(context ? context() : SlotContext{});
        });
        if (bar.place) bar.place(button, previous);
        previous = button;
        wanted.emplace(key, button);
    }
    for (auto& [key, button] : bar.shown)
        if (button && !wanted.contains(key)) { button->hide(); button->deleteLater(); }
    bar.shown = std::move(wanted);
}

void SlotMenus::RemovePlugin(std::string_view pluginId) {
    registry_.RemovePlugin(pluginId);
    std::erase_if(bindings_, [&](const auto& pair) { return std::get<1>(pair.first) == pluginId; });
    SyncBars();
}

int SlotMenus::Populate(QMenu& menu, std::string_view slot, const SlotContext& context) const {
    int shown = 0;
    // 上一个加进来的项所在的分组；换组时在新组第一项前面插一条分隔线。
    const std::string* previousGroup = nullptr;
    for (const auto& entry : registry_.Ordered(slot)) {
        const auto found = bindings_.find(Key{std::string(slot), entry.pluginId, entry.id});
        if (found == bindings_.end()) continue;
        const qsizetype before = menu.actions().size();
        if (found->second.action) menu.addAction(found->second.action);
        else if (found->second.build) found->second.build(menu, context);
        else continue;
        const QList<QAction*> actions = menu.actions();
        if (actions.size() <= before) continue;
        // 分隔线按“加进来的项”算，不看当时显不显示：固定菜单里的项以后可能再显示出来，
        // 整组都隐藏时多出来的分隔线由 QMenu 自己折叠掉。
        if (previousGroup && *previousGroup != entry.item.group) menu.insertSeparator(actions.at(before));
        previousGroup = &entry.item.group;
        shown += static_cast<int>(actions.size() - before);
    }
    return shown;
}

std::vector<QAction*> SlotMenus::Actions(std::string_view slot) const {
    std::vector<QAction*> actions;
    for (const auto& entry : registry_.Ordered(slot)) {
        const auto found = bindings_.find(Key{std::string(slot), entry.pluginId, entry.id});
        if (found != bindings_.end() && found->second.action) actions.push_back(found->second.action);
    }
    return actions;
}

QAction* MenuRuns::Bind(QAction* action, std::function<void()> run) {
    if (action && run) runs_.emplace_back(action, std::move(run));
    return action;
}

void MenuRuns::Run(const QAction* chosen) {
    // 先取走再运行：处理函数里可能再弹一次菜单。
    const auto runs = std::exchange(runs_, {});
    if (!chosen) return;
    for (const auto& [action, run] : runs) {
        if (action == chosen) {
            run();
            return;
        }
    }
}

struct SlotMenusHandle::Own {
    Plugins::SlotRegistry registry;
    SlotMenus menus{registry};
};

SlotMenusHandle::SlotMenusHandle() = default;
SlotMenusHandle::~SlotMenusHandle() = default;

void SlotMenusHandle::Attach(SlotMenus* shared) {
    // 已经用自带的那份登记过东西再换宿主，登记就丢了：这是组装顺序写错。
    if (own_) qFatal("slot menus attached after first use");
    shared_ = shared;
}

SlotMenus& SlotMenusHandle::Get() {
    if (shared_) return *shared_;
    if (!own_) {
        own_ = std::make_unique<Own>();
        if (const auto status = Plugins::DefineCoreSlots(own_->registry); !status.Succeeded())
            qFatal("slot table: %s", status.diagnostics.empty() ? "definition failed" : status.diagnostics.front().message.c_str());
    }
    return own_->menus;
}

} // namespace War3Map::QtPlugins
