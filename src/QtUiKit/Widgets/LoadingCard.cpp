#include "Widgets/LoadingCard.h"

#include "Theme/ThemeManager.h"
#include "Widgets/Motion.h"

#include <QEvent>
#include <QFontMetrics>
#include <QPainter>
#include <QPainterPath>
#include <QTimer>

#include <algorithm>
#include <cmath>

namespace War3Map::UiKit {
namespace {

constexpr int kShadow = 16;     // 卡片四周留给阴影的边
constexpr int kCardWidth = 460;
constexpr int kCardHeight = 128;
constexpr int kPadding = 20;
constexpr int kGap = 3;          // 分段之间的缝

QColor WithAlpha(QColor color, int alpha) {
    color.setAlpha(alpha);
    return color;
}

} // namespace

LoadingCard::LoadingCard(QWidget* owner, QString title, QStringList stages)
    : QWidget(owner ? owner->window() : nullptr, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowDoesNotAcceptFocus
          | Qt::WindowTransparentForInput | Qt::NoDropShadowWindowHint),
      owner_(owner),
      title_(std::move(title)),
      stages_(std::move(stages)) {
    setObjectName(QStringLiteral("loadingCard"));
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_ShowWithoutActivating);
    setAttribute(Qt::WA_DeleteOnClose, false);
    setFixedSize(kCardWidth + kShadow * 2, kCardHeight + kShadow * 2);
    if (stages_.isEmpty()) stages_.push_back(QString());
    clock_.start();
    timer_ = new QTimer(this);
    timer_->setInterval(33);
    connect(timer_, &QTimer::timeout, this, &LoadingCard::Tick);
    timer_->start();
    if (owner_) owner_->window()->installEventFilter(this);
}

LoadingCard::~LoadingCard() {
    if (owner_) owner_->window()->removeEventFilter(this);
}

void LoadingCard::SetStage(int index) {
    index = std::clamp(index, 0, StageCount() - 1);
    if (index < stage_) return;
    stage_ = index;
    sink_->store(index, std::memory_order_relaxed);
    ShowIfDue();
    // 界面线程这时多半被同步工作占着：直接重绘，不等事件循环。
    if (isVisible()) repaint();
}

void LoadingCard::SetDetail(const QString& text) {
    if (detail_ == text) return;
    detail_ = text;
    if (isVisible()) repaint();
}

void LoadingCard::Suspend() {
    suspended_ = true;
    hide();
}

void LoadingCard::Resume() {
    suspended_ = false;
    ShowIfDue();
}

void LoadingCard::ShowIfDue() {
    if (suspended_ || isVisible() || !owner_ || clock_.elapsed() < kShowDelayMs) return;
    if (!owner_->window()->isVisible() || owner_->window()->isMinimized()) return;
    Place();
    show();
    raise();
}

void LoadingCard::Place() {
    if (!owner_) return;
    const QWidget* window = owner_->window();
    const QRect frame = window->geometry();
    move(frame.center() - QPoint(width() / 2, height() / 2));
}

void LoadingCard::Tick() {
    const int fromWorker = sink_->load(std::memory_order_relaxed);
    if (fromWorker > stage_) stage_ = std::min(fromWorker, StageCount() - 1);
    ShowIfDue();
    if (!isVisible()) return;
    sweep_ = AnimationsEnabled() ? std::fmod(sweep_ + 0.018, 1.0) : 0.5;
    update();
}

