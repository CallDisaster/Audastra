#pragma once

#include "War3MapCore/Match/GameHost.h"
#include "War3MapCore/Runtime/MatchWindow.h"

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
    explicit MatchTestWindow(std::vector<Player> players, QWidget* parent = nullptr);

    void Hear(const News& news);
    void SeeStage(std::size_t player, Runtime::MatchStage stage); // 这台电脑上的游戏窗口走到了哪一步
    void SeeWindowGone(std::size_t player);                       // 这个玩家的窗口没了，或者一直没开起来
    void SeeCount(const Match::GameHost::Tally& tally);
    void SeeEnd();                                                // 游戏都关掉了

    // 从什么时候起不同步，以及谁和谁不一样；一直同步时为空。
    [[nodiscard]] QString Since() const { return since_; }
    [[nodiscard]] QString Split() const { return split_; }

signals:
    void StartRequested(); // 不等没来的
    void StopRequested();

private:
    enum class Step { Starting, Menu, Joining, Refused, Joined, WrongMap, Loading, Loaded, Playing, Slow, Left, Gone };
    void Set(std::size_t player, Step step);
    void Refresh();

    std::vector<Player> players_;
    std::vector<Step> steps_;
    bool started_ = false, ended_ = false;
    QString since_, split_;
    QTableWidget* table_ = nullptr;
    QLabel* sync_ = nullptr;
    QPushButton* start_ = nullptr;
    QPushButton* stop_ = nullptr;
};

} // namespace War3Map::QtApp
