#pragma once

#include <QByteArray>
#include <QWidget>

#include <functional>

class QVBoxLayout;

namespace War3Map::Agent {

// 助手的独立窗口：系统标题栏（拖动、缩放、贴靠、最小化/最大化/关闭都由系统提供）。
// 在 Qt 里仍是主窗口的子对象（随主窗口销毁、沿用主窗口字体与调色板），但显示后去掉系统归属：
// 点主窗口不会把它一起提前、不随主窗口最小化，任务栏有自己的按钮。
// 关闭按钮不销毁窗口，只通知宿主收起助手；会话与后台任务照常继续。
class AgentDetachedFrame final : public QWidget {
    Q_OBJECT

public:
    explicit AgentDetachedFrame(QWidget* owner);

    // 装入、取出会话视图；视图始终是普通子控件，不会自己变成顶层窗口。
    void SetContent(QWidget* content);
    void ReleaseContent(QWidget* content);

    // 第一次显示前放到保存的位置；保存的位置不可用时按 fallbackSize 放在 owner 所在屏幕中央。
    void PlaceOnce(const QByteArray& savedGeometry, const QSize& fallbackSize);
    // 当前的位置大小（最小化时返回上一次正常显示的值）。
    [[nodiscard]] QByteArray Geometry() const;

    std::function<void()> closeRequested;

protected:
    bool event(QEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
    void moveEvent(QMoveEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    void RememberGeometry();
    void ApplyNativeStyle();
    void DropOwner();
    void StayReachable();

    QVBoxLayout* layout_ = nullptr;
    QByteArray geometry_;
    bool placed_ = false;
};

} // namespace War3Map::Agent
