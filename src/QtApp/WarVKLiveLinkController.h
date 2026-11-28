#pragma once

#include "War3MapCore/Services/WarVKLiveLink.h"

#include <QObject>
#include <QString>

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace War3Map::QtApp {

// 一局测试的 WarVK 联动在界面线程的一侧。连接与收发都在 Core 客户端的工作线程里；本对象只在界面线程整理事件：
// 握手或游戏里重进地图时整份发送地图 WarVK 设置，设置改动时补发差异，命令被拒时报告问题，给状态栏一句连接状态。
// 业务判断（发什么、何时复原）在 Core 的 PlanWarVKLiveLinkSettingsUpdate；这里不另写一套。
class WarVKLiveLinkController final : public QObject {
    Q_OBJECT
public:
    // 取当前地图的 WarVK 设置命令（MapData::WarVKInitCommands）。地图已换或设置读不出时返回失败，此时不发送。
    using SettingsSource = std::function<Result<std::vector<std::string>>()>;
    enum class State { Waiting, Linked, Ended };

    [[nodiscard]] static Result<std::unique_ptr<WarVKLiveLinkController>> Start(std::wstring pipeName, SettingsSource settings);
    ~WarVKLiveLinkController() override;

    // 地图 WarVK 设置可能变了（导入表变化时调用）；与上次发出的相同则不发。
    void SettingsChanged();
    // 测试游戏已退出：断开并停止等待。
    void GameEnded();

    [[nodiscard]] State CurrentState() const noexcept { return state_; }
    [[nodiscard]] QString StatusText() const;
    [[nodiscard]] Services::WarVKLiveLinkClientStatus ClientStatus() const;
    [[nodiscard]] const QString& EndReason() const noexcept { return endReason_; }

signals:
    void StatusChanged(const QString& text);
    // 命令被拒、设置读不出等，按警告记入问题列表。
    void Problem(const QString& code, const QString& message);

private:
    explicit WarVKLiveLinkController(SettingsSource settings);
    void Drain();
    void Handle(const Services::WarVKLiveLinkEvent& event);
    void SendSettings(bool full);

    SettingsSource settings_;
    std::unique_ptr<Services::WarVKLiveLinkClient> client_;
    std::atomic<bool> drainQueued_{false};
    State state_ = State::Waiting;
    QString endReason_;
    std::vector<std::string> sentSettings_;
};

} // namespace War3Map::QtApp
