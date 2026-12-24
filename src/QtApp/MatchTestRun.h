#pragma once

#include "War3MapCore/Match/GameHost.h"
#include "War3MapCore/Script/MapTestToolchain.h"

#include <QObject>
#include <QString>
#include <QTimer>

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace War3Map::Match { struct Area; }

namespace War3Map::QtApp {

class MatchTestWindow;

// 正在打的一局测试，几个窗口的和房间里一起的都是它：把主机的消息和这台电脑上几个游戏窗口的样子转给编辑器里的小窗口，记进运行日志。
class MatchTestRun final : public QObject {
    Q_OBJECT
public:
    struct Player {
        QString title;    // 玩家 2（蓝）；这台电脑上的游戏窗口也叫这个
        QString name;
        bool here = true; // 他的游戏在这台电脑上
    };
    struct Match { // 这一局的消息从哪里来，话对谁说
        QString title; // 小窗口叫什么，日志里也这样叫
        std::function<std::vector<War3Map::Match::GameHost::News>()> news; // 上次问过以后发生的
        std::function<War3Map::Match::GameHost::Tally()> count;
        std::function<bool()> going;   // 这台电脑上的游戏都关了以后，这一局是不是还在打；空的就是不在
        std::function<void()> start;   // 不等没来的。空的：轮不到这台电脑说了算，下面一个也是
        std::function<void()> goOn;    // 开局以后：不等图还没读完的
        std::function<void()> stop;    // 结束大家的这一局。空的：只能关掉自己的游戏
        std::function<QString()> trouble; // 眼下为什么停着，没有就是空的，例如和房主断开了。整个可以不给
    };
    MatchTestRun(Match match, std::vector<Player> players, std::shared_ptr<Script::MapTestLaunchLease> lease, QWidget* parent);
    ~MatchTestRun() override;
    void ShowWindow();
    void SitBeside(const std::vector<War3Map::Match::Area>& games); // 见 MatchTestWindow
    void SeeMissing(std::size_t player);                            // 这个人的游戏没能开起来
    [[nodiscard]] bool Playing() const { return lease_->IsActive(); }

signals:
    void OutOfStep(const QString& what); // 第一次不同步时
    void GamesClosed();                  // 这台电脑上的游戏都关了，这一局可能还在打

private:
    struct Game { // 一个玩家的游戏窗口
        std::uint64_t window = 0;
        bool open = false, seen = false; // 还开着；露出来过
    };
    void Look();
    void LookAtWindows();
    void Hear(const War3Map::Match::GameHost::News& news);
    void Log(const QString& text) const;

    Match match_;
    std::vector<Player> players_;
    std::shared_ptr<Script::MapTestLaunchLease> lease_;
    MatchTestWindow* window_ = nullptr;
    std::vector<Game> games_;
    bool started_ = false; // 开局了
    bool told_ = false;    // 不同步已经说过了
    bool closed_ = false;  // GamesClosed 说过了
    QTimer timer_;
};

} // namespace War3Map::QtApp
