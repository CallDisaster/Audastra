#include "Widgets/BackgroundTasks.h"

#include "Theme/ThemeManager.h"
#include "Widgets/Motion.h"

#include <QApplication>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QProgressBar>
#include <QScreen>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <utility>

namespace War3Map::UiKit {
namespace {

std::atomic<quint64> nextTaskId{1};

QString ElapsedText(qint64 ms) {
    if (ms < 60'000) return QObject::tr("%1 秒").arg(ms / 1000.0, 0, 'f', 1);
    return QObject::tr("%1 分 %2 秒").arg(ms / 60'000).arg((ms / 1000) % 60);
}

} // namespace

BackgroundTasks::BackgroundTasks() : QObject(QCoreApplication::instance()) {
    clock_.start();
}

BackgroundTasks& BackgroundTasks::Global() {
    // 挂在 QCoreApplication 下，随应用析构；只在界面线程第一次取用时创建。
    static QPointer<BackgroundTasks> instance;
    if (!instance) instance = new BackgroundTasks();
    return *instance;
}

void BackgroundTasks::Post(std::function<void()> work) {
    if (QThread::currentThread() == thread()) {
        work();
        return;
    }
    QMetaObject::invokeMethod(this, std::move(work), Qt::QueuedConnection);
}

quint64 BackgroundTasks::Begin(const QString& title, const QString& detail) {
    const quint64 id = nextTaskId.fetch_add(1, std::memory_order_relaxed);
    Post([this, id, title, detail] {
        tasks_.push_back({id, title, detail, -1.0, clock_.elapsed()});
        emit Changed();
    });
    return id;
}

void BackgroundTasks::Update(quint64 id, double fraction, const QString& detail) {
    Post([this, id, fraction, detail] {
        for (auto& task : tasks_) {
            if (task.id != id) continue;
            task.fraction = std::isfinite(fraction) ? std::min(fraction, 1.0) : -1.0;
            if (!detail.isEmpty()) task.detail = detail;
            emit Changed();
            return;
        }
    });
}

void BackgroundTasks::End(quint64 id) {
    Post([this, id] {
        const auto removed = tasks_.removeIf([id](const Task& task) { return task.id == id; });
        if (removed) emit Changed();
    });
}

BackgroundTask::BackgroundTask(const QString& title, const QString& detail)
    : id_(BackgroundTasks::Global().Begin(title, detail)) {}

BackgroundTask::~BackgroundTask() { End(); }

BackgroundTask::BackgroundTask(BackgroundTask&& other) noexcept : id_(std::exchange(other.id_, 0)) {}

BackgroundTask& BackgroundTask::operator=(BackgroundTask&& other) noexcept {
    if (this != &other) {
        End();
        id_ = std::exchange(other.id_, 0);
    }
    return *this;
}

void BackgroundTask::Update(double fraction, const QString& detail) {
    if (id_) BackgroundTasks::Global().Update(id_, fraction, detail);
}

void BackgroundTask::End() {
    if (id_) BackgroundTasks::Global().End(std::exchange(id_, 0));
}

void TrackThread(QThread* worker, const QString& title, const QString& detail) {
    if (!worker) return;
    const quint64 id = BackgroundTasks::Global().Begin(title, detail);
    QObject::connect(worker, &QThread::finished, &BackgroundTasks::Global(), [id] { BackgroundTasks::Global().End(id); });
    // 线程对象在结束前被删掉时也要移除。
    QObject::connect(worker, &QObject::destroyed, &BackgroundTasks::Global(), [id] { BackgroundTasks::Global().End(id); });
}

BackgroundTaskIndicator::BackgroundTaskIndicator(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("backgroundTaskIndicator"));
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::NoFocus);
    hide();
    timer_ = new QTimer(this);
    timer_->setInterval(40);
    connect(timer_, &QTimer::timeout, this, &BackgroundTaskIndicator::Tick);
    connect(&BackgroundTasks::Global(), &BackgroundTasks::Changed, this, &BackgroundTaskIndicator::Refresh);
    timer_->start();
}

QSize BackgroundTaskIndicator::sizeHint() const {
    const QFontMetrics metrics(font());
    return {std::min(320, 64 + 10 + metrics.horizontalAdvance(text_) + 8), std::max(18, metrics.height())};
}

QList<BackgroundTasks::Task> BackgroundTaskIndicator::VisibleTasks() const {
    auto& registry = BackgroundTasks::Global();
    const qint64 now = registry.NowMs();
    QList<BackgroundTasks::Task> visible;
    for (const auto& task : registry.Tasks())
        if (now - task.startedMs >= kShowDelayMs) visible.push_back(task);
    return visible;
}

void BackgroundTaskIndicator::Refresh() {
    const auto tasks = VisibleTasks();
    if (tasks.isEmpty()) {
        text_.clear();
        if (isVisible()) hide();
        if (popup_) popup_->close();
        return;
    }
    const auto& first = tasks.front();
    QString text = first.title;
    if (first.fraction >= 0.0) text += tr(" %1%").arg(int(std::round(first.fraction * 100)));
    if (tasks.size() > 1) text += tr("（另 %1 项）").arg(tasks.size() - 1);
    setToolTip(tasks.size() == 1 && !first.detail.isEmpty() ? first.detail : QString());
    if (text != text_) {
        text_ = text;
        updateGeometry();
    }
    if (!isVisible()) show();
    if (popup_ && popup_->isVisible()) FillPopup();
}

void BackgroundTaskIndicator::Tick() {
    // 任务过了延迟才显示：没有事件时也要靠定时器把它“放出来”；可见的任务数变了才重排。
    const auto count = VisibleTasks().size();
    if (count != shownCount_) {
        shownCount_ = count;
        Refresh();
    }
    if (!isVisible()) return;
    // 列表弹窗里的已用时间每秒刷新一次。
    if (popup_ && popup_->isVisible() && BackgroundTasks::Global().NowMs() - popupFilledMs_ >= 1000) FillPopup();
    sweep_ = AnimationsEnabled() ? std::fmod(sweep_ + 0.025, 1.0) : 0.5;
    update();
}

void BackgroundTaskIndicator::paintEvent(QPaintEvent*) {
    const auto& c = ThemeManager::ThemeForWidget(this).colors;
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF bar(0, height() / 2.0 - 2, 56, 4);
    painter.setPen(Qt::NoPen);
    painter.setBrush(ToQColor(c.hover));
    painter.drawRoundedRect(bar, 2, 2);
    const QColor accent = ToQColor(c.accent);
    const auto tasks = VisibleTasks();
    const double fraction = tasks.isEmpty() ? -1.0 : tasks.front().fraction;
    if (fraction >= 0.0) {
        painter.setBrush(accent);
        painter.drawRoundedRect(QRectF(bar.left(), bar.top(), std::max(4.0, bar.width() * fraction), bar.height()), 2, 2);
    } else {
        const double band = 22.0;
        const double start = bar.left() - band + (bar.width() + band) * sweep_;
        const QRectF light = QRectF(start, bar.top(), band, bar.height()).intersected(bar);
        if (!light.isEmpty()) {
            QLinearGradient gradient(start, 0, start + band, 0);
            QColor clear = accent;
            clear.setAlpha(0);
            gradient.setColorAt(0.0, clear);
            gradient.setColorAt(0.5, accent);
            gradient.setColorAt(1.0, clear);
            painter.setBrush(gradient);
            painter.drawRoundedRect(light, 2, 2);
        }
    }
    painter.setPen(ToQColor(c.muted));
    const QRect textRect(int(bar.right()) + 8, 0, width() - int(bar.right()) - 8, height());
    painter.drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter,
        fontMetrics().elidedText(text_, Qt::ElideRight, textRect.width()));
}

