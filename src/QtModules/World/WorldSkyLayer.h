#pragma once
#include "WorldTerrainAssets.h"
#include "War3MapCore/RenderPluginSkyLight.h"
#include "War3MapCore/Render/DayNightLighting.h"
#include "War3MapCore/Render/ModelAnimation.h"
#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QThread>
#include <QTimer>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace War3Map::Modules {
class WorldViewport;

struct PreparedWorldSky {
    std::shared_ptr<Render::ModelAnimationService> service;
    std::shared_ptr<const Render::AnimationFrame> frame;
    std::uint64_t durationMs = 0; // 动作的长度；0 表示没有动作
    bool looping = false;         // 带全局序列：与时刻无关，一直在动
    std::shared_ptr<const Render::MdxModel> light; // 只含模型的光源与动作，求天空自己的光用；没有光源为空
};
// 天空模型的动作由游戏时刻决定，不自己循环：整段动作线性对应一天 0–24 时（1.27a 与昼夜模型同一个回调）。
[[nodiscard]] std::uint64_t WorldSkyElapsedMs(std::uint64_t durationMs, float hours);
// 天空自己的光：1.27a 画天空用光照组 0，即天空模型带的平行光（取法与昼夜模型相同）。模型没有平行光时为空。
[[nodiscard]] std::optional<War3RenderSkyLightV2> WorldSkyLight(const Render::MdxModel& model, float hours);
// 读取天空模型并求 hours 时刻的画面；在后台线程调用。模型没有可画的网格时返回 WORLD_SKY_MODEL_UNAVAILABLE。
[[nodiscard]] Result<PreparedWorldSky> PrepareWorldSky(const std::string& modelPath,
    const Render::AnimationSession& session, const Render::AnimationResourceReader& read,
    float hours = Render::kDefaultDayNightHours);

// 地图天空模型（WarVK 设置的 sky.model，游戏里由 SetSkyModel 设置）单独成一个天空附加层：
// 插件以镜头为原点最先画、雾按材质自己的标志、不遮挡场景。模型在后台线程读取；画面跟着时刻走，只有带全局序列的才按 10 帧/秒更新。
// 附加层挂在主模型场景上，主场景换代后重新提交；地图没有任何模型（没有主场景）时不显示。
class WorldSkyLayer final : public QObject {
    Q_OBJECT
public:
    explicit WorldSkyLayer(WorldViewport& viewport, QObject* parent = nullptr);
    ~WorldSkyLayer() override;
    // 显示指定天空模型；模型和来源都相同时只重挂（主场景换代不重读天空）。换模型时旧的留到新的读好再换。
    // current 为假时丢弃迟到的读取结果。
    void Show(std::string modelPath, WorldTerrainSources sources, Render::AnimationSession session,
        std::function<bool()> current);
    void SetHours(float hours); // 时刻（0–24）；值没变不做事
    void RebindParent(); // 主场景或实例名单安装后由宿主调用
    // 主名单事务进行中不得增删改附加层；结束后补交。
    void SetSubmissionDeferred(bool deferred);
    void Clear();
    [[nodiscard]] const std::string& ModelPath() const noexcept { return path_; }
    [[nodiscard]] const std::vector<Diagnostic>& LastDiagnostics() const noexcept { return lastDiagnostics_; }
signals:
    void Message(const QString& text);
protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
private:
    struct Work;
    void Submit();
    void Tick();
    void Remove();
    void UpdateTimer();
    void ShowHours();
    void ApplyLight();
    void Report(QString text, std::vector<Diagnostic> diagnostics);
    QPointer<WorldViewport> viewport_;
    QPointer<QThread> worker_;
    QTimer timer_;
    QElapsedTimer clock_;
    std::string path_, shownPath_; // 要显示的；正在显示的（换模型时旧的留到新的读好）
    std::optional<WorldTerrainSources> sources_;
    Render::AnimationSession session_;
    std::function<bool()> current_;
    std::shared_ptr<Render::ModelAnimationService> service_;
    std::shared_ptr<const Render::AnimationFrame> frame_;
    std::shared_ptr<const Render::MdxModel> light_;
    std::uint64_t serial_ = 0, parentEpoch_ = 0, failedEpoch_ = 0;
    std::uint64_t durationMs_ = 0;
    float hours_ = Render::kDefaultDayNightHours, shownHours_ = Render::kDefaultDayNightHours;
    bool looping_ = false, submitted_ = false, deferred_ = false, removalPending_ = false;
    QString lastMessage_;
    std::vector<Diagnostic> lastDiagnostics_;
    const std::uint64_t layerId_;
};
} // namespace War3Map::Modules
