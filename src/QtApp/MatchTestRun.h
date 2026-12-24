#pragma once

#include "War3MapCore/Match/MatchPlan.h"
#include "War3MapCore/Script/MapTestToolchain.h"

#include <QObject>
#include <QString>
#include <QTimer>

#include <cstdint>
#include <memory>
#include <vector>

namespace War3Map::QtApp {

class MatchTestWindow;

// 正在打的一局多开测试：把主机的消息和几个游戏窗口的样子转给编辑器里的小窗口，记进运行日志。
class MatchTestRun final : public QObject {
    Q_OBJECT
public:
    MatchTestRun(Match::LocalMatch match, std::shared_ptr<Script::MapTestLaunchLease> lease, QWidget* parent);
    ~MatchTestRun() override;
    void ShowWindow();
    void SitBeside(const std::vector<Match::Area>& games); // 见 MatchTestWindow
    [[nodiscard]] bool Playing() const { return lease_->IsActive(); }

signals:
    void OutOfStep(const QString& what); // 第一次不同步时

private:
    struct Game { // 一个玩家的游戏窗口
        std::uint64_t window = 0;
        bool open = false, seen = false; // 还开着；露出来过
    };
    void Look();
    void LookAtWindows();
    void Hear(const Match::GameHost::News& news);

    Match::LocalMatch match_;
    std::shared_ptr<Script::MapTestLaunchLease> lease_;
    MatchTestWindow* window_ = nullptr;
    std::vector<QString> titles_;
    std::vector<Game> games_;
    bool told_ = false; // 不同步已经说过了
    QTimer timer_;
};

} // namespace War3Map::QtApp
