#pragma once

#include <QElapsedTimer>
#include <QPointer>
#include <QStringList>
#include <QWidget>

#include <atomic>
#include <memory>

class QTimer;

namespace War3Map::UiKit {

// 打开地图这类长操作的进度卡：一个不抢焦点、不接收输入的小工具窗口，属于 owner 的顶层窗口，居中浮在上面
// （用独立窗口而不是子控件，世界页的原生渲染窗口也盖得住）。进度按阶段分段显示，当前阶段里有一道
// 来回走的光带，表示仍在工作。
//
// 两种推进方式：
//   - 界面线程上一段段同步工作之间调 SetStage：立即同步重绘，界面线程被占用时进度照样前进；
//   - 工作线程只写 StageSink() 返回的原子量，卡片的动画定时器在事件循环里读取（不跨线程碰控件）。
// 操作很快（不到 kShowDelayMs）时卡片不出现。
class LoadingCard final : public QWidget {
    Q_OBJECT
public:
    LoadingCard(QWidget* owner, QString title, QStringList stages);
    ~LoadingCard() override;

    // 界面线程：进入第 index 个阶段（只前进不后退），并立即重绘。
    void SetStage(int index);
    // 界面线程：阶段下面的一行补充说明，空串清除。
    void SetDetail(const QString& text);
    [[nodiscard]] std::shared_ptr<std::atomic<int>> StageSink() const { return sink_; }
    [[nodiscard]] const QString& Title() const noexcept { return title_; }
    [[nodiscard]] int Stage() const noexcept { return stage_; }
    [[nodiscard]] int StageCount() const noexcept { return static_cast<int>(stages_.size()); }
    // 暂时让开（例如弹出确认框前），Resume 后按已用时间决定是否立即出现。
    void Suspend();
    void Resume();

    static constexpr int kShowDelayMs = 200;

protected:
    void paintEvent(QPaintEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void Tick();
    void Place();
    void ShowIfDue();
    QPointer<QWidget> owner_;
    QString title_;
    QStringList stages_;
    QString detail_;
    std::shared_ptr<std::atomic<int>> sink_ = std::make_shared<std::atomic<int>>(0);
    int stage_ = 0;
    double sweep_ = 0.0;
    QElapsedTimer clock_;
    QTimer* timer_ = nullptr;
    bool suspended_ = false;
};

} // namespace War3Map::UiKit
