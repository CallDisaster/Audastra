#include "Widgets/LoadingCard.h"

#include "Fonts/FontLoader.h"
#include "Theme/ThemeManager.h"
#include "Widgets/Motion.h"
#include "Widgets/RoundedPopups.h"

#include <QEvent>
#include <QFontMetrics>
#include <QPainter>
#include <QPainterPath>
#include <QRadialGradient>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace War3Map::UiKit {
namespace {

constexpr int kCardWidth = 460;
constexpr int kCardHeight = 128;
constexpr int kPadding = 20;
constexpr int kGap = 4;          // 分段之间的缝
constexpr int kBarHeight = 5;    // 胶囊进度条高度（设计稿的 .prog）

QColor WithAlpha(QColor color, int alpha) {
    color.setAlpha(alpha);
    return color;
}

// 已用时间按整秒显示，满一分钟写成“1 分 5 秒”。
QString ElapsedText(qint64 milliseconds) {
    const qint64 seconds = std::max<qint64>(1, milliseconds / 1000);
    if (seconds < 60) return QObject::tr("%1 秒").arg(seconds);
    return QObject::tr("%1 分 %2 秒").arg(seconds / 60).arg(seconds % 60);
}

} // namespace

LoadingCard::LoadingCard(QWidget* owner, QString title, QStringList stages)
    : QWidget(owner ? owner->window() : nullptr, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowDoesNotAcceptFocus
          | Qt::WindowTransparentForInput | Qt::NoDropShadowWindowHint),
      owner_(owner),
      title_(std::move(title)),
      stages_(std::move(stages)) {
    setObjectName(QStringLiteral("loadingCard"));
    // 不用分层透明窗口：界面线程被长时间占住时，系统会用“未响应”替身图代替窗口，
    // 透明阴影边在替身图里变成一圈黑框。卡片就是整个窗口，圆角交给系统合成（Windows 11 起）。
    setAttribute(Qt::WA_ShowWithoutActivating);
    setAttribute(Qt::WA_DeleteOnClose, false);
    setFixedSize(kCardWidth, kCardHeight);
    ConfigureOpaquePopup(*this);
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
    const QColor track = ToQColor(c.hover);
    const QColor text = ToQColor(c.text);
    const QColor body = ToQColor(c.textBody);
    const QColor muted = ToQColor(c.muted);
    const QColor accent = ToQColor(c.accent);

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF card(rect());
    painter.fillRect(card, panel);
    // 顶边中间一道强调色淡光（设计稿品牌下方的光带）。
    QLinearGradient glow(card.width() * 0.25, 0, card.width() * 0.75, 0);
    glow.setColorAt(0.0, WithAlpha(accent, 0));
    glow.setColorAt(0.5, WithAlpha(accent, 170));
    glow.setColorAt(1.0, WithAlpha(accent, 0));
    painter.fillRect(QRectF(card.width() * 0.25, 0, card.width() * 0.5, 2), glow);
    // 系统已画圆角与边框时不再画直角边线。
    if (!property("forgeNativeRoundCorners").toBool()) {
        painter.setPen(QPen(line, 1));
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(card.adjusted(0.5, 0.5, -0.5, -0.5));
    }

    const int left = kPadding;
    const int width = kCardWidth - kPadding * 2;
    int y = kPadding;

    QFont titleFont = font();
    titleFont.setPixelSize(15);
    titleFont.setWeight(QFont::Bold);
    const QFontMetrics titleMetrics(titleFont);
    QFont smallFont = MonoFont(12);
    const QFontMetrics smallMetrics(smallFont);
    const QString elapsed = ElapsedText(clock_.elapsed());
    const int elapsedWidth = smallMetrics.horizontalAdvance(elapsed);

    // 标题行：呼吸的工作指示点 + 标题，右侧整秒计时。
    const double pulse = AnimationsEnabled() ? 0.5 + 0.5 * std::sin(sweep_ * 2.0 * std::numbers::pi) : 1.0;
    const QPointF dot(left + 4, y + titleMetrics.height() / 2.0);
    QRadialGradient halo(dot, 9);
    halo.setColorAt(0.0, WithAlpha(accent, static_cast<int>(90 * pulse)));
    halo.setColorAt(1.0, WithAlpha(accent, 0));
    painter.setPen(Qt::NoPen);
    painter.setBrush(halo);
    painter.drawEllipse(dot, 9, 9);
    painter.setBrush(accent);
    painter.drawEllipse(dot, 3.5, 3.5);
    const int titleLeft = left + 16;
    const int titleWidth = width - 16 - elapsedWidth - 12;
    painter.setFont(titleFont);
    painter.setPen(text);
    painter.drawText(QRect(titleLeft, y, titleWidth, titleMetrics.height()), Qt::AlignLeft | Qt::AlignVCenter,
        titleMetrics.elidedText(title_, Qt::ElideMiddle, titleWidth));
    painter.setFont(smallFont);
    painter.setPen(muted);
    painter.drawText(QRect(left + width - elapsedWidth, y, elapsedWidth, titleMetrics.height()),
        Qt::AlignRight | Qt::AlignVCenter, elapsed);
    y += titleMetrics.height() + 8;

    QFont bodyFont = font();
    bodyFont.setPixelSize(13);
    const QFontMetrics bodyMetrics(bodyFont);
    const QString step = StageCount() > 1
        ? tr("%1 / %2 · %3").arg(stage_ + 1).arg(StageCount()).arg(stages_.value(stage_))
        : stages_.value(stage_);
    painter.setFont(bodyFont);
    painter.setPen(body);
    painter.drawText(QRect(left, y, width, bodyMetrics.height()), Qt::AlignLeft | Qt::AlignVCenter,
        bodyMetrics.elidedText(step, Qt::ElideRight, width));
    y += bodyMetrics.height() + 12;

    // 分段胶囊进度条：做完的段满色，当前段底色上走一道光带，后面的段只有底色。
    const int count = StageCount();
    const double segment = (width - kGap * (count - 1)) / double(count);
    const double radius = kBarHeight / 2.0;
    for (int index = 0; index < count; ++index) {
        const QRectF bar(left + index * (segment + kGap), y, segment, kBarHeight);
        painter.setPen(Qt::NoPen);
        if (index < stage_) {
            painter.setBrush(accent);
            painter.drawRoundedRect(bar, radius, radius);
            continue;
        }
        painter.setBrush(track);
        painter.drawRoundedRect(bar, radius, radius);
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
        QPainterPath clip;
        clip.addRoundedRect(bar, radius, radius);
        painter.save();
        painter.setClipPath(clip);
        painter.setBrush(gradient);
        painter.drawRect(light);
        painter.restore();
    }
    y += kBarHeight + 12;

    if (!detail_.isEmpty()) {
        QFont detailFont = font();
        detailFont.setPixelSize(12);
        const QFontMetrics detailMetrics(detailFont);
        painter.setFont(detailFont);
        painter.setPen(muted);
        painter.drawText(QRect(left, y, width, detailMetrics.height()), Qt::AlignLeft | Qt::AlignVCenter,
            detailMetrics.elidedText(detail_, Qt::ElideMiddle, width));
    }
}

} // namespace War3Map::UiKit