void BackgroundTaskIndicator::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) ShowPopup();
    QWidget::mousePressEvent(event);
}

void BackgroundTaskIndicator::ShowPopup() {
    if (!popup_) {
        popup_ = new QFrame(this, Qt::Popup);
        popup_->setObjectName(QStringLiteral("backgroundTaskPopup"));
        popup_->setAttribute(Qt::WA_DeleteOnClose, false);
        popupLayout_ = new QVBoxLayout(popup_);
        popupLayout_->setContentsMargins(12, 10, 12, 10);
        popupLayout_->setSpacing(10);
    }
    FillPopup();
    popup_->adjustSize();
    QPoint at = mapToGlobal(QPoint(0, 0)) - QPoint(0, popup_->sizeHint().height() + 6);
    if (const auto* screen = this->screen()) {
        const QRect area = screen->availableGeometry();
        at.setX(std::clamp(at.x(), area.left(), area.right() - popup_->sizeHint().width()));
        at.setY(std::max(at.y(), area.top()));
    }
    popup_->move(at);
    popup_->show();
}

void BackgroundTaskIndicator::FillPopup() {
    if (!popup_ || !popupLayout_) return;
    while (auto* item = popupLayout_->takeAt(0)) {
        if (auto* widget = item->widget()) widget->deleteLater();
        delete item;
    }
    auto* heading = new QLabel(tr("后台任务"), popup_);
    heading->setObjectName(QStringLiteral("backgroundTaskHeading"));
    popupLayout_->addWidget(heading);
    const qint64 now = BackgroundTasks::Global().NowMs();
    popupFilledMs_ = now;
    for (const auto& task : BackgroundTasks::Global().Tasks()) {
        auto* row = new QWidget(popup_);
        auto* rowLayout = new QVBoxLayout(row);
        rowLayout->setContentsMargins(0, 0, 0, 0);
        rowLayout->setSpacing(4);
        auto* titleRow = new QHBoxLayout;
        auto* title = new QLabel(task.title, row);
        title->setObjectName(QStringLiteral("backgroundTaskTitle"));
        auto* elapsed = new QLabel(ElapsedText(now - task.startedMs), row);
        elapsed->setObjectName(QStringLiteral("backgroundTaskElapsed"));
        titleRow->addWidget(title, 1);
        titleRow->addWidget(elapsed);
        rowLayout->addLayout(titleRow);
        auto* bar = new QProgressBar(row);
        bar->setProperty("forgeThin", true);
        bar->setTextVisible(false);
        if (task.fraction >= 0.0) {
            bar->setRange(0, 1000);
            bar->setValue(int(task.fraction * 1000));
        } else {
            bar->setRange(0, 0);
        }
        bar->setMinimumWidth(300);
        rowLayout->addWidget(bar);
        if (!task.detail.isEmpty()) {
            auto* detail = new QLabel(task.detail, row);
            detail->setObjectName(QStringLiteral("backgroundTaskDetail"));
            detail->setWordWrap(true);
            rowLayout->addWidget(detail);
        }
        popupLayout_->addWidget(row);
    }
    popup_->adjustSize();
}

} // namespace War3Map::UiKit
