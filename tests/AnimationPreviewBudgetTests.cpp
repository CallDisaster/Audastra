#include "War3MapCore/Render/AnimationPreviewBudget.h"
#include "AnimationParticleContinuityTests.h"
#include <algorithm>
#include <bit>
#include <cstring>
#include <iostream>
#include <stdexcept>

namespace {
using namespace War3Map;
using namespace War3Map::Render;
void Check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
AnimationPreviewBudgetSample Sample(std::uint64_t number, std::uint64_t cost) {
    AnimationPreviewBudgetSample sample;
    sample.frameNumber = sample.contentVersion = number;
    sample.completedSteadyNs = 1000000000ull + number * 33000000ull;
    sample.completedCpuNs = cost; sample.animationCpuNs = cost / 2;
    sample.completed = sample.visible = true; return sample;
}
void Controller() {
    AnimationPreviewBudgetController controller;
    Check(controller.Status().quality == AnimationPreviewQuality::Balanced && controller.Status().instanceLimit == 2048 &&
        !controller.Status().hasCompletedFrameSample, "default quality fabricated a measured sample");
    Check(!AnimationPreviewQualityFromName("unknown") && AnimationPreviewQualityFromName("power-saving") ==
        AnimationPreviewQuality::PowerSaving, "quality parser accepted an unknown preference");
    controller.SetOmissions(997, 1100);
    auto invalid = Sample(1, 8000000); invalid.completed = false;
    Check(!controller.Observe(invalid) && !controller.Status().hasCompletedFrameSample, "rejected frame changed budget evidence");
    invalid = Sample(1, 8000000); invalid.visible = false;
    Check(!controller.Observe(invalid), "occluded frame influenced adaptation");
    for (std::uint64_t i = 1; i <= 11; ++i) (void)controller.Observe(Sample(i, 8000000));
    Check(controller.Status().instanceLimit == 2048, "one fast sample raised the budget without hysteresis");
    Check(controller.Observe(Sample(12, 8000000)) && controller.Status().instanceLimit == 2560,
        "completed fast frames did not expand a visibly omitted budget");
    Check(!controller.Status().gpuDrawNs && controller.Status().completedCpuNs == 8000000,
        "CPU upload/draw/present was mislabeled as GPU time");
    auto duplicate = Sample(13, 100000000); duplicate.contentVersion = 12;
    Check(!controller.Observe(duplicate) && controller.Status().completedCpuNs == 8000000,
        "a repeated pose was charged repeatedly by renderer frames");
    controller.SetQuality(AnimationPreviewQuality::PowerSaving);
    Check(controller.Status().instanceLimit == 256 && controller.Status().minimumIntervalMs == 66,
        "power-saving did not use its own bounded work/cadence");
    controller.SetOmissions(100, 100);
    for (std::uint64_t i = 1; i <= 12; ++i) (void)controller.Observe(Sample(i, 8000000));
    Check(controller.Status().instanceLimit == 320, "power-saving did not expand a visibly omitted budget");
    controller.SetTemporaryFull(true);
    Check(controller.ParticleBudget().maxInstances == UINT32_MAX && controller.ParticleBudget().maxAnchorSamples ==
        kMaximumPreviewAnchorSamples, "temporary full removed structural safety limits or retained a time cap");
    for (std::uint64_t i = 13; i <= 30; ++i) (void)controller.Observe(Sample(i, 100000000));
    controller.SetTemporaryFull(false);
    Check(controller.Status().instanceLimit == 320, "temporary full secretly changed the selected adaptive limit");
    for (std::uint64_t i = 31; i <= 40; ++i) (void)controller.Observe(Sample(i, 100000000));
    Check(controller.Status().instanceLimit == 256, "sustained slow completed frames did not reduce admission");
    for (std::uint64_t i = 41; i <= 400; ++i) (void)controller.Observe(Sample(i, 100000000));
    Check(controller.Status().instanceLimit == 256, "power-saving fell below its starting limit");
    controller.ResetMeasurements();
    Check(controller.Status().quality == AnimationPreviewQuality::PowerSaving && !controller.Status().temporaryFull &&
        !controller.Status().hasCompletedFrameSample && controller.Status().instanceLimit == 256,
        "scene reset persisted temporary full or lost the author quality preference");
    controller.SetQuality(AnimationPreviewQuality::Complete);
    Check(controller.ParticleBudget().maxInstances == UINT32_MAX, "complete mode retained time-based omissions");
    AnimationPreviewBudgetController idle;
    for (std::uint64_t i = 1; i <= 120; ++i) (void)idle.Observe(Sample(i, 1000000));
    Check(idle.Status().instanceLimit == 2048, "budget expanded despite no omitted effects");
    // 慢的原因不是特效时（例如显卡画地形），一直很慢也停在起始值，不会白白少播。
    AnimationPreviewBudgetController stuck;
    for (std::uint64_t i = 1; i <= 1000; ++i) (void)stuck.Observe(Sample(i, 45000000));
    Check(stuck.Status().hasCompletedFrameSample && stuck.Status().instanceLimit == 2048,
        "a cost that fewer effects cannot lower still removed effects");
    AnimationPreviewBudgetController gpu; gpu.SetOmissions(997, 1100);
    for (std::uint64_t i = 1; i <= 24; ++i) (void)gpu.Observe(Sample(i, 1000000));
    Check(gpu.Status().instanceLimit == 3200, "sustained fast frames did not keep expanding the budget");
    const auto busy = [&](std::uint64_t number) {
        auto actual = Sample(number, 1000000); actual.gpuDrawNs = 100000000; (void)gpu.Observe(actual);
    };
    for (std::uint64_t i = 25; i <= 31; ++i) busy(i);
    Check(gpu.Status().instanceLimit == 3200, "budget oscillated within the 250ms hold period");
    busy(32);
    Check(gpu.Status().instanceLimit == 2400 && gpu.Status().gpuDrawNs == 100000000,
        "actual GPU timestamp was ignored or confused with CPU time");
    for (std::uint64_t i = 33; i <= 300; ++i) busy(i);
    Check(gpu.Status().instanceLimit == 2048, "a raised budget did not return to exactly its starting limit");
    for (std::uint64_t i = 301; i <= 400; ++i) (void)gpu.Observe(Sample(i, 1000000));
    Check(gpu.Status().instanceLimit > 2048, "budget did not expand again after the load went away");
    std::cout << "controller: measured feedback, hysteresis, modes, unknown/duplicate frames and scene reset\n";
}
void Admission() {
    using AnimationParticleContinuityTest::Model;
    using AnimationParticleContinuityTest::Texture;
    using AnimationParticleContinuityTest::Good;
    auto model = Model();
    Image::DecodedImage image; image.width=image.height=8; image.rgba.assign(8*8*4,std::byte{255});
    const auto texture = Good(Image::EncodeBlpPaletted(image));
    // 降低原创夹具的发射率，单独命中全图锚样瓶颈，而非总活粒子内存门。
    const auto word = [&](std::size_t offset) {
        std::uint32_t value = 0;
        for (unsigned i = 0; i < 4; ++i) value |= std::to_integer<std::uint32_t>(model[offset + i]) << (i * 8);
        return value;
    };
    bool changedRate = false;
    for (std::size_t at = 4; at + 8 <= model.size();) {
        const auto size = word(at + 4);
        if (std::memcmp(model.data() + at, "PRE2", 4) == 0) {
            const auto nodeSize = word(at + 12);
            const auto rateOffset = at + 12 + nodeSize + 20;
            Check(rateOffset + 4 <= at + 8 + size, "fixture PRE2 rate offset was invalid");
            const auto raw = std::bit_cast<std::uint32_t>(1.0f);
            for (unsigned i = 0; i < 4; ++i) model[rateOffset + i] = static_cast<std::byte>((raw >> (i * 8)) & 255u);
            changedRate = true; break;
        }
        at += 8 + size;
    }
    Check(changedRate, "fixture did not contain PRE2");
    const auto read = [&](std::string_view path, std::uint64_t) {
        return Result<AnimationResource>::Success({path == "budget.mdx" ? model : texture,
            "budget-admission-fixture", std::string(64, 'b')});
    };
    constexpr std::size_t count = 800;
    std::vector<AnimationInstanceSpec> specs(count);
    for (std::size_t i = 0; i < count; ++i) {
        auto& spec = specs[i]; spec.identity = {i + 1, 7}; spec.hostKey = "budget:" + std::to_string(i);
        spec.model.modelPath = "budget.mdx"; spec.sequenceIndex = 1;
        spec.elapsedMs = 500; spec.globalMs = 0; spec.playing = true;
    }
    AnimationLimits limits; limits.enableParticles = limits.retainUnsupportedStatic = true;
    limits.playbackPolicy = AnimationPlaybackPolicy::InteractivePreview;
    auto service = Good(ModelAnimationService::Create({7, 1, "budget-fixture"}, specs, read, limits));
    const auto residentScene=service->Scene();
    Check(!residentScene->geometry.textures.empty() && !residentScene->particleTextures.empty(),
        "source mip budget fixture did not create actual model and particle texture owners");
    std::uint64_t fullTextureBytes=0,topTextureBytes=0;
    for (const auto* textures:{&residentScene->geometry.textures,&residentScene->particleTextures})
        for (const auto& decoded:*textures) {
            Check(decoded.additionalMips.size()==3 && ModelTextureRgbaBytes(decoded)==340,
                "model/particle admission discarded lower source mip levels");
            fullTextureBytes+=ModelTextureRgbaBytes(decoded); topTextureBytes+=decoded.rgba.size();
        }
    auto tightTextures=limits; tightTextures.geometry.maxTotalTextureBytes=fullTextureBytes-1;
    Check(topTextureBytes<=tightTextures.geometry.maxTotalTextureBytes,
        "source mip budget fixture would already exceed its old top-only bill");
    // 预览模式：粒子贴图副本放不进完整 mip 链预算时只省略这组粒子（记为预算省略），模型照常；严格模式仍整体拒绝。
    const auto degradedTextures=Good(ModelAnimationService::Create({7,1,"budget-fixture"},std::span(specs.data(),1),read,tightTextures));
    const auto degradedScene=degradedTextures->Scene();
    Check(!degradedScene->geometry.textures.empty() && degradedScene->particleTextures.empty() &&
        !degradedScene->particleCapabilities[0].available &&
        degradedScene->particleCapabilities[0].rejectionCode=="ANIMATION_PARTICLE_INSTANCE_BUDGET",
        "particle copy used the old top-only budget, or its overflow failed the whole preview scene");
    auto degradedAdvance=AnimationAdvance{}; degradedAdvance.playAll=true;
    degradedAdvance.worldCamera=War3RenderCore::LocalCamera{{0,0,100},{0,0,1}};
    const auto degradedFrame=Good(degradedTextures->Prepare(nullptr,degradedAdvance));
    Check(degradedFrame->instances.size()==1 && degradedFrame->budgetParticleInstances==1 && degradedFrame->particleVertices.empty(),
        "over-budget particle texture hid the model or was not reported as a budget omission");
    auto strictTextures=tightTextures; strictTextures.retainUnsupportedStatic=false;
    const auto rejectedTextures=ModelAnimationService::Create({7,1,"budget-fixture"},std::span(specs.data(),1),read,strictTextures);
    Check(!rejectedTextures.Succeeded() && !rejectedTextures.diagnostics.empty() &&
        rejectedTextures.diagnostics.front().code=="ANIMATION_PARTICLE_TEXTURE_BUDGET",
        "strict particle copy admitted a complete source chain using the old top-only budget");
    AnimationAdvance advance; advance.deltaMs = 33; advance.playAll = true;
    advance.worldCamera = War3RenderCore::LocalCamera{{0, 0, 100}, {0, 0, 1}};
    auto baseline = Good(service->Prepare(nullptr, advance));
    // 锚点取自本帧主姿势、不再逐步求骨骼后，原先的全图锚样瓶颈在默认预算下不再出现。
    Check(baseline->budgetParticleInstances == 0 && baseline->timings.particleSimulationRequests == count &&
        baseline->timings.particleAnchorRequests == 0 && baseline->timings.particleAnchorReuses == count,
        "main-pose anchors still hit the old anchor-sample bottleneck under the default budget");
    advance.previewParticleBudget = AnimationParticleFrameBudget{2, 18};
    auto limited = Good(service->Prepare(baseline.get(), advance));
    Check(limited->timings.particleSimulationRequests == 2 && limited->budgetParticleInstances == count - 2 &&
        limited->budgetParticleEmitters == count - 2 && limited->instances.size() == count,
        "soft effect admission hid models or counted PREM/offscreen as omitted supported emitters");
    const auto frozen = std::find_if(limited->particleLinks.begin(), limited->particleLinks.end(), [](const auto& link) {
        return link.budgetLimited && link.frozen;
    });
    Check(frozen != limited->particleLinks.end(), "budget omitted a prior particle state without retaining its checkpoint");
    advance.previewParticleBudget = AnimationParticleFrameBudget{UINT32_MAX, kMaximumPreviewAnchorSamples};
    auto full = Good(service->Prepare(limited.get(), advance));
    Check(full->timings.particleSimulationRequests == count && full->budgetParticleInstances == 0 &&
        full->budgetParticleEmitters == 0 && full->instances.size() == count && full->states.size() == count,
        "explicit complete preview did not resolve a safe anchor-budget bottleneck");
    Check(full->states.front().elapsedMs == baseline->states.front().elapsedMs + 66,
        "soft/full transition reset the animation clock or advanced unaccepted history");
    const auto savedVersion = full->contentVersion;
    advance.previewParticleBudget->maxAnchorSamples = kMaximumPreviewAnchorSamples + 1;
    const auto invalid = service->Prepare(full.get(), advance);
    Check(!invalid.Succeeded() && invalid.diagnostics.front().code == "ANIMATION_PREVIEW_BUDGET_INVALID" &&
        full->contentVersion == savedVersion, "oversized preview anchors bypassed safety or mutated accepted frame");
    AnimationLimits strictLimits;
    auto strictSpec = specs.front(); strictSpec.identity.generation = 8;
    auto strict = Good(ModelAnimationService::Create({8, 1, "strict-fixture"}, std::span(&strictSpec, 1), read, strictLimits));
    advance.previewParticleBudget = AnimationParticleFrameBudget{};
    Check(!strict->Prepare(nullptr, advance).Succeeded(), "preview soft policy silently weakened strict replay");
    auto constrained = limits; constrained.particles.maxAnchorNodeVisits = 1;
    auto hardSpec = specs.front(); hardSpec.identity.generation = 9;
    auto hard = Good(ModelAnimationService::Create({9, 1, "hard-node-fixture"}, std::span(&hardSpec, 1), read, constrained));
    auto retained = Good(hard->Prepare(nullptr, advance));
    Check(retained->budgetParticleInstances == 1 && retained->budgetParticleEmitters == 1 &&
        retained->timings.particleSimulationRequests == 0, "complete preview bypassed the node safety budget");
    // 缩放很小的摆放（常见的“缩到看不见”）会把世界视点换算到核心有界范围之外。
    // 预览按方向收回视点、模型照常求值；非预览仍如实拒绝，且不能连累同场景的其他实例。
    std::vector<AnimationInstanceSpec> tinySpecs(specs.begin(), specs.begin() + 2);
    for (auto& spec : tinySpecs) spec.identity.generation = 10;
    tinySpecs[1].hostKey = "budget:tiny"; tinySpecs[1].model.scale = {0.0001f, 0.0001f, 0.0001f};
    AnimationAdvance tinyAdvance; tinyAdvance.playAll = true;
    tinyAdvance.worldCamera = War3RenderCore::LocalCamera{{0, 0, 100}, {0, 0, 1}};
    const auto tiny = Good(ModelAnimationService::Create({10, 1, "tiny-fixture"}, tinySpecs, read, limits));
    const auto tinyFrame = Good(tiny->Prepare(nullptr, tinyAdvance));
    Check(tinyFrame->instances.size() == 2 && tinyFrame->hiddenInstances == 0 && tinyFrame->animatedInstances == 2 &&
        std::none_of(tinyFrame->particleLinks.begin(), tinyFrame->particleLinks.end(), [](const auto& link) {
            return link.rejectionCode == "MDX_POSE_CAMERA_INVALID"; }),
        "a tiny-scale placement pushed the local camera out of range and hid a model or failed the preview frame");
    auto exactCamera = limits; exactCamera.retainUnsupportedStatic = false;
    for (auto& spec : tinySpecs) spec.identity.generation = 11;
    const auto exact = Good(ModelAnimationService::Create({11, 1, "tiny-exact-fixture"}, tinySpecs, read, exactCamera));
    const auto refused = exact->Prepare(nullptr, tinyAdvance);
    Check(!refused.Succeeded() && !refused.diagnostics.empty() && refused.diagnostics.front().code == "MDX_POSE_CAMERA_INVALID",
        "non-preview evaluation silently replaced an out-of-range local camera");
    // 缩放为 0 的摆放没有体积、变换不可逆：预览里只是它自己不参与朝向相机，其余实例和整帧不受影响。
    for (auto& spec : tinySpecs) spec.identity.generation = 12;
    tinySpecs[1].model.scale = {0, 0, 0};
    const auto flat = Good(ModelAnimationService::Create({12, 1, "flat-fixture"}, tinySpecs, read, limits));
    const auto flatFrame = Good(flat->Prepare(nullptr, tinyAdvance));
    Check(flatFrame->instances.size() == 2 && flatFrame->animatedInstances >= 1,
        "a zero-scale placement failed the whole preview frame");
    std::cout << "admission: main-pose anchors clear the old bottleneck, model retention, frozen checkpoint, full recovery and hard/strict gates\n";
}
} // namespace
int main(int argc, char** argv) try {
    const std::string_view group = argc > 1 ? argv[1] : "all";
    if (group == "all" || group == "controller") Controller();
    if (group == "all" || group == "admission") Admission();
    if (group != "all" && group != "controller" && group != "admission") throw std::runtime_error("unknown budget test group");
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n'; return 1;
}
