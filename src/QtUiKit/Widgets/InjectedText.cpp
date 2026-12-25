#include "Widgets/InjectedText.h"

#include <QAbstractNativeEventFilter>
#include <QCoreApplication>
#include <QObject>

#include <Windows.h>

#include <utility>

namespace War3Map::UiKit {
namespace {
class InjectedText final : public QObject, public QAbstractNativeEventFilter {
public:
    using QObject::QObject;
    bool nativeEventFilter(const QByteArray& type, void* message, qintptr* result) override {
        // 按键从队列里取出来时没有 result，这时 Qt 还没处理它。
        if (result || type != "windows_generic_MSG") return false;
        const auto& key = *static_cast<const MSG*>(message);
        const bool down = key.message == WM_KEYDOWN;
        if ((!down && key.message != WM_KEYUP) || key.wParam != VK_PACKET) return false;
        // 灌进来的字不会“按着不放”：上一个字还没松开，就是那次松开被吞了。
        if (std::exchange(held_, down) && down) SendMessageW(key.hwnd, WM_KEYUP, VK_PACKET, static_cast<LPARAM>(0xC0000001));
        return false;
    }

private:
    bool held_ = false;
};
} // namespace

void AcceptInjectedText(QCoreApplication& application) {
    application.installNativeEventFilter(new InjectedText(&application));
}

} // namespace War3Map::UiKit
