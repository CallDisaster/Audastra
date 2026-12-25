#pragma once

class QCoreApplication;

namespace War3Map::UiKit {

// 远程桌面、语音输入、手机打字这类工具把字一个个“灌”进窗口（VK_PACKET），每个字都有按下和松开。
// 中文输入法会吞掉全角标点的松开，Qt 就以为那个键一直按着：下一个字来了，又打一遍标点，把那个字丢掉。
// 这里替它补上那次松开。启动时装一次。
void AcceptInjectedText(QCoreApplication& application);

} // namespace War3Map::UiKit
