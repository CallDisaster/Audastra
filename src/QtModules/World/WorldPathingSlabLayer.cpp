#include "WorldPathingSlabLayer.h"
#include "WorldViewport.h"

#include "War3MapCore/MapData/MapTerrain.h"

#include <algorithm>

namespace War3Map::Modules {
namespace {
bool SameInputs(const std::vector<Render::PathingSlabInput>& a, const std::vector<Render::PathingSlabInput>& b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](const auto& left, const auto& right) {
        return left.center == right.center && left.pathTexture == right.pathTexture;
    });
}
} // namespace

WorldPathingSlabLayer::WorldPathingSlabLayer(WorldViewport* viewport, QObject* parent)
    : QObject(parent), viewport_(viewport) {
    // 主场景换代（换图、实例增量、渲染器重启）会使附加层失效；按父场景身份检查并重提交。
    timer_.setInterval(250);
    connect(&timer_, &QTimer::timeout, this, [this] {
        if (!viewport_ || !scene_) return;
        const auto epoch = viewport_->MeasurementModelEpoch();
        if (submitted_ ? epoch != parentEpoch_ : epoch != failedEpoch_) Submit(); // 同一父场景上失败不反复重试。
    });
}
WorldPathingSlabLayer::~WorldPathingSlabLayer() { Clear(); }

bool WorldPathingSlabLayer::Show(std::vector<Render::PathingSlabInput> inputs,
    std::shared_ptr<const MapData::TerrainGridSnapshot> terrain, Render::AnimationSession session) {
    if (terrain == terrain_ && SameInputs(inputs, inputs_)) {
        if (scene_ && !submitted_) Submit(); // 输入没变只补提交；渲染器未就绪时由定时器接着试
        return false;
    }
    inputs_ = std::move(inputs); terrain_ = std::move(terrain);
    scene_.reset(); frame_.reset(); cells_ = omittedOffTerrain_ = 0; submitted_ = false; failedEpoch_ = 0;
    const auto remove = [this] {
        timer_.stop();
        if (viewport_) {
            auto removed = viewport_->RemoveModelLayer(LayerId);
            if (status_.Succeeded()) status_ = std::move(removed);
        }
    };
    status_ = {};
    if (inputs_.empty() || !terrain_) { remove(); return true; }
    constexpr float alpha = 0.5f; // 编辑器标记的透明度，不是原版数据
    auto built = Render::CreatePathingSlabAsset(inputs_, *terrain_, alpha);
    if (!built.Succeeded()) { status_ = {std::move(built.diagnostics)}; remove(); return true; }
    cells_ = built.value->cells; omittedOffTerrain_ = built.value->omittedOffTerrain;
    if (!built.value->asset) { remove(); return true; }
    Render::AnimationInstanceSpec spec;
    spec.identity = {1, session.generation}; spec.hostKey = "world-pathing-slabs"; // 实例代次必须等于会话代次
    spec.model.modelPath = "editor-pathing-slabs"; spec.model.ownedStaticAsset = std::move(built.value->asset);
    const Render::AnimationResourceReader noRead = [](std::string_view, std::uint64_t) {
        return Result<Render::AnimationResource>::Failure("World.PathingSlab", "WORLD_PATHING_SLAB_UNEXPECTED_READ",
            "占地格子是编辑器自己画的，不读取资源。");
    };
    auto limits = Render::InteractiveAnimationPreviewLimits();
    limits.enableParticles = false; limits.geometry.maxModels = 1; limits.geometry.maxInstances = 1;
    auto service = Render::ModelAnimationService::Create(std::move(session), std::span(&spec, 1), noRead, limits);
    if (!service.Succeeded()) { status_ = {std::move(service.diagnostics)}; remove(); return true; }
    auto frame = (*service.value)->Prepare(nullptr, {});
    if (!frame.Succeeded()) { status_ = {std::move(frame.diagnostics)}; remove(); return true; }
    scene_ = (*service.value)->Scene(); frame_ = std::move(*frame.value);
    timer_.start(); Submit();
    return true;
}

void WorldPathingSlabLayer::RebindParent() { submitted_ = false; failedEpoch_ = 0; if (scene_) Submit(); }

void WorldPathingSlabLayer::Clear() {
    timer_.stop();
    if (viewport_) status_ = viewport_->RemoveModelLayer(LayerId);
    inputs_.clear(); terrain_.reset(); scene_.reset(); frame_.reset();
    cells_ = omittedOffTerrain_ = 0; submitted_ = false; parentEpoch_ = 0; failedEpoch_ = 0;
}

void WorldPathingSlabLayer::Submit() {
    if (!viewport_ || !scene_ || !viewport_->RendererReady()) return;
    const auto epoch = viewport_->MeasurementModelEpoch();
    if (!epoch) return; // 主场景尚未就绪；附加层必须挂在有效父场景上。
    status_ = viewport_->SetModelLayer(LayerId, scene_, frame_, WAR3_RENDER_MODEL_LAYER_GROUND_DECAL_PREVIEW);
    submitted_ = status_.Succeeded();
    parentEpoch_ = submitted_ ? epoch : 0;
    failedEpoch_ = submitted_ ? 0 : epoch;
}

} // namespace War3Map::Modules
