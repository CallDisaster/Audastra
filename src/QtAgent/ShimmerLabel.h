#pragma once

#include <QColor>
#include <QElapsedTimer>
#include <QLabel>
#include <QTimer>

namespace War3Map::Agent {

// 单行标签：放不下时末尾省略、悬停显示全文；运行中在文字上循环扫过一道高光（对应 DSH 的 TextShimmer）。
// text() 始终是完整文本；减少动画时只显示静态文字。
class ShimmerLabel final : public QLabel {
    Q_OBJECT

public:
    explicit ShimmerLabel(QWidget* parent = nullptr);
    explicit ShimmerLabel(const QString& text, QWidget* parent = nullptr);

    void SetActive(bool active);
    [[nodiscard]] bool Active() const noexcept { return active_; }
    void SetReducedMotion(bool reduced);
    // 高光颜色；不设置时按文字颜色自动取更亮（浅色主题取更深）的一档。
    void SetHighlightColor(const QColor& color);
    [[nodiscard]] QSize minimumSizeHint() const override;
    [[nodiscard]] bool IsElided() const;
    // 当前是否在扫光（可见、激活且允许动画）；测试与布局诊断用。
    [[nodiscard]] bool Animating() const { return animation_.isActive(); }

protected:
    bool event(QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    void UpdateAnimation();
    [[nodiscard]] QColor Highlight() const;

    bool active_ = false;
    bool reduced_ = false;
    QColor highlight_;
    QTimer animation_;
    QElapsedTimer clock_;
};

} // namespace War3Map::Agent
