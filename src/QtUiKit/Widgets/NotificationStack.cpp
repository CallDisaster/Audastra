#include "Widgets/NotificationStack.h"

#include "Icons/SvgIcons.h"
#include "Widgets/Motion.h"
#include "Widgets/RoundedPopups.h"

#include <QEnterEvent>
#include <QEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>

namespace War3Map::UiKit {
namespace {

// 卡片表面（不含阴影留白）的宽度、卡片间距、离窗口边缘的距离。
constexpr int kSurfaceWidth = 360;
constexpr int kGap = 8;
constexpr int kEdge = 14;
constexpr int kStripe = 3;
constexpr int kFadeInMs = 180;
constexpr int kFadeOutMs = 320;

struct LevelStyle {
    const char* icon;
    const char* color;
};

// 和诊断列表的错误 / 警告 / 消息同一套图标和颜色；要用户决定的用强调色。
LevelStyle StyleOf(NotificationCardData::Level level) {
    switch (level) {
    case NotificationCardData::Level::Error: return {"lucide/circle-x", "#f85149"};
    case NotificationCardData::Level::Warning: return {"lucide/triangle-alert", "#e3b341"};
    case NotificationCardData::Level::Decision: return {"lucide/refresh-cw", nullptr};
    case NotificationCardData::Level::Info: break;
    }
    return {"lucide/info", "#58a6ff"};
}

// 文件路径、标识符这类没有空格的长串，标签不会从中间换行，会顶出卡片右边。
// 在分隔符后面加零宽空格（没有分隔符的隔一段加一个）：看起来不变，只是允许在那里换行。
QString Breakable(const QString& text) {
    constexpr int kAfterSeparator = 8;
    constexpr int kAnywhere = 24;
    QString output;
    output.reserve(text.size() + text.size() / 8);
    int run = 0;
    for (qsizetype index = 0; index < text.size(); ++index) {
        const auto ch = text[index].unicode();
        output += text[index];
        if (ch <= 0x20 || ch > 0x7e) {
            run = 0;
            continue;
        }
        ++run;
        const bool separator = ch == '\\' || ch == '/' || ch == '_' || ch == '.' || ch == '-' || ch == ':';
        if ((separator && run >= kAfterSeparator) || run >= kAnywhere) {
            output += QChar(0x200b);
            run = 0;
        }
    }
    return output;
}

} // namespace

// 一张卡：不抢焦点的无边框工具窗口，圆角表面加左边一条级别色。
class NotificationStack::Card final : public QFrame {
public:
    Card(NotificationStack& stack, QWidget* window)
        : QFrame(window, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowDoesNotAcceptFocus | Qt::NoDropShadowWindowHint),
          stack_(stack) {
        setObjectName(QStringLiteral("uikitNotificationCard"));
        setAttribute(Qt::WA_ShowWithoutActivating);
        setAttribute(Qt::WA_TranslucentBackground);
        setAttribute(Qt::WA_NoSystemBackground);
        setAutoFillBackground(false);
        setFocusPolicy(Qt::NoFocus);
        setProperty("forgePopoverSurface", true);
        setStyleSheet(QStringLiteral("QFrame#uikitNotificationCard { background-color:transparent; border:0; }"));
        const int shadow = PopupShadowExtent();
        auto* outer = new QVBoxLayout(this);
        outer->setContentsMargins(shadow + 12 + kStripe, shadow + 10, shadow + 10, shadow + 10);
        outer->setSpacing(6);
        auto* head = new QHBoxLayout;
        head->setSpacing(8);
        icon_ = new QLabel(this);
        icon_->setFixedSize(16, 16);
        title_ = new QLabel(this);
        title_->setObjectName(QStringLiteral("notificationTitle"));
        title_->setTextFormat(Qt::PlainText);
        title_->setWordWrap(true);
        QFont bold = title_->font();
        bold.setBold(true);
        title_->setFont(bold);
        count_ = new QLabel(this);
        count_->setObjectName(QStringLiteral("notificationCount"));
        close_ = new QToolButton(this);
        close_->setObjectName(QStringLiteral("notificationClose"));
        close_->setAutoRaise(true);
        close_->setFocusPolicy(Qt::NoFocus);
        SetToolButtonSvgIcon(*close_, QStringLiteral("lucide/x"), tr("关闭"));
        close_->setToolTip(tr("关闭"));
        head->addWidget(icon_, 0, Qt::AlignTop);
        head->addWidget(title_, 1);
        head->addWidget(count_, 0, Qt::AlignTop);
        head->addWidget(close_, 0, Qt::AlignTop);
        outer->addLayout(head);
        text_ = new QLabel(this);
        text_->setObjectName(QStringLiteral("notificationText"));
        text_->setTextFormat(Qt::PlainText);
        text_->setWordWrap(true);
        outer->addWidget(text_);
        actions_ = new QHBoxLayout;
        actions_->setSpacing(6);
        actions_->addStretch(1);
        outer->addLayout(actions_);
        setFixedWidth(kSurfaceWidth + 2 * shadow);
        fade_ = new QPropertyAnimation(this, "windowOpacity", this);
        QObject::connect(close_, &QToolButton::clicked, this, [this] {
            if (overflow_) emit stack_.DismissAllRequested();
            else emit stack_.CloseRequested(id_);
        });
    }

