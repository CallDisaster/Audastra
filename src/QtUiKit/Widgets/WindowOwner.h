#pragma once

class QWidget;

namespace War3Map::UiKit {

// 把一个顶层窗口归到 owner 所在的窗口名下：Windows 让它一直在那个窗口上面，跟着一起最小化。
// owner 给空就去掉归属，点主窗口会盖住它。不重建原生窗口；还没显示过的窗口不处理，显示以后再调一次。
void SetWindowOwner(const QWidget& window, const QWidget* owner);

} // namespace War3Map::UiKit
