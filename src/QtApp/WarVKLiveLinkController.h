#pragma once

#include "War3MapCore/Services/WarVKLiveLink.h"

#include <QObject>
#include <QString>
#include <QTimer>

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace War3Map::QtApp {

// 一局测试的 WarVK 联动在界面线程的一侧。连接与收发都在 Core 客户端的工作线程里；本对象只在界面线程整理事件：
// 握手或游戏里重进地图时整份发送地图 WarVK 设置、点光和视口镜头，改动时补发差异、镜头变化时发最新的一份，
// 命令被拒、镜头被游戏夹住或游戏的昼夜开关会覆盖发去的太阳时报告问题，给状态栏一句连接状态，并留着游戏回传的实际镜头供核对。
// 业务判断（发什么、何时复原）在 Core 的 PlanWarVKLiveLinkUpdate；这里不另写一套。
class WarVKLiveLinkController final : public QObject {
    Q_OBJECT
public:
    // 取当前地图要联动的内容（Plugins::WarVKPackageCommandSet，命令文字由 WarVK 包里的 Lua 生成）。地图已换或设置读不出时返回失败，此时不发送。
    using SettingsSource = std::function<Result<Services::WarVKLiveLinkMapState>()>;
    // 取当前视口镜头（已换成魔兽字段）；没有视口、新镜头的帧还没画完或换算失败时为空，此时不发，稍后补发。
    using CameraSource = std::function<std::optional<Services::WarVKLiveLinkCamera>()>;
    enum class State { Waiting, Linked, Ended };

    // omittedObjects：这一局测试副本没有建、交给联动建的点光数（联动测试的副本不建对象）。
    [[nodiscard]] static Result<std::unique_ptr<WarVKLiveLinkController>> Start(std::wstring pipeName, SettingsSource settings,
        CameraSource camera = {}, std::size_t omittedObjects = 0);
    ~WarVKLiveLinkController() override;

    // 地图 WarVK 设置可能变了（导入表变化时调用）；与上次发出的相同则不发。
    void SettingsChanged();
    // 视口镜头变了；客户端只留最新的一份，拖动时不堆积。镜头刚提交、帧还没画完时取不到，每 50 毫秒补取一次，最多 2 秒；
    // 仍取不到就在问题列表里记一条（握手、重进地图和复原时世界页可能没开，那几处取不到不报）。
    void CameraChanged();
    // 测试游戏已退出：断开并停止等待。
    void GameEnded();

    [[nodiscard]] State CurrentState() const noexcept { return state_; }
    [[nodiscard]] QString StatusText() const;
    [[nodiscard]] Services::WarVKLiveLinkClientStatus ClientStatus() const;
    [[nodiscard]] const QString& EndReason() const noexcept { return endReason_; }
    [[nodiscard]] std::size_t OmittedObjects() const noexcept { return omittedObjects_; }
    // 游戏最近回传的实际镜头与矩阵（W1 验收时用来定换算公式）。
    [[nodiscard]] const std::optional<Services::WarVKLiveLinkCameraState>& GameCamera() const noexcept { return gameCamera_; }
    // 最近一次交给客户端发出的视口镜头（换算后的魔兽字段），与 GameCamera 对照。
    // 客户端会合并还没写出的镜头，管道上实际写出的是其中最后一个。
    [[nodiscard]] const std::optional<Services::WarVKLiveLinkCamera>& SentCamera() const noexcept { return sentCamera_; }

signals:
    void StatusChanged(const QString& text);
    // 命令被拒、设置读不出等，按警告记入问题列表。
    void Problem(const QString& code, const QString& message);
    // 收到游戏回传的镜头（GameCamera 已更新）。
    void GameCameraChanged();

private:
    WarVKLiveLinkController(SettingsSource settings, CameraSource camera, std::size_t omittedObjects);
    void Drain();
    void Handle(const Services::WarVKLiveLinkEvent& event);
    void SendSettings(bool full);
    void RequestCamera(bool fromViewport = false);
    void SendCamera();

    SettingsSource settings_;
    CameraSource camera_;
    std::unique_ptr<Services::WarVKLiveLinkClient> client_;
    std::atomic<bool> drainQueued_{false};
    State state_ = State::Waiting;
    QString endReason_;
    Services::WarVKLiveLinkMapState sent_;
    std::size_t omittedObjects_ = 0;
    std::optional<Services::WarVKLiveLinkCameraState> gameCamera_;
    std::optional<Services::WarVKLiveLinkCamera> sentCamera_;
    std::set<std::string> reportedClamps_; // 每个被夹的镜头字段一局只报一次
    Services::WarVKLiveLinkDayNightOverride reportedDayNight_; // 昼夜开关覆盖太阳：每项一局只报一次
    QTimer cameraRetry_;
    int cameraRetries_ = 0;
    bool cameraFromViewport_ = false;   // 正在补取的是视口里的改动：最终取不到要报告
    bool cameraDropReported_ = false;   // 已报过一次，发出成功前不再重复
};

} // namespace War3Map::QtApp