    [[nodiscard]] quint64 Id() const noexcept { return id_; }
    [[nodiscard]] bool Retiring() const noexcept { return retiring_; }

    void SetData(const NotificationCardData& data) {
        id_ = data.id;
        overflow_ = false;
        level_ = data.level;
        const auto style = StyleOf(level_);
        icon_->setPixmap((style.color ? SvgIcon(QLatin1String(style.icon), QColor(QLatin1String(style.color)))
                                      : SvgIcon(QLatin1String(style.icon))).pixmap(16, 16));
        title_->setText(Breakable(data.title));
        count_->setText(data.count > 1 ? QStringLiteral("×%1").arg(data.count) : QString());
        count_->setVisible(data.count > 1);
        text_->setText(Breakable(data.text));
        text_->setVisible(!data.text.isEmpty());
        QStringList labels;
        for (const auto& action : data.actions) labels << action.label + QLatin1Char('\n') + action.command;
        if (labels != actionKeys_) {
            actionKeys_ = labels;
            ClearActions();
            for (int index = 0; index < data.actions.size(); ++index) {
                const auto action = data.actions[index];
                auto* button = AddButton(action.label, index == 0);
                QObject::connect(button, &QPushButton::clicked, this, [this, command = action.command] {
                    emit stack_.ActionTriggered(id_, command);
                });
            }
        }
        Refit();
    }

    // 合并卡：“还有 N 条通知”，按钮是查看全部和全部关闭。
    void SetOverflow(int hidden) {
        id_ = 0;
        overflow_ = true;
        level_ = NotificationCardData::Level::Info;
        icon_->setPixmap(SvgIcon(QStringLiteral("lucide/info")).pixmap(16, 16));
        title_->setText(tr("还有 %1 条通知").arg(hidden));
        count_->hide();
        text_->hide();
        close_->setToolTip(tr("全部关闭"));
        if (actionKeys_ != QStringList{QStringLiteral("overflow")}) {
            actionKeys_ = {QStringLiteral("overflow")};
            ClearActions();
            QObject::connect(AddButton(tr("查看全部"), true), &QPushButton::clicked, this, [this] { emit stack_.ShowAllRequested(); });
            QObject::connect(AddButton(tr("全部关闭"), false), &QPushButton::clicked, this, [this] { emit stack_.DismissAllRequested(); });
        }
        Refit();
    }

    void FadeIn(bool animated) {
        fade_->stop();
        if (!animated) {
            setWindowOpacity(1.0);
            show();
            return;
        }
        setWindowOpacity(0.0);
        show();
        fade_->setDuration(kFadeInMs);
        fade_->setEasingCurve(QEasingCurve::OutCubic);
        fade_->setStartValue(0.0);
        fade_->setEndValue(1.0);
        fade_->start();
    }

    void FadeOut(bool animated) {
        retiring_ = true;
        fade_->stop();
        if (!animated || !isVisible()) {
            deleteLater();
            return;
        }
        fade_->setDuration(kFadeOutMs);
        fade_->setEasingCurve(QEasingCurve::InCubic);
        fade_->setStartValue(windowOpacity());
        fade_->setEndValue(0.0);
        QObject::connect(fade_, &QPropertyAnimation::finished, this, &QObject::deleteLater);
        fade_->start();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        PaintRoundedSurface(painter, QRectF(rect()), palette());
        // 左边一条级别色，贴着表面内侧。
        const int shadow = PopupShadowExtent();
        const auto style = StyleOf(level_);
        const QColor color = style.color ? QColor(QLatin1String(style.color)) : palette().color(QPalette::Highlight);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(color);
        const QRectF stripe(shadow + 1.0, shadow + 8.0, kStripe, height() - 2.0 * shadow - 16.0);
        if (stripe.height() > 0) painter.drawRoundedRect(stripe, kStripe / 2.0, kStripe / 2.0);
    }

    void enterEvent(QEnterEvent* event) override {
        QFrame::enterEvent(event);
        if (!overflow_ && !retiring_) emit stack_.HoverChanged(id_, true);
    }

    void leaveEvent(QEvent* event) override {
        QFrame::leaveEvent(event);
        if (!overflow_ && !retiring_) emit stack_.HoverChanged(id_, false);
    }

private:
    QPushButton* AddButton(const QString& label, bool primary) {
        auto* button = new QPushButton(label, this);
        button->setObjectName(primary ? QStringLiteral("primaryButton") : QStringLiteral("quietButton"));
        button->setFocusPolicy(Qt::NoFocus);
        actions_->addWidget(button);
        return button;
    }

