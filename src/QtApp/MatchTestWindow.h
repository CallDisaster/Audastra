#pragma once

#include "War3MapCore/Match/MatchPlan.h"

#include <QDialog>
#include <QString>

#include <optional>
#include <vector>

class QLabel;
class QPushButton;
class QTableWidget;

namespace War3Map::QtApp {

// 几个人打一局测试时编辑器里的小窗口：每个玩家走到了哪一步，这一局同步不同步。只管显示，消息由外面送进来。
class MatchTestWindow final : public QDialog {
    Q_OBJECT
public:
    using News = Match::GameHost::News;
    struct Player {
        QString title; // 玩家 2（蓝）
        QString name;
    };
    // leads：能让它先开始、能结束大家的这一局；不能的只能自己退出。
    MatchTestWindow(const QString& title, std::vector<Player> players, bool leads, QWidget* parent = nullptr);
    [[nodiscard]] static QSize SizeFor(std::size_t players);
    // 挪到这几个游戏窗口（屏幕上的实际像素）挡不住的地方；它们排在别的屏幕上时不动。
    void SitBeside(const std::vector<Match::Area>& games);

    void Hear(const News& news);
    void SeeStage(std::size_t player, Runtime::MatchStage stage); // 这台电脑上的游戏窗口走到了哪一步
    void SeeWindowGone(std::size_t player);                       // 这个玩家的窗口没了，或者一直没开起来
    void SeeTrouble(const QString& why);                          // 眼下为什么停着；空的：没有这回事了
    void SeeCount(const Match::GameHost::Tally& tally);           // 开打以后不停地送进来
    void SeeEnd();                                                // 游戏都关掉了

    [[nodiscard]] static QString Played(std::uint64_t steps); // 几分几秒
    // 从什么时候起不同步，以及谁和谁不一样；一直同步时为空。
    [[nodiscard]] QString Since() const { return since_; }
    [[nodiscard]] QString Split() const { return split_; }

signals:
    void StartRequested(); // 不等没来的，或者图还没读完的
    void StopRequested();

private:
    enum class Step { Starting, Menu, Joining, Refused, Joined, WrongMap, Loading, Loaded, Playing, Slow, Left, Gone };
    void Set(std::size_t player, Step step);
    void Refresh();

    std::vector<Player> players_;
    std::vector<Step> steps_;
    const bool leads_;
    bool started_ = false, ended_ = false;
    QString since_, split_, trouble_;
    QTableWidget* table_ = nullptr;
    QLabel* sync_ = nullptr;
    QPushButton* start_ = nullptr;
    QPushButton* stop_ = nullptr;
};

} // namespace War3Map::QtApp
