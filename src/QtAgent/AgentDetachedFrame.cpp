#include "AgentDetachedFrame.h"

#include "Widgets/DialogReach.h"

#include <QApplication>
#include <QCloseEvent>
#include <QGuiApplication>
#include <QMoveEvent>
#include <QResizeEvent>
#include <QScreen>
#include <QStyle>
#include <QTimer>
#include <QVBoxLayout>
#include <QWindow>

#include <windows.h>

#include <algorithm>

namespace War3Map::Agent {
namespace {

bool OnWindowsPlatform() { return QGuiApplication::platformName() == QStringLiteral("windows"); }

} // namespace

AgentDetachedFrame::AgentDetachedFrame(QWidget* owner) : QWidget(owner, Qt::Window) {
    setObjectName(QStringLiteral("agentDetachedWindow"));
    setWindowTitle(tr("AI 助手"));
    setAttribute(Qt::WA_DeleteOnClose, false);
    // 不参与“最后一个窗口关闭就退出”：主窗口关闭时程序照常退出。
    setAttribute(Qt::WA_QuitOnClose, false);
    setMinimumSize(380, 420);
    layout_ = new QVBoxLayout(this);
    layout_->setContentsMargins(0, 0, 0, 0);
    layout_->setSpacing(0);
}

void AgentDetachedFrame::SetContent(QWidget* content) {
    if (content->parentWidget() != this || content->isWindow()) content->setParent(this, Qt::Widget);
    if (layout_->indexOf(content) < 0) layout_->addWidget(content);
}

void AgentDetachedFrame::ReleaseContent(QWidget* content) {
    layout_->removeWidget(content);
}

void AgentDetachedFrame::PlaceOnce(const QByteArray& savedGeometry, const QSize& fallbackSize) {
    if (placed_) return;
    placed_ = true;
    if (!savedGeometry.isEmpty() && restoreGeometry(savedGeometry)) {
        geometry_ = savedGeometry;
        return;
    }
    QScreen* screen = nullptr;
    if (QWidget* owner = parentWidget()) {
        if (QWindow* handle = owner->window()->windowHandle()) screen = handle->screen();
    }
    if (screen == nullptr) screen = QGuiApplication::primaryScreen();
    const QRect available = screen != nullptr ? screen->availableGeometry() : QRect(0, 0, 1280, 900);
    const QSize size(std::min(fallbackSize.width(), available.width() * 4 / 5),
        std::min(fallbackSize.height(), available.height() * 5 / 6));
    setGeometry(QStyle::alignedRect(Qt::LeftToRight, Qt::AlignCenter, size, available));
}

QByteArray AgentDetachedFrame::Geometry() const {
    return geometry_;
}

bool AgentDetachedFrame::event(QEvent* event) {
    // 显示事件在系统真正显示窗口之前到达，此时原生窗口已建好。
    if (event->type() == QEvent::WinIdChange || event->type() == QEvent::Show) ApplyNativeStyle();
    const bool handled = QWidget::event(event);
    // Qt 显示时会按父控件把主窗口写成系统归属；显示完成后再去掉。
    if (event->type() == QEvent::Show) QTimer::singleShot(0, this, [this] { DropOwner(); });
    if (event->type() == QEvent::WindowBlocked) QTimer::singleShot(0, this, [this] { StayReachable(); });
    return handled;
}

void AgentDetachedFrame::closeEvent(QCloseEvent* event) {
    // 窗口本身不销毁、也不自己隐藏：由宿主统一收起助手，保持呈现状态只有一处真值。
    event->ignore();
    if (closeRequested) closeRequested();
}

void AgentDetachedFrame::moveEvent(QMoveEvent* event) {
    QWidget::moveEvent(event);
    RememberGeometry();
}

void AgentDetachedFrame::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    RememberGeometry();
}

void AgentDetachedFrame::RememberGeometry() {
    if (isVisible() && !isMinimized()) geometry_ = saveGeometry();
}

// 原生窗口刚建好、还没显示时加上 WS_EX_APPWINDOW：系统归属去掉之前也有自己的任务栏按钮，最小化后能从任务栏找回。
void AgentDetachedFrame::ApplyNativeStyle() {
    // internalWinId 不会触发创建原生窗口；还没建好时等下一次。
    const WId id = internalWinId();
    if (!OnWindowsPlatform() || id == 0) return;
    const auto hwnd = reinterpret_cast<HWND>(id);
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((style & WS_EX_APPWINDOW) == 0) SetWindowLongPtrW(hwnd, GWL_EXSTYLE, style | WS_EX_APPWINDOW);
}

void AgentDetachedFrame::DropOwner() {
    QWindow* self = windowHandle();
    if (self == nullptr) return;
    if (self->transientParent() != nullptr) self->setTransientParent(nullptr);
    if (!OnWindowsPlatform()) return;
    const auto hwnd = reinterpret_cast<HWND>(self->winId());
    if (GetWindowLongPtrW(hwnd, GWLP_HWNDPARENT) != 0) SetWindowLongPtrW(hwnd, GWLP_HWNDPARENT, 0);
}

// 触发器的参数窗口开着时，作者常要抄内容给助手：在 Qt 里把这个窗口挂到它名下，就不算被它挡住。
// 只改 Qt 里的从属关系，系统归属不动，前后次序不变；对话框收起后还原。
void AgentDetachedFrame::StayReachable() {
    QWindow* self = windowHandle();
    const auto* dialog = QApplication::activeModalWidget();
    if (self == nullptr || dialog == nullptr || !dialog->property(UiKit::kLeavesAssistantOpen).toBool()) return;
    QWindow* modal = dialog->windowHandle();
    if (modal == nullptr || self->transientParent() == modal || self->isAncestorOf(modal)) return;
    connect(modal, &QWindow::visibleChanged, this, [this](bool visible) { if (!visible) DropOwner(); }, Qt::SingleShotConnection);
    self->setTransientParent(modal);
}

} // namespace War3Map::Agent
