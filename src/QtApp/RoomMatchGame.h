#pragma once

#include "MapTestFolder.h"
#include "MatchTestRun.h"
#include "RoomMatches.h"
#include "War3MapCore/Script/MapTestToolchain.h"

#include <QObject>

#include <functional>
#include <memory>
#include <optional>

namespace War3Map::QtApp {

struct RoomMatchFacts { // 发起以前先弄清楚的，请人的时候告诉大家
    Match::MatchMap map; // 座位照选好的坐
    Match::GameIdentity game;
    Services::MapTestExtras extras;
};

// 和房间里的人一起测试时，这台电脑上的那个魔兽：地图到了就准备好，人齐了就打开它自己走进那一局，这一局完了就收拾。
// 谁参加、什么时候开始归 QtCollab::RoomMatches；谁发起的都一样走这里。
class RoomMatchGame final : public QObject {
    Q_OBJECT
public:
    struct Editor { // 主窗口给的
        std::function<QString()> busy; // 现在开不了游戏的原因，例如别的测试还开着；能开时为空
        std::function<bool()> saving;  // 正在存盘：不用推掉，等它存完
        std::function<std::vector<Match::Area>(std::size_t players)> area; // 游戏窗口放在哪里；players 是这一局有几个人
        // 游戏开起来了：接着登记、等它结束、清理，都和平常的测试一样。
        std::function<void(const MapTestFolder& folder, const std::filesystem::path& testMap, std::shared_ptr<Script::MapTestLaunchLease> lease, MatchTestRun* run)> started;
        std::function<void(const std::vector<Diagnostic>&)> report;
        QWidget* window = nullptr;
    };
    struct Copy { // 一份测试地图和它在的文件夹。拿着它的人用完了要清掉
        MapTestFolder folder;
        Services::MapTestArtifact artifact;
    };
    RoomMatchGame(QtCollab::RoomSession& room, Editor editor);
    ~RoomMatchGame() override;

    // 发起的人先看自己这边开不开得了，再去请别人。要读完整张地图，放在后台做；下面那个也是。
    [[nodiscard]] static Result<RoomMatchFacts> Study(const Services::MapTestArtifact& artifact, const std::vector<Match::SeatChoice>& seats, const std::vector<Match::Seat>& offered);
    struct Prepared {
        std::optional<Copy> copy; // 空的：来不了
        std::vector<Diagnostic> diagnostics;
        std::string why, note; // 来不了的原因；来得了，可是要大家知道的。房间里的人都看得到
    };
    // 收来的那份地图放进这台电脑自己的测试文件夹，看看和发起的人能不能打到一起、游戏开不开得了。
    [[nodiscard]] static Prepared Prepare(Services::MapTestRequest request, const Collab::MatchTerms& terms);
    void Keep(Copy made); // 本机发起的：测试地图已经做好、看过开得了，房主会来要
    void Discard();       // 没发起成

private:
    void Place(quint64 match, const QString& file);
    void Enter(quint64 match, const QString& name, quint32 key, quint16 port);
    void Launched(quint64 match, quint64 attempt, const Copy& copy, Result<Script::MapTestLaunchReceipt> launched);
    void Refuse(quint64 match, const QString& why);
    void End(quint64 match);
    [[nodiscard]] MatchTestRun* Follow(std::shared_ptr<Script::MapTestLaunchLease> lease);
    static void Drop(std::optional<Copy>& copy); // 没用上，在后台删掉

    QtCollab::RoomSession& room_;
    QtCollab::RoomMatches& matches_;
    const Editor editor_;
    std::optional<Copy> own_;   // 本机做好、还没用上的
    std::optional<Copy> ready_; // 准备好了，人齐了就能开
    quint64 match_ = 0;         // 给哪一局准备的
    quint64 attempt_ = 0;       // 第几次准备。后台做完时已经不是这一次了的，做出来的自己收走
    std::weak_ptr<Script::MapTestLaunchLease> lease_;
    std::vector<Match::Area> area_; // 游戏窗口放在了哪里
    QtCollab::WorkerLife life_;
};

} // namespace War3Map::QtApp