    void ClearActions() {
        while (actions_->count() > 1) {
            auto* item = actions_->takeAt(1);
            if (auto* widget = item->widget()) widget->deleteLater();
            delete item;
        }
    }

    void Refit() {
        // 宽度固定，高度按换行后的内容算。
        layout()->activate();
        resize(width(), heightForWidth(width()) > 0 ? heightForWidth(width()) : sizeHint().height());
        update();
    }

    NotificationStack& stack_;
    QLabel* icon_ = nullptr;
    QLabel* title_ = nullptr;
    QLabel* count_ = nullptr;
    QLabel* text_ = nullptr;
    QToolButton* close_ = nullptr;
    QHBoxLayout* actions_ = nullptr;
    QStringList actionKeys_;
    QPropertyAnimation* fade_ = nullptr;
    quint64 id_ = 0;
    NotificationCardData::Level level_ = NotificationCardData::Level::Info;
    bool overflow_ = false;
    bool retiring_ = false;
};

NotificationStack::NotificationStack(QWidget* window) : QObject(window), window_(window) {
    setObjectName(QStringLiteral("uikitNotificationStack"));
    if (window_) window_->installEventFilter(this);
}

NotificationStack::~NotificationStack() {
    if (window_) window_->removeEventFilter(this);
    for (auto& entry : cards_) delete entry.second.data();
    delete overflow_.data();
}

bool NotificationStack::Animated() const {
    return !reducedMotion_ && AnimationsEnabled();
}

bool NotificationStack::WindowShowing() const {
    return window_ && window_->isVisible() && !window_->isMinimized();
}

void NotificationStack::Show(const QList<NotificationCardData>& cards) {
    const int shown = static_cast<int>(std::min<qsizetype>(cards.size(), maxVisible_));
    QList<quint64> wanted;
    for (int index = 0; index < shown; ++index) wanted << cards[index].id;
    // 不在了的淡出。
    for (auto it = cards_.begin(); it != cards_.end();) {
        if (!wanted.contains(it->first)) {
            if (it->second) Retire(it->second.data());
            it = cards_.erase(it);
        } else {
            ++it;
        }
    }
    const bool visible = WindowShowing();
    for (int index = 0; index < shown; ++index) {
        const auto& data = cards[index];
        auto& slot = cards_[data.id];
        const bool fresh = !slot;
        if (fresh) slot = new Card(*this, window_);
        slot->SetData(data);
        if (fresh && visible) slot->FadeIn(Animated());
    }
    order_ = wanted;
    overflowCount_ = static_cast<int>(cards.size()) - shown;
    if (overflowCount_ > 0) {
        const bool fresh = !overflow_;
        if (fresh) overflow_ = new Card(*this, window_);
        overflow_->SetOverflow(overflowCount_);
        if (fresh && visible) overflow_->FadeIn(Animated());
    } else if (overflow_) {
        Retire(overflow_.data());
        overflow_.clear();
    }
    Place();
}

void NotificationStack::Retire(Card* card) {
    if (!card || card->Retiring()) return;
    card->FadeOut(Animated() && WindowShowing());
}

void NotificationStack::SetBottomInset(int pixels) {
    bottomInset_ = std::max(0, pixels);
    Place();
}

void NotificationStack::SetMaxVisible(int count) {
    maxVisible_ = std::max(1, count);
}

QList<QWidget*> NotificationStack::CardWindows() const {
    QList<QWidget*> windows;
    for (const auto id : order_)
        if (const auto found = cards_.find(id); found != cards_.end() && found->second) windows << found->second.data();
    if (overflow_) windows << overflow_.data();
    return windows;
}

void NotificationStack::Place() {
    if (!WindowShowing()) {
        for (auto* card : CardWindows()) card->hide();
        return;
    }
    // 窗口客户区（屏幕坐标）的右下角往里缩，最新的贴着角，往上叠。
    const QRect area = window_->geometry();
    const int shadow = PopupShadowExtent();
    int bottom = area.bottom() - bottomInset_ - kEdge;
    const int right = area.right() - kEdge;
    for (auto* card : CardWindows()) {
        const int surface = card->height() - 2 * shadow;
        const int top = bottom - surface + 1;
        card->move(right - (card->width() - shadow) + 1, top - shadow);
        if (!card->isVisible()) {
            card->setWindowOpacity(1.0);
            card->show();
        }
        card->raise();
        bottom = top - kGap - 1;
    }
}

bool NotificationStack::eventFilter(QObject* watched, QEvent* event) {
    if (watched == window_) {
        switch (event->type()) {
        case QEvent::Move:
        case QEvent::Resize:
        case QEvent::Show:
        case QEvent::WindowStateChange:
        case QEvent::Hide:
            Place();
            break;
        default:
            break;
        }
    }
    return QObject::eventFilter(watched, event);
}

} // namespace War3Map::UiKit
