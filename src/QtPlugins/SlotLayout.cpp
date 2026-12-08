#include "SlotLayout.h"

#include <QAbstractButton>

namespace War3Map::QtPlugins {

SlotLayout& SlotLayout::Group(std::string_view group) {
    group_ = std::string(group);
    next_ = 10;
    return *this;
}

void SlotLayout::Contribute(std::string id, Plugins::SlotItem item, Binding binding) {
    item.group = group_;
    item.order = next_;
    next_ += 10;
    Key key{"core", id};
    const auto status = registry_.Contribute(slot_, "core", std::move(id), std::move(item));
    // 内置项登记不上是这张表自己写错了（id 重复、分组名不对），第一次建页面就暴露。
    if (!status.Succeeded())
        qFatal("slot %s: %s", slot_.c_str(),
            status.diagnostics.empty() ? "registration failed" : status.diagnostics.front().message.c_str());
    bindings_.insert_or_assign(std::move(key), std::move(binding));
}

void SlotLayout::AddWidget(std::string id, QWidget* widget, std::string_view command) {
    if (!widget) qFatal("slot %s: item %s has no widget", slot_.c_str(), id.c_str());
    Plugins::SlotItem item;
    if (const auto* button = qobject_cast<const QAbstractButton*>(widget)) item.title = button->text().toStdString();
    item.objectName = widget->objectName().toStdString();
    item.command = std::string(command);
    Binding binding;
    binding.widgets.emplace_back(widget);
    Contribute(std::move(id), std::move(item), std::move(binding));
}

void SlotLayout::AddStep(std::string id, Plugins::SlotItem describe, Step step) {
    if (!step) qFatal("slot %s: item %s has nothing to run", slot_.c_str(), id.c_str());
    Binding binding;
    binding.step = std::move(step);
    Contribute(std::move(id), std::move(describe), std::move(binding));
}

bool SlotLayout::BindExisting(std::string_view pluginId, std::string_view id, Binding binding) {
    const auto* slot = registry_.Find(slot_);
    if (!slot || !slot->items.Find(pluginId, id)) return false;
    bindings_.insert_or_assign(Key{std::string(pluginId), std::string(id)}, std::move(binding));
    return true;
}

bool SlotLayout::Bind(std::string_view pluginId, std::string_view id, std::initializer_list<QWidget*> widgets) {
    Binding binding;
    for (QWidget* widget : widgets) {
        if (widget) binding.widgets.emplace_back(widget);
    }
    return BindExisting(pluginId, id, std::move(binding));
}

bool SlotLayout::BindStep(std::string_view pluginId, std::string_view id, Step step) {
    if (!step) return false;
    Binding binding;
    binding.step = std::move(step);
    return BindExisting(pluginId, id, std::move(binding));
}

int SlotLayout::Fill(const Place& place, const Enter& enter) const {
    int placed = 0;
    // 上一个摆出来的项所在的分组；换组时先告诉主人。
    const std::string* previousGroup = nullptr;
    for (const auto& entry : registry_.Ordered(slot_)) {
        const auto found = bindings_.find(Key{entry.pluginId, entry.id});
        if (found == bindings_.end()) continue;
        const Binding& binding = found->second;
        bool live = static_cast<bool>(binding.step);
        for (const auto& widget : binding.widgets) live = live || !widget.isNull();
        if (!live) continue;
        if (enter && (!previousGroup || *previousGroup != entry.item.group)) enter(entry.item.group);
        previousGroup = &entry.item.group;
        if (binding.step) binding.step();
        for (const auto& widget : binding.widgets) {
            if (widget && place) place(widget);
        }
        ++placed;
    }
    return placed;
}

} // namespace War3Map::QtPlugins
