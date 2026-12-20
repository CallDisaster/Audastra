#include "Dock/SideGroup.h"

#include "Dock/ModuleDrag.h"
#include "Icons/SvgIcons.h"

#include <QContextMenuEvent>
#include <QDragEnterEvent>
#include <QMimeData>
#include <QMouseEvent>
#include <QStackedWidget>
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>

namespace War3Map::Shell {

SideTabBar::SideTabBar(QWidget* parent)
    : QTabBar(parent) {
    setObjectName(QStringLiteral("sideTabs"));
    setDocumentMode(true);
    setDrawBase(false);
    setExpanding(false);
    setElideMode(Qt::ElideRight);
    setUsesScrollButtons(true);
}

void SideTabBar::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) {
        pressPos_ = event->position().toPoint();
        pressIndex_ = tabAt(pressPos_);
    }
    QTabBar::mousePressEvent(event);
}

void SideTabBar::mouseMoveEvent(QMouseEvent* event) {
    if (pressIndex_ >= 0 && (event->buttons() & Qt::LeftButton) &&
        PassedDragThreshold(pressPos_, event->position().toPoint())) {
        const int index = pressIndex_;
        pressIndex_ = -1;
        emit DragStarted(index);
        return;
    }
    QTabBar::mouseMoveEvent(event);
}

void SideTabBar::contextMenuEvent(QContextMenuEvent* event) {
    const int index = tabAt(event->pos());
    if (index >= 0) {
        emit MenuRequested(index, event->globalPos());
    }
}

SideGroup::SideGroup(QWidget* parent)
    : QFrame(parent) {
    setObjectName(QStringLiteral("shellSide"));
    setAcceptDrops(true);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    tabs_ = new SideTabBar(this);
    stack_ = new QStackedWidget(this);
    // 标签行：左边模块标签，右边收起按钮；收成窄条时整行改为竖排。
    header_ = new QBoxLayout(QBoxLayout::LeftToRight);
    header_->setContentsMargins(0, 0, 0, 0);
    header_->setSpacing(2);
    collapse_ = new QToolButton(this);
    collapse_->setObjectName(QStringLiteral("sideCollapse"));
    collapse_->setAutoRaise(true);
    collapse_->setIconSize(QSize(14, 14));
    collapse_->setFocusPolicy(Qt::TabFocus);
    connect(collapse_, &QToolButton::clicked, this, [this] { SetCollapsed(!collapsed_); });
    header_->addWidget(tabs_);
    header_->addStretch(1);
    header_->addWidget(collapse_, 0, Qt::AlignTop);
    layout->addLayout(header_);
    layout->addWidget(stack_, 1);
    ApplyCollapsedLook();
    // 窄条里点任一模块图标先展开（当前项不会触发 currentChanged）。
    connect(tabs_, &QTabBar::tabBarClicked, this, [this](int index) {
        if (collapsed_ && index >= 0) SetCollapsed(false);
    });

    connect(tabs_, &QTabBar::currentChanged, this, [this](int index) {
        if (updating_ || index < 0 || index >= static_cast<int>(ids_.size())) {
            return;
        }
        emit ActivateRequested(ids_[static_cast<std::size_t>(index)]);
    });
    connect(tabs_, &SideTabBar::DragStarted, this, [this](int index) {
        if (index < 0 || index >= static_cast<int>(ids_.size())) {
            return;
        }
        const ModuleId id = ids_[static_cast<std::size_t>(index)];
        if (DragModule(tabs_, id) == DragOutcome::Released) {
            emit DetachRequested(id, QCursor::pos());
        }
    });
    connect(tabs_, &SideTabBar::MenuRequested, this, [this](int index, QPoint pos) {
        if (index >= 0 && index < static_cast<int>(ids_.size())) {
            emit MenuRequested(ids_[static_cast<std::size_t>(index)], pos);
        }
    });
}

