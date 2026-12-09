#pragma once

#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>

#include <map>

class QWidget;

namespace War3Map::UiKit {

// 一张通知卡要显示的内容。和队列模型（Plugins::NotificationQueue）分开：界面库不依赖内核。
struct NotificationCardData {
    enum class Level { Info, Warning, Error, Decision };
    struct Action {
        QString command; // 空 = 只关掉这张
        QString label;
    };
    quint64 id = 0;
    Level level = Level::Info;
    QString title;
    QString text;
    int count = 1;
    QList<Action> actions;
};

// 固定在窗口右下角的通知浮窗：每张卡是一个不抢焦点的小工具窗口，从角上往上叠，最新的贴着角。
// 新卡淡入，没了的淡出；最多同时显示 MaxVisible() 张，多出来的合成最上面一张“还有 N 条”。
// 这里只管显示和把点击交出去；排队、合并、到期、按钮执行哪个命令都由调用方决定。
class NotificationStack final : public QObject {
    Q_OBJECT
public:
    // window：跟随的顶层窗口（卡片随它移动、最小化时一起藏起来）。
    explicit NotificationStack(QWidget* window);
    ~NotificationStack() override;

    // 按给定内容同步卡片（最新的在前）：新卡淡入，不在了的淡出，留下的就地更新内容。
    void Show(const QList<NotificationCardData>& cards);
    // 离窗口下边缘留多少（让开状态栏）。
    void SetBottomInset(int pixels);
    void SetMaxVisible(int count);
    [[nodiscard]] int MaxVisible() const noexcept { return maxVisible_; }
    // 关掉动画（系统关了动画或测试要立即生效时）。
    void SetReducedMotion(bool reduced) { reducedMotion_ = reduced; }

    // 测试和截图用：当前显示着（不含正在淡出的）的卡片窗口，最新的在前；多出来的那张合并卡在最后。
    [[nodiscard]] QList<QWidget*> CardWindows() const;

signals:
    void ActionTriggered(quint64 id, const QString& command);
    void CloseRequested(quint64 id);
    void HoverChanged(quint64 id, bool hovered);
    // 合并卡上的两个按钮。
    void ShowAllRequested();
    void DismissAllRequested();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    class Card;
    [[nodiscard]] bool Animated() const;
    void Retire(Card* card);
    void Place();
    [[nodiscard]] bool WindowShowing() const;

    QPointer<QWidget> window_;
    std::map<quint64, QPointer<Card>> cards_;
    QList<quint64> order_; // 最新的在前，只含显示着的
    QPointer<Card> overflow_;
    int overflowCount_ = 0;
    int bottomInset_ = 0;
    int maxVisible_ = 3;
    bool reducedMotion_ = false;
};

} // namespace War3Map::UiKit
