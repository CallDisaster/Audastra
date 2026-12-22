#include "WorldNearbyModels.h"
#include "WorldAnimationPlayer.h"
#include "WorldSelectionProperties.h"
#include "War3MapCore/DiagnosticTrace.h"
#include "War3MapCore/Render/TerrainCliffs.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string_view>
#include <unordered_set>
#include <utility>

namespace War3Map::Modules {
namespace {
std::string ModelKey(std::string_view path) {
    std::string key(path);
    for (auto& c : key) c = c == '/' ? '\\' : c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    return key;
}
}
std::vector<std::uint32_t> NearbyPlacements(std::span<const Render::ModelInstanceRequest> requests, float x, float y,
    const NearbyPlacementLimits& limits) {
    struct Candidate { float distance = 0; std::uint32_t request = 0; };
    std::vector<Candidate> candidates;
    std::unordered_set<std::string> all;
    for (std::size_t i = 0; i < requests.size(); ++i) {
        const auto& request = requests[i];
        if (request.modelPath.empty()) continue;
        all.insert(ModelKey(request.modelPath));
        const float distance = std::hypot(request.position[0] - x, request.position[1] - y);
        if (distance <= limits.radius) candidates.push_back({distance, static_cast<std::uint32_t>(i)}); // 非有限坐标不满足
    }
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        return a.distance != b.distance ? a.distance < b.distance : a.request < b.request;
    });
    std::vector<std::uint32_t> result;
    std::unordered_set<std::string> used;
    for (const auto& candidate : candidates) {
        if (result.size() >= limits.instances) break;
        auto key = ModelKey(requests[candidate.request].modelPath);
        if (!used.contains(key)) {
            if (used.size() >= limits.models) continue; // 种类到上限后，仍补上已选种类的其它实例
            used.insert(std::move(key));
        }
        result.push_back(candidate.request);
    }
    if (all.size() < used.size() + limits.minimumRemaining) return {};
    return result;
}

Render::AnimationLimits WorldAnimationLimits(bool particles) {
    auto limits=Render::InteractiveAnimationPreviewLimits();
    limits.retainUnsupportedStatic=true; limits.enableParticles=particles;
    limits.enablePremPreview=true;
    // 整张世界共用一份帧预算：上万实例的姿势会占满默认 64 MiB，粒子几乎全被预算拒绝。
    // 世界页放宽到 512 MiB（仍是有界活跃预算，独立预览/缩略图保持原默认）。
    limits.maxFrameBytes=512ull*1024*1024;
    // 视野内全部特效共用的粒子池：默认 65536 个粒子在特效多的大图上只够一百多个实例，其余全被省略。
    // 世界页放宽到 8 倍，顶点用到单帧硬上限；实际显示多少仍由帧预算和按帧耗时自适应的实例数控制。
    limits.particles.maxParticles=524288; limits.particles.maxRibbonSegments=262144;
    limits.particles.maxVertices=Render::kMaxParticleFrameVertices;
    // 整张世界的模型与贴图原始字节：大型地图光导入资源就有几百 MiB，默认 256 MiB 会让后读到的资源全部不可用。
    limits.maxAssetBytes=2048ull*1024*1024;
    // 贴图用满总量时仍给 sampler / 绑定留出位置：多出的贴图逐张降级，不让整个场景加载失败。
    limits.geometry.textureMetadataReserveBytes=16ull*1024*1024;
    // 测量对照用 FORGE_WORLD_TEXTURE_BUDGET_MIB 压低贴图总量（不低于预留），验证超预算时逐张降级的是同一批贴图。
    if(const auto* budget=std::getenv("FORGE_WORLD_TEXTURE_BUDGET_MIB")){
        const auto mib=std::strtoull(budget,nullptr,10);
        if(mib>0&&mib<limits.geometry.maxTotalTextureBytes/(1024*1024))
            limits.geometry.maxTotalTextureBytes=std::max(limits.geometry.textureMetadataReserveBytes+1,mib*1024*1024);
    }
    return limits;
}

