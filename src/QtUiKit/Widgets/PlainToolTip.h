#pragma once

#include <QString>

class QApplication;
class QPoint;
class QWidget;

namespace War3Map::UiKit {

// 名称和说明可能来自别人的地图或别人的电脑。Qt 会把像“<img …>”这样的文字当成排版，
// 鼠标一停就去读里面写的地址；写成网络路径时，Windows 还可能把登录凭据的散列发过去。

// 按纯文字显示用的写法，给 setToolTip、ToolTipRole 和提示框用。普通文字原样返回。
[[nodiscard]] QString PlainToolTip(const QString& text);
void ShowPlainToolTip(const QPoint& globalPosition, const QString& text, QWidget* widget);
// 整个程序的提示都先过一遍：只有编辑器自己用的那几种不取外部内容的排版照常显示，其余按纯文字。启动时装一次。
void GuardToolTips(QApplication& application);

} // namespace War3Map::UiKit
