#pragma once
#include "WorldTerrainBuild.h"
#include "War3MapCore/Render/ModelAnimation.h"
#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QThread>
#include <QTimer>
#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace War3Map::Modules {
class WorldViewport;

// 浪花模型播哪个动作：1.27a 进图时在模型的全部动作里按权重挑一个，之后一直播它；权重是 100 / 2^稀有度 取整。
// 没有动作或读不懂的文件得到空表。
[[nodiscard]] std::vector<std::uint32_t> ShoreActionWeights(std::span<const std::byte> model);
// pick 决定挑中哪个动作，同一处总是同一个；空表或全是 0 时返回 0。
[[nodiscard]] std::uint32_t PickShoreAction(std::span<const std::uint32_t> weights, std::uint64_t pick);

struct PreparedWorldShore {
    struct Placed {
        MapData::ShoreWave wave;
        War3RenderCore::InstanceIdentity identity;
    };
    std::shared_ptr<const WorldShore> shore;
    std::shared_ptr<Render::ModelAnimationService> service;
    std::shared_ptr<const Render::AnimationFrame> frame; // 准备好时的第一帧
    std::vector<Placed> placed;
    std::array<std::optional<std::vector<std::uint32_t>>, 3> weights; // 用到过的模型各动作的权重
    std::uint64_t lastIdentity = 0;
    std::size_t kept = 0; // 从上一份接着播的段数
};
// 后台线程调用。previous（latest 是它最近一帧）用同一组模型时只增删变了的浪花，其余的粒子接着走；否则全部新建。
// 只有第一次用到某个模型时才调用 read。
[[nodiscard]] Result<PreparedWorldShore> PrepareWorldShore(std::shared_ptr<const WorldShore> shore, const std::string& sourceIdentity,
    const Render::AnimationResourceReader& read, const Render::AnimationView& view,
    const PreparedWorldShore* previous = nullptr, const Render::AnimationFrame* latest = nullptr);
// 后台线程调用：从 latest 往前走 deltaMs，镜头外的不算。
[[nodiscard]] Result<std::shared_ptr<const Render::AnimationFrame>> AdvanceWorldShore(const PreparedWorldShore& shore,
    const Render::AnimationFrame& latest, const Render::AnimationView& view, std::uint64_t deltaMs);

// 岸边浪花单独成一个附加模型层，每秒更新 20 次，求值在后台线程。位置由地形算出，不是地图里的摆放物，不能选中。
// 附加层挂在主模型场景上，主场景换代后重新提交；地图里一个模型都没有时主场景是空的，照样能挂。
class WorldShoreLayer final : public QObject {
    Q_OBJECT
public:
    explicit WorldShoreLayer(WorldViewport& viewport, QObject* parent = nullptr);
    ~WorldShoreLayer() override;
    // 地形就绪或改动之后：要显示哪些浪花，空指针表示没有。
    void SetShore(std::shared_ptr<const WorldShore> shore);
    // 主场景装好之后：从哪里读模型。current 为假时丢弃迟到的结果。
    void SetSources(WorldTerrainSources sources, std::function<bool()> current);
    void SetPlaying(bool playing);
    void RebindParent(); // 主场景或实例名单安装后由宿主调用
    // 主名单事务进行中不得增删改附加层；结束后补交。
    void SetSubmissionDeferred(bool deferred);
    void Clear();
    [[nodiscard]] std::shared_ptr<const Render::AnimationFrame> CurrentFrame() const noexcept { return frame_; }
    [[nodiscard]] bool Submitted() const noexcept { return submitted_; }
    [[nodiscard]] const std::vector<Diagnostic>& LastDiagnostics() const noexcept { return lastDiagnostics_; }
    struct State {
        std::size_t waves = 0, particleVertices = 0; // 要显示的段数；当前帧镜头里的粒子
        bool submitted = false, failed = false;
        double workMs = 0; // 最近一次在后台求值用的时间
        double showMs = 0; // 最近一次在界面线程交给渲染器用的时间
    };
    [[nodiscard]] State Current() const;
signals:
    void Message(const QString& text);
protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
private:
    struct Work;
    void Next();
    void Finish(const Work& work, bool build);
    void Present();
    void Remove();
    void UpdateTimer();
    void Report(QString text, std::vector<Diagnostic> diagnostics);
    QPointer<WorldViewport> viewport_;
    QPointer<QThread> worker_;
    QTimer timer_;
    QElapsedTimer clock_;
    std::shared_ptr<const WorldShore> wanted_, failed_; // 要显示的；读不出来的不反复重试
    std::optional<WorldTerrainSources> sources_;
    std::function<bool()> current_;
    std::shared_ptr<const PreparedWorldShore> shown_;
    std::shared_ptr<const Render::AnimationFrame> frame_;
    std::uint64_t serial_ = 0, parentEpoch_ = 0, failedEpoch_ = 0, presented_ = 0; // presented_：已交给渲染器的那一帧
    bool playing_ = true, viewChanged_ = false, submitted_ = false, needsSubmit_ = false;
    bool deferred_ = false, removalPending_ = false, blank_ = false;
    double workMs_ = 0, showMs_ = 0;
    QString lastMessage_;
    std::vector<Diagnostic> lastDiagnostics_;
    const std::uint64_t layerId_;
};
} // namespace War3Map::Modules
