#include "WorldShoreLayer.h"
#include "WorldViewport.h"

#include <QEvent>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <exception>
#include <map>
#include <numbers>

namespace War3Map::Modules {
namespace {
constexpr int kIntervalMs = 50;
// 离镜头最近的这么多段才放粒子：平常视角下只有几十段，拉到全图时远处的浪花只有几个像素。
constexpr Render::AnimationParticleFrameBudget kBudget{1024, Render::kMaximumPreviewAnchorSamples};

Render::AnimationLimits Limits() {
    auto limits = Render::InteractiveAnimationPreviewLimits();
    limits.retainUnsupportedStatic = true;
    limits.enableParticles = true;
    limits.maxFrameBytes = 256ull * 1024 * 1024;
    limits.particles.maxParticles = 262144;
    limits.particles.staggerEmission = true;
    limits.poseWorkers = 2; // 每段只有几个粒子，不和主场景抢核心
    return limits;
}
// 由位置定出的随机数：同一处每次都一样，相邻的格子互不相干。
std::uint64_t PlaceHash(const std::array<float, 3>& position) {
    std::uint64_t value = 14695981039346656037ull;
    for (std::size_t i = 0; i < 2; ++i) {
        std::uint32_t bits = 0;
        std::memcpy(&bits, &position[i], sizeof(bits));
        value = (value ^ bits) * 1099511628211ull;
    }
    value ^= value >> 30; value *= 0xbf58476d1ce4e5b9ull;
    value ^= value >> 27; value *= 0x94d049bb133111ebull;
    return value ^ (value >> 31);
}
Diagnostic UnusableModel(const WorldShore& shore, std::string_view reason) {
    return {DiagnosticSeverity::Warning, "World.Shore", "WORLD_SHORE_MODEL_UNAVAILABLE",
        "浪花模型“" + shore.models.front() + "”不能用：" + std::string(reason), std::nullopt};
}
QString DiagnosticText(const std::vector<Diagnostic>& diagnostics) {
    if (diagnostics.empty()) return QStringLiteral("岸边浪花没有显示");
    return QString::fromUtf8("岸边浪花没有显示：" + diagnostics.front().message + "（" + diagnostics.front().code + "）");
}
} // namespace

std::vector<std::uint32_t> ShoreActionWeights(std::span<const std::byte> model) {
    const auto word = [&](std::size_t at) {
        std::uint32_t value = 0;
        std::memcpy(&value, model.data() + at, sizeof(value));
        return value;
    };
    std::vector<std::uint32_t> weights;
    if (model.size() < 4 || std::memcmp(model.data(), "MDLX", 4) != 0) return weights;
    for (std::size_t at = 4; at + 8 <= model.size();) {
        const std::size_t size = word(at + 4), body = at + 8;
        if (size > model.size() - body) break;
        if (std::memcmp(model.data() + at, "SEQS", 4) != 0) { at = body + size; continue; }
        constexpr std::size_t kRecord = 132, kRarity = 96;
        for (std::size_t i = 0; i < size / kRecord; ++i) {
            float rarity = 0;
            std::memcpy(&rarity, model.data() + body + i * kRecord + kRarity, sizeof(rarity));
            const auto weight = 100.0 / std::pow(2.0, static_cast<double>(rarity));
            weights.push_back(weight >= 1 && weight <= 1000000 ? static_cast<std::uint32_t>(weight) : 0);
        }
        break;
    }
    return weights;
}
std::uint32_t PickShoreAction(std::span<const std::uint32_t> weights, std::uint64_t pick) {
    std::uint64_t total = 0;
    for (const auto weight : weights) total += weight;
    if (total == 0) return 0;
    auto left = pick % total;
    for (std::uint32_t i = 0; i < weights.size(); ++i) {
        if (left < weights[i]) return i;
        left -= weights[i];
    }
    return 0;
}

Result<PreparedWorldShore> PrepareWorldShore(std::shared_ptr<const WorldShore> shore, const std::string& sourceIdentity,
    const Render::AnimationResourceReader& read, const Render::AnimationView& view,
    const PreparedWorldShore* previous, const Render::AnimationFrame* latest) {
    using Output = Result<PreparedWorldShore>;
    const bool update = previous && latest && previous->service && previous->shore && previous->shore->models == shore->models
        && previous->service->Scene()->sourceIdentity == sourceIdentity;
    PreparedWorldShore next;
    next.shore = shore;
    if (update) { next.weights = previous->weights; next.lastIdentity = previous->lastIdentity; }
    const auto generation = update ? previous->service->Scene()->generation : Render::NextAnimationSerial();
    Render::AnimationInstanceDelta change;
    change.session = {generation, update ? previous->service->Scene()->documentRevision + 1 : 1, sourceIdentity};

    // 每格至多一段，按位置对；形状、朝向、水面高度都没变的接着用原来的实例。
    std::map<std::pair<float, float>, const PreparedWorldShore::Placed*> before;
    if (update) for (const auto& placed : previous->placed)
        before.emplace(std::pair{placed.wave.position[0], placed.wave.position[1]}, &placed);
    next.placed.reserve(shore->waves.size());
    for (const auto& wave : shore->waves) {
        if (const auto same = before.find({wave.position[0], wave.position[1]}); same != before.end() && same->second->wave == wave) {
            next.placed.push_back(*same->second); ++next.kept;
            before.erase(same);
            continue;
        }
        const auto shape = static_cast<std::size_t>(wave.shape);
        auto& weights = next.weights[shape];
        if (!weights) {
            const auto model = read(shore->models[shape], 4 * 1024 * 1024);
            weights = model.Succeeded() && model.value ? ShoreActionWeights(model.value->bytes) : std::vector<std::uint32_t>{};
        }
        const auto pick = PlaceHash(wave.position);
        Render::AnimationInstanceSpec spec;
        spec.identity = {++next.lastIdentity, generation};
        spec.hostKey = "shore:" + std::to_string(next.lastIdentity);
        spec.model.modelPath = shore->models[shape];
        spec.model.position = wave.position;
        spec.model.angle = static_cast<float>(wave.degrees) * std::numbers::pi_v<float> / 180.0f;
        spec.sequenceIndex = PickShoreAction(*weights, pick);
        spec.elapsedMs = spec.globalMs = pick >> 40 & 4095; // 各段从动作的不同位置开始，水花不会一起溅
        spec.playing = true;
        next.placed.push_back({wave, spec.identity});
        change.additions.push_back(std::move(spec));
    }
    for (const auto& [place, placed] : before) change.removals.push_back(placed->identity);

    Render::AnimationAdvance first;
    first.worldView = view;
    first.previewParticleBudget = kBudget;
    if (update) {
        if (change.additions.empty() && change.removals.empty()) {
            next.service = previous->service; next.frame = previous->frame;
            return Output::Success(std::move(next));
        }
        // 一段不剩时动画服务没有东西可留，直接新建更简单；增删出错同样退回全部新建。
        if (next.kept != 0) {
            auto plan = previous->service->PrepareInstanceCatalog(std::move(change), read);
            if (plan.Succeeded()) {
                auto changed = previous->service->PrepareInstanceDelta(*latest, **plan.value, first);
                if (changed.Succeeded()) {
                    next.service = std::move(changed.value->service); next.frame = std::move(changed.value->frame);
                    return Output::Success(std::move(next));
                }
            }
        }
        return PrepareWorldShore(std::move(shore), sourceIdentity, read, view);
    }
    auto service = Render::ModelAnimationService::Create(change.session, change.additions, read, Limits());
    if (!service.Succeeded()) {
        auto reasons = std::move(service.diagnostics);
        if (!reasons.empty() && reasons.front().code == "ANIMATION_GEOMETRY_UNAVAILABLE")
            reasons.insert(reasons.begin(), UnusableModel(*shore, reasons.front().message));
        return {std::nullopt, std::move(reasons)};
    }
    const auto scene = (*service.value)->Scene();
    if (!scene->particlesEnabled || scene->particleInstanceCount == 0)
        return {std::nullopt, {UnusableModel(*shore, "模型里没有能播放的粒子。")}};
    auto frame = (*service.value)->Prepare(nullptr, first);
    if (!frame.Succeeded()) return {std::nullopt, std::move(frame.diagnostics)};
    next.service = std::move(*service.value); next.frame = std::move(*frame.value);
    return Output::Success(std::move(next));
}

Result<std::shared_ptr<const Render::AnimationFrame>> AdvanceWorldShore(const PreparedWorldShore& shore,
    const Render::AnimationFrame& latest, const Render::AnimationView& view, std::uint64_t deltaMs) {
    Render::AnimationAdvance advance;
    advance.deltaMs = std::min<std::uint64_t>(deltaMs, 1000);
    advance.worldView = view;
    advance.previewParticleBudget = kBudget;
    return shore.service->Prepare(&latest, advance);
}

struct WorldShoreLayer::Work {
    std::uint64_t serial = 0;
    std::shared_ptr<const WorldShore> shore;
    std::shared_ptr<const PreparedWorldShore> prepared;
    std::shared_ptr<const Render::AnimationFrame> frame;
    std::vector<Diagnostic> diagnostics;
    double ms = 0;
};

WorldShoreLayer::WorldShoreLayer(WorldViewport& viewport, QObject* parent)
    : QObject(parent), viewport_(&viewport), layerId_(Render::NextAnimationSerial()) {
    viewport.installEventFilter(this);
    timer_.setInterval(kIntervalMs);
    connect(&timer_, &QTimer::timeout, this, &WorldShoreLayer::Next);
    connect(&viewport, &WorldViewport::AnimationCameraChanged, this, [this] { viewChanged_ = true; });
}
WorldShoreLayer::~WorldShoreLayer() {
    timer_.stop();
    if (worker_) disconnect(worker_, nullptr, this, nullptr);
    if (viewport_) {
        viewport_->removeEventFilter(this);
        (void)viewport_->RemoveModelLayer(layerId_);
    }
}
void WorldShoreLayer::SetShore(std::shared_ptr<const WorldShore> shore) {
    if (shore && shore->waves.empty()) shore.reset();
    // 地形的多数改动不碰水岸：内容一样就不动。
    if (shore && wanted_ && shore->models == wanted_->models && shore->waves == wanted_->waves) return;
    wanted_ = std::move(shore);
    if (!wanted_) { ++serial_; Remove(); shown_.reset(); frame_.reset(); }
    UpdateTimer();
    Next();
}
void WorldShoreLayer::SetSources(WorldTerrainSources sources, std::function<bool()> current) {
    if (sources_ && !SameWorldTerrainSources(*sources_, sources)) {
        ++serial_; Remove(); shown_.reset(); frame_.reset(); failed_.reset(); // 换了来源：模型可能不同
    }
    sources_ = std::move(sources); current_ = std::move(current);
    RebindParent();
}
void WorldShoreLayer::SetPlaying(bool playing) {
    if (playing_ == playing) return;
    playing_ = playing;
    clock_.invalidate();
    UpdateTimer();
}
void WorldShoreLayer::RebindParent() {
    // 主名单事务已清掉旧父场景上的层；不能用本地 submitted 猜它仍在。
    submitted_ = false; removalPending_ = false; parentEpoch_ = failedEpoch_ = 0;
    Present(); UpdateTimer(); Next();
}
void WorldShoreLayer::SetSubmissionDeferred(bool deferred) {
    if (deferred_ == deferred) return;
    deferred_ = deferred;
    if (deferred) return;
    if (removalPending_) Remove();
    Present(); UpdateTimer();
}
void WorldShoreLayer::Clear() {
    ++serial_; timer_.stop();
    Remove();
    wanted_.reset(); failed_.reset(); sources_.reset(); current_ = {}; shown_.reset(); frame_.reset();
    parentEpoch_ = failedEpoch_ = 0; clock_.invalidate(); lastMessage_.clear(); lastDiagnostics_.clear();
}
void WorldShoreLayer::Remove() {
    if (deferred_) { removalPending_ = submitted_ || removalPending_; submitted_ = false; return; }
    if (viewport_ && (submitted_ || removalPending_)) (void)viewport_->RemoveModelLayer(layerId_);
    submitted_ = false; removalPending_ = false;
}
void WorldShoreLayer::UpdateTimer() {
    if (wanted_ && sources_ && viewport_ && viewport_->isVisible()) { if (!timer_.isActive()) timer_.start(); }
    else { timer_.stop(); clock_.invalidate(); }
}
void WorldShoreLayer::Next() {
    if (worker_ || deferred_ || !wanted_ || !sources_ || !viewport_ || !viewport_->isVisible() || !viewport_->RendererReady()
        || !viewport_->HasModelLayerSupport() || !viewport_->HasParticleSupport()) return;
    if (current_ && !current_()) return;
    const bool build = !shown_ || shown_->shore != wanted_;
    if (build && wanted_ == failed_) return;
    if (!build) {
        Present(); // 主场景换代后重新挂上
        if (!submitted_ || (!playing_ && !viewChanged_)) return;
    }
    auto work = std::make_shared<Work>();
    work->serial = serial_; work->shore = wanted_;
    const auto delta = playing_ && clock_.isValid() ? static_cast<std::uint64_t>(std::max<qint64>(clock_.elapsed(), 0)) : 0;
    if (playing_) clock_.start();
    viewChanged_ = false;
    auto* worker = QThread::create([work, build, delta, sources = *sources_, shown = shown_, frame = frame_, view = viewport_->AnimationViewSnapshot()] {
        try {
            if (!build) {
                QElapsedTimer spent; spent.start();
                auto advanced = AdvanceWorldShore(*shown, *frame, view, delta);
                work->ms = static_cast<double>(spent.nsecsElapsed()) / 1e6;
                if (advanced.Succeeded()) work->frame = std::move(*advanced.value);
                else work->diagnostics = std::move(advanced.diagnostics);
                return;
            }
            // 用到新模型才打开地图与游戏文件：平常改地形不碰它们。
            std::optional<Result<std::unique_ptr<WorldResourceReader>>> reader;
            const Render::AnimationResourceReader read = [&](std::string_view path, std::uint64_t maximum) -> Result<Render::AnimationResource> {
                if (!reader) reader.emplace(WorldResourceReader::Open(sources));
                if (!reader->Succeeded()) return {std::nullopt, reader->diagnostics};
                return (*reader->value)->ReadAnimationResource(path, maximum);
            };
            auto prepared = PrepareWorldShore(work->shore, sources.archiveSha, read, view, shown.get(), frame.get());
            if (reader && !reader->Succeeded()) { work->diagnostics = std::move(reader->diagnostics); return; }
            if (!prepared.Succeeded()) { work->diagnostics = std::move(prepared.diagnostics); return; }
            if (reader)
                if (const auto valid = (*reader->value)->VerifyCurrentSource(); !valid.Succeeded()) { work->diagnostics = valid.diagnostics; return; }
            work->prepared = std::make_shared<const PreparedWorldShore>(std::move(*prepared.value));
            work->frame = work->prepared->frame;
        } catch (const std::exception& error) {
            work->diagnostics.push_back({DiagnosticSeverity::Error, "World.Shore", "WORLD_SHORE_BUILD", error.what(), std::nullopt});
        }
    });
    worker_ = worker;
    connect(worker, &QThread::finished, this, [this, work, build] { worker_ = nullptr; Finish(*work, build); });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start(QThread::LowPriority);
}
void WorldShoreLayer::Finish(const Work& work, bool build) {
    if (work.serial != serial_ || (current_ && !current_())) return; // 已换图或不要了
    if (!build) workMs_ = work.ms;
    if (!work.frame) {
        Remove(); shown_.reset(); frame_.reset();
        // 播放中出错（例如连续开了很久）重新准备一次；连准备都不成就不再试。
        if (build) { failed_ = work.shore; Report(DiagnosticText(work.diagnostics), work.diagnostics); }
        return;
    }
    if (build) {
        shown_ = work.prepared; needsSubmit_ = true;
        const auto unavailable = shown_->service->Scene()->unavailableInstances.size();
        auto text = tr("岸边浪花：%1 处").arg(static_cast<qulonglong>(shown_->placed.size()));
        if (unavailable) text += tr("，其中 %1 处的模型不能用").arg(static_cast<qulonglong>(unavailable));
        Report(std::move(text), {});
    }
    frame_ = work.frame;
    Present();
    if (shown_->shore != wanted_) Next();
}
void WorldShoreLayer::Present() {
    if (deferred_ || !viewport_ || !shown_ || !frame_ || !viewport_->isVisible() || !viewport_->RendererReady()) return;
    const auto epoch = viewport_->MeasurementModelEpoch();
    if (!epoch) { submitted_ = false; parentEpoch_ = failedEpoch_ = 0; return; } // 主场景尚未就绪或正在重启
    if (needsSubmit_ || !submitted_ || epoch != parentEpoch_) {
        if (!needsSubmit_ && epoch == failedEpoch_) return; // 同一主场景上失败不反复重试
        const auto status = viewport_->SetModelLayer(layerId_, shown_->service->Scene(), frame_);
        needsSubmit_ = false;
        submitted_ = status.Succeeded(); parentEpoch_ = submitted_ ? epoch : 0; failedEpoch_ = submitted_ ? 0 : epoch;
        presented_ = frame_->contentVersion; blank_ = frame_->particleVertices.empty();
        if (!submitted_) { (void)viewport_->RemoveModelLayer(layerId_); Report(DiagnosticText(status.diagnostics), status.diagnostics); }
        return;
    }
    if (frame_->contentVersion == presented_) return;
    // 画面里没有浪花、上一帧也没有：不用惊动渲染器。
    const bool blank = frame_->particleVertices.empty();
    if (blank && blank_) return;
    presented_ = frame_->contentVersion; blank_ = blank;
    QElapsedTimer spent; spent.start();
    if (!viewport_->UpdateModelLayer(layerId_, frame_).Succeeded()) submitted_ = false; // 下次重交
    showMs_ = static_cast<double>(spent.nsecsElapsed()) / 1e6;
}
bool WorldShoreLayer::eventFilter(QObject* watched, QEvent* event) {
    if (watched == viewport_) {
        if (event->type() == QEvent::Hide) { timer_.stop(); clock_.invalidate(); Remove(); }
        else if (event->type() == QEvent::Show)
            QTimer::singleShot(0, this, [this] { if (viewport_ && viewport_->isVisible()) RebindParent(); });
    }
    return QObject::eventFilter(watched, event);
}
WorldShoreLayer::State WorldShoreLayer::Current() const {
    return {wanted_ ? wanted_->waves.size() : 0, frame_ ? frame_->particleVertices.size() : 0,
        submitted_, wanted_ && wanted_ == failed_, workMs_, showMs_};
}
void WorldShoreLayer::Report(QString text, std::vector<Diagnostic> diagnostics) {
    if (text == lastMessage_) return;
    lastMessage_ = std::move(text); lastDiagnostics_ = std::move(diagnostics);
    emit Message(lastMessage_);
}
} // namespace War3Map::Modules