bool LoadingCard::eventFilter(QObject* watched, QEvent* event) {
    if (owner_ && watched == owner_->window()) {
        switch (event->type()) {
        case QEvent::Move:
        case QEvent::Resize:
            Place();
            break;
        case QEvent::WindowStateChange:
            if (owner_->window()->isMinimized()) hide();
            else if (!suspended_) ShowIfDue();
            break;
        default:
            break;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void LoadingCard::paintEvent(QPaintEvent*) {
    const auto& c = ThemeManager::ThemeForWidget(owner_ ? owner_.data() : this).colors;
    const QColor panel = ToQColor(c.panel);
    const QColor line = ToQColor(c.line);
    const QColor hover = ToQColor(c.hover);
    const QColor text = ToQColor(c.text);
    const QColor body = ToQColor(c.textBody);
    const QColor muted = ToQColor(c.muted);
    const QColor accent = ToQColor(c.accent);

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF card(kShadow, kShadow, kCardWidth, kCardHeight);
    // 柔和阴影：几圈逐渐变淡的圆角框。
    for (int ring = kShadow; ring > 0; ring -= 2) {
        const int alpha = static_cast<int>(26.0 * (1.0 - double(ring) / kShadow));
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(0, 0, 0, alpha));
        painter.drawRoundedRect(card.adjusted(-ring, -ring + 6, ring, ring + 6), 12 + ring, 12 + ring);
    }
    painter.setPen(QPen(line, 1));
    painter.setBrush(panel);
    painter.drawRoundedRect(card.adjusted(0.5, 0.5, -0.5, -0.5), 12, 12);

    const int left = kShadow + kPadding;
    const int width = kCardWidth - kPadding * 2;
    int y = kShadow + kPadding;

    QFont titleFont = font();
    titleFont.setPixelSize(15);
    titleFont.setWeight(QFont::Bold);
    painter.setFont(titleFont);
    painter.setPen(text);
    const QFontMetrics titleMetrics(titleFont);
    painter.drawText(QRect(left, y, width, titleMetrics.height()), Qt::AlignLeft | Qt::AlignVCenter,
        titleMetrics.elidedText(title_, Qt::ElideMiddle, width));
    y += titleMetrics.height() + 8;

    QFont bodyFont = font();
    bodyFont.setPixelSize(13);
    const QFontMetrics bodyMetrics(bodyFont);
    QFont smallFont = font();
    smallFont.setPixelSize(12);
    const QFontMetrics smallMetrics(smallFont);
    const QString elapsed = tr("%1 秒").arg(clock_.elapsed() / 1000.0, 0, 'f', 1);
    const int elapsedWidth = smallMetrics.horizontalAdvance(elapsed);
    painter.setFont(smallFont);
    painter.setPen(muted);
    painter.drawText(QRect(left + width - elapsedWidth, y, elapsedWidth, bodyMetrics.height()),
        Qt::AlignRight | Qt::AlignVCenter, elapsed);
    const QString step = StageCount() > 1
        ? tr("%1 / %2 · %3").arg(stage_ + 1).arg(StageCount()).arg(stages_.value(stage_))
        : stages_.value(stage_);
    painter.setFont(bodyFont);
    painter.setPen(body);
    painter.drawText(QRect(left, y, width - elapsedWidth - 12, bodyMetrics.height()), Qt::AlignLeft | Qt::AlignVCenter,
        bodyMetrics.elidedText(step, Qt::ElideRight, width - elapsedWidth - 12));
    y += bodyMetrics.height() + 12;

    // 分段进度条：做完的段满色，当前段底色上走一道光带，后面的段只有底色。
    const int count = StageCount();
    const double segment = (width - kGap * (count - 1)) / double(count);
    for (int index = 0; index < count; ++index) {
        const QRectF bar(left + index * (segment + kGap), y, segment, 4);
        painter.setPen(Qt::NoPen);
        if (index < stage_) {
            painter.setBrush(accent);
            painter.drawRoundedRect(bar, 2, 2);
            continue;
        }
        painter.setBrush(hover);
        painter.drawRoundedRect(bar, 2, 2);
        if (index != stage_) continue;
        const double band = std::max(segment * 0.45, 12.0);
        const double travel = segment + band;
        const double start = bar.left() - band + travel * sweep_;
        QRectF light(start, bar.top(), band, bar.height());
        light = light.intersected(bar);
        if (light.isEmpty()) continue;
        QLinearGradient gradient(start, 0, start + band, 0);
        gradient.setColorAt(0.0, WithAlpha(accent, 0));
        gradient.setColorAt(0.5, accent);
        gradient.setColorAt(1.0, WithAlpha(accent, 0));
        painter.setBrush(gradient);
        painter.drawRoundedRect(light, 2, 2);
    }
    y += 4 + 12;

    if (!detail_.isEmpty()) {
        painter.setFont(smallFont);
        painter.setPen(muted);
        painter.drawText(QRect(left, y, width, smallMetrics.height()), Qt::AlignLeft | Qt::AlignVCenter,
            smallMetrics.elidedText(detail_, Qt::ElideMiddle, width));
    }
}

} // namespace War3Map::UiKit