void AppendStandPhases(Render::AnimationAdvance& advance, const Render::AnimatedModelScene& scene,
    std::span<const Render::AnimationInstanceSpec> specs) {
    for (std::size_t i = 0; i < specs.size() && i < scene.sequences.size(); ++i) {
        const auto stand = Render::FindAnimationSequence(scene.sequences[i], "Stand", specs[i].model.animationProperties);
        if (!stand) continue;
        const auto& sequence = scene.sequences[i][*stand];
        if (sequence.end <= sequence.start) continue;
        Render::AnimationEdit phase; phase.identity = specs[i].identity;
        phase.elapsedMs = WorldStandStartMs(specs[i].hostKey,
            std::min<std::uint64_t>(1000, static_cast<std::uint64_t>(sequence.end) - sequence.start));
        advance.edits.push_back(std::move(phase));
    }
}

NearbyModels PrepareNearbyModels(NearbyModelsRequest request, const WorldTerrainSources& sources, const WorldResourceReader* verified) try {
    DiagnosticTrace::Scope timing("world-models-nearby");
    NearbyModels result;
    auto opened = OpenWorldResourceReader(sources, verified);
    if (!opened.Succeeded()) { result.diagnostics = std::move(opened.diagnostics); return result; }
    const std::shared_ptr<WorldResourceReader> reader(std::move(*opened.value));
    request.ground.Apply(request.models, reader->Resolver());
    std::vector<Render::AnimationInstanceSpec> specs;
    specs.reserve(request.models.size());
    for (std::size_t i = 0; i < request.models.size(); ++i) {
        Render::AnimationInstanceSpec spec; spec.identity = {i + 1, request.session.generation};
        spec.hostKey = WorldPlacementHostKey(request.ids[i]);
        spec.model = std::move(request.models[i]);
        spec.elapsedMs = 0; spec.globalMs = 1000;
        specs.push_back(std::move(spec));
    }
    auto limits = WorldAnimationLimits(false); // 特效随整图一起出现，这里只求快
    limits.enablePremPreview = false;
    limits.loadReaderFactory = WorldPrefetchReaderFactory(sources, reader);
    auto service = Render::ModelAnimationService::Create(request.session, specs,
        [&](auto path, auto maximum) { return reader->ReadAnimationResource(path, maximum); }, limits,
        request.cliffs ? std::span<const Render::BakedModelMesh>(request.cliffs->meshes) : std::span<const Render::BakedModelMesh>{});
    if (!service.Succeeded()) { result.diagnostics = std::move(service.diagnostics); return result; }
    // 不给视区：读取期间镜头可能移动，附近实例都要有姿势。
    Render::AnimationAdvance first; first.worldCamera = request.camera;
    AppendStandPhases(first, *(*service.value)->Scene(), specs);
    auto frame = (*service.value)->Prepare(nullptr, first);
    if (!frame.Succeeded()) { result.diagnostics = std::move(frame.diagnostics); return result; }
    if (auto current = reader->VerifyCurrentSource(); !current.Succeeded()) {
        result.diagnostics = std::move(current.diagnostics); return result;
    }
    result.service = std::move(*service.value); result.frame = std::move(*frame.value); result.ids = std::move(request.ids);
    return result;
} catch (const std::exception& error) {
    NearbyModels result;
    result.diagnostics.push_back({DiagnosticSeverity::Error, "World", "WORLD_NEARBY_MODELS", error.what(), std::nullopt});
    return result;
}
void NearbyModelsShown::Show(const std::shared_ptr<const Render::AnimatedModelScene>& scene, std::vector<MapData::PlacementId> ids) {
    scene_ = scene; address_ = scene.get(); ids_ = std::move(ids); submitting_ = true;
}
bool NearbyModelsShown::Shows(const std::shared_ptr<const Render::AnimatedModelScene>& shown) const noexcept {
    return shown && shown.get() == address_ && !scene_.owner_before(shown) && !shown.owner_before(scene_);
}
const std::vector<MapData::PlacementId>* NearbyModelsShown::Ids(
    const std::shared_ptr<const Render::AnimatedModelScene>& shown) const noexcept {
    return !ids_.empty() && (submitting_ || Shows(shown)) ? &ids_ : nullptr;
}
std::vector<MapData::PlacementId> NearbyModelsShown::Take() noexcept { submitting_ = false; return std::exchange(ids_, {}); }
void NearbyModelsShown::Restore(std::vector<MapData::PlacementId> ids, const std::shared_ptr<const Render::AnimatedModelScene>& shown) {
    if (Shows(shown)) ids_ = std::move(ids); else Clear();
}
void NearbyModelsShown::Clear() noexcept { scene_.reset(); address_ = nullptr; ids_.clear(); submitting_ = false; }

}
