#pragma once

#include <QElapsedTimer>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QWidget>

#include <functional>

class QFrame;
class QThread;
class QTimer;
class QVBoxLayout;

namespace War3Map::UiKit {

// 进程内的后台任务登记处：打开地图后在后台继续加载的地形、模型、资源索引、小地图等都在这里报到，
// 状态栏的 BackgroundTaskIndicator 据此显示“后台还在忙什么”（类似 VS 左下角的后台任务）。
// 只用于显示，不参与业务状态、取消或排队。任何线程都可以调用：不在界面线程时排队转到界面线程执行。
class BackgroundTasks final : public QObject {
    Q_OBJECT
public:
    struct Task {
        quint64 id = 0;
        QString title;
        QString detail;
        double fraction = -1.0; // <0 不确定进度
        qint64 startedMs = 0;   // 相对进程计时器
    };

    [[nodiscard]] static BackgroundTasks& Global();

    // 登记一项后台工作，返回编号；End 之前一直显示。
    quint64 Begin(const QString& title, const QString& detail = {});
    // fraction 取 0..1；小于 0 表示进度未知。detail 为空时保留原说明。
    void Update(quint64 id, double fraction, const QString& detail = {});
    void End(quint64 id);
    // 界面线程读取。
    [[nodiscard]] QList<Task> Tasks() const { return tasks_; }
    [[nodiscard]] qint64 NowMs() const { return clock_.elapsed(); }

signals:
    void Changed();

private:
    BackgroundTasks();
    void Post(std::function<void()> work);
    QList<Task> tasks_;
    QElapsedTimer clock_;
};

// 跟着作用域走的一项后台工作：析构或 End 时从登记处移除。可移动，不可复制。
class BackgroundTask {
public:
    BackgroundTask() = default;
    explicit BackgroundTask(const QString& title, const QString& detail = {});
    ~BackgroundTask();
    BackgroundTask(BackgroundTask&& other) noexcept;
    BackgroundTask& operator=(BackgroundTask&& other) noexcept;
    BackgroundTask(const BackgroundTask&) = delete;
    BackgroundTask& operator=(const BackgroundTask&) = delete;

    void Update(double fraction, const QString& detail = {});
    void End();
    [[nodiscard]] bool Active() const noexcept { return id_ != 0; }

private:
    quint64 id_ = 0;
};

// 把一个工作线程登记成一项后台任务：线程结束（finished）时自动移除。界面线程调用，在 start() 前后均可。
void TrackThread(QThread* worker, const QString& title, const QString& detail = {});

// 状态栏上的后台任务指示：没有任务时隐藏；有任务时显示一道走动的细进度和“正在…（另 N 项）”，
// 点一下弹出全部任务的列表。很快结束的任务（不到 kShowDelayMs）不出现，免得闪一下。
class BackgroundTaskIndicator final : public QWidget {
    Q_OBJECT
public:
    explicit BackgroundTaskIndicator(QWidget* parent = nullptr);
    [[nodiscard]] QSize sizeHint() const override;
    static constexpr int kShowDelayMs = 300;

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;

private:
    void Refresh();
    void Tick();
    [[nodiscard]] QList<BackgroundTasks::Task> VisibleTasks() const;
    void ShowPopup();
    void FillPopup();
    QTimer* timer_ = nullptr;
    double sweep_ = 0.0;
    QString text_;
    QPointer<QFrame> popup_;
    QVBoxLayout* popupLayout_ = nullptr;
    qsizetype shownCount_ = -1;
    qint64 popupFilledMs_ = 0;
};

} // namespace War3Map::UiKit
