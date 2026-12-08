#include "SlotMenus.h"

#include <QAction>
#include <QMenu>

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
    return Add(slot, pluginId, std::move(id), std::move(item), Binding{action, {}});
}

Status SlotMenus::AddBuilder(std::string_view slot, std::string_view group, int order, std::string id, Build build,
    Plugins::SlotItem describe, std::string_view pluginId) {
    if (!build)
        return Status::Failure("Plugins", "SLOT_ITEM_ACTION_MISSING", "“" + id + "”没有给出建菜单项的函数。");
    describe.group = std::string(group);
    describe.order = order;
    return Add(slot, pluginId, std::move(id), std::move(describe), Binding{nullptr, std::move(build)});
}

void SlotMenus::RemovePlugin(std::string_view pluginId) {
    registry_.RemovePlugin(pluginId);
    std::erase_if(bindings_, [&](const auto& pair) { return std::get<1>(pair.first) == pluginId; });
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
        else found->second.build(menu, context);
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

} // namespace War3Map::QtPlugins
