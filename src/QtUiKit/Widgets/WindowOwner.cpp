#include "Widgets/WindowOwner.h"

#include <QGuiApplication>
#include <QWidget>
#include <QWindow>

#include <windows.h>

namespace War3Map::UiKit {

void SetWindowOwner(const QWidget& window, const QWidget* owner) {
    QWindow* self = window.windowHandle();
    if (self == nullptr) return;
    QWindow* above = owner != nullptr ? owner->window()->windowHandle() : nullptr;
    if (self->transientParent() != above) self->setTransientParent(above);
    // Qt 只在显示时把 transientParent 写成系统归属；已显示的窗口直接改系统归属。
    if (QGuiApplication::platformName() != QStringLiteral("windows")) return;
    const auto hwnd = reinterpret_cast<HWND>(self->winId());
    const auto ownerHwnd = above != nullptr ? reinterpret_cast<HWND>(above->winId()) : nullptr;
    if (reinterpret_cast<HWND>(GetWindowLongPtrW(hwnd, GWLP_HWNDPARENT)) != ownerHwnd)
        SetWindowLongPtrW(hwnd, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(ownerHwnd));
}

} // namespace War3Map::UiKit
