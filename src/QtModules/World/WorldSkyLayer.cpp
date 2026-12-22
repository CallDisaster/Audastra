#include "WorldSkyLayer.h"
#include "WorldViewport.h"
#include "War3MapCore/RenderPluginModelLayers.h"

#include <QEvent>

#include <algorithm>
#include <cmath>
#include <exception>

namespace War3Map::Modules {
namespace {
QString DiagnosticText(const std::vector<Diagnostic>& diagnostics) {
    if (diagnostics.empty()) return QStringLiteral("天空模型没有显示");
    return QString::fromUtf8(diagnostics.front().code + "：" + diagnostics.front().message);
}
// 把动作放到 hours 对应的位置；deltaMs 只推进全局序列。
Render::AnimationAdvance AtHours(const Render::AnimationFrame& frame, std::uint64_t durationMs, float hours, std::uint64_t deltaMs = 0) {
    Render::AnimationAdvance advance;
    advance.deltaMs = deltaMs;
    Render::AnimationEdit edit;
    edit.identity = frame.states.front().identity;
    if (durationMs) edit.elapsedMs = WorldSkyElapsedMs(durationMs, hours);
    advance.edits.push_back(edit);
    return advance;
}
}
std::uint64_t WorldSkyElapsedMs(std::uint64_t durationMs, float hours) {
    if (durationMs == 0) return 0;
    const auto day = std::clamp(std::isfinite(hours) ? hours : Render::kDefaultDayNightHours, 0.0f, 24.0f) / 24.0;
    // 24 时取最后一毫秒：动作末尾一到就会绕回开头。
    return std::min(static_cast<std::uint64_t>(std::llround(static_cast<double>(durationMs) * day)), durationMs - 1);
}
std::optional<War3RenderSkyLightV2> WorldSkyLight(const Render::MdxModel& model, float hours) {
    const auto sampled = Render::SampleDayNight(model, hours);
    if (!sampled) return std::nullopt;
    War3RenderSkyLightV2 output{};
    output.structSize = sizeof(output);
    float length = 0;
    for (std::size_t i = 0; i < 3; ++i) {
        // 模型里的数值不可信：非有限的不用，超出插件范围的夹住。
        if (!std::isfinite(sampled->towardLight[i]) || !std::isfinite(sampled->diffuse[i]) || !std::isfinite(sampled->ambient[i]))
            return std::nullopt;
        output.towardLight[i] = sampled->towardLight[i];
        output.lightColor[i] = std::clamp(sampled->diffuse[i], 0.0f, 16.0f);
        output.ambientColor[i] = std::clamp(sampled->ambient[i], 0.0f, 16.0f);
        length += output.towardLight[i] * output.towardLight[i];
    }
    if (!(length > 1.0e-6f)) return std::nullopt;
    return output;
}
Result<PreparedWorldSky> PrepareWorldSky(const std::string& modelPath, const Render::AnimationSession& session,
    const Render::AnimationResourceReader& read, float hours) {
    using Output = Result<PreparedWorldSky>;
    Render::AnimationInstanceSpec spec;
    spec.identity = {1, session.generation}; spec.hostKey = "world-sky"; // 实例代次必须等于会话代次
    spec.model.modelPath = modelPath; spec.elapsedMs = 0; spec.playing = true;
    auto limits = Render::InteractiveAnimationPreviewLimits();
    limits.retainUnsupportedStatic = true; limits.enableParticles = false; limits.poseWorkers = 1;
    limits.geometry.maxModels = 1; limits.geometry.maxInstances = 1;
    limits.geometry.maxTextureDimension = 1024; // 天空铺满画面，贴图按 1024 读取
    // 场景里不带全局序列和光源这两项：从模型字节里取。
    bool looping = false;
    std::shared_ptr<Render::MdxModel> light;
    const Render::AnimationResourceReader reader = [&](std::string_view path, std::uint64_t maximum) {
        auto resource = read(path, maximum);
        if (path == modelPath && resource.Succeeded() && resource.value)
            if (auto model = Render::ParseMdx(resource.value->bytes); model.Succeeded() && model.value) {
                looping = std::any_of(model.value->globalSequences.begin(), model.value->globalSequences.end(),
                    [](std::uint32_t period) { return period > 0; });
                if (!model.value->lights.empty()) {
                    light = std::make_shared<Render::MdxModel>();
                    light->lights = std::move(model.value->lights); light->sequences = std::move(model.value->sequences);
                }
            }
        return resource;
    };
    auto service = Render::ModelAnimationService::Create(session, std::span(&spec, 1), reader, limits);
    if (!service.Succeeded()) return {std::nullopt, std::move(service.diagnostics)};
    const auto scene = (*service.value)->Scene();
    if (!scene->unavailableInstances.empty() || scene->models.empty()) {
        const auto code = scene->unavailableInstances.empty() ? std::string("没有可画的网格")
                                                               : scene->unavailableInstances.front().code;
        return {std::nullopt, {{DiagnosticSeverity::Warning, "World.Sky", "WORLD_SKY_MODEL_UNAVAILABLE",
            "天空模型“" + modelPath + "”无法显示（" + code + "）。", std::nullopt}}};
    }
    auto frame = (*service.value)->Prepare(nullptr);
    if (!frame.Succeeded()) return {std::nullopt, std::move(frame.diagnostics)};
    const auto& states = (*frame.value)->states;
    const auto& sequences = scene->sequences[0];
    std::uint64_t duration = 0;
    if (!states.empty() && states[0].sequenceIndex < sequences.size())
        if (const auto& sequence = sequences[states[0].sequenceIndex]; sequence.end > sequence.start)
            duration = sequence.end - sequence.start;
    if (duration) {
        auto timed = (*service.value)->Prepare(frame.value->get(), AtHours(**frame.value, duration, hours));
        if (!timed.Succeeded()) return {std::nullopt, std::move(timed.diagnostics)};
        *frame.value = std::move(*timed.value);
    }
    return Output::Success({std::move(*service.value), std::move(*frame.value), duration, looping, std::move(light)});
}
struct WorldSkyLayer::Work {
    std::optional<PreparedWorldSky> sky;
    std::vector<Diagnostic> diagnostics;
};
WorldSkyLayer::WorldSkyLayer(WorldViewport& viewport, QObject* parent)
    : QObject(parent), viewport_(&viewport), layerId_(Render::NextAnimationSerial()) {
    viewport.installEventFilter(this);
    // 同一个定时器检查主场景换代（换代后重交）并推进动作。
    timer_.setInterval(100);
    connect(&timer_, &QTimer::timeout, this, &WorldSkyLayer::Tick);
}
WorldSkyLayer::~WorldSkyLayer() {
    timer_.stop();
    if (worker_) disconnect(worker_, nullptr, this, nullptr);
    if (viewport_) {
        viewport_->removeEventFilter(this);
        (void)viewport_->RemoveModelLayer(layerId_);
    }
}
void WorldSkyLayer::Show(std::string modelPath, WorldTerrainSources sources, Render::AnimationSession session,
    std::function<bool()> current) {
    if (modelPath.empty()) { Clear(); return; }
    // 天空的模型只由路径和来源决定，不随主场景的代次变：摆一个新类型的单位也会换代，那时不必重读。
    if (modelPath == path_ && sources_ && SameWorldTerrainSources(*sources_, sources)) {
        current_ = std::move(current);
        RebindParent();
        return;
    }
    ++serial_; // 还没读完的旧请求作废；已显示的旧天空留着，新的读好后原地替换
    path_ = std::move(modelPath); sources_ = std::move(sources); session_ = std::move(session); current_ = std::move(current);
    lastMessage_.clear(); lastDiagnostics_.clear();
    RebindParent();
    const auto serial = serial_;
    auto work = std::make_shared<Work>();
    auto* worker = QThread::create([work, path = path_, sources = *sources_, session = session_, hours = hours_] {
        try {
            auto reader = WorldResourceReader::Open(sources);
            if (!reader.Succeeded()) { work->diagnostics = std::move(reader.diagnostics); return; }
            const std::shared_ptr<WorldResourceReader> source(std::move(*reader.value));
            auto sky = PrepareWorldSky(path, session,
                [&](auto resource, auto maximum) { return source->ReadAnimationResource(resource, maximum); }, hours);
            if (!sky.Succeeded()) { work->diagnostics = std::move(sky.diagnostics); return; }
            const auto valid = source->VerifyCurrentSource();
            if (!valid.Succeeded()) { work->diagnostics = valid.diagnostics; return; }
            work->sky = std::move(*sky.value);
        } catch (const std::exception& error) {
            work->diagnostics.push_back({DiagnosticSeverity::Error, "World.Sky", "WORLD_SKY_BUILD", error.what(), std::nullopt});
        }
    });
    worker_ = worker;
    connect(worker, &QThread::finished, this, [this, work, serial, hours = hours_] {
        if (serial != serial_) return; // 已有更新的请求（worker_ 是它的）
        worker_ = nullptr;
        if (!current_ || !current_()) return;
        if (!work->sky) {
            // 旧天空不属于现在的设置，不能留着。
            Remove(); service_.reset(); frame_.reset(); light_.reset(); shownPath_.clear(); UpdateTimer();
            Report(DiagnosticText(work->diagnostics), work->diagnostics);
            return;
        }
        service_ = std::move(work->sky->service); frame_ = std::move(work->sky->frame);
        shownPath_ = path_; durationMs_ = work->sky->durationMs; looping_ = work->sky->looping;
        light_ = std::move(work->sky->light);
        submitted_ = false; failedEpoch_ = 0; // 插件里还是旧天空，下面的 Submit 原地替换它
        shownHours_ = hours; ShowHours();
        clock_.start();
        Submit(); UpdateTimer();
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start(QThread::LowPriority);
}
void WorldSkyLayer::SetHours(float hours) {
    if (!std::isfinite(hours) || hours == hours_) return;
    hours_ = hours;
    ShowHours();
    if (submitted_) ApplyLight();
}
// 天空挂着时用它自己的光；撤下时清掉（见 Remove）。模型没有光源的保持原样：与模型同一组光。
void WorldSkyLayer::ApplyLight() {
    if (viewport_) (void)viewport_->SetSkyLight(light_ ? WorldSkyLight(*light_, hours_) : std::nullopt);
}
// 时刻变了：求那一刻的画面；已经挂上的原地更新，没挂上的下次提交带走。
void WorldSkyLayer::ShowHours() {
    if (!service_ || !frame_ || shownHours_ == hours_) return;
    shownHours_ = hours_;
    if (!durationMs_) return;
    auto next = service_->Prepare(frame_.get(), AtHours(*frame_, durationMs_, hours_));
    if (!next.Succeeded()) { Report(DiagnosticText(next.diagnostics), next.diagnostics); return; }
    frame_ = std::move(*next.value);
    if (submitted_ && !deferred_ && viewport_ && !viewport_->UpdateModelLayer(layerId_, frame_).Succeeded()) submitted_ = false;
}
void WorldSkyLayer::RebindParent() {
    // 主名单事务已清掉旧父场景上的层；不能用本地 submitted 猜它仍在。
    submitted_ = false; removalPending_ = false; parentEpoch_ = 0; failedEpoch_ = 0;
    Submit(); UpdateTimer();
}
void WorldSkyLayer::SetSubmissionDeferred(bool deferred) {
    if (deferred_ == deferred) return;
    deferred_ = deferred;
    if (deferred) return;
    if (removalPending_) Remove();
    Submit(); UpdateTimer();
}
void WorldSkyLayer::Clear() {
    ++serial_; timer_.stop();
    Remove();
    service_.reset(); frame_.reset(); light_.reset(); path_.clear(); shownPath_.clear(); sources_.reset(); session_ = {}; current_ = {};
    durationMs_ = 0; looping_ = false; parentEpoch_ = failedEpoch_ = 0; lastMessage_.clear(); lastDiagnostics_.clear();
}
void WorldSkyLayer::Remove() {
    if (deferred_) { removalPending_ = submitted_ || removalPending_; submitted_ = false; return; }
    if (viewport_ && (submitted_ || removalPending_)) {
        (void)viewport_->RemoveModelLayer(layerId_);
        (void)viewport_->SetSkyLight(std::nullopt);
    }
    submitted_ = false; removalPending_ = false;
}
void WorldSkyLayer::UpdateTimer() {
    if (frame_ && viewport_ && viewport_->isVisible()) { if (!timer_.isActive()) timer_.start(); }
    else timer_.stop();
}
void WorldSkyLayer::Submit() {
    if (deferred_ || !viewport_ || !service_ || !frame_ || !viewport_->isVisible() || !viewport_->RendererReady()) return;
    if (current_ && !current_()) { Clear(); return; }
    const auto epoch = viewport_->MeasurementModelEpoch();
    if (!epoch) return; // 主场景尚未就绪；附加层必须挂在有效的主场景上。
    const auto status = viewport_->SetModelLayer(layerId_, service_->Scene(), frame_, WAR3_RENDER_MODEL_LAYER_SKY);
    submitted_ = status.Succeeded();
    parentEpoch_ = submitted_ ? epoch : 0;
    failedEpoch_ = submitted_ ? 0 : epoch; // 同一主场景上失败不反复重试
    if (submitted_) {
        ApplyLight();
        Report(tr("天空模型：%1").arg(QString::fromStdString(shownPath_)), {});
    }
    else {
        (void)viewport_->RemoveModelLayer(layerId_); // 换模型时被拒：旧天空也不能留着
        Report(DiagnosticText(status.diagnostics), status.diagnostics);
    }
}
void WorldSkyLayer::Tick() {
    if (!viewport_ || !viewport_->isVisible() || !frame_) { UpdateTimer(); return; }
    if (deferred_) return;
    const auto epoch = viewport_->MeasurementModelEpoch();
    // 渲染器正在重启或主场景撤下：旧层已经不在了。新渲染器的代次可能恰好等于旧值，不能只靠比较代次判断。
    if (!epoch) { submitted_ = false; parentEpoch_ = failedEpoch_ = 0; return; }
    if (!submitted_ || epoch != parentEpoch_) {
        if (epoch != failedEpoch_) Submit();
        return;
    }
    if (!looping_ || !service_) return;
    const auto delta = static_cast<std::uint64_t>(std::clamp<qint64>(clock_.restart(), 0, 1000));
    auto next = service_->Prepare(frame_.get(), AtHours(*frame_, durationMs_, hours_, delta));
    if (!next.Succeeded()) {
        looping_ = false; // 停在当前姿势，不反复报同一错误
        Report(DiagnosticText(next.diagnostics), next.diagnostics);
        return;
    }
    if (!viewport_->UpdateModelLayer(layerId_, *next.value).Succeeded()) { submitted_ = false; return; } // 下次重交
    frame_ = std::move(*next.value);
}
bool WorldSkyLayer::eventFilter(QObject* watched, QEvent* event) {
    if (watched == viewport_) {
        if (event->type() == QEvent::Hide) { timer_.stop(); Remove(); }
        else if (event->type() == QEvent::Show)
            QTimer::singleShot(0, this, [this] { if (viewport_ && viewport_->isVisible()) RebindParent(); });
    }
    return QObject::eventFilter(watched, event);
}
void WorldSkyLayer::Report(QString text, std::vector<Diagnostic> diagnostics) {
    if (text == lastMessage_) return;
    lastMessage_ = std::move(text); lastDiagnostics_ = std::move(diagnostics);
    emit Message(lastMessage_);
}
} // namespace War3Map::Modules
