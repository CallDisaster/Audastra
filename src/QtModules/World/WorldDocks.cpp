// 世界页停靠面板的开关：工具条上的按钮、“面板”菜单和面板自己的 ✗ 说的是同一件事，关掉的面板点一下就回到原来的位置。
#include "WorldModule.h"
#include "WorldAssetBrowser.h"
#include "Icons/SvgIcons.h"

#include <QAction>
#include <QDockWidget>
#include <QMainWindow>
#include <QMenu>
#include <QPushButton>
#include <QSignalBlocker>

#include <map>

namespace War3Map::Modules {
namespace {
// 面板现在看得见：没关掉，也没有被同一组的别的标签挡在后面（Qt 把后面的挪到画面外）。
bool InFront(const QDockWidget& dock) {
    return !dock.isHidden() && (dock.isFloating() || (dock.geometry().right() >= 0 && dock.geometry().bottom() >= 0));
}
} // namespace

void WorldModule::AddDefaultDock(QDockWidget* dock, Qt::DockWidgetArea area, bool tabbed) {
    defaultDocks_.push_back({dock, area, tabbed});
    // 关掉、切标签、浮动和恢复布局都会改变看得见的面板；等 Qt 排好再看。
    const auto changed = [this, dock = QPointer(dock)] {
        // 关掉的浮动面板先放回停靠的位置（仍然关着）：再打开时回到原处，不会又飘在外面找不到。
        if (dock && dock->isHidden() && dock->isFloating()) dock->setFloating(false);
        SyncDockButtons();
    };
    connect(dock, &QDockWidget::visibilityChanged, this, changed, Qt::QueuedConnection);
    connect(dock->toggleViewAction(), &QAction::toggled, this, changed, Qt::QueuedConnection);
}

void WorldModule::ShowDock(QDockWidget* dock) {
    if (!dock) return;
    if (dock->isHidden() && dock->isFloating()) dock->setFloating(false);
    dock->show();
    dock->raise();
}

void WorldModule::ToggleDock(QDockWidget* dock) {
    if (!dock) return;
    if (InFront(*dock)) dock->close();
    else ShowDock(dock); // 关着的打开，挡在后面的翻到前面
    SyncDockButtons();
}

void WorldModule::SyncDockButtons() {
    for (const auto& [button, dock] : {std::pair{outlinerToggle_, toolDock_}, std::pair{inspectorToggle_, inspectorDock_}}) {
        if (!button || !dock) continue;
        const QSignalBlocker blocker(button);
        button->setChecked(InFront(*dock));
    }
}

void WorldModule::SizeDefaultDocks() {
    worldDockHost_->resizeDocks({toolDock_, inspectorDock_}, {264, 292}, Qt::Horizontal);
}

void WorldModule::ResetDocks() {
    std::map<Qt::DockWidgetArea, QDockWidget*> first; // 每一侧的第一个面板，叠在一起时显示它
    for (const auto& [dock, area, tabbed] : defaultDocks_) {
        if (!dock) continue;
        dock->setFloating(false);
        worldDockHost_->addDockWidget(area, dock);
        const auto [anchor, added] = first.try_emplace(area, dock);
        if (!added && tabbed) worldDockHost_->tabifyDockWidget(anchor->second, dock);
        dock->show();
    }
    for (const auto& [area, dock] : first) dock->raise();
    SizeDefaultDocks();
    SyncDockButtons();
}

QPushButton* WorldModule::BuildPanelMenu(QWidget* parent) {
    auto* button = new QPushButton(UiKit::SvgIcon(QStringLiteral("lucide/panel-top")), tr("面板"), parent);
    button->setObjectName(QStringLiteral("worldPanelMenu"));
    button->setProperty("worldToggle", true);
    button->setProperty("menuButton", true);
    button->setIconSize(QSize(14, 14));
    button->setCursor(Qt::PointingHandCursor);
    button->setToolTip(tr("打开或关闭世界页的面板"));
    auto* menu = new QMenu(button);
    button->setMenu(menu);
    connect(menu, &QMenu::aboutToShow, this, [this, menu] {
        menu->clear();
        for (const auto& entry : defaultDocks_) {
            if (!entry.dock) continue;
            auto* action = menu->addAction(entry.dock->windowTitle());
            action->setCheckable(true);
            action->setChecked(InFront(*entry.dock)); // 和工具条的按钮同一个说法：挡在后面的点一下是翻到前面
            connect(action, &QAction::triggered, this, [this, dock = entry.dock] { ToggleDock(dock); });
        }
        menu->addSeparator();
        connect(menu->addAction(tr("恢复默认布局")), &QAction::triggered, this, &WorldModule::ResetDocks);
    });
    return button;
}

} // namespace War3Map::Modules
