#pragma once

#include "MapTestFolder.h"
#include "MatchTestRun.h"
#include "RoomMatches.h"
#include "War3MapCore/Script/MapTestToolchain.h"

#include <QObject>

#include <functional>
#include <memory>

namespace War3Map::QtApp {

// 和房间里的人一起测试时，这台电脑上的那个魔兽：地图到了就准备好，人齐了就打开它自己走进那一局，这一局完了就收拾。
// 谁参加、什么时候开始归 QtCollab::RoomMatches；谁发起的都一样走这里。
class RoomMatchGame final : public QObject {
    Q_OBJECT
public:
    struct Editor { // 主窗口给的
        std::function<QString()> busy; // 现在开不了游戏的原因，例如别的测试还开着；能开时为空
        std::function<std::vector<Match::Area>(std::size_t players)> area; // 游戏窗口放在哪里；players 是这一局有几个人
        // 游戏开起来了：接着登记、等它结束、清理，都和平常的测试一样。
        std::function<void(const MapTestFolder& folder, const std::filesystem::path& testMap, std::shared_ptr<Script::MapTestLaunchLease> lease, MatchTestRun* run)> started;
        std::function<void(const std::vector<Diagnostic>&)> report;
        QWidget* window = nullptr;
    };
    RoomMatchGame(QtCollab::RoomSession& room, Editor editor);

    void Keep(MapTestFolder folder, Services::MapTestArtifact artifact); // 本机发起的：测试地图已经做好了，房主会来要
    void Discard();                                                      // 没发起成

private:
    struct Prepared {
        std::optional<Services::MapTestArtifact> artifact;
        std::vector<Diagnostic> diagnostics;
        std::string why; // 来不了的原因，房间里的人都看得到
        bool differs = false;
    };
    void Place(quint64 match, const QString& file);
    void Enter(quint64 match, const QString& name, quint32 key, quint16 port);
    void Launched(quint64 match, Result<Script::MapTestLaunchReceipt> launched);
    void End(quint64 match);
    [[nodiscard]] MatchTestRun* Follow(std::shared_ptr<Script::MapTestLaunchLease> lease);
    static void Drop(MapTestFolder folder); // 没用上或者用完了，在后台删掉

    QtCollab::RoomSession& room_;
    QtCollab::RoomMatches& matches_;
    const Editor editor_;
    MapTestFolder folder_;                              // 测试地图在这里面，用到这一局完了
    std::optional<Services::MapTestArtifact> own_;      // 本机做好、还没用上的
    std::optional<Services::MapTestArtifact> artifact_; // 准备好了，人齐了就能开
    quint64 match_ = 0;                                 // 给哪一局准备的
    std::weak_ptr<Script::MapTestLaunchLease> lease_;
    std::vector<Match::Area> area_;                     // 游戏窗口放在了哪里
    QtCollab::WorkerLife life_;
};

} // namespace War3Map::QtApp