void SideGroup::SetModules(const std::vector<ModuleId>& ids, const std::vector<QWidget*>& widgets,
    const std::vector<QString>& labels, const std::vector<QIcon>& icons, const std::optional<ModuleId>& active) {
    updating_ = true;
    // 先移除不再属于右侧组的内容（控件由调用方重新安置，不在这里销毁）。
    for (int index = stack_->count() - 1; index >= 0; --index) {
        QWidget* widget = stack_->widget(index);
        if (std::find(widgets.begin(), widgets.end(), widget) == widgets.end()) {
            stack_->removeWidget(widget);
        }
    }
    while (tabs_->count() > 0) {
        tabs_->removeTab(0);
    }
    ids_ = ids;
    labels_ = labels;
    int current = -1;
    for (std::size_t index = 0; index < ids.size(); ++index) {
        if (stack_->indexOf(widgets[index]) < 0) {
            stack_->addWidget(widgets[index]);
        }
        const int tab = tabs_->addTab(icons[index], collapsed_ ? QString() : labels[index]);
        tabs_->setTabToolTip(tab, labels[index]);
        if (active && *active == ids[index]) {
            current = static_cast<int>(index);
        }
    }
    if (current < 0 && !ids.empty()) {
        current = 0;
    }
    if (current >= 0) {
        tabs_->setCurrentIndex(current);
        stack_->setCurrentWidget(widgets[static_cast<std::size_t>(current)]);
    }
    updating_ = false;
}

void SideGroup::SetCollapsed(bool collapsed) {
    if (collapsed_ == collapsed) return;
    collapsed_ = collapsed;
    ApplyCollapsedLook();
    emit CollapsedChanged(collapsed_);
}

void SideGroup::ApplyCollapsedLook() {
    const bool wasUpdating = updating_;
    updating_ = true;
    header_->setDirection(collapsed_ ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
    tabs_->setShape(collapsed_ ? QTabBar::RoundedEast : QTabBar::RoundedNorth);
    for (int index = 0; index < tabs_->count(); ++index) {
        tabs_->setTabText(index, collapsed_ ? QString() : labels_.at(static_cast<std::size_t>(index)));
    }
    stack_->setVisible(!collapsed_);
    (void)header_->setAlignment(collapse_, collapsed_ ? Qt::AlignHCenter : Qt::AlignTop);
    collapse_->setIcon(UiKit::SvgIcon(collapsed_ ? QStringLiteral("lucide/panel-right") : QStringLiteral("lucide/chevron-right")));
    collapse_->setToolTip(collapsed_ ? tr("展开右侧组") : tr("收成窄条"));
    setProperty("collapsed", collapsed_);
    // 窄条样式写在祖先属性选择器里：自身和标签栏都要重新套用样式表。
    for (QWidget* widget : {static_cast<QWidget*>(this), static_cast<QWidget*>(tabs_)}) {
        widget->style()->unpolish(widget);
        widget->style()->polish(widget);
    }
    updating_ = wasUpdating;
}

int SideGroup::DropIndex(QPoint globalPos) const {
    const QPoint local = tabs_->mapFromGlobal(globalPos);
    for (int index = 0; index < tabs_->count(); ++index) {
        const QRect rect = tabs_->tabRect(index);
        if (collapsed_ ? local.y() < rect.center().y() : local.x() < rect.center().x()) {
            return index;
        }
    }
    return tabs_->count();
}

void SideGroup::SetDropHighlight(bool on) {
    if (property("dropTarget").toBool() == on) {
        return;
    }
    setProperty("dropTarget", on);
    style()->unpolish(this);
    style()->polish(this);
}

void SideGroup::dragEnterEvent(QDragEnterEvent* event) {
    if (ModuleFromMime(event->mimeData())) {
        SetDropHighlight(true);
        event->acceptProposedAction();
    }
}

void SideGroup::dragMoveEvent(QDragMoveEvent* event) {
    if (ModuleFromMime(event->mimeData())) {
        event->acceptProposedAction();
    }
}

void SideGroup::dragLeaveEvent(QDragLeaveEvent* event) {
    SetDropHighlight(false);
    QFrame::dragLeaveEvent(event);
}

void SideGroup::dropEvent(QDropEvent* event) {
    SetDropHighlight(false);
    const auto id = ModuleFromMime(event->mimeData());
    if (!id) {
        return;
    }
    event->acceptProposedAction();
    emit ModuleDropped(*id, DropIndex(mapToGlobal(event->position().toPoint())));
}

} // namespace War3Map::Shell
