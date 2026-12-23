#include "ShimmerLabel.h"

#include "Widgets/Motion.h"
#include "Widgets/PlainToolTip.h"

#include <QHelpEvent>
#include <QLinearGradient>
#include <QPainter>
#include <QStyle>
#include <QStyleOption>

#include <algorithm>

namespace War3Map::Agent {
namespace {

// 与 DSH TextShimmer 相同的节奏：1.5 秒一个周期，前 2/3 扫过、后 1/3 停顿；约 30 帧。
constexpr int kCycleMs = 1500;
constexpr int kSweepMs = 1000;
constexpr int kFrameMs = 33;

} // namespace

ShimmerLabel::ShimmerLabel(QWidget* parent) : ShimmerLabel(QString{}, parent) {}

ShimmerLabel::ShimmerLabel(const QString& text, QWidget* parent) : QLabel(text, parent) {
    setWordWrap(false);
    setTextFormat(Qt::PlainText);
    animation_.setInterval(kFrameMs);
    QObject::connect(&animation_, &QTimer::timeout, this, [this] { update(); });
}

void ShimmerLabel::SetActive(bool active) {
    if (active_ == active) return;
    active_ = active;
    if (active_) clock_.restart();
    UpdateAnimation();
    update();
}

void ShimmerLabel::SetReducedMotion(bool reduced) {
    if (reduced_ == reduced) return;
    reduced_ = reduced;
    UpdateAnimation();
    update();
}

void ShimmerLabel::SetHighlightColor(const QColor& color) {
    highlight_ = color;
    update();
}

QSize ShimmerLabel::minimumSizeHint() const {
    QSize size = QLabel::minimumSizeHint();
    size.setWidth(fontMetrics().horizontalAdvance(QStringLiteral("…")) + contentsMargins().left() + contentsMargins().right());
    return size;
}

bool ShimmerLabel::IsElided() const {
    return fontMetrics().horizontalAdvance(text()) > contentsRect().width();
}

bool ShimmerLabel::event(QEvent* event) {
    if (event->type() == QEvent::ToolTip && toolTip().isEmpty() && IsElided()) {
        UiKit::ShowPlainToolTip(static_cast<QHelpEvent*>(event)->globalPos(), text(), this);
        return true;
    }
    return QLabel::event(event);
}

void ShimmerLabel::showEvent(QShowEvent* event) {
    QLabel::showEvent(event);
    UpdateAnimation();
}

void ShimmerLabel::hideEvent(QHideEvent* event) {
    QLabel::hideEvent(event);
    UpdateAnimation();
}

void ShimmerLabel::UpdateAnimation() {
    const bool run = active_ && !reduced_ && UiKit::AnimationsEnabled() && isVisible();
    if (run && !animation_.isActive()) animation_.start();
    else if (!run && animation_.isActive()) animation_.stop();
}

QColor ShimmerLabel::Highlight() const {
    if (highlight_.isValid()) return highlight_;
    const QColor base = palette().color(QPalette::Active, foregroundRole());
    // 深色背景上的弱化文字取更亮一档，浅色背景上取更深一档。
    return base.lightnessF() < 0.5 ? base.darker(220) : base.lighter(160);
}

void ShimmerLabel::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    QStyleOption option;
    option.initFrom(this);
    style()->drawPrimitive(QStyle::PE_Widget, &option, &painter, this);
    const QRect area = contentsRect();
    const QString shown = fontMetrics().elidedText(text(), Qt::ElideRight, area.width());
    const int flags = static_cast<int>(alignment() | Qt::TextSingleLine);
    painter.setPen(palette().color(isEnabled() ? QPalette::Active : QPalette::Disabled, foregroundRole()));
    painter.drawText(area, flags, shown);
    if (!animation_.isActive() || shown.isEmpty()) return;
    const qint64 phase = clock_.elapsed() % kCycleMs;
    if (phase >= kSweepMs) return;
    // 高光带宽约为文字宽度的 0.6 倍（至少 48 像素），从文字左侧外移到右侧外。
    const QRect bounds = painter.boundingRect(area, flags, shown);
    const qreal band = std::max<qreal>(48.0, bounds.width() * 0.6);
    const qreal progress = static_cast<qreal>(phase) / kSweepMs;
    const qreal center = bounds.left() - band / 2.0 + progress * (bounds.width() + band);
    QLinearGradient gradient(QPointF(center - band / 2.0, 0), QPointF(center + band / 2.0, 0));
    QColor clear = Highlight();
    clear.setAlpha(0);
    gradient.setColorAt(0.0, clear);
    gradient.setColorAt(0.5, Highlight());
    gradient.setColorAt(1.0, clear);
    painter.setPen(QPen(QBrush(gradient), 1.0));
    painter.drawText(area, flags, shown);
}

} // namespace War3Map::Agent
