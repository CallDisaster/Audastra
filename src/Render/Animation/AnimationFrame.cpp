#include "AnimationInternal.h"
#include "War3MapCore/IO/PathText.h"
#include "AnimationParticles.h"
#include "AnimationPrem.h"
#include "AnimationPoseWarnings.h"
#include "AnimationVisibility.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <tuple>
#include <stdexcept>

namespace War3Map::Render {
using namespace War3RenderCore;
namespace {
using TimingClock = std::chrono::steady_clock;
std::uint64_t ElapsedNs(TimingClock::time_point start) noexcept {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(TimingClock::now()-start).count());
}
// 清空回收帧：各数组只留容量，其余字段取新建默认值，之后的准备与新建帧走完全相同的写入路径。
// 新增数组字段不在此列也照样正确，只是不复用其容量。
// 逐实例数组（实例状态、实例、姿势链、两种层片段）连元素一起留下：Prepare 打包时逐个整体重写，
// 省掉每帧串行析构/构造几万条姿势链，改由打包分段并行覆盖。
// keepPose 时五个姿势数组与点选包围盒连内容留下（见 AnimationFramePool::Take）。
void ResetAnimationFrameKeepingCapacity(AnimationFrame& frame, bool keepPose) noexcept {
    AnimationFrame fresh;
    const auto keep=[](auto& from,auto& to) noexcept { from.clear(); to.swap(from); };
    const auto keepElements=[](auto& from,auto& to) noexcept { to.swap(from); };
    const auto keepPoseArray=[&](auto& from,auto& to) noexcept { if (keepPose) keepElements(from,to); else keep(from,to); };
    keep(frame.requestVisibility,fresh.requestVisibility); keep(frame.requestBounds,fresh.requestBounds);
    keepElements(frame.states,fresh.states); keepElements(frame.instances,fresh.instances);
    keepPoseArray(frame.groups,fresh.groups); keepPoseArray(frame.alphas,fresh.alphas); keepPoseArray(frame.colors,fresh.colors);
    keepPoseArray(frame.layerAlphas,fresh.layerAlphas); keepElements(frame.layerSlices,fresh.layerSlices);
    keepPoseArray(frame.materialStates,fresh.materialStates); keepElements(frame.materialStateSlices,fresh.materialStateSlices);
    keepElements(frame.poses,fresh.poses); keep(frame.changedInstances,fresh.changedInstances);
    keep(frame.viewInstances,fresh.viewInstances);
    keep(frame.geosetIssues,fresh.geosetIssues); keep(frame.materialIssues,fresh.materialIssues);
    keep(frame.collisionMatrices,fresh.collisionMatrices); keepPoseArray(frame.pickBounds,fresh.pickBounds);
    // 粒子顶点连元素留下：合并时从 0 起整段覆盖再定长，只为超出旧长度的部分清零。
    keepElements(frame.particleVertices,fresh.particleVertices); keep(frame.particleDraws,fresh.particleDraws);
    keep(frame.particleMaterialFlags,fresh.particleMaterialFlags); keep(frame.particleLinks,fresh.particleLinks);
    keep(frame.diagnostics,fresh.diagnostics);
    frame=std::move(fresh);
}
void AddMotionHash(std::uint64_t& hash, const void* data, std::size_t size) noexcept {
    const auto* bytes=static_cast<const unsigned char*>(data);
    for (std::size_t i=0;i<size;++i) { hash^=bytes[i]; hash*=1099511628211ull; }
}
}
namespace {
std::atomic<std::uint32_t> framePoolSpares{4};
}
void SetAnimationFramePoolSparesOverride(std::uint32_t frames) noexcept {
    framePoolSpares.store(std::clamp(frames,1u,4u),std::memory_order_relaxed);
}
std::shared_ptr<AnimationFrame> AnimationFramePool::Take(AnimationParticleHost* particles, std::uint64_t* residentContentVersion,
    bool* recycledUnfinalized) {
    if (residentContentVersion) *residentContentVersion=0;
    if (recycledUnfinalized) *recycledUnfinalized=false;
    AnimationJitter(AnimationJitterSite::Take);
    std::unique_ptr<AnimationFrame> frame;
    {
        std::lock_guard lock(mutex_);
        if (spareCount_) {
            frame=std::move(spares_[0]);
            std::move(spares_.begin()+1, spares_.begin()+spareCount_, spares_.begin());
            --spareCount_;
        }
    }
    if (frame) {
        // 回收帧已无其他持有者：其中只剩本服务持有的粒子状态交给对应绑定借用容量。
        if (particles) RetireAnimationParticleCheckpoint(*particles,std::move(frame->particleCheckpoint));
        // 两段准备未收尾的帧（发布前被丢弃）点选包围盒与指纹不属于其内容版本，不能作沿用来源。
        const bool resident=residentContentVersion && !frame->sharedPoseRanges && frame->contentVersion && !frame->finalizePending;
        if (recycledUnfinalized) *recycledUnfinalized=frame->finalizePending;
        if (resident) *residentContentVersion=frame->contentVersion;
        ResetAnimationFrameKeepingCapacity(*frame,resident);
    } else frame=std::make_unique<AnimationFrame>();
    { std::lock_guard lock(mutex_); ++live_; } // 之后交出失败时删除器照常放回并减一
    auto self=shared_from_this();
    // 控制块分配失败时标准库会对指针调用删除器，帧回到备用位，不泄漏。
    return std::shared_ptr<AnimationFrame>(frame.release(),[self](AnimationFrame* returned) noexcept { self->Return(returned); });
}
void AnimationFramePool::Return(AnimationFrame* frame) noexcept {
    std::unique_ptr<AnimationFrame> owned(frame);
    AnimationJitter(AnimationJitterSite::Return);
    try {
        std::lock_guard lock(mutex_);
        if (live_) --live_;
        if (spareCount_ < std::min<std::size_t>(framePoolSpares.load(std::memory_order_relaxed), kMaxSpares))
            spares_[spareCount_++]=std::move(owned);
    } catch (...) {}
    // 备用位都占着时这一帧照常在此释放（锁外）。
}
AnimationFrameCounts AnimationFramePool::Count() noexcept {
    std::lock_guard lock(mutex_);
    return {live_, spareCount_};
}
bool AnimationFramePool::HasRoom() noexcept {
    std::lock_guard lock(mutex_);
    return spareCount_ < std::min<std::size_t>(framePoolSpares.load(std::memory_order_relaxed), kMaxSpares);
}
AnimationFrameCounts ModelAnimationService::FrameCounts() const noexcept { return state_->framePool->Count(); }
bool ModelAnimationService::FramePoolHasRoom() const noexcept { return state_->framePool->HasRoom(); }
AnimationFrameMemory AnimationFrameRetainedMemory(const AnimationFrame& frame) noexcept {
    AnimationFrameMemory m;
    const auto bytes=[](const auto& values) {
        return std::uint64_t(values.capacity())*sizeof(typename std::decay_t<decltype(values)>::value_type);
    };
    const auto text=[](const std::string& value) { return std::uint64_t(value.capacity())+1; };
    m.states=bytes(frame.states);
    m.instances=bytes(frame.instances)+bytes(frame.requestVisibility)+bytes(frame.changedInstances)+bytes(frame.viewInstances);
    m.groups=bytes(frame.groups);
    m.colors=bytes(frame.alphas)+bytes(frame.colors);
    m.layers=bytes(frame.layerAlphas)+bytes(frame.layerSlices)+bytes(frame.materialStates)+bytes(frame.materialStateSlices);
    m.pick=bytes(frame.collisionMatrices)+bytes(frame.pickBounds)+bytes(frame.requestBounds);
    m.other=sizeof(AnimationFrame)+bytes(frame.geosetIssues)+bytes(frame.materialIssues)+bytes(frame.diagnostics);
    // 姿势链按帧预算同一口径（含可能独占的警告记录），不逐个探查共享状态。
    m.poses=std::uint64_t(frame.poses.capacity())*kAnimationPoseLinkBudgetBytes;
    for (const auto& pose:frame.poses) m.poses+=text(pose.rejectionCode)+text(pose.rejectionMessage);
    m.particles=bytes(frame.particleVertices)+bytes(frame.particleDraws)+bytes(frame.particleMaterialFlags)+bytes(frame.particleLinks);
    for (const auto& link:frame.particleLinks) m.particles+=text(link.rejectionCode)+text(link.rejectionMessage)+text(link.resetReason);
    if (frame.particleCheckpoint) {
        const auto& checkpoint=*frame.particleCheckpoint;
        m.particleCheckpoint=sizeof(checkpoint)+checkpoint.stateBytes+checkpoint.frozen.capacity()+
            std::uint64_t(checkpoint.instances.capacity())*sizeof(std::shared_ptr<const AnimationParticleState>);
    }
    if (frame.prem) m.prem=sizeof(AnimationPremFrame)+frame.prem->storageBytes+frame.prem->workingBytes;
    return m;
}
std::uint64_t AnimationFrameRetainedBytes(const AnimationFrame& frame) noexcept {
    const auto m=AnimationFrameRetainedMemory(frame);
    return m.states+m.instances+m.poses+m.groups+m.colors+m.layers+m.pick+m.particles+m.particleCheckpoint+m.prem+m.other;
}
namespace {
std::atomic<std::uint64_t> framesAlive{0};
}
AnimationFrameLiveCount::AnimationFrameLiveCount() noexcept { framesAlive.fetch_add(1,std::memory_order_relaxed); }
AnimationFrameLiveCount::AnimationFrameLiveCount(const AnimationFrameLiveCount&) noexcept { framesAlive.fetch_add(1,std::memory_order_relaxed); }
AnimationFrameLiveCount::~AnimationFrameLiveCount() { framesAlive.fetch_sub(1,std::memory_order_relaxed); }
std::uint64_t AnimationFramesAlive() noexcept { return framesAlive.load(std::memory_order_relaxed); }
War3RenderSkinUpdateV2 AnimationFrame::Describe() const noexcept {
    return {sizeof(War3RenderSkinUpdateV2),static_cast<std::uint32_t>(instances.size()),
        static_cast<std::uint32_t>(groups.size()),static_cast<std::uint32_t>(alphas.size()),sceneVersion,contentVersion,
        sharedPoseRanges ? WAR3_RENDER_GROUP_LOCAL_COLUMN_3X4_SHARED_RANGES : WAR3_RENDER_GROUP_LOCAL_COLUMN_3X4,
        sizeof(War3RenderGroupMatrixV2),0,0,instances.data(),groups.data(),alphas.data()};
}
War3RenderDynamicColoredSkinUpdateV2 AnimationFrame::DescribeColored() const noexcept {
    War3RenderDynamicColoredSkinUpdateV2 result{}; result.base=Describe(); result.base.structSize=sizeof(result);
    result.colorFormat=WAR3_RENDER_DYNAMIC_MESH_RGB_V1;
    result.colorCount=static_cast<std::uint32_t>(colors.size()); result.colors=colors.data(); return result;
}
War3RenderMaterialSkinUpdateV2 AnimationFrame::DescribeMaterial() const noexcept {
    War3RenderMaterialSkinUpdateV2 result{}; result.base.base=Describe(); result.base.base.structSize=sizeof(result);
    if (dynamicColors) {
        result.base.colorFormat=WAR3_RENDER_DYNAMIC_MESH_RGB_V1;
        result.base.colorCount=static_cast<std::uint32_t>(colors.size()); result.base.colors=colors.data();
    }
    result.layerAlphaFormat=WAR3_RENDER_DYNAMIC_LAYER_ALPHA_V1;
    result.layerAlphaCount=static_cast<std::uint32_t>(layerAlphas.size());
    result.instanceSliceCount=static_cast<std::uint32_t>(layerSlices.size());
    result.layerAlphas=layerAlphas.empty() ? nullptr : layerAlphas.data();
    result.instanceSlices=layerSlices.empty() ? nullptr : layerSlices.data(); return result;
}
War3RenderMaterialStateSkinUpdateV2 AnimationFrame::DescribeMaterialState() const noexcept {
    War3RenderMaterialStateSkinUpdateV2 result{}; result.base=DescribeMaterial(); result.base.base.base.structSize=sizeof(result);
    result.materialStateFormat=WAR3_RENDER_DYNAMIC_MATERIAL_STATE_V1;
    result.materialStateCount=static_cast<std::uint32_t>(materialStates.size());
    result.materialInstanceSliceCount=static_cast<std::uint32_t>(materialStateSlices.size());
    result.materialStates=materialStates.empty() ? nullptr : materialStates.data();
    result.materialInstanceSlices=materialStateSlices.empty() ? nullptr : materialStateSlices.data(); return result;
}
War3RenderParticleUpdateV2 AnimationFrame::DescribeParticles(const War3RenderSkinUpdateV2* modelPose) const noexcept {
    return {sizeof(War3RenderParticleUpdateV2), static_cast<std::uint32_t>(particleVertices.size()),
        static_cast<std::uint32_t>(particleDraws.size()), 0, sceneVersion, contentVersion,
        particleVertices.data(), particleDraws.data(), modelPose};
}
War3RenderParticleMaterialUpdateV2 AnimationFrame::DescribeParticleMaterial(const War3RenderSkinUpdateV2* modelPose) const noexcept {
    War3RenderParticleMaterialUpdateV2 result{};
    result.base = DescribeParticles(modelPose); result.base.structSize = sizeof(result);
    result.materialFlagsFormat = WAR3_RENDER_PARTICLE_MATERIAL_FLAGS_V1;
    result.materialFlagsCount = static_cast<std::uint32_t>(particleMaterialFlags.size());
    result.materialFlags = particleMaterialFlags.empty() ? nullptr : particleMaterialFlags.data();
    return result;
}
void AnimatedSceneDescriptor::Refresh(const AnimatedModelScene& data, const AnimationFrame& frame) {
    textures=DescribeModelTextures(data.geometry.textures); update=frame.Describe();
    scene={sizeof(scene),static_cast<std::uint32_t>(data.vertices.size()),static_cast<std::uint32_t>(data.geometry.indices.size()),
        static_cast<std::uint32_t>(data.geometry.layers.size()),static_cast<std::uint32_t>(data.meshes.size()),
        static_cast<std::uint32_t>(data.models.size()),static_cast<std::uint32_t>(textures.chains.size()),
        data.vertices.data(),data.geometry.indices.data(),data.geometry.layers.data(),data.meshes.data(),data.models.data(),
        textures.chains.data(),&update};
    if (data.dynamicColors) { coloredUpdate=frame.DescribeColored(); scene.initialPose=&coloredUpdate.base; }
    if (data.dynamicMaterialAlphas) { materialUpdate=frame.DescribeMaterial(); scene.initialPose=&materialUpdate.base.base; }
    if (data.dynamicMaterialStates) { materialStateUpdate=frame.DescribeMaterialState(); scene.initialPose=&materialStateUpdate.base.base.base; }
}
std::shared_ptr<WorldModelScene> AnimationPickingScene(const AnimatedModelScene& scene, const AnimationFrame& frame) {
    auto result=std::make_shared<WorldModelScene>();
    result->models=scene.geometry.models; result->modelBounds=scene.geometry.modelBounds;
    AnimationPickingInstances(scene,frame,*result);
    return result;
}
void AnimationPickingInstances(const AnimatedModelScene& scene, const AnimationFrame& frame, WorldModelScene& output, bool fullScan) {
    output.instances.clear(); output.instanceRequests.clear();
    std::size_t noGeometry=0;
    const auto visit=[&](std::size_t i) {
        const auto& pose=frame.poses.at(i);
        if (pose.hidden || pose.outsideView) return;
        if (pose.noVisibleGeometry) {
            const auto particle=std::lower_bound(frame.particleLinks.begin(),frame.particleLinks.end(),pose.requestIndex,
                [](const auto& link,auto request) { return link.requestIndex<request; });
            const bool drawable=particle!=frame.particleLinks.end() && particle->requestIndex==pose.requestIndex &&
                particle->identity==pose.identity && particle->simulated && !particle->hidden && particle->vertexCount && particle->drawCount;
            if (!drawable) { ++noGeometry; return; }
        }
        output.instances.push_back(frame.instances.at(i).instance);
        output.instanceRequests.push_back(pose.requestIndex);
    };
    // 视野外的链既不可点选也不隐藏计数之外的东西：清单完整时只扫清单，视野外数量即其余链数。
    std::size_t outside=0;
    if (!fullScan && frame.viewInstancesComplete && frame.viewInstances.size()<=frame.poses.size()) {
        for (const auto i:frame.viewInstances) visit(i);
        outside=frame.poses.size()-frame.viewInstances.size();
    } else {
        for (std::size_t i=0;i<frame.instances.size();++i) visit(i);
        outside=static_cast<std::size_t>(std::count_if(frame.poses.begin(),frame.poses.end(),[](const auto& pose) { return pose.outsideView; }));
    }
    output.requestedInstances=scene.geometry.requestedInstances;
    output.skippedInstances=scene.geometry.skippedInstances+frame.hiddenInstances+noGeometry+outside;
}
Status ModelAnimationService::PrepareStandStorage(State& s, std::uint64_t frameBudget, std::uint64_t activeBudget) {
    const auto& scene=*s.scene; const auto& geometry=scene.geometry;
    const auto fail=[](const char* code,const char* text) { return AnimationFailure(code,text); };
    auto stand=std::make_shared<AnimationFrame>();
    stand->sceneVersion=scene.sceneVersion; stand->documentRevision=scene.documentRevision;
    stand->dynamicMaterialAlphas=scene.dynamicMaterialAlphas; stand->dynamicColors=scene.dynamicColors;
    stand->dynamicMaterialStates=scene.dynamicMaterialStates;
    const auto mappingBytes=(geometry.instances.size()+scene.models.size())*sizeof(std::uint32_t);
    if (mappingBytes>frameBudget-s.frameBytes)
        return fail("ANIMATION_FRAME_BUDGET","Stand变体的实例映射超过帧预算；未截断地图实例。");
    s.frameBytes+=mappingBytes;
    s.modelSlots.resize(scene.models.size()); s.modelStandPoses.assign(scene.models.size(),UINT32_MAX);
    s.standPoseIndices.resize(geometry.instances.size());
    std::vector<std::uint32_t> counts(scene.models.size()),representatives,poseModels,poseSequences;
    std::map<std::pair<std::uint32_t,std::uint32_t>,std::uint32_t> variants;
    for (std::uint32_t i=0;i<geometry.instances.size();++i) {
        const auto model=geometry.instances[i].model,request=geometry.instanceRequests[i];
        std::uint32_t sequence=UINT32_MAX;
        if (request!=kBakedInstance) {
            ++counts[model];
            const auto& spec=scene.specs[request];
            sequence=spec.action=="Stand" && !spec.sequenceIndex ? s.initial[request].sequenceIndex :
                FindAnimationSequence(scene.sequences[request],"Stand",spec.model.animationProperties).value_or(0);
        }
        const auto [found,inserted]=variants.try_emplace(std::make_pair(model,sequence),static_cast<std::uint32_t>(representatives.size()));
        if (inserted) {
            const auto metadataBytes=variants.size()*(3*kAnimationPoseLinkBudgetBytes+2*sizeof(AnimationPickBounds)+3*sizeof(std::uint32_t));
            if (metadataBytes>(frameBudget-s.frameBytes)/2)
                return fail("ANIMATION_FRAME_BUDGET","实际Stand变体缓存元数据超过帧预算；未混用其他形态。");
            representatives.push_back(request); poseModels.push_back(model); poseSequences.push_back(sequence);
            if (s.modelStandPoses[model]==UINT32_MAX) s.modelStandPoses[model]=found->second;
        }
        s.standPoseIndices[i]=found->second;
    }
    s.standPoses.resize(representatives.size());
    for (std::uint32_t p=0;p<s.standPoses.size();++p) {
        const auto m=poseModels[p]; auto& link=s.standPoses[p]; const auto& model=scene.models[m];
        link.standPoseIndex=p;
        const auto assetIndex=s.modelAssets[m]; const auto* asset=assetIndex==UINT32_MAX ? nullptr : &s.assets[assetIndex];
        link.firstGroup=static_cast<std::uint32_t>(stand->groups.size()); link.groupCount=model.groupCount;
        link.firstAlpha=static_cast<std::uint32_t>(stand->alphas.size()); link.alphaCount=model.model.meshCount;
        if (scene.dynamicMaterialAlphas)
            link.materialAlphas={static_cast<std::uint32_t>(stand->layerAlphas.size()),scene.modelLayerRanges[m].count};
        if (scene.dynamicMaterialStates) link.materialStates=link.materialAlphas;
        const auto shapeCount=asset && asset->parsed ? asset->parsed->collisionShapes.size() : 0;
        if (link.groupCount>1048576-stand->groups.size() || link.alphaCount>1048576-stand->alphas.size() ||
            shapeCount>1048576-stand->collisionMatrices.size() || link.materialAlphas.count>1048576-stand->layerAlphas.size())
            return fail("ANIMATION_FRAME_BUDGET","共享 Stand 资产片段超出一次姿势池容量；未截断实例，保留静态场景。");
        link.collisionMatrices={static_cast<std::uint32_t>(stand->collisionMatrices.size()),static_cast<std::uint32_t>(shapeCount)};
        stand->collisionMatrices.resize(stand->collisionMatrices.size()+shapeCount);
        stand->groups.resize(stand->groups.size()+link.groupCount);
        stand->alphas.resize(stand->alphas.size()+link.alphaCount,1.0f);
        stand->colors.resize(stand->colors.size()+link.alphaCount,War3RenderMeshColorV2{{1,1,1}});
        stand->layerAlphas.resize(stand->layerAlphas.size()+link.materialAlphas.count);
        if (scene.dynamicMaterialStates) {
            stand->materialStates.resize(stand->layerAlphas.size());
            if (auto status=FillAnimationMaterialStates(scene,m,link.materialStates,stand->materialStates); !status.Succeeded()) return status;
        }
        if (auto status=FillAnimationLayerAlphas(scene,m,link.materialAlphas,stand->layerAlphas); !status.Succeeded()) return status;
        for (std::uint32_t k=0;k<link.groupCount;++k) stand->groups[link.firstGroup+k]={{1,0,0,0,1,0,0,0,1,0,0,0}};
        for (std::uint32_t k=0;k<link.alphaCount;++k)
            if (!scene.meshColors.empty()) stand->colors[link.firstAlpha+k]=scene.meshColors[model.model.firstMesh+k];
        link.evaluationEpoch=s.epoch; link.poseVersion=++s.staticPoseVersion;
        if (asset) link.asset={static_cast<std::uint64_t>(assetIndex)+1,scene.generation};
        if (asset && asset->compiled.Valid() && representatives[p]!=kBakedInstance) {
            const auto requestIndex=representatives[p];
            const auto sequence=poseSequences[p];
            const auto& selected=scene.sequences[requestIndex][sequence];
            PoseRequest request; request.instance=scene.specs[requestIndex].identity; request.asset=asset->compiled.Identity();
            request.assetIndex=asset->evaluatorIndex; request.sequenceIndex=sequence;
            request.sequenceElapsedMs=selected.end>=selected.start ? (std::uint64_t(selected.end)-selected.start)/2 : 0;
            link.staticSequenceIndex=sequence; link.staticElapsedMs=request.sequenceElapsedMs;
            const auto outcome=s.evaluator->Evaluate(std::span(&request,1));
            if (outcome.error!=Code::Ok) return AnimationFailure(CodeName(outcome.error),CodeMessage(outcome.error));
            auto receipt=s.evaluator->Receipts()[0]; link.asset=receipt.asset;
            if (receipt.poseVersion) receipt.poseVersion=++s.poseVersion; // 与逐帧姿势共用宿主编号。
            link.evaluationEpoch=receipt.evaluationEpoch; link.poseVersion=receipt.poseVersion;
            link.requestIndex=requestIndex; link.identity=receipt.instance;
            if (receipt.error!=Code::Ok) {
                if (!AnimationLocalDataFailure(receipt.error)) return AnimationFailure(CodeName(receipt.error),CodeMessage(receipt.error));
                link.hidden=true; link.poseVersion=0; link.materialStateHash=0;
                const auto diagnostics=s.evaluator->Diagnostics(0);
                link.rejection=FirstAnimationPoseError(diagnostics,receipt.error);
                std::fill_n(stand->alphas.begin()+link.firstAlpha,link.alphaCount,0.0f);
                if (scene.dynamicMaterialAlphas) {
                    std::fill_n(stand->layerAlphas.begin()+link.materialAlphas.offset,link.materialAlphas.count,0.0f);
                    const auto issues=s.evaluator->MaterialIssues(0);
                    link.materialIssues={static_cast<std::uint32_t>(stand->materialIssues.size()),static_cast<std::uint32_t>(issues.size())};
                    for (const auto& issue:issues) stand->materialIssues.push_back({issue});
                    if (scene.dynamicMaterialStates) {
                        const auto textureIssues=s.evaluator->TextureIssues(0);
                        link.materialIssues.count+=static_cast<std::uint32_t>(textureIssues.size());
                        for (const auto& issue:textureIssues) stand->materialIssues.push_back({issue});
                    }
                }
            } else {
                if (auto status=CaptureAnimationPoseWarnings(link,receipt,request,s.evaluator->Diagnostics(0),true,
                    s.evaluator->MaterialAlphaPreviewWarnings(0));
                    !status.Succeeded()) return status;
                const auto groups=s.evaluator->Groups(0); const auto alphas=s.evaluator->Alphas(0); const auto colors=s.evaluator->Colors(0);
                if (groups.size()!=link.groupCount) return fail("ANIMATION_STATIC_MAPPING","共享 Stand 实际矩阵组数量不一致。");
                for (std::uint32_t k=0;k<link.groupCount;++k)
                    std::copy(groups[k].values.begin(),groups[k].values.end(),stand->groups[link.firstGroup+k].values);
                for (std::uint32_t k=0;k<link.alphaCount;++k) {
                    const auto geoset=geometry.meshGeosets[model.model.firstMesh+k];
                    if (geoset>=alphas.size() || geoset>=colors.size()) return fail("ANIMATION_STATIC_MAPPING","共享 Stand GEOA 来源越界。");
                    stand->alphas[link.firstAlpha+k]=alphas[geoset];
                    std::copy(colors[geoset].begin(),colors[geoset].end(),stand->colors[link.firstAlpha+k].rgb);
                }
                if (scene.dynamicMaterialAlphas) {
                    if (s.evaluator->LayerAlphas(0).size()!=asset->compiled.MaterialLayerCount())
                        return fail("ANIMATION_LAYER_ALPHA_MAPPING","共享 Stand 材质输出与编译布局不同。");
                    if (auto status=FillAnimationLayerAlphas(scene,m,link.materialAlphas,stand->layerAlphas,s.evaluator->LayerAlphas(0)); !status.Succeeded()) return status;
                }
                const auto issues=s.evaluator->GeosetIssues(0);
                if (scene.dynamicMaterialStates) {
                    if (s.evaluator->LayerTextureIds(0).size()!=asset->compiled.MaterialLayerCount())
                        return fail("ANIMATION_TEXTURE_MAPPING","共享Stand贴图输出与编译布局不同。");
                    if (auto status=FillAnimationMaterialStates(scene,m,link.materialStates,stand->materialStates,s.evaluator->LayerTextureIds(0),
                        s.evaluator->LayerUvTransforms(0)); !status.Succeeded()) return status;
                }
                if (issues.size()>1048576-stand->geosetIssues.size()) return fail("ANIMATION_FRAME_BUDGET","共享 Stand GEOA 诊断超过 owned 预算。");
                link.geosetIssues={static_cast<std::uint32_t>(stand->geosetIssues.size()),static_cast<std::uint32_t>(issues.size())};
                link.partial=!issues.empty();
                for (const auto& issue:issues) stand->geosetIssues.push_back({issue.geosetIndex,issue.diagnostic});
                if (asset->collisionNodes) {
                    const auto nodes=s.evaluator->Nodes(0);
                    constexpr std::array<unsigned,12> columns{0,1,2,4,5,6,8,9,10,12,13,14};
                    for (std::uint32_t k=0;k<link.collisionMatrices.count;++k) {
                        const auto node=(*asset->collisionNodes)[k]; if (node==NoIndex) continue;
                        if (node>=nodes.size()) return fail("ANIMATION_STATIC_MAPPING","共享 Stand 没有实际单节点矩阵。");
                        auto& output=stand->collisionMatrices[link.collisionMatrices.offset+k];
                        for (std::size_t column=0;column<columns.size();++column) output.matrix.values[column]=nodes[node].worldMatrix[columns[column]];
                        output.available=true;
                    }
                }
            }
        }
        link.noVisibleGeometry=!AnimationHasVisibleLayers(scene,*stand,link,m);
        if (!link.hidden) {
            link.matrixHash=AnimationBitsHash(stand->groups.data()+link.firstGroup,link.groupCount*sizeof(War3RenderGroupMatrixV2));
            link.alphaHash=AnimationBitsHash(stand->alphas.data()+link.firstAlpha,link.alphaCount*sizeof(float));
            link.colorHash=AnimationBitsHash(stand->colors.data()+link.firstAlpha,link.alphaCount*sizeof(War3RenderMeshColorV2));
            if (scene.dynamicMaterialAlphas) link.materialAlphaHash=AnimationBitsHash(stand->layerAlphas.data()+link.materialAlphas.offset,link.materialAlphas.count*sizeof(float));
            if (scene.dynamicMaterialStates) link.materialStateHash=AnimationBitsHash(stand->materialStates.data()+link.materialStates.offset,link.materialStates.count*sizeof(War3RenderMaterialStateV2));
        }
        auto instance=War3RenderSkinnedModelInstanceV2{}; instance.instance.model=m;
        instance.instance.transform[0]=instance.instance.transform[5]=instance.instance.transform[10]=1;
        instance.firstGroup=link.firstGroup; instance.firstAlpha=link.firstAlpha;
        stand->instances.push_back(instance); stand->poses.push_back(link); stand->poses.back().requestIndex=representatives[p];
        if (scene.dynamicMaterialAlphas) stand->layerSlices.push_back({link.materialAlphas.offset,link.materialAlphas.count});
        if (scene.dynamicMaterialStates) stand->materialStateSlices.push_back({link.materialStates.offset,link.materialStates.count});
    }
    if (auto status=PrepareAnimationPickBounds(scene,*stand); !status.Succeeded()) return status;
    s.scene->standPickBounds=stand->pickBounds;
    const auto standBytes=stand->groups.size()*sizeof(War3RenderGroupMatrixV2)+stand->alphas.size()*(sizeof(float)+sizeof(War3RenderMeshColorV2))+
        stand->collisionMatrices.size()*sizeof(AnimationCollisionMatrix)+stand->geosetIssues.size()*sizeof(AnimationGeosetIssue)+
        stand->layerAlphas.size()*sizeof(float)+stand->layerSlices.size()*sizeof(War3RenderMaterialLayerSliceV2)+stand->materialIssues.size()*sizeof(AnimationMaterialIssue)+
        stand->materialStates.size()*sizeof(War3RenderMaterialStateV2)+stand->materialStateSlices.size()*sizeof(War3RenderMaterialLayerSliceV2)+
        s.standPoses.size()*(3*kAnimationPoseLinkBudgetBytes+2*sizeof(AnimationPickBounds)+3*sizeof(std::uint32_t))+
        scene.models.size()*sizeof(std::vector<std::uint32_t>);
    if (standBytes>(frameBudget-s.frameBytes)/2) return fail("ANIMATION_FRAME_BUDGET","全量身份与共享 Stand 真实内存超过预算；未截断实例。");
    s.frameBytes+=2*standBytes; // 缓存与候选 owned 副本一起核算。
    s.sharedGroupCount=static_cast<std::uint32_t>(stand->groups.size());
    s.sharedAlphaCount=static_cast<std::uint32_t>(stand->alphas.size());
    s.sharedLayerAlphaCount=static_cast<std::uint32_t>(stand->layerAlphas.size());
    s.maxCollisionMatrices=stand->collisionMatrices.size(); s.maxGeosetIssues=stand->geosetIssues.size();
    s.maxMaterialIssues=stand->materialIssues.size();
    std::deque<std::uint32_t> ready;
    for (std::uint32_t m=0;m<scene.models.size();++m) {
        const auto asset=s.modelAssets[m];
        if (counts[m] && asset!=UINT32_MAX && s.assets[asset].compiled.Valid()) ready.push_back(m);
    }
    std::uint64_t activeBytes=0;
    while (!ready.empty()) {
        const auto m=ready.front(); ready.pop_front(); const auto& base=s.standPoses[s.modelStandPoses[m]];
        const auto asset=s.modelAssets[m]; const auto geosets=s.assets[asset].compiled.GeosetCount();
        const auto bytes=std::uint64_t(base.groupCount)*sizeof(War3RenderGroupMatrixV2)+
            std::uint64_t(base.alphaCount)*(sizeof(float)+sizeof(War3RenderMeshColorV2))+
            std::uint64_t(base.collisionMatrices.count)*sizeof(AnimationCollisionMatrix)+std::uint64_t(geosets)*sizeof(AnimationGeosetIssue)+
            std::uint64_t(base.materialAlphas.count)*sizeof(float)+(scene.dynamicMaterialAlphas ? sizeof(AnimationMaterialIssue) : 0)+
            (scene.dynamicMaterialStates ? std::uint64_t(base.materialAlphas.count)*sizeof(War3RenderMaterialStateV2)+sizeof(AnimationMaterialIssue) : 0)+
            2*kAnimationPoseLinkBudgetBytes+sizeof(std::uint32_t)+2*sizeof(std::pair<double,std::uint32_t>);
        if (bytes>activeBudget-activeBytes || bytes>frameBudget-s.frameBytes ||
            base.groupCount>1048576-s.sharedGroupCount || base.alphaCount>1048576-s.sharedAlphaCount ||
            base.collisionMatrices.count>1048576-s.maxCollisionMatrices || geosets>1048576-s.maxGeosetIssues) continue;
        if (base.materialAlphas.count>1048576-s.sharedLayerAlphaCount) continue;
        auto slot=base; slot.firstGroup=s.sharedGroupCount; slot.firstAlpha=s.sharedAlphaCount;
        slot.materialAlphas.offset=s.sharedLayerAlphaCount; slot.materialIssues={};
        if (scene.dynamicMaterialStates) slot.materialStates=slot.materialAlphas;
        slot.collisionMatrices.offset=static_cast<std::uint32_t>(s.maxCollisionMatrices);
        slot.geosetIssues={}; slot.staticForBudget=false; slot.hidden=false; slot.partial=false; slot.warnings={};
        s.modelSlots[m].push_back(static_cast<std::uint32_t>(s.activeSlots.size())); s.activeSlots.push_back(slot);
        s.sharedGroupCount+=base.groupCount; s.sharedAlphaCount+=base.alphaCount;
        s.sharedLayerAlphaCount+=base.materialAlphas.count;
        s.maxCollisionMatrices+=base.collisionMatrices.count; s.maxGeosetIssues+=geosets;
        if (scene.dynamicMaterialAlphas) ++s.maxMaterialIssues;
        if (scene.dynamicMaterialStates) ++s.maxMaterialIssues;
        activeBytes+=bytes; s.frameBytes+=bytes;
        if (s.modelSlots[m].size()<counts[m]) ready.push_back(m);
    }
    std::size_t eligible=0;
    for (std::uint32_t m=0;m<scene.models.size();++m) {
        const auto asset=s.modelAssets[m];
        if (asset!=UINT32_MAX && s.assets[asset].compiled.Valid()) eligible+=counts[m];
    }
    s.scene->budgetStaticInstances=eligible-s.activeSlots.size();
    s.standFrame=std::move(stand); return Status::Ok();
}
AnimationPlaybackPolicy ModelAnimationService::PlaybackPolicy() const noexcept { return state_->limits.playbackPolicy; }
Result<std::shared_ptr<const AnimationFrame>> ModelAnimationService::Prepare(const AnimationFrame* previous,
    const AnimationAdvance& advance) {
    return PrepareFrame(previous,advance,nullptr);
}
Result<AnimationStagedFrame> ModelAnimationService::PrepareStaged(const AnimationFrame* previous,
    const AnimationAdvance& advance) {
    std::function<Status()> finalize;
    auto frame=PrepareFrame(previous,advance,&finalize);
    if (!frame.Succeeded()) return {std::nullopt,std::move(frame.diagnostics)};
    return Result<AnimationStagedFrame>::Success(AnimationStagedFrame{std::move(*frame.value),std::move(finalize)});
}
Result<std::shared_ptr<const AnimationFrame>> ModelAnimationService::PrepareFrame(const AnimationFrame* previous,
    const AnimationAdvance& advance, std::function<Status()>* deferred) try {
    const auto prepareStarted=TimingClock::now();
    using Output=Result<std::shared_ptr<const AnimationFrame>>;
    const auto fail=[](const char* code,const char* text) { return Output::Failure("Render.Animation",code,text); };
    auto& s=*state_; const auto& scene=*s.scene; const auto& g=scene.geometry;
    if (advance.previewParticleBudget && (s.limits.playbackPolicy != AnimationPlaybackPolicy::InteractivePreview ||
        !advance.previewParticleBudget->maxAnchorSamples ||
        advance.previewParticleBudget->maxAnchorSamples > kMaximumPreviewAnchorSamples))
        return fail("ANIMATION_PREVIEW_BUDGET_INVALID", "单帧特效预算只适用于交互预览，且必须在锚样硬上限内。");
    if (previous && (previous->sceneVersion!=scene.sceneVersion || previous->documentRevision!=scene.documentRevision))
        return fail("ANIMATION_FRAME_STALE","旧帧不属于当前模型场景或地图修订。");
    std::uint64_t residentVersion=0; // 回收帧留着的姿势数组属于哪一帧；0 = 没有留下
    bool recycledUnfinalized=false;
    auto frame=s.framePool->Take(s.particles.get(),&residentVersion,&recycledUnfinalized);
    frame->timings.recycledUnfinalized=recycledUnfinalized ? 1 : 0;
    frame->sceneVersion=scene.sceneVersion; frame->documentRevision=scene.documentRevision;
    frame->previewParticleBudget=advance.previewParticleBudget;
    frame->timings.candidateInstances=g.instances.size();
    AnimationJitter(AnimationJitterSite::PrepareStart);
    // 本次编辑过的请求（升序）：其余请求的变换与颜色与上一帧（推进来源）逐位相同。
    std::vector<std::uint32_t> editedRequests;
    const auto stateStarted=TimingClock::now();
    frame->worldCamera=advance.worldCamera ? advance.worldCamera : previous ? previous->worldCamera : std::nullopt;
    frame->worldView=advance.worldView ? advance.worldView : previous ? previous->worldView : std::nullopt;
    if (frame->worldView) frame->worldCamera=AnimationWorldCamera(frame->worldView->camera);
    {
        // 回收帧留着上一轮的状态数组：数量相同时各分段直接从上一帧复制本段、套编辑并推进（一遍），否则先整份复制。
        // 两者结果相同。上一帧由调用方持有到 Prepare 返回，收尾也不写状态数组。
        const auto& source=previous ? previous->states : s.initial;
        Status check;
        if (frame->states.size()!=source.size()) {
            frame->states=source;
            check=AdvanceAnimationStates(frame->states,scene,advance,s.limits.poseWorkers,{},&editedRequests);
        } else check=AdvanceAnimationStates(frame->states,scene,advance,s.limits.poseWorkers,source,&editedRequests);
        if (!check.Succeeded()) return {std::nullopt,std::move(check.diagnostics)};
    }
    frame->timings.stateAdvanceNs=ElapsedNs(stateStarted);
    const auto visibilityStarted=TimingClock::now();
    if (auto visibility=PrepareAnimationVisibility(s.visibility,scene,s.assets,s.requestAssets,*frame,advance.edits,s.maxVisibilityBytes); !visibility.Succeeded())
        return {std::nullopt,std::move(visibility.diagnostics)};
    frame->timings.visibilityNs=frame->worldView ? ElapsedNs(visibilityStarted) : 0;
    const auto poseStarted=TimingClock::now();
    // 交互预览的粒子直接复用本帧主姿势的发射器节点；严格回放仍由粒子自己逐步求值。
    const bool captureParticleAnchors=s.particles && s.particles->playbackPolicy==AnimationPlaybackPolicy::InteractivePreview;
    if (captureParticleAnchors) BeginAnimationParticleAnchors(*s.particles,scene.specs.size(),s.assets);
    frame->sharedPoseRanges=s.sharedPoseRanges;
    frame->dynamicMaterialAlphas=scene.dynamicMaterialAlphas; frame->dynamicColors=scene.dynamicColors;
    frame->dynamicMaterialStates=scene.dynamicMaterialStates;
    frame->instances.resize(g.instances.size()); frame->poses.resize(g.instances.size());
    if (scene.dynamicMaterialAlphas) frame->layerSlices.resize(g.instances.size()); else frame->layerSlices.clear();
    if (scene.dynamicMaterialStates) frame->materialStateSlices.resize(g.instances.size()); else frame->materialStateSlices.clear();
    frame->geosetIssues.reserve(static_cast<std::size_t>(s.maxGeosetIssues));
    frame->materialIssues.reserve(static_cast<std::size_t>(s.maxMaterialIssues));
    frame->collisionMatrices.reserve(static_cast<std::size_t>(s.maxCollisionMatrices));
    std::vector<std::uint32_t> slots;
    if (s.sharedPoseRanges) {
        // 每模型容量由真实字节分配。维护至多该模型容量的近处候选，不排序或复制整张地图。
        using Candidate=std::pair<double,std::uint32_t>;
        const auto less=[&](const Candidate& left,const Candidate& right) {
            if (left.first!=right.first) return left.first<right.first;
            if (frame->worldView) {
                const auto a=frame->states[g.instanceRequests[left.second]].identity.value;
                const auto b=frame->states[g.instanceRequests[right.second]].identity.value;
                if (a!=b) return a<b;
            }
            return left.second<right.second;
        };
        std::vector<std::vector<Candidate>> nearest(scene.models.size()); slots.assign(g.instances.size(),UINT32_MAX);
        for (std::uint32_t i=0;i<g.instances.size();++i) {
            const auto model=g.instances[i].model,request=g.instanceRequests[i]; const auto capacity=s.modelSlots[model].size();
            if (request==kBakedInstance || !capacity) continue;
            if (!frame->requestVisibility.empty() && !frame->requestVisibility[request]) continue;
            const auto& transform=frame->states[request].transform;
            double distance=0;
            if (frame->worldCamera) for (unsigned axis=0;axis<3;++axis) {
                const auto delta=double(transform[axis*4+3])-frame->worldCamera->eye[axis]; distance+=delta*delta;
            }
            // worldView 使用256世界单位粗距离桶，同桶按稳定实例身份排序；微小相机移动不抢换槽。
            const auto priority=frame->worldView ? std::floor(std::sqrt(distance)/256.0) : distance;
            auto& list=nearest[model]; const Candidate candidate{priority,i};
            if (list.size()<capacity) { list.push_back(candidate); std::push_heap(list.begin(),list.end(),less); }
            else if (less(candidate,list.front())) {
                std::pop_heap(list.begin(),list.end(),less); list.back()=candidate; std::push_heap(list.begin(),list.end(),less);
            }
        }
        for (std::uint32_t m=0;m<nearest.size();++m) {
            auto& list=nearest[m]; std::sort(list.begin(),list.end(),less);
            for (std::size_t k=0;k<list.size();++k) slots[list[k].second]=s.modelSlots[m][k];
        }
        frame->groups=s.standFrame->groups; frame->alphas=s.standFrame->alphas; frame->colors=s.standFrame->colors;
        frame->layerAlphas=s.standFrame->layerAlphas; frame->materialIssues=s.standFrame->materialIssues;
        frame->materialStates=s.standFrame->materialStates;
        frame->collisionMatrices=s.standFrame->collisionMatrices; frame->geosetIssues=s.standFrame->geosetIssues;
    }
    frame->timings.poseSlotsNs=ElapsedNs(poseStarted);
    std::uint32_t groupCount=s.sharedPoseRanges ? s.sharedGroupCount : 0,alphaCount=s.sharedPoseRanges ? s.sharedAlphaCount : 0;
    std::uint32_t layerAlphaCount=s.sharedPoseRanges ? s.sharedLayerAlphaCount : 0;
    const auto outsideAt=[&](std::uint32_t request) {
        return request!=kBakedInstance && !frame->requestVisibility.empty() && !frame->requestVisibility[request];
    };
    // 不共享片段时布局逐实例累加：组/透明度/层偏移只由场景决定，同一场景只算一次；碰撞偏移只计视野内实例，
    // 每帧按实例顺序重算（只做加法与预算检查）。之后的逐实例打包与共享模式一样按固定分段并行。
    auto& fixed=s.fixedLayout;
    const auto layoutStarted=TimingClock::now();
    if (!s.sharedPoseRanges) {
        if (s.fixedLayoutScene!=scene.sceneVersion || s.fixedLayoutTable!=g.instances.data() || fixed.size()!=g.instances.size()) {
            s.fixedLayoutScene=0; fixed.assign(g.instances.size(),{}); s.fixedModels.assign(g.instances.size(),0);
            s.fixedPickInstances.clear(); s.fixedPickShapes.clear();
            std::uint32_t groups=0,alphas=0,layers=0;
            for (std::uint32_t i=0;i<g.instances.size();++i) {
                const auto m=g.instances[i].model;
                fixed[i]={groups,alphas,layers,0}; s.fixedModels[i]=m;
                groups+=scene.models[m].groupCount; alphas+=g.models[m].meshCount;
                if (scene.dynamicMaterialAlphas) layers+=scene.modelLayerRanges[m].count;
                if (const auto& pick=scene.pickModels[m]; pick.source) {
                    s.fixedPickInstances.push_back(i);
                    s.fixedPickShapes.push_back(static_cast<std::uint32_t>(pick.source->collisionShapes.size()));
                }
            }
            s.fixedGroups=groups; s.fixedAlphas=alphas; s.fixedLayers=layers;
            s.fixedLayoutScene=scene.sceneVersion; s.fixedLayoutTable=g.instances.data();
        }
        groupCount=s.fixedGroups; alphaCount=s.fixedAlphas; layerAlphaCount=s.fixedLayers;
        // 只有带点选来源且在视野内的实例读自己的碰撞偏移（打包时），其余实例的值不被使用。
        std::size_t collisions=frame->collisionMatrices.size();
        for (std::size_t k=0;k<s.fixedPickInstances.size();++k) {
            const auto i=s.fixedPickInstances[k];
            fixed[i].collision=static_cast<std::uint32_t>(collisions);
            if (!outsideAt(g.instanceRequests[i])) {
                const std::size_t count=s.fixedPickShapes[k];
                if (count>s.maxCollisionMatrices-collisions)
                    return fail("ANIMATION_PICK_COLLISION_BUDGET","碰撞节点 owned 帧超出冻结预算。");
                collisions+=count;
            }
        }
        frame->collisionMatrices.resize(collisions);
    }
    frame->timings.poseLayoutNs=ElapsedNs(layoutStarted);
    // 不共享片段时布局只由场景决定。上一帧同布局时整段沿用其数组，只重写视野内实例和刚出视野/布局变化的实例；
    // 一直在视野外的实例本就是单位矩阵、alpha 1、颜色 1、材质沿用上一帧，与逐实例重建逐位相同。
    const bool forward=s.limits.reusePreviousFrame && !s.sharedPoseRanges && previous && !previous->sharedPoseRanges &&
        previous->poses.size()==frame->poses.size() && previous->groups.size()==groupCount &&
        previous->alphas.size()==alphaCount && previous->colors.size()==alphaCount &&
        previous->dynamicMaterialAlphas==scene.dynamicMaterialAlphas && previous->dynamicMaterialStates==scene.dynamicMaterialStates &&
        previous->layerAlphas.size()==layerAlphaCount && (!scene.dynamicMaterialStates || previous->materialStates.size()==layerAlphaCount);
    const auto sameRange=[](War3RenderCore::Range32 a,War3RenderCore::Range32 b) { return a.offset==b.offset && a.count==b.count; };
    const auto sameLayout=[&](const AnimationPoseLink& old,const AnimationPoseLink& link) {
        return old.identity==link.identity && old.requestIndex==link.requestIndex &&
            old.firstGroup==link.firstGroup && old.groupCount==link.groupCount &&
            old.firstAlpha==link.firstAlpha && old.alphaCount==link.alphaCount &&
            sameRange(old.materialAlphas,link.materialAlphas) && sameRange(old.materialStates,link.materialStates);
    };
    // 回收帧留着较早一帧的姿势数组、且变化记录能接到上一帧时，不整段复制上一帧：只把其间变化、本帧又在视野外的实例
    // 补成上一帧内容。本帧视野内实例的各片段在下面（默认值、求值或占位）整段重写，不必先补。
    std::vector<std::uint32_t> residentChanges;
    const bool resident=forward && residentVersion && frame->groups.size()==previous->groups.size() &&
        frame->alphas.size()==previous->alphas.size() && frame->colors.size()==previous->colors.size() &&
        frame->layerAlphas.size()==previous->layerAlphas.size() && frame->materialStates.size()==previous->materialStates.size() &&
        CollectSkinPoseChanges(s.changeHistory.get(),scene.sceneVersion,residentVersion,previous->contentVersion,&residentChanges) &&
        (residentChanges.empty() || residentChanges.back()<frame->poses.size());
    // 回收帧接得上时，其间各帧一直在视野外、没有变化的实例（不在变化记录里），回收帧里的姿势链、实例记录、层片段与点选
    // 包围盒已与上一帧逐位相同。本帧它仍在视野外、上一帧未隐藏、变换与颜色未被编辑时，本帧要写的内容也逐位相同
    // （视野外只写身份、资产、场景决定的布局与当前变换颜色），下面打包、默认值、扫描、指纹、变化清单与点选都直接跳过。
    // kept：1=沿用；2=其间变化过（打包时改回 0，照常重写）。
    std::vector<std::uint8_t> kept;
    if (resident) {
        kept.assign(frame->poses.size(),0);
        for (const auto i:residentChanges) kept[i]=2;
    }
    // 上一帧该请求是否在视野外：读上一帧打包时用的请求可见性，它与上一帧姿势链的 outsideView 同一版本、逐项相同；
    // 本帧一侧用本帧按当前镜头算出的可见性。上一帧隐藏过的实例必在变化记录里（kept 已是 2），不必再查隐藏。
    const auto previousOutside=[&](std::uint32_t request) {
        return request!=kBakedInstance && !previous->requestVisibility.empty() && !previous->requestVisibility[request];
    };
    const auto sameRecord=[](const AnimationInstanceState& a,const AnimationInstanceState& b) {
        return std::memcmp(a.transform.data(),b.transform.data(),sizeof(a.transform))==0 &&
            std::memcmp(a.tint.data(),b.tint.data(),sizeof(a.tint))==0;
    };
    // 逐实例打包：各实例只写自己的姿势链、实例与片段描述，按固定分段并行，计数分段累加，结果与线程数无关。
    struct PackCounts { std::uint64_t offscreen=0, eligible=0, kept=0; };
    // 每模型的资产能否求值本帧只算一次；固定布局时实例的模型序号读紧凑副本，不读整条实例记录。
    std::vector<std::uint8_t> modelEligible(scene.models.size());
    for (std::uint32_t m=0;m<modelEligible.size();++m) {
        const auto asset=s.modelAssets[m];
        modelEligible[m]=asset!=UINT32_MAX && s.assets[asset].compiled.Valid();
    }
    const bool compactModels=!s.sharedPoseRanges && s.fixedModels.size()==g.instances.size();
    const auto editedAt=[&](std::uint32_t request) {
        return !editedRequests.empty() && std::binary_search(editedRequests.begin(),editedRequests.end(),request);
    };
    const auto packOne=[&](std::uint32_t i, PackCounts& counts) {
        const auto request=g.instanceRequests[i];
        const auto m=compactModels ? s.fixedModels[i] : g.instances[i].model;
        const bool outside=outsideAt(request);
        if (request!=kBakedInstance && modelEligible[m]) {
            if (outside) ++counts.offscreen;
            else ++counts.eligible;
        }
        if (!kept.empty()) {
            if (kept[i]==2) kept[i]=0;
            // 沿用时上一帧存在，本帧状态由它复制推进而来：没编辑过的请求变换与颜色逐位不变，只有编辑过的才比对。
            else if (outside && previousOutside(request) && (!editedAt(request) ||
                sameRecord(frame->states[request],previous->states[request]))) { kept[i]=1; ++counts.kept; return; }
        }
        auto& link=frame->poses[i];
        if (s.sharedPoseRanges) {
            link=slots[i]==UINT32_MAX ? s.standPoses[s.standPoseIndices[i]] : s.activeSlots[slots[i]];
            link.standPoseIndex=s.standPoseIndices[i];
            const auto assetIndex=s.modelAssets[m];
            link.staticForBudget=!outside && request!=kBakedInstance && slots[i]==UINT32_MAX && assetIndex!=UINT32_MAX && s.assets[assetIndex].compiled.Valid();
        } else link={}; // 回收帧留着旧链：整条复位后再写，与新建帧逐位相同。
        link.outsideView=outside;
        auto& instance=frame->instances[i];
        instance={g.instances[i],s.sharedPoseRanges ? link.firstGroup : fixed[i].group,s.sharedPoseRanges ? link.firstAlpha : fixed[i].alpha};
        if (request!=kBakedInstance) {
            const auto& current=frame->states[request];
            std::copy(current.transform.begin(),current.transform.end(),instance.instance.transform);
            std::copy(current.tint.begin(),current.tint.end(),instance.instance.color);
        }
        link.requestIndex=request; link.renderedInstance=i;
        if (!s.sharedPoseRanges) {
            const auto& pick=scene.pickModels[m];
            if (pick.source && !outside)
                link.collisionMatrices={fixed[i].collision,static_cast<std::uint32_t>(pick.source->collisionShapes.size())};
            link.firstGroup=fixed[i].group; link.groupCount=scene.models[m].groupCount;
            link.firstAlpha=fixed[i].alpha; link.alphaCount=g.models[m].meshCount;
            if (scene.dynamicMaterialAlphas) link.materialAlphas={fixed[i].layer,scene.modelLayerRanges[m].count};
        }
        if (request!=kBakedInstance) link.identity=frame->states[request].identity;
        if (s.sharedPoseRanges && slots[i]==UINT32_MAX) RebindCachedAnimationPoseWarnings(link);
        else if (s.sharedPoseRanges) link.warnings={}; // 不共享时整条链刚复位，警告已是默认。
        if (scene.dynamicMaterialStates) {
            link.materialStates=link.materialAlphas;
            frame->materialStateSlices[i]={link.materialStates.offset,link.materialStates.count};
        }
        if (scene.dynamicMaterialAlphas) frame->layerSlices[i]={link.materialAlphas.offset,link.materialAlphas.count};
    };
    const auto packStarted=TimingClock::now();
    {
        constexpr std::uint32_t chunk=1024;
        const auto count=static_cast<std::uint32_t>(g.instances.size());
        const auto tasks=(count+chunk-1)/chunk;
        std::vector<PackCounts> counted(tasks);
        std::atomic<bool> failed{false};
        const std::function<void(std::uint32_t)> pack=[&](std::uint32_t task) {
            try {
                const auto last=std::min(count,(task+1)*chunk);
                for (auto i=task*chunk;i<last;++i) packOne(i,counted[task]);
            } catch (...) { failed.store(true,std::memory_order_relaxed); }
        };
        RunAnimationTasksWith(s.limits.poseWorkers,tasks,pack);
        if (failed.load()) throw std::bad_alloc();
        for (const auto& counts:counted) {
            frame->offscreenPoseInstances+=counts.offscreen; frame->timings.eligiblePoseInstances+=counts.eligible;
            frame->timings.keptInstances+=counts.kept;
        }
    }
    frame->timings.posePackNs=ElapsedNs(packStarted);
    const auto materialStarted=TimingClock::now();
    const auto identityGroups=[&](const AnimationPoseLink& link) {
        for (std::uint32_t k=0;k<link.groupCount;++k)
            frame->groups[link.firstGroup+k]={{1,0,0,0,1,0,0,0,1,0,0,0}};
    };
    // 沿用路径对该实例没有任何写入（两帧都在视野外、布局相同、上一帧未隐藏）；变化清单据此只再看隐藏与实例记录。
    std::vector<std::uint8_t> steady;
    if (forward) steady.assign(frame->poses.size(),0);
    if (!forward && !s.sharedPoseRanges) {
        // 逐实例布局但不沿用：回收帧留下的旧内容不能当默认值。共享片段模式上面已整段赋值。
        frame->groups.clear(); frame->alphas.clear(); frame->colors.clear(); frame->layerAlphas.clear(); frame->materialStates.clear();
    }
    if (forward) {
        if (resident) {
            for (const auto i:residentChanges) {
                const auto& link=frame->poses[i];
                if (!link.outsideView) continue;
                std::copy_n(previous->groups.begin()+link.firstGroup,link.groupCount,frame->groups.begin()+link.firstGroup);
                std::copy_n(previous->alphas.begin()+link.firstAlpha,link.alphaCount,frame->alphas.begin()+link.firstAlpha);
                std::copy_n(previous->colors.begin()+link.firstAlpha,link.alphaCount,frame->colors.begin()+link.firstAlpha);
                if (scene.dynamicMaterialAlphas) std::copy_n(previous->layerAlphas.begin()+link.materialAlphas.offset,
                    link.materialAlphas.count,frame->layerAlphas.begin()+link.materialAlphas.offset);
                if (scene.dynamicMaterialStates) std::copy_n(previous->materialStates.begin()+link.materialStates.offset,
                    link.materialStates.count,frame->materialStates.begin()+link.materialStates.offset);
            }
        } else {
            frame->groups.assign(previous->groups.begin(),previous->groups.end());
            frame->alphas.assign(previous->alphas.begin(),previous->alphas.end());
            frame->colors.assign(previous->colors.begin(),previous->colors.end());
            frame->layerAlphas.assign(previous->layerAlphas.begin(),previous->layerAlphas.end());
            if (scene.dynamicMaterialStates) frame->materialStates.assign(previous->materialStates.begin(),previous->materialStates.end());
        }
        constexpr std::uint32_t chunk=256;
        const auto count=static_cast<std::uint32_t>(frame->poses.size());
        const auto tasks=(count+chunk-1)/chunk;
        // 默认值写入失败按原顺序报告：先全体材质状态，再全体层透明度，各取最小实例序号。
        std::vector<Status> stateFailures(tasks), alphaFailures(tasks);
        std::atomic<bool> failed{false};
        const std::function<void(std::uint32_t)> reset=[&](std::uint32_t task) {
            try {
                const auto last=std::min(count,(task+1)*chunk);
                for (auto i=task*chunk;i<last;++i) {
                    if (!kept.empty() && kept[i]==1) { steady[i]=1; continue; }
                    const auto& link=frame->poses[i]; const auto& old=previous->poses[i];
                    const bool kept=sameLayout(old,link);
                    if (link.outsideView && kept && old.outsideView && !old.hidden) { steady[i]=1; continue; }
                    if (link.outsideView) identityGroups(link); // 视野内实例的矩阵在求值/占位路径整段重写。
                    std::fill_n(frame->alphas.begin()+link.firstAlpha,link.alphaCount,1.0f);
                    std::fill_n(frame->colors.begin()+link.firstAlpha,link.alphaCount,War3RenderMeshColorV2{{1,1,1}});
                    if (link.outsideView && kept) continue; // 刚出视野：材质保持上一帧值，已在整段复制中。
                    const auto model=frame->instances[i].instance.model;
                    if (scene.dynamicMaterialStates) {
                        if (auto status=FillAnimationMaterialStates(scene,model,link.materialStates,frame->materialStates); !status.Succeeded()) {
                            if (stateFailures[task].Succeeded()) stateFailures[task]=std::move(status);
                        } else if (link.outsideView && old.identity==link.identity && old.requestIndex==link.requestIndex &&
                            old.materialStates.count==link.materialStates.count && old.materialStates.offset<=previous->materialStates.size() &&
                            old.materialStates.count<=previous->materialStates.size()-old.materialStates.offset)
                            std::copy_n(previous->materialStates.begin()+old.materialStates.offset,old.materialStates.count,frame->materialStates.begin()+link.materialStates.offset);
                    }
                    if (scene.dynamicMaterialAlphas) {
                        if (auto status=FillAnimationLayerAlphas(scene,model,link.materialAlphas,frame->layerAlphas); !status.Succeeded()) {
                            if (alphaFailures[task].Succeeded()) alphaFailures[task]=std::move(status);
                        } else if (link.outsideView && old.identity==link.identity && old.requestIndex==link.requestIndex &&
                            old.materialAlphas.count==link.materialAlphas.count && old.materialAlphas.offset<=previous->layerAlphas.size() &&
                            old.materialAlphas.count<=previous->layerAlphas.size()-old.materialAlphas.offset)
                            std::copy_n(previous->layerAlphas.begin()+old.materialAlphas.offset,old.materialAlphas.count,frame->layerAlphas.begin()+link.materialAlphas.offset);
                    }
                }
            } catch (...) { failed.store(true,std::memory_order_relaxed); }
        };
        RunAnimationTasksWith(s.limits.poseWorkers,tasks,reset);
        if (failed.load()) throw std::bad_alloc();
        for (auto& status:stateFailures) if (!status.Succeeded()) return {std::nullopt,std::move(status.diagnostics)};
        for (auto& status:alphaFailures) if (!status.Succeeded()) return {std::nullopt,std::move(status.diagnostics)};
    } else {
        frame->groups.resize(groupCount); frame->alphas.resize(alphaCount,1.0f); frame->colors.resize(alphaCount,War3RenderMeshColorV2{{1,1,1}});
        frame->layerAlphas.resize(layerAlphaCount);
        if (scene.dynamicMaterialStates) {
            frame->materialStates.resize(layerAlphaCount);
            for (std::uint32_t i=0;i<frame->poses.size();++i) {
                const auto& link=frame->poses[i];
                if (s.sharedPoseRanges && slots[i]==UINT32_MAX) continue;
                if (auto status=FillAnimationMaterialStates(scene,frame->instances[i].instance.model,link.materialStates,frame->materialStates); !status.Succeeded())
                    return {std::nullopt,std::move(status.diagnostics)};
                if (!s.sharedPoseRanges && link.outsideView && previous && previous->dynamicMaterialStates && i<previous->poses.size()) {
                    const auto& old=previous->poses[i];
                    if (old.identity==link.identity && old.requestIndex==link.requestIndex && old.materialStates.count==link.materialStates.count &&
                        old.materialStates.offset<=previous->materialStates.size() && old.materialStates.count<=previous->materialStates.size()-old.materialStates.offset)
                        std::copy_n(previous->materialStates.begin()+old.materialStates.offset,old.materialStates.count,frame->materialStates.begin()+link.materialStates.offset);
                }
            }
        }
        if (scene.dynamicMaterialAlphas) for (std::uint32_t i=0;i<frame->poses.size();++i) {
            const auto& link=frame->poses[i];
            if (s.sharedPoseRanges && slots[i]==UINT32_MAX) continue;
            if (auto status=FillAnimationLayerAlphas(scene,frame->instances[i].instance.model,link.materialAlphas,frame->layerAlphas); !status.Succeeded())
                return {std::nullopt,std::move(status.diagnostics)};
            if (!s.sharedPoseRanges && link.outsideView && previous && previous->dynamicMaterialAlphas && i<previous->poses.size()) {
                const auto& old=previous->poses[i];
                if (old.identity==link.identity && old.requestIndex==link.requestIndex && old.materialAlphas.count==link.materialAlphas.count &&
                    old.materialAlphas.offset<=previous->layerAlphas.size() && old.materialAlphas.count<=previous->layerAlphas.size()-old.materialAlphas.offset)
                    std::copy_n(previous->layerAlphas.begin()+old.materialAlphas.offset,old.materialAlphas.count,frame->layerAlphas.begin()+link.materialAlphas.offset);
            }
        }
    }
    if (s.sharedPoseRanges) frame->collisionMatrices.resize(static_cast<std::size_t>(s.maxCollisionMatrices));
    frame->timings.poseMaterialNs=ElapsedNs(materialStarted);
    const auto appendDiagnostics=[&](std::span<const PoseDiagnostic> ds) {
        // 逐实例拒绝始终留在 link；共享摘要最多256条，不能靠截断掩盖哪个对象被隐藏。
        const auto n=std::min<std::size_t>(ds.size(),256-frame->diagnostics.size());
        frame->diagnostics.insert(frame->diagnostics.end(),ds.begin(),ds.begin()+static_cast<std::ptrdiff_t>(n));
        frame->omittedDiagnostics+=static_cast<std::uint64_t>(ds.size()-n);
    };
    std::uint32_t active=0;
    // 每 batchWidth 个连续请求为一批，与单线程划分相同；一轮内各批并行求值，再按原顺序合并，
    // 版本号由宿主按合并顺序统一编号，因此输出与线程数无关。
    const auto width=s.batchWidth;
    std::vector<War3RenderCore::BatchOutcome> outcomes(s.poseHelpers.size()+1);
    const auto evaluatorFor=[&](std::uint32_t batch) -> War3RenderCore::PoseBatchEvaluator& {
        return batch==0 ? *s.evaluator : s.poseHelpers[batch-1];
    };
    if (s.evaluator) frame->timings.poseWorkers=s.poseHelpers.size()+1;
    // 求值结果中逐实例的数组（碰撞矩阵、矩阵组、层透明度、材质状态、mesh 透明度与颜色）只写本实例的区间，
    // 在各批求值任务里紧接着求值写入；版本编号、警告、问题清单、诊断与隐藏占位仍在 flush 里按请求顺序合并。
    // 复制中的映射错误按原合并顺序报告：1=原在 GEOA 问题清单之前（碰撞），2=之后（其余），3=分配失败。
    std::vector<std::uint8_t> copyStage(s.requests.size());
    std::atomic<bool> evaluatedInvalid{false}; // 沿用时：本帧求值写入的矩阵组有超出插件有限值预算的值
    std::vector<Status> copyStatus(s.requests.size());
    const auto copyOutputs=[&](std::uint32_t k,const War3RenderCore::PoseBatchEvaluator& evaluator,std::uint32_t local) noexcept {
        copyStage[k]=0;
        try {
            const auto fail=[&](std::uint8_t stage,Status status) { copyStage[k]=stage; copyStatus[k]=std::move(status); };
            if (evaluator.Receipts()[local].error!=Code::Ok) return; // 隐藏占位或整帧失败在合并时处理。
            const auto i=s.renderedIndices[k]; const auto& link=frame->poses[i];
            const auto modelIndex=frame->instances[i].instance.model;
            const auto groups=evaluator.Groups(local); const auto alphas=evaluator.Alphas(local); const auto colors=evaluator.Colors(local);
            const auto& pick=scene.pickModels[modelIndex];
            if (pick.collisionNodes) {
                const auto nodes=evaluator.Nodes(local);
                if (pick.collisionNodes->size()!=link.collisionMatrices.count)
                    return fail(1,AnimationFailure("ANIMATION_PICK_COLLISION_MAPPING","碰撞 shape 与节点来源数量不一致。"));
                constexpr std::array<unsigned,12> columns{0,1,2,4,5,6,8,9,10,12,13,14};
                for (std::uint32_t c=0;c<link.collisionMatrices.count;++c) {
                    const auto node=(*pick.collisionNodes)[c];
                    if (node==NoIndex) continue; // 没有实际节点输出不能拿组矩阵或 identity 代替。
                    if (node>=nodes.size()) return fail(1,AnimationFailure("ANIMATION_PICK_COLLISION_MAPPING","碰撞节点没有当前完整姿势输出。"));
                    auto& output=frame->collisionMatrices[link.collisionMatrices.offset+c];
                    for (std::size_t q=0;q<columns.size();++q) output.matrix.values[q]=nodes[node].worldMatrix[columns[q]];
                    output.available=true;
                }
            }
            if (groups.size()!=link.groupCount) return fail(2,AnimationFailure("ANIMATION_GROUP_MAPPING","实例矩阵组映射不一致。"));
            for (std::size_t q=0;q<groups.size();++q) {
                std::copy(groups[q].values.begin(),groups[q].values.end(),frame->groups[link.firstGroup+q].values);
                if (forward) for (const auto f:groups[q].values)
                    if (!std::isfinite(f) || std::abs(f)>1e7f) evaluatedInvalid.store(true,std::memory_order_relaxed);
            }
            const auto& model=g.models[modelIndex];
            if (scene.dynamicMaterialAlphas) {
                const auto assetIndex=s.modelAssets[modelIndex];
                if (assetIndex==UINT32_MAX || evaluator.LayerAlphas(local).size()!=s.assets[assetIndex].compiled.MaterialLayerCount())
                    return fail(2,AnimationFailure("ANIMATION_LAYER_ALPHA_MAPPING","材质输出与当前姿势资产布局不同。"));
                if (auto status=FillAnimationLayerAlphas(scene,modelIndex,link.materialAlphas,frame->layerAlphas,
                    evaluator.LayerAlphas(local)); !status.Succeeded()) return fail(2,std::move(status));
            }
            if (scene.dynamicMaterialStates) {
                const auto assetIndex=s.modelAssets[modelIndex];
                if (assetIndex==UINT32_MAX || evaluator.LayerTextureIds(local).size()!=s.assets[assetIndex].compiled.MaterialLayerCount())
                    return fail(2,AnimationFailure("ANIMATION_TEXTURE_MAPPING","贴图输出与当前姿势资产布局不同。"));
                if (auto status=FillAnimationMaterialStates(scene,modelIndex,link.materialStates,frame->materialStates,
                    evaluator.LayerTextureIds(local),evaluator.LayerUvTransforms(local)); !status.Succeeded()) return fail(2,std::move(status));
            }
            for (std::uint32_t mesh=0;mesh<model.meshCount;++mesh) {
                const auto geoset=g.meshGeosets[model.firstMesh+mesh];
                if (geoset>=alphas.size() || geoset>=colors.size())
                    return fail(2,AnimationFailure("ANIMATION_COLOR_MAPPING","颜色/透明度片段缺少geoset。"));
                frame->alphas[link.firstAlpha+mesh]=alphas[geoset];
                std::copy(colors[geoset].begin(),colors[geoset].end(),frame->colors[link.firstAlpha+mesh].rgb);
            }
        } catch (...) { copyStage[k]=3; }
    };
    const std::function<void(std::uint32_t)> evaluateBatch=[&](std::uint32_t batch) {
        const auto first=batch*width, count=std::min(width,active-first);
        auto& evaluator=evaluatorFor(batch);
        outcomes[batch]=evaluator.Evaluate(std::span(s.requests.data()+first,count));
        if (outcomes[batch].error!=Code::Ok) return; // 整批失败在合并时按原顺序报告。
        for (std::uint32_t local=0;local<count;++local) copyOutputs(first+local,evaluator,local);
    };
    const auto flush=[&]() -> Status {
        if (!active) return {};
        frame->timings.poseEvaluationRequests+=active;
        const auto evaluationStarted=TimingClock::now();
        RunAnimationTasks((active+width-1)/width,evaluateBatch);
        frame->timings.poseEvaluationNs+=ElapsedNs(evaluationStarted);
        const auto mergeStarted=TimingClock::now();
        for (std::uint32_t k=0;k<active;++k) {
            const auto batch=k/width, local=k%width; const auto& evaluator=evaluatorFor(batch);
            if (local==0 && outcomes[batch].error!=Code::Ok)
                return AnimationFailure(CodeName(outcomes[batch].error),CodeMessage(outcomes[batch].error));
            const auto i=s.renderedIndices[k]; auto& link=frame->poses[i];
            auto receipt=evaluator.Receipts()[local];
            if (receipt.poseVersion) receipt.poseVersion=++s.poseVersion;
            link.asset=receipt.asset; link.evaluationEpoch=receipt.evaluationEpoch; link.poseVersion=receipt.poseVersion;
            if (receipt.error!=Code::Ok) {
                // 局部相机被核心拒绝（越界或方向退化）同样只是这一个实例的问题：交互预览里本帧隐藏它。
                if (!s.retainUnsupportedStatic ||
                    (!AnimationLocalDataFailure(receipt.error) && receipt.error!=Code::PoseCameraInvalid)) {
                    if (scene.dynamicMaterialStates) {
                        const auto issues=evaluator.TextureIssues(local);
                        if (!issues.empty()) {
                            const auto& issue=issues.front(); const auto& spec=scene.specs[link.requestIndex];
                            return Status{{Diagnostic{DiagnosticSeverity::Error,"Render.Animation",CodeName(issue.error),
                                spec.hostKey+" material="+std::to_string(issue.materialIndex)+" layer="+std::to_string(issue.layerIndex)+
                                " sourceFrame="+std::to_string(issue.sourceFrame)+" TEXS/原值="+std::to_string(issue.sourceValueBits)+
                                "："+CodeMessage(issue.error),OriginSpan{IO::PathFromUtf8(spec.model.modelPath),issue.sourceByteOffset,4,{}}}}};
                        }
                    }
                    return AnimationFailure(CodeName(receipt.error),scene.specs[link.requestIndex].hostKey+"："+CodeMessage(receipt.error));
                }
                link.hidden=true; link.poseVersion=0; link.materialStateHash=0;
                const auto ds=evaluator.Diagnostics(local);
                link.rejection=FirstAnimationPoseError(ds,receipt.error);
                appendDiagnostics(ds);
                // 固定布局的不透明几何不能删；全部mesh alpha=0，有限矩阵仅作隐藏占位。
                identityGroups(link);
                std::fill_n(frame->alphas.begin()+link.firstAlpha,link.alphaCount,0.0f);
                if (scene.dynamicMaterialAlphas) {
                    std::fill_n(frame->layerAlphas.begin()+link.materialAlphas.offset,link.materialAlphas.count,0.0f);
                    const auto issues=evaluator.MaterialIssues(local);
                    if (issues.size()>s.maxMaterialIssues-frame->materialIssues.size())
                        return AnimationFailure("ANIMATION_MATERIAL_ISSUE_BUDGET","材质层原始诊断超过 owned 帧预算。");
                    link.materialIssues={static_cast<std::uint32_t>(frame->materialIssues.size()),static_cast<std::uint32_t>(issues.size())};
                    for (const auto& issue:issues) frame->materialIssues.push_back({issue});
                    if (scene.dynamicMaterialStates) {
                        const auto textureIssues=evaluator.TextureIssues(local);
                        if (textureIssues.size()>s.maxMaterialIssues-frame->materialIssues.size())
                            return AnimationFailure("ANIMATION_MATERIAL_ISSUE_BUDGET","KMTF原始字段诊断超过owned预算。");
                        link.materialIssues.count+=static_cast<std::uint32_t>(textureIssues.size());
                        for (const auto& issue:textureIssues) frame->materialIssues.push_back({issue});
                    }
                }
                ++frame->hiddenInstances;
                continue;
            }
            if (auto status=CaptureAnimationPoseWarnings(link,receipt,s.requests[k],evaluator.Diagnostics(local),false,
                evaluator.MaterialAlphaPreviewWarnings(local));
                !status.Succeeded()) return status;
            link.animated=true;
            ++frame->animatedInstances;
            if (captureParticleAnchors && s.requests[k].hasCamera) {
                const auto assetIndex=s.modelAssets[frame->instances[i].instance.model];
                CaptureAnimationParticleAnchors(*s.particles,link.requestIndex,assetIndex,s.assets[assetIndex],evaluator.Nodes(local));
            }
            // 数组已在求值任务里写入；这里按原顺序报告其中的映射错误。
            if (copyStage[k]==3) throw std::bad_alloc();
            if (copyStage[k]==1) return std::move(copyStatus[k]);
            const auto alphas=evaluator.Alphas(local);
            const auto issues=evaluator.GeosetIssues(local);
            if (issues.size()>s.maxGeosetIssues-frame->geosetIssues.size())
                return AnimationFailure("ANIMATION_GEOSET_ISSUE_BUDGET","当前 GEOA 来源记录超出冻结帧预算。");
            link.geosetIssues={static_cast<std::uint32_t>(frame->geosetIssues.size()),static_cast<std::uint32_t>(issues.size())};
            link.partial=!issues.empty();
            for (const auto& issue:issues) {
                if (issue.geosetIndex>=alphas.size())
                    return AnimationFailure("ANIMATION_GEOSET_ISSUE_MAPPING","局部来源记录没有对应的原 geoset。");
                frame->geosetIssues.push_back({issue.geosetIndex,issue.diagnostic});
            }
            if (copyStage[k]==2) return std::move(copyStatus[k]);
            appendDiagnostics(evaluator.Diagnostics(local));
        }
        frame->timings.poseMergeNs+=ElapsedNs(mergeStarted);
        active=0; return {};
    };
    const auto scanStarted=TimingClock::now();
    for (std::uint32_t i=0;i<g.instances.size();++i) {
        if (!kept.empty() && kept[i]==1) continue;
        auto& link=frame->poses[i]; const auto m=g.instances[i].model, assetIndex=s.modelAssets[m];
        const auto* asset=assetIndex==UINT32_MAX ? nullptr : &s.assets[assetIndex];
        if (link.outsideView) {
            // 身份与时钟保留；离屏只保留安全片段，重入直接求当前时间，不重放历史。
            if (!s.sharedPoseRanges && !forward) identityGroups(link); // 沿用模式已在上面只为刚出视野的实例写过。
            if (asset) link.asset={static_cast<std::uint64_t>(assetIndex)+1,scene.generation};
            continue;
        }
        frame->viewInstances.push_back(i); // 按实例顺序扫描，清单天然升序；沿用的链都在视野外。
        if (s.sharedPoseRanges && slots[i]==UINT32_MAX) {
            if (link.hidden) ++frame->hiddenInstances;
            else { ++frame->retainedStaticInstances; if (link.staticForBudget) ++frame->budgetStaticInstances; }
            continue;
        }
        if (!asset || !asset->compiled.Valid()) {
            identityGroups(link);
            for (std::uint32_t k=0;k<link.alphaCount;++k)
                if (!scene.meshColors.empty()) frame->colors[link.firstAlpha+k]=scene.meshColors[g.models[m].firstMesh+k];
            link.evaluationEpoch=s.epoch; link.poseVersion=++s.staticPoseVersion;
            if (asset) link.asset={static_cast<std::uint64_t>(assetIndex)+1,scene.generation};
            ++frame->retainedStaticInstances;
            continue;
        }
        const auto& current=frame->states[link.requestIndex];
        PoseRequest request; request.instance=current.identity; request.asset=asset->compiled.Identity();
        request.assetIndex=asset->evaluatorIndex; request.sequenceIndex=current.sequenceIndex;
        request.sequenceElapsedMs=current.elapsedMs; request.globalElapsedMs=current.globalMs;
        if (frame->worldCamera) {
            auto local=ToAnimationLocalCamera(*frame->worldCamera,current.transform,s.retainUnsupportedStatic);
            // 交互预览：变换不可逆的实例没有体积，按无相机求值；不让一个实例的变换拒绝整帧。
            if (local.Succeeded()) { request.hasCamera=1; request.camera=*local.value; }
            else if (!s.retainUnsupportedStatic) return {std::nullopt,std::move(local.diagnostics)};
        }
        if (s.requests.empty()) return fail("ANIMATION_EVALUATOR_MISSING","可求值实例没有对应的姿势求值器。");
        s.requests[active]=request; s.renderedIndices[active]=i; ++active;
        if (active==s.requests.size()) if (auto result=flush(); !result.Succeeded()) return {std::nullopt,std::move(result.diagnostics)};
    }
    if (auto result=flush(); !result.Succeeded()) return {std::nullopt,std::move(result.diagnostics)};
    frame->viewInstancesComplete=true;
    frame->timings.poseScanNs=ElapsedNs(scanStarted)-frame->timings.poseEvaluationNs-frame->timings.poseMergeNs;
    const auto checkStarted=TimingClock::now();
    if (forward) {
        // 沿用上一帧时：视野外的矩阵组是单位矩阵或上一帧已整份/同样检查过的值，视野内的是单位矩阵占位或本帧求值结果，
        // 后者已在写入时逐项检查，结论与整份检查相同。
        if (evaluatedInvalid.load()) return fail("ANIMATION_GROUP_INVALID","组矩阵不满足插件有限值预算。");
    } else {
        // 按固定分段并行检查；只读，结果与线程数无关。
        constexpr std::size_t chunk=8192;
        const auto matrices=frame->groups.size();
        std::atomic<bool> invalid{false};
        const std::function<void(std::uint32_t)> check=[&](std::uint32_t task) {
            const auto end=std::min(matrices,(std::size_t(task)+1)*chunk);
            for (std::size_t q=std::size_t(task)*chunk;q<end;++q) for (const auto f:frame->groups[q].values)
                if (!std::isfinite(f) || std::abs(f)>1e7f) { invalid.store(true,std::memory_order_relaxed); return; }
        };
        RunAnimationTasksWith(s.limits.poseWorkers,static_cast<std::uint32_t>((matrices+chunk-1)/chunk),check);
        if (invalid.load()) return fail("ANIMATION_GROUP_INVALID","组矩阵不满足插件有限值预算。");
    }
    frame->timings.poseCheckNs=ElapsedNs(checkStarted);
    frame->timings.posePackingNs=ElapsedNs(poseStarted)-frame->timings.poseEvaluationNs;
    frame->contentVersion=NextAnimationSerial();
    AnimationJitter(AnimationJitterSite::PreviousRead);
    if (!s.particles) frame->particleVertices.clear(); // 回收帧留着的旧顶点只由粒子合并覆盖；不模拟时清空。
    if (s.particles) {
        const auto particlesStarted=TimingClock::now();
        auto status=PrepareAnimationParticles(*s.particles,scene,s.assets,s.requestAssets,*frame,previous);
        frame->timings.particlesTotalNs=ElapsedNs(particlesStarted);
        if (!status.Succeeded()) return {std::nullopt,std::move(status.diagnostics)};
    }
    auto& measurement=frame->timings;
    if (s.prem) {
        const auto premStarted=TimingClock::now();
        auto status = PrepareAnimationPrem(s, *frame, previous, advance);
        measurement.premNs=ElapsedNs(premStarted);
        if (!status.Succeeded()) return {std::nullopt, std::move(status.diagnostics)};
    }
    AnimationJitter(AnimationJitterSite::PreviousRead);
    const auto changeStarted=TimingClock::now();
    // 沿用上一帧数组时给出相对上一帧的变化实例：沿用路径没有写入（steady）、本帧也没被粒子隐藏、实例记录逐字节相同的
    // 实例不列，其余一律列出，宁多勿漏。消费者据此只复制/上传这些实例。
    if (forward) {
        const auto count=static_cast<std::uint32_t>(frame->poses.size());
        constexpr std::uint32_t chunk=4096;
        const auto tasks=(count+chunk-1)/chunk;
        std::vector<std::vector<std::uint32_t>> parts(tasks);
        std::atomic<bool> failed{false};
        const std::function<void(std::uint32_t)> collect=[&](std::uint32_t task) {
            try {
                const auto last=std::min(count,(task+1)*chunk);
                for (auto i=task*chunk;i<last;++i) {
                    if (!kept.empty() && kept[i]==1) continue;
                    if (steady[i] && !frame->poses[i].hidden &&
                        std::memcmp(&frame->instances[i],&previous->instances[i],sizeof(frame->instances[i]))==0) continue;
                    parts[task].push_back(i);
                }
            } catch (...) { failed.store(true,std::memory_order_relaxed); }
        };
        RunAnimationTasksWith(s.limits.poseWorkers,tasks,collect);
        if (failed.load()) throw std::bad_alloc();
        for (const auto& part:parts) frame->changedInstances.insert(frame->changedInstances.end(),part.begin(),part.end());
        frame->changeBaseContentVersion=previous->contentVersion;
    }
    measurement.changeListNs=ElapsedNs(changeStarted);
    if (frame->changeBaseContentVersion)
        s.changeHistory=AppendSkinPoseChanges(s.changeHistory,{scene.sceneVersion,frame->contentVersion,frame->changeBaseContentVersion,
            std::make_shared<const std::vector<std::uint32_t>>(frame->changedInstances)});
    // 收尾：逐实例指纹与可见几何判断、整帧运动摘要与时钟范围、点选包围盒。只读场景与本帧、只写本帧这些字段，
    // 不碰服务状态；以本帧为 previous 的下一帧 Prepare 不读它们（PREM、粒子、打包、变化清单都在上面用完）。
    // 两段准备时交给调用方，可与下一帧求值同时执行，并行段作为后台任务只用空闲线程。
    AnimationJitter(AnimationJitterSite::PendingMark);
    frame->finalizePending=true;
    // 只能执行一次；执行后（成功或失败）放开帧与场景，调用方忘了销毁闭包也不会把帧扣在回收处之外。
    auto finalize=[frame,scenePointer=std::shared_ptr<const AnimatedModelScene>(s.scene),kept=std::move(kept),
        workers=s.limits.poseWorkers,shared=s.sharedPoseRanges,background=deferred!=nullptr]() mutable -> Status {
      if (!frame) return AnimationFailure("ANIMATION_FINALIZE_REPEATED","动画帧收尾只能执行一次。");
      struct Release {
          std::shared_ptr<AnimationFrame>& frame; std::shared_ptr<const AnimatedModelScene>& scene;
          ~Release() { frame.reset(); scene.reset(); }
      } release{frame,scenePointer};
      try {
        const auto& scene=*scenePointer;
        auto& measurement=frame->timings;
        AnimationJitter(AnimationJitterSite::FinalizeStart);
        const auto finalizeStarted=TimingClock::now();
        {
            // 逐实例指纹只写本实例的姿势链，按固定分段并行；合并哈希仍在下方按实例顺序进行。
            // 视野内实例常按模型扎堆，分段要小才能分到各线程（视野外实例只做一次判断）。
            constexpr std::size_t chunk=64;
            const auto count=frame->poses.size();
            const std::function<void(std::uint32_t)> fingerprint=[&](std::uint32_t task) {
                const auto end=std::min(count,(std::size_t(task)+1)*chunk);
                for (std::size_t p=std::size_t(task)*chunk;p<end;++p) {
                    if (!kept.empty() && kept[p]==1) continue;
                    auto& link=frame->poses[p];
                    // 粒子链可能在主姿势成功后隐藏整实例。不共享时视野外的链在打包时整条复位、之后无人写警告，不再重复清。
                    if (link.hidden || (link.outsideView && shared)) link.warnings={};
                    if (link.outsideView) continue;
                    if (shared && !link.animated && !link.hidden) continue; // 实际缓存片段的指纹/可见度不逐实例重复计算。
                    link.noVisibleGeometry=!AnimationHasVisibleLayers(scene,*frame,link,frame->instances[link.renderedInstance].instance.model);
                    if (link.hidden) continue; // 占位矩阵/透明度没有成功姿势指纹。
                    link.matrixHash=AnimationBitsHash(frame->groups.data()+link.firstGroup,link.groupCount*sizeof(War3RenderGroupMatrixV2));
                    link.alphaHash=AnimationBitsHash(frame->alphas.data()+link.firstAlpha,link.alphaCount*sizeof(float));
                    link.colorHash=AnimationBitsHash(frame->colors.data()+link.firstAlpha,link.alphaCount*sizeof(War3RenderMeshColorV2));
                    if (scene.dynamicMaterialAlphas) link.materialAlphaHash=AnimationBitsHash(frame->layerAlphas.data()+link.materialAlphas.offset,link.materialAlphas.count*sizeof(float));
                    if (scene.dynamicMaterialStates) link.materialStateHash=AnimationBitsHash(frame->materialStates.data()+link.materialStates.offset,link.materialStates.count*sizeof(War3RenderMaterialStateV2));
                }
            };
            RunAnimationTasksWith(workers,static_cast<std::uint32_t>((count+chunk-1)/chunk),fingerprint,background);
        }
        measurement.outputMotionHash=measurement.particleStateHash=14695981039346656037ull;
        for (std::size_t i=0;i<frame->poses.size();++i) {
            if (!kept.empty() && kept[i]==1) continue;
            const auto& pose=frame->poses[i];
            if (pose.hidden || pose.noVisibleGeometry || pose.outsideView) continue;
            AddMotionHash(measurement.outputMotionHash,&pose.matrixHash,sizeof(pose.matrixHash));
            AddMotionHash(measurement.outputMotionHash,&pose.alphaHash,sizeof(pose.alphaHash));
            AddMotionHash(measurement.outputMotionHash,&pose.colorHash,sizeof(pose.colorHash));
            if (scene.dynamicMaterialAlphas) AddMotionHash(measurement.outputMotionHash,&pose.materialAlphaHash,sizeof(pose.materialAlphaHash));
            if (scene.dynamicMaterialStates) AddMotionHash(measurement.outputMotionHash,&pose.materialStateHash,sizeof(pose.materialStateHash));
            const auto& instance=frame->instances[i].instance;
            AddMotionHash(measurement.outputMotionHash,instance.transform,sizeof(instance.transform));
            AddMotionHash(measurement.outputMotionHash,instance.color,sizeof(instance.color));
        }
        for (const auto& particle:frame->particleLinks) if (particle.simulated && !particle.hidden) {
            // StateHash 还含模拟时钟，只供诊断。有效动画不能拿该时钟替代实际几何变化。
            AddMotionHash(measurement.particleStateHash,&particle.stateHash,sizeof(particle.stateHash));
            if (particle.vertexCount && particle.drawCount)
                AddMotionHash(measurement.outputMotionHash,&particle.geometryHash,sizeof(particle.geometryHash));
        }
        if (!frame->states.empty()) {
            // 按固定分段并行求各段最小/最大值，再按段序合并；结果与线程数无关。
            struct Range { std::uint64_t minElapsed=UINT64_MAX, maxElapsed=0, minGlobal=UINT64_MAX, maxGlobal=0; };
            constexpr std::size_t chunk=4096;
            const auto count=frame->states.size();
            std::vector<Range> ranges((count+chunk-1)/chunk);
            const std::function<void(std::uint32_t)> scan=[&](std::uint32_t task) {
                auto& range=ranges[task];
                const auto last=std::min(count,(std::size_t(task)+1)*chunk);
                for (auto i=std::size_t(task)*chunk;i<last;++i) {
                    const auto& state=frame->states[i];
                    range.minElapsed=std::min(range.minElapsed,state.elapsedMs); range.maxElapsed=std::max(range.maxElapsed,state.elapsedMs);
                    range.minGlobal=std::min(range.minGlobal,state.globalMs); range.maxGlobal=std::max(range.maxGlobal,state.globalMs);
                }
            };
            RunAnimationTasksWith(workers,static_cast<std::uint32_t>(ranges.size()),scan,background);
            measurement.minElapsedMs=measurement.minGlobalMs=UINT64_MAX;
            for (const auto& range:ranges) {
                measurement.minElapsedMs=std::min(measurement.minElapsedMs,range.minElapsed);
                measurement.maxElapsedMs=std::max(measurement.maxElapsedMs,range.maxElapsed);
                measurement.minGlobalMs=std::min(measurement.minGlobalMs,range.minGlobal);
                measurement.maxGlobalMs=std::max(measurement.maxGlobalMs,range.maxGlobal);
            }
        }
        measurement.fingerprintNs=ElapsedNs(finalizeStarted);
        const auto boundsStarted=TimingClock::now();
        AnimationJitter(AnimationJitterSite::FinalizeBounds);
        auto bounds=PrepareAnimationPickBounds(scene,*frame,kept,background);
        measurement.pickBoundsNs=ElapsedNs(boundsStarted);
        if (!bounds.Succeeded()) return bounds;
        AnimationJitter(AnimationJitterSite::FinalizeDone);
        frame->finalizePending=false;
        measurement.finalizeNs=ElapsedNs(finalizeStarted);
        return Status::Ok();
      } catch (const std::bad_alloc&) {
        return AnimationFailure("ANIMATION_ALLOCATION_FAILED","动画帧收尾分配失败；未发布半帧。");
      }
    };
    if (deferred) {
        *deferred=std::move(finalize);
        measurement.prepareNs=ElapsedNs(prepareStarted);
        return Output::Success(std::move(frame));
    }
    if (auto status=finalize(); !status.Succeeded()) return {std::nullopt,std::move(status.diagnostics)};
    measurement.prepareNs=ElapsedNs(prepareStarted);
    return Output::Success(std::move(frame));
} catch (const std::bad_alloc&) {
    return Result<std::shared_ptr<const AnimationFrame>>::Failure("Render.Animation","ANIMATION_ALLOCATION_FAILED","动画帧包分配失败；未发布半帧。");
} catch (const std::exception& e) {
    return Result<std::shared_ptr<const AnimationFrame>>::Failure("Render.Animation","ANIMATION_FRAME_FAILED",e.what());
}
} // namespace War3Map::Render
