#include "War3MapCore/Render/ModelAnimation.h"
#include "War3MapCore/Render/AnimationRenderer.h"
#include "War3MapCore/Render/WorldModelScene.h"
#include "War3MapCore/Render/ModelShadowCast.h"
#include "../src/Render/Scene/ModelSkinInput.h"
#include "../src/Render/Particles/ParticleInput.h"
#include "AnimationTestModel.h"
#include "AnimationParticleContinuityTests.h"
#include "AnimationParticleVisibilityPreviewTests.h"
#include "AnimationRibbonMaterialTests.h"
#include "AnimationRibbonRendererTests.h"
#include "AnimationInstanceDeltaTests.h"
#include "ModelAnimationMaterialTextures.h"
#include "ModelPreviewReplacementTests.h"
#include "War3MapCore/Render/ModelAnimationCapture.h"
#include "../src/Render/Animation/AnimationWorkers.h"
#include "support/GeosetLimitMdxFixture.h"
#include <fstream>
#include <algorithm>
#include <bit>
#include <cstring>
#include <cmath>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <atomic>
#include <chrono>
#include <random>
#include <thread>

namespace {
using namespace War3Map;
using namespace War3Map::Render;
void Require(bool x,const char* message) { if (!x) throw std::runtime_error(message); }
template<class T> const T& Good(const Result<T>& r) {
    if (!r.Succeeded()) throw std::runtime_error(r.diagnostics.empty()?"empty failure":r.diagnostics.front().code+": "+r.diagnostics.front().message);
    return *r.value;
}
struct Input {
    std::vector<std::byte> bytes;
    unsigned reads=0;
    std::array<AnimationInstanceSpec,2> specs;
    Input() {
        bytes=AnimationTest::Bytes();
        for (std::size_t i=0;i<2;++i) {
            specs[i].identity={i+1,7}; specs[i].hostKey="row"+std::to_string(i);
            specs[i].model.modelPath="same.mdx"; specs[i].sequenceIndex=static_cast<std::uint32_t>(i==0?0:1); // Stand=0、Walk=1
            specs[i].elapsedMs=100+static_cast<std::uint64_t>(i)*300; specs[i].model.position={static_cast<float>(i)*200,0,0};
        }
    }
    Result<AnimationResource> Read(std::string_view path,std::uint64_t) {
        if (path!="same.mdx") return Result<AnimationResource>::Failure("Test","missing","合成模型没有贴图文件。");
        ++reads; return Result<AnimationResource>::Success({bytes,"synthetic",std::string(64,'a')});
    }
    std::shared_ptr<ModelAnimationService> Build(std::span<const BakedModelMesh> baked={}) {
        return Good(ModelAnimationService::Create({7,33,"synthetic-source"},specs,
            [&](auto p,auto n){return Read(p,n);},{},baked));
    }
};
void LargeScene() {
    Input in;
    constexpr std::size_t count = 100000;
    std::vector<AnimationInstanceSpec> specs(count, in.specs[0]);
    for (std::size_t i = 0; i < count; ++i) {
        specs[i].identity.value = i + 1; specs[i].hostKey = "large:" + std::to_string(i);
        specs[i].model.position[0] = static_cast<float>(i) * 20;
    }
    AnimationLimits limits; limits.retainUnsupportedStatic = true;
    limits.maxFrameBytes = count * (sizeof(War3RenderSkinnedModelInstanceV2) + kAnimationPoseLinkBudgetBytes
        + sizeof(AnimationInstanceState) + sizeof(AnimationPickBounds)) + 1024ull * 1024;
    limits.maxActivePoseBytes = 128 * 1024;
    auto service = Good(ModelAnimationService::Create({7,33,"large-synthetic"}, specs,
        [&](auto p,auto n) { return in.Read(p,n); }, limits));
    AnimationAdvance advance; advance.worldCamera = War3RenderCore::LocalCamera{{0,0,100},{0,0,1}};
    auto nearFirst = Good(service->Prepare(nullptr, advance));
    Require(nearFirst->instances.size() == count && !nearFirst->poses.front().staticForBudget
        && nearFirst->poses.back().staticForBudget && nearFirst->budgetStaticInstances > 0
        && nearFirst->hiddenInstances == 0, "large scene lost instances or did not retain real Stand");
    Require(nearFirst->Describe().matrixFormat == WAR3_RENDER_GROUP_LOCAL_COLUMN_3X4_SHARED_RANGES,
        "shared Stand did not declare explicit plugin format");
    Require(nearFirst->timings.candidateInstances==count && nearFirst->timings.eligiblePoseInstances==count &&
        nearFirst->timings.poseEvaluationRequests==count-nearFirst->budgetStaticInstances,
        "timing counted shared Stand reuse as a fresh pose evaluation");
    advance.worldCamera->eye[0] = specs.back().model.position[0];
    auto nearLast = Good(service->Prepare(nearFirst.get(), advance));
    Require(nearLast->instances.size() == count && nearLast->poses.front().staticForBudget
        && !nearLast->poses.back().staticForBudget && nearLast->groups.size() == nearFirst->groups.size()
        && nearLast->alphas.size() == nearFirst->alphas.size() && in.reads == 1,
        "camera scheduling changed static assets or pool capacity");
    std::cout << "large_scene_instances=" << count << " retained_stand=" << nearLast->budgetStaticInstances << '\n';
}
void ParallelPoses(std::size_t count=300, bool shared=false) {
    // 多批实例：单线程与并行求值逐位相同（含宿主统一编号的姿势版本），并行数只影响快慢。
    // 超过 2048 个实例时状态推进分成多段并行；shared 时走共享 Stand 片段（大地图模式），逐实例打包也分段并行。
    Input in;
    std::vector<AnimationInstanceSpec> specs(count,in.specs[0]);
    for (std::size_t i=0;i<count;++i) {
        specs[i].identity.value=i+1; specs[i].hostKey="parallel:"+std::to_string(i);
        specs[i].sequenceIndex=static_cast<std::uint32_t>(i%2); specs[i].elapsedMs=37*i;
        specs[i].model.position={static_cast<float>(i%20)*150,static_cast<float>(i/20)*150,0};
    }
    const auto create=[&](std::uint32_t workers) {
        AnimationLimits limits; limits.poseWorkers=workers;
        if (shared) {
            // 余量须小于逐实例矩阵本身（2600 实例至少 2600 组，约 122 KiB），整帧放不下才转共享片段；
            // 又须容得下请求表、材质切片与调度索引（约 55 KiB 以内）。
            limits.retainUnsupportedStatic=true; limits.maxActivePoseBytes=128*1024;
            limits.maxFrameBytes=count*(sizeof(War3RenderSkinnedModelInstanceV2)+kAnimationPoseLinkBudgetBytes+
                sizeof(AnimationInstanceState)+sizeof(AnimationPickBounds))+96ull*1024;
        }
        return Good(ModelAnimationService::Create({7,33,"parallel-synthetic"},specs,
            [&](auto p,auto n){return in.Read(p,n);},limits));
    };
    AnimationAdvance advance; advance.playAll=true; advance.deltaMs=33;
    constexpr std::size_t frameCount=5;
    const auto run=[&](std::uint32_t workers) {
        auto service=create(workers);
        std::vector<std::shared_ptr<const AnimationFrame>> frames{Good(service->Prepare(nullptr))};
        while (frames.size()<frameCount) frames.push_back(Good(service->Prepare(frames.back().get(),advance)));
        return frames;
    };
    const auto same=[](const AnimationFrame& a,const AnimationFrame& b) {
        if (a.poses.size()!=b.poses.size() || a.groups.size()!=b.groups.size() || a.colors.size()!=b.colors.size() || a.alphas!=b.alphas)
            return false;
        if (std::memcmp(a.groups.data(),b.groups.data(),a.groups.size()*sizeof(a.groups[0]))!=0 ||
            std::memcmp(a.colors.data(),b.colors.data(),a.colors.size()*sizeof(a.colors[0]))!=0) return false;
        for (std::size_t i=0;i<a.poses.size();++i) {
            const auto& x=a.poses[i]; const auto& y=b.poses[i];
            if (x.poseVersion!=y.poseVersion || x.matrixHash!=y.matrixHash || x.alphaHash!=y.alphaHash ||
                x.animated!=y.animated || x.hidden!=y.hidden || x.identity!=y.identity || x.requestIndex!=y.requestIndex ||
                x.renderedInstance!=y.renderedInstance || x.firstGroup!=y.firstGroup || x.firstAlpha!=y.firstAlpha ||
                x.standPoseIndex!=y.standPoseIndex || x.staticForBudget!=y.staticForBudget || x.outsideView!=y.outsideView)
                return false;
        }
        if (a.instances.size()!=b.instances.size() || a.states.size()!=b.states.size() ||
            std::memcmp(a.instances.data(),b.instances.data(),a.instances.size()*sizeof(a.instances[0]))!=0) return false;
        for (std::size_t i=0;i<a.states.size();++i) {
            const auto& x=a.states[i]; const auto& y=b.states[i];
            if (x.identity!=y.identity || x.sequenceIndex!=y.sequenceIndex || x.elapsedMs!=y.elapsedMs || x.globalMs!=y.globalMs ||
                x.speed!=y.speed || x.fractionalMs!=y.fractionalMs || x.playing!=y.playing || x.transform!=y.transform || x.tint!=y.tint)
                return false;
        }
        return a.timings.outputMotionHash==b.timings.outputMotionHash && a.timings.poseEvaluationRequests==b.timings.poseEvaluationRequests &&
            a.timings.eligiblePoseInstances==b.timings.eligiblePoseInstances && a.offscreenPoseInstances==b.offscreenPoseInstances &&
            a.retainedStaticInstances==b.retainedStaticInstances && a.animatedInstances==b.animatedInstances;
    };
    const auto serial=run(1), parallel=run(4);
    Require(serial[1]->timings.outputMotionHash!=serial[0]->timings.outputMotionHash,"parallel test frames did not advance");
    for (std::size_t f=0;f<frameCount;++f) Require(same(*serial[f],*parallel[f]),"parallel pose evaluation changed output");
    Require(serial[0]->timings.poseWorkers==1 && parallel[0]->timings.poseWorkers==4 &&
        parallel[0]->timings.poseEvaluationRequests>0 && (shared || parallel[0]->timings.poseEvaluationRequests==count),
        "parallel pose evaluators not used");
    Require(serial[0]->sharedPoseRanges==shared && parallel[0]->sharedPoseRanges==shared,"parallel test used the wrong pose layout");
    {
        // 只留上一帧：更早的帧放手后回到回收处，被下一次准备清空复用；内容须与全部保留时逐位相同。
        auto service=create(4);
        auto frame=Good(service->Prepare(nullptr));
        Require(same(*serial[0],*frame),"recycling run changed the first frame");
        std::vector<std::uintptr_t> addresses{reinterpret_cast<std::uintptr_t>(frame.get())};
        bool reused=false;
        for (std::size_t f=1;f<frameCount;++f) {
            frame=Good(service->Prepare(frame.get(),advance));
            reused=reused || (f>=2 && reinterpret_cast<std::uintptr_t>(frame.get())==addresses[f-2]);
            addresses.push_back(reinterpret_cast<std::uintptr_t>(frame.get()));
            Require(same(*serial[f],*frame),"recycled frame changed output");
        }
        Require(reused,"released frames were not recycled");
    }
    std::cout<<"parallel_pose_instances="<<count<<" shared="<<shared<<" workers="<<parallel[0]->timings.poseWorkers<<" frames="<<frameCount<<" recycled=1 identical=1\n";
}
void Instances() {
    Input in; auto service=in.Build(); auto first=Good(service->Prepare(nullptr));
    Require(first->poses.size()==2 && first->poses[0].matrixHash!=first->poses[1].matrixHash,"instances mixed");
    AnimationAdvance command; AnimationEdit edit; edit.identity={2,7}; edit.elapsedMs=433; command.edits.push_back(edit);
    auto second=Good(service->Prepare(first.get(),command)); auto repeat=Good(service->Prepare(second.get()));
    Require(second->poses[0].matrixHash==first->poses[0].matrixHash && second->poses[1].matrixHash!=first->poses[1].matrixHash,"time leaked");
    Require(std::memcmp(second->groups.data(),repeat->groups.data(),second->groups.size()*sizeof(second->groups[0]))==0 &&
        second->alphas==repeat->alphas && second->contentVersion<repeat->contentVersion &&
        second->poses[1].poseVersion<repeat->poses[1].poseVersion,"determinism or version");
    Require(second->timings.outputMotionHash==repeat->timings.outputMotionHash &&
        second->timings.outputMotionHash!=first->timings.outputMotionHash && repeat->timings.poseEvaluationRequests==2,
        "motion fingerprint used content/pose versions instead of evaluated numerical output");
    Require(repeat->timings.prepareNs>=repeat->timings.stateAdvanceNs+repeat->timings.poseEvaluationNs+
        repeat->timings.posePackingNs+repeat->timings.particlesTotalNs+repeat->timings.pickBoundsNs+repeat->timings.fingerprintNs,
        "CPU timing phases overlapped or exceeded Prepare");
    command={}; command.deltaMs=33;
    auto paused=Good(service->Prepare(repeat.get(),command));
    Require(paused->states[1].elapsedMs==repeat->states[1].elapsedMs,"pause advanced");
    Require(paused->timings.outputMotionHash==repeat->timings.outputMotionHash,"paused redraw counted as motion");
    command.stepPaused=true; auto step=Good(service->Prepare(paused.get(),command));
    Require(step->states[1].elapsedMs==paused->states[1].elapsedMs+33,"step missing");
    Require(in.reads==1,"pose re-read static asset");
    command.deltaMs=1001; Require(!service->Prepare(step.get(),command).Succeeded(),"unbounded dt");
    auto recovered=Good(service->Prepare(repeat.get())); Require(recovered->groups.size()==repeat->groups.size(),"cancel recovery");
    // 分数速度累积、瞬时位移、无效动作与身份；都从明确已接受帧推进。
    command={}; command.deltaMs=33;
    AnimationEdit slow; slow.identity={2,7}; slow.speed=0.5; slow.playing=true; command.edits.push_back(slow);
    auto half=Good(service->Prepare(repeat.get(),command)); command.edits.clear();
    auto halfAgain=Good(service->Prepare(half.get(),command));
    Require(half->states[1].elapsedMs==repeat->states[1].elapsedMs+16 &&
        halfAgain->states[1].elapsedMs==repeat->states[1].elapsedMs+33 && halfAgain->states[0].elapsedMs==repeat->states[0].elapsedMs,"speed/pause mixed");
    command={}; slow={}; slow.identity={1,7}; slow.transform=repeat->states[0].transform; (*slow.transform)[3]+=50;
    command.edits.push_back(slow); auto moved=Good(service->Prepare(repeat.get(),command));
    Require(moved->poses[0].matrixHash==repeat->poses[0].matrixHash && moved->instances[0].instance.transform[3]!=repeat->instances[0].instance.transform[3],"world transform baked into groups");
    Require(moved->timings.outputMotionHash!=repeat->timings.outputMotionHash,"motion fingerprint omitted instance transforms");
    command.edits[0].identity.generation=8; Require(!service->Prepare(repeat.get(),command).Succeeded(),"stale identity accepted");
    command.edits[0].identity.generation=7; command.edits[0].sequenceIndex=999;
    Require(!service->Prepare(repeat.get(),command).Succeeded(),"bad sequence accepted");
    Require(FindAnimationSequence(service->Scene()->sequences[0],"Stand")==0u && FindAnimationSequence(service->Scene()->sequences[1],"Walk")==1u,"actual SEQS resolution");
    Require(first->states[0].sequenceIndex!=first->states[1].sequenceIndex,"fixture did not use independent actions");
    std::cout<<"instances=2 actions=Stand,Walk independent=1 deterministic=1 pause_step=1 same_source_reads="<<in.reads<<" cancelled_frame_not_advanced=1\n";
}
void ViewAdmission() {
    Input input;
    for (auto& spec:input.specs) {
        spec.sequenceIndex=0; spec.elapsedMs=0; spec.globalMs=0; spec.playing=true;
    }
    input.specs[1].model.position[0]=100000;
    auto service=input.Build();
    AnimationAdvance command;
    AnimationView view; view.physicalWidth=1200; view.physicalHeight=800;
    view.camera={sizeof(War3RenderCameraV2),0,0,0,500,0,0.8f};
    command.worldView=view; command.worldCamera=AnimationWorldCamera(view.camera);
    const auto first=Good(service->Prepare(nullptr,command));
    Require(first->requestVisibility.size()==2 && first->requestVisibility[0]==1 && first->requestVisibility[1]==0 &&
        first->offscreenInstances==1 && first->offscreenPoseInstances==1 && first->timings.poseEvaluationRequests==1 &&
        first->budgetStaticInstances==0,"frustum did not exclude far pose before evaluation/budget");
    const auto poseFor=[](const AnimationFrame& frame,std::uint32_t request)->const AnimationPoseLink& {
        return *std::find_if(frame.poses.begin(),frame.poses.end(),[&](const auto& p){return p.requestIndex==request;});
    };
    Require(poseFor(*first,1).outsideView && !poseFor(*first,1).animated,
        "outside pose reported a fresh successful evaluation");
    command.deltaMs=33; command.worldView->camera.targetX=-100000;
    command.worldCamera=AnimationWorldCamera(command.worldView->camera);
    const auto empty=Good(service->Prepare(first.get(),command));
    Require(empty->offscreenInstances==2 && empty->timings.poseEvaluationRequests==0 &&
        empty->budgetStaticInstances==0 && empty->states[0].elapsedMs==33 && empty->states[1].elapsedMs==33,
        "ground-only frustum evaluated poses, spent budget or stopped offscreen clocks");
    command.worldView->camera.targetX=100000;
    command.worldCamera=AnimationWorldCamera(command.worldView->camera);
    const auto reentered=Good(service->Prepare(empty.get(),command));
    Require(reentered->requestVisibility[0]==0 && reentered->requestVisibility[1]==1 &&
        reentered->states[1].elapsedMs==66 && poseFor(*reentered,1).animated &&
        reentered->timings.poseEvaluationRequests==1 && input.reads==1,
        "reentry replayed old clock, rebuilt assets or evaluated outside pose");
    command={};
    const auto legacy=Good(service->Prepare(nullptr,command));
    Require(legacy->requestVisibility.empty() && legacy->timings.poseEvaluationRequests==2,
        "legacy unfiltered service acquired hidden view semantics");
    std::cout<<"view_admission=1 outside_pose_work=0 ground_pose_work=0 reentry_current_time=66 legacy_unfiltered=1\n";
}
// 放大竞争窗口：在交接点随机让步 0–200 µs（忙等加 yield，Windows 的 sleep 粒度太粗）。每轮换种子；
// 各线程的随机序列由种子和线程身份决定。逐任务的点只偶尔让步，免得测试太慢。
std::atomic<std::uint32_t> jitterSeed{0};
void Jitter(AnimationJitterSite site) noexcept {
    thread_local std::uint32_t generation=0; thread_local std::minstd_rand random;
    const auto seed=jitterSeed.load(std::memory_order_relaxed);
    if (generation!=seed) {
        generation=seed;
        random.seed(seed*2654435761u ^ static_cast<std::uint32_t>(std::hash<std::thread::id>{}(std::this_thread::get_id())));
    }
    const auto value=static_cast<std::uint32_t>(random());
    if (site==AnimationJitterSite::Task && value%16) return;
    const auto until=std::chrono::steady_clock::now()+std::chrono::microseconds((value>>4)%201);
    while (std::chrono::steady_clock::now()<until) std::this_thread::yield();
}
struct JitterScope {
    explicit JitterScope(std::uint32_t seed) { jitterSeed.store(seed); SetAnimationJitterHook(&Jitter); }
    ~JitterScope() { SetAnimationJitterHook(nullptr); }
    JitterScope(const JitterScope&)=delete; JitterScope& operator=(const JitterScope&)=delete;
};
void WorkerSharing(bool jitter) {
    // 几个调用方同时提交普通与后台任务：每个编号恰好执行一次，且调用返回时本组任务已全部做完。
    constexpr std::uint32_t tasks=4096; const int rounds=jitter ? 40 : 300;
    std::atomic<bool> wrong{false};
    for (int round=0;round<rounds;++round) {
        std::optional<JitterScope> scope; if (jitter) scope.emplace(static_cast<std::uint32_t>(round+1));
        std::array<std::vector<std::uint8_t>,3> hits;
        for (auto& h:hits) h.assign(tasks,0);
        const auto submit=[&](std::size_t k,bool background) {
            const std::function<void(std::uint32_t)> task=[&hits,k](std::uint32_t i) {
                volatile std::uint32_t spin=0; for (std::uint32_t n=0;n<(i*7919u)%64u;++n) spin=spin+n;
                ++hits[k][i];
            };
            if (background) RunAnimationBackgroundTasks(tasks,task); else RunAnimationTasks(tasks,task);
            for (const auto h:hits[k]) if (h!=1) wrong.store(true);
        };
        std::thread normal([&] { submit(0,false); }), background([&] { submit(1,true); });
        submit(2,(round&1)!=0);
        normal.join(); background.join();
        Require(!wrong.load(),"shared worker pool ran a task zero or several times, or returned early");
    }
    std::cout<<"worker_pool_sharing rounds="<<rounds<<" jitter="<<jitter<<" callers=3 exact=1"<<std::endl;
}
void ResidentFrames() {
    // 沿用上一帧数组只重写视野内与刚出视野的实例：随镜头进出视野、整片离开再回来、旧帧回收复用，
    // 结果须与单线程逐实例重建逐位相同。
    Input in;
    constexpr std::size_t count=400;
    std::vector<AnimationInstanceSpec> specs(count,in.specs[0]);
    for (std::size_t i=0;i<count;++i) {
        specs[i].identity.value=i+1; specs[i].hostKey="resident:"+std::to_string(i);
        specs[i].sequenceIndex=static_cast<std::uint32_t>(i%2); specs[i].elapsedMs=29*i;
        specs[i].model.position={static_cast<float>(i%40)*400,static_cast<float>(i/40)*400,0};
    }
    const auto create=[&](bool reuse,std::uint32_t workers) {
        AnimationLimits limits; limits.reusePreviousFrame=reuse; limits.poseWorkers=workers;
        return Good(ModelAnimationService::Create({7,33,"resident-synthetic"},specs,[&](auto p,auto n){return in.Read(p,n);},limits));
    };
    // 镜头沿地图移动、拉远：实例依次进入、留在、离开视野；随后整片离开再回到起点。
    const std::array<std::array<float,3>,8> path{{{0,0,900},{2000,0,900},{6000,1200,900},{6000,1200,2500},
        {-100000,0,900},{2000,0,900},{0,0,900},{0,0,900}}};
    // 编辑：第 2、3 帧把一直在视野外的实例 399 设成同一挪动后的变换（第 3 帧编辑过但逐位不变），第 5 帧改视野外
    // 实例 39 的颜色，第 6 帧挪动视野内的实例 0。身份与原变换取自一帧未推进的参照。
    std::array<float,12> moved{},nearMoved{};
    War3RenderCore::InstanceIdentity farIdentity{},fadedIdentity{},nearIdentity{};
    {
        auto probe=create(false,1);
        const auto first=Good(probe->Prepare(nullptr,AnimationAdvance{}));
        moved=first->states[399].transform; moved[3]+=1; farIdentity=first->states[399].identity;
        nearMoved=first->states[0].transform; nearMoved[3]+=5; nearIdentity=first->states[0].identity;
        fadedIdentity=first->states[39].identity;
    }
    const auto command=[&](std::size_t f) {
        AnimationAdvance advance; advance.playAll=true; advance.deltaMs=f ? 33 : 0;
        AnimationView view; view.physicalWidth=1200; view.physicalHeight=800;
        view.camera={sizeof(War3RenderCameraV2),path[f][0],path[f][1],0,path[f][2],0,0.8f};
        advance.worldView=view; advance.worldCamera=AnimationWorldCamera(view.camera);
        const auto edit=[&](War3RenderCore::InstanceIdentity identity) -> AnimationEdit& {
            advance.edits.emplace_back(); advance.edits.back().identity=identity; return advance.edits.back();
        };
        if (f==2 || f==3) edit(farIdentity).transform=moved;
        if (f==5) edit(fadedIdentity).tint=std::array<float,3>{0.5f,0.75f,1.0f};
        if (f==6) edit(nearIdentity).transform=nearMoved;
        return advance;
    };
    // 返回第一处不同（空表示逐位相同），失败时直接指出数组或姿势字段与实例序号。
    const auto difference=[&](const AnimationFrame& a,const AnimationFrame& b) -> std::string {
        const auto bytes=[](const char* name,const auto& x,const auto& y) -> std::string {
            if (x.size()!=y.size()) return std::string(name)+" size "+std::to_string(x.size())+"/"+std::to_string(y.size());
            const auto* p=reinterpret_cast<const unsigned char*>(x.data()); const auto* q=reinterpret_cast<const unsigned char*>(y.data());
            const auto element=sizeof(x[0]);
            for (std::size_t k=0;k<x.size()*element;++k) if (p[k]!=q[k])
                return std::string(name)+"["+std::to_string(k/element)+"] byte "+std::to_string(k%element);
            return {};
        };
        for (auto text:{bytes("groups",a.groups,b.groups),bytes("alphas",a.alphas,b.alphas),bytes("colors",a.colors,b.colors),
            bytes("layerAlphas",a.layerAlphas,b.layerAlphas),bytes("materialStates",a.materialStates,b.materialStates),
            bytes("instances",a.instances,b.instances),bytes("layerSlices",a.layerSlices,b.layerSlices),
            bytes("materialStateSlices",a.materialStateSlices,b.materialStateSlices)}) if (!text.empty()) return text;
        if (a.poses.size()!=b.poses.size()) return "poses size";
        if (a.collisionMatrices.size()!=b.collisionMatrices.size()) return "collisionMatrices size";
        for (std::size_t i=0;i<a.poses.size();++i) {
            const auto& x=a.poses[i]; const auto& y=b.poses[i];
            const auto field=[&](const char* name,bool equal) { return equal ? std::string{} : "pose["+std::to_string(i)+"]."+name; };
            for (auto text:{field("poseVersion",x.poseVersion==y.poseVersion),field("matrixHash",x.matrixHash==y.matrixHash),
                field("alphaHash",x.alphaHash==y.alphaHash),field("colorHash",x.colorHash==y.colorHash),
                field("materialAlphaHash",x.materialAlphaHash==y.materialAlphaHash),field("materialStateHash",x.materialStateHash==y.materialStateHash),
                field("animated",x.animated==y.animated),field("hidden",x.hidden==y.hidden),field("outsideView",x.outsideView==y.outsideView),
                field("noVisibleGeometry",x.noVisibleGeometry==y.noVisibleGeometry),field("identity",x.identity==y.identity),
                field("requestIndex",x.requestIndex==y.requestIndex),field("renderedInstance",x.renderedInstance==y.renderedInstance),
                field("groups",x.firstGroup==y.firstGroup && x.groupCount==y.groupCount),field("alphaRange",x.firstAlpha==y.firstAlpha && x.alphaCount==y.alphaCount),
                field("materialAlphas",x.materialAlphas.offset==y.materialAlphas.offset && x.materialAlphas.count==y.materialAlphas.count),
                field("materialStates",x.materialStates.offset==y.materialStates.offset && x.materialStates.count==y.materialStates.count),
                field("collisionMatrices",x.collisionMatrices.offset==y.collisionMatrices.offset && x.collisionMatrices.count==y.collisionMatrices.count),
                // 求值代号取自进程全局序号，不同服务天然不同；只比较是否有求值。
                field("asset",x.asset==y.asset),field("evaluationEpoch",(x.evaluationEpoch!=0)==(y.evaluationEpoch!=0)),
                field("warnings",x.warnings.count==y.warnings.count)}) if (!text.empty()) return text;
        }
        if (a.pickBounds.size()!=b.pickBounds.size()) return "pickBounds size";
        for (std::size_t i=0;i<a.pickBounds.size();++i) {
            const auto& x=a.pickBounds[i]; const auto& y=b.pickBounds[i];
            if (x.available!=y.available || x.collisionIncomplete!=y.collisionIncomplete ||
                std::memcmp(x.box.data(),y.box.data(),sizeof(x.box))!=0) return "pickBounds["+std::to_string(i)+"]";
        }
        if (a.finalizePending || b.finalizePending) return "finalizePending";
        // 视野内清单：两帧相同，且恰好列出本帧 outsideView 为 false 的链（升序）。
        if (auto text=bytes("viewInstances",a.viewInstances,b.viewInstances); !text.empty()) return text;
        if (!a.viewInstancesComplete || !b.viewInstancesComplete) return "viewInstances incomplete";
        {
            std::size_t k=0;
            for (std::uint32_t i=0;i<b.poses.size();++i) if (!b.poses[i].outsideView) {
                if (k>=b.viewInstances.size() || b.viewInstances[k]!=i) return "viewInstances["+std::to_string(k)+"]";
                ++k;
            }
            if (k!=b.viewInstances.size()) return "viewInstances size";
        }
        if (a.timings.outputMotionHash!=b.timings.outputMotionHash) return "outputMotionHash";
        if (a.timings.minElapsedMs!=b.timings.minElapsedMs || a.timings.maxElapsedMs!=b.timings.maxElapsedMs ||
            a.timings.minGlobalMs!=b.timings.minGlobalMs || a.timings.maxGlobalMs!=b.timings.maxGlobalMs) return "clock range";
        if (a.offscreenPoseInstances!=b.offscreenPoseInstances || a.timings.poseEvaluationRequests!=b.timings.poseEvaluationRequests ||
            a.animatedInstances!=b.animatedInstances || a.hiddenInstances!=b.hiddenInstances ||
            a.retainedStaticInstances!=b.retainedStaticInstances) return "frame counts";
        return {};
    };
    // 点选列表：只扫视野内清单与逐条扫描全部姿势链逐项相同（同一组请求的场景几何计数相同，借参照服务的场景）。
    const auto pickService=create(false,1);
    const auto check=[&](const char* run,std::size_t f,const AnimationFrame& expected,const AnimationFrame& actual) {
        if (const auto text=difference(expected,actual); !text.empty())
            throw std::runtime_error(std::string(run)+" frame "+std::to_string(f)+" differs from a single-threaded full rebuild: "+text);
        WorldModelScene listed,full;
        AnimationPickingInstances(*pickService->Scene(),actual,listed); AnimationPickingInstances(*pickService->Scene(),actual,full,true);
        if (listed.instanceRequests!=full.instanceRequests || listed.skippedInstances!=full.skippedInstances ||
            listed.requestedInstances!=full.requestedInstances || listed.instances.size()!=full.instances.size() ||
            (!listed.instances.empty() && std::memcmp(listed.instances.data(),full.instances.data(),listed.instances.size()*sizeof(listed.instances[0]))!=0))
            throw std::runtime_error(std::string(run)+" frame "+std::to_string(f)+" listed picking differs from a full scan");
    };
    // 变化清单：沿用时以传入的上一帧为基，升序；未列出的实例在两帧里全部姿势数据逐字节相同。
    std::size_t listedTotal=0,unlistedTotal=0;
    const auto checkChanges=[&](const char* run,std::size_t f,const AnimationFrame* before,const AnimationFrame& after,bool reuse) {
        const auto fail=[&](const std::string& text) {
            throw std::runtime_error(std::string(run)+" frame "+std::to_string(f)+" change list: "+text);
        };
        if (!reuse || !before) {
            if (after.changeBaseContentVersion || !after.changedInstances.empty()) fail("unexpected base without reuse");
            return;
        }
        if (after.changeBaseContentVersion!=before->contentVersion) fail("base is not the previous frame");
        const auto& changed=after.changedInstances;
        for (std::size_t k=0;k<changed.size();++k)
            if (changed[k]>=after.poses.size() || (k && changed[k]<=changed[k-1])) fail("not strictly increasing");
        const auto same=[](const auto& x,const auto& y,std::size_t first,std::size_t n) {
            return x.size()==y.size() && first<=x.size() && n<=x.size()-first &&
                (!n || std::memcmp(x.data()+first,y.data()+first,n*sizeof(x[0]))==0);
        };
        std::size_t next=0;
        for (std::uint32_t i=0;i<after.poses.size();++i) {
            if (next<changed.size() && changed[next]==i) { ++next; ++listedTotal; continue; }
            ++unlistedTotal;
            const auto& link=after.poses[i];
            if (!same(after.instances,before->instances,i,1) || !same(after.groups,before->groups,link.firstGroup,link.groupCount) ||
                !same(after.alphas,before->alphas,link.firstAlpha,link.alphaCount) ||
                !same(after.colors,before->colors,link.firstAlpha,link.alphaCount) ||
                (after.dynamicMaterialAlphas && (!same(after.layerSlices,before->layerSlices,i,1) ||
                    !same(after.layerAlphas,before->layerAlphas,link.materialAlphas.offset,link.materialAlphas.count))) ||
                (after.dynamicMaterialStates && (!same(after.materialStateSlices,before->materialStateSlices,i,1) ||
                    !same(after.materialStates,before->materialStates,link.materialStates.offset,link.materialStates.count))))
                fail("unlisted instance "+std::to_string(i)+" differs from the base frame");
        }
    };
    std::vector<std::shared_ptr<const AnimationFrame>> rebuilt;
    {
        auto service=create(false,1);
        for (std::size_t f=0;f<path.size();++f)
            rebuilt.push_back(Good(service->Prepare(f ? rebuilt.back().get() : nullptr,command(f))));
    }
    Require(!rebuilt[0]->sharedPoseRanges && rebuilt[1]->offscreenPoseInstances>0 && rebuilt[1]->timings.poseEvaluationRequests>0 &&
        rebuilt[4]->timings.poseEvaluationRequests==0 && rebuilt[5]->timings.poseEvaluationRequests>0,
        "resident test camera path did not move instances in and out of view");
    for (std::size_t f=1;f<=5;++f)
        Require(!rebuilt[f]->requestVisibility.empty() && !rebuilt[f]->requestVisibility[399] && !rebuilt[f]->requestVisibility[39],
            "edited far instances were not outside the view");
    Require(rebuilt[3]->states[399].transform==moved && rebuilt[5]->states[39].tint[0]==0.5f && rebuilt[6]->states[0].transform==nearMoved,
        "resident test edits did not apply");
    std::size_t transitions=0;
    for (std::size_t f=1;f<path.size();++f) for (std::size_t i=0;i<count;++i)
        transitions+=rebuilt[f]->poses[i].outsideView!=rebuilt[f-1]->poses[i].outsideView;
    Require(transitions>=20,"resident test did not exercise view transitions");
    // 分开验证：多线程整帧重建、单线程沿用、多线程沿用；全部保留时每帧以刚发布的上一帧为基。
    const auto keepAll=[&](const char* run,bool reuse,std::uint32_t workers) {
        auto service=create(reuse,workers);
        std::vector<std::shared_ptr<const AnimationFrame>> frames;
        for (std::size_t f=0;f<path.size();++f) {
            frames.push_back(Good(service->Prepare(f ? frames.back().get() : nullptr,command(f))));
            check(run,f,*rebuilt[f],*frames[f]);
            checkChanges(run,f,f ? frames[f-1].get() : nullptr,*frames[f],reuse);
        }
    };
    keepAll("parallel rebuild",false,4);
    keepAll("serial reuse",true,1);
    keepAll("parallel reuse",true,4);
    {
        // 只留上一帧：更早的帧回到回收处后带着旧内容被复用，仍须逐位相同。
        auto service=create(true,4);
        std::shared_ptr<const AnimationFrame> frame;
        for (std::size_t f=0;f<path.size();++f) {
            const auto before=frame;
            frame=Good(service->Prepare(before.get(),command(f)));
            check("recycled reuse",f,*rebuilt[f],*frame);
            checkChanges("recycled reuse",f,before.get(),*frame,true);
        }
    }
    {
        // 多留一帧：回收到的帧比上一帧早两帧，须沿两段变化记录补齐，仍与整帧重建逐位相同。
        auto service=create(true,4);
        std::shared_ptr<const AnimationFrame> older,frame;
        for (std::size_t f=0;f<path.size();++f) {
            const auto before=frame;
            frame=Good(service->Prepare(before.get(),command(f)));
            check("recycled two behind",f,*rebuilt[f],*frame);
            checkChanges("recycled two behind",f,before.get(),*frame,true);
            older=before;
        }
    }
    // 两段准备：本帧在另一线程收尾，同时以尚未收尾的本帧为基求下一帧（播放器的做法）；
    // 收尾完成后须与整帧重建逐位相同。旧帧放手后回到回收处，沿用路径照常走到。重叠执行的错常是偶发的，多跑几轮。
    // 前 6 轮不加让步，后 6 轮在交接点随机让步（每轮换种子）。
    for (int pass=0;pass<12;++pass) {
        std::optional<JitterScope> scope; if (pass>=6) scope.emplace(static_cast<std::uint32_t>(1000+pass));
        auto service=create(true,4);
        AnimationStagedFrame current=Good(service->PrepareStaged(nullptr,command(0)));
        for (std::size_t f=0;f<path.size();++f) {
            Require(current.frame->finalizePending && bool(current.finalize),"staged frame was finalized before the caller ran it");
            std::optional<Result<AnimationStagedFrame>> next;
            Status finalized;
            std::thread finisher([&] { finalized=current.finalize(); });
            if (f+1<path.size()) next.emplace(service->PrepareStaged(current.frame.get(),command(f+1)));
            finisher.join();
            Require(finalized.Succeeded(),"staged finalize failed");
            check("staged",f,*rebuilt[f],*current.frame);
            if (!next) break;
            AnimationStagedFrame following=Good(*next);
            checkChanges("staged",f+1,current.frame.get(),*following.frame,true);
            current=std::move(following);
        }
        Require(!current.finalize().Succeeded(),"staged finalize ran twice");
    }
    {
        // 未收尾即丢弃的帧回到回收处：不作沿用来源，下一帧整帧重写，仍与重建逐位相同。
        JitterScope scope(77);
        auto service=create(true,4);
        AnimationStagedFrame zero=Good(service->PrepareStaged(nullptr,command(0)));
        Require(zero.finalize().Succeeded(),"staged finalize failed");
        check("discarded",0,*rebuilt[0],*zero.frame);
        AnimationStagedFrame one=Good(service->PrepareStaged(zero.frame.get(),command(1)));
        zero={}; // 第 0 帧（已收尾）回到回收处
        AnimationStagedFrame two=Good(service->PrepareStaged(one.frame.get(),command(2)));
        Require(two.finalize().Succeeded(),"staged finalize failed");
        check("discarded",2,*rebuilt[2],*two.frame);
        Require(!two.frame->timings.recycledUnfinalized,"finalized frame counted as unfinalized");
        one={}; // 第 1 帧没有收尾就丢弃
        AnimationStagedFrame three=Good(service->PrepareStaged(two.frame.get(),command(3)));
        Require(three.frame->timings.recycledUnfinalized==1 && !three.frame->timings.keptInstances,
            "unfinalized frame was recycled as a resident source");
        Require(three.finalize().Succeeded(),"staged finalize failed");
        check("discarded",3,*rebuilt[3],*three.frame);
    }
    // 上一帧在被读时被另一线程收尾、拒收并放手，读完即回到回收处；以它为基算出的下一帧随之作废，再从最后接受的帧重算
    // （播放器拒收后的做法）。参照服务按同样调用顺序单线程整帧求出（姿势版本号随调用顺序递增），逐帧逐位相同。
    // 回收处按 f%3 依次留下：比基准帧新的被拒帧、未收尾的作废帧、拖到重算之后才放手的被拒帧（死分支，下一轮取用）；
    // 都不得错当沿用来源。前 3 轮不加让步，后 3 轮在交接点随机让步。
    for (int pass=0;pass<6;++pass) {
        std::optional<JitterScope> scope; if (pass>=3) scope.emplace(static_cast<std::uint32_t>(3000+pass));
        auto reference=create(false,1);
        auto service=create(true,4);
        std::shared_ptr<const AnimationFrame> expected=Good(reference->Prepare(nullptr,command(0)));
        AnimationStagedFrame accepted=Good(service->PrepareStaged(nullptr,command(0)));
        Require(accepted.finalize().Succeeded(),"staged finalize failed");
        check("rejected",0,*expected,*accepted.frame);
        std::uint64_t unfinalized=0;
        for (std::size_t f=1;f<path.size();++f) {
            const auto mode=f%3; const bool chain=f+1<path.size();
            const auto rejectedExpected=Good(reference->Prepare(expected.get(),command(f)));
            std::shared_ptr<const AnimationFrame> chainedExpected;
            if (chain) chainedExpected=Good(reference->Prepare(rejectedExpected.get(),command(f+1)));
            const auto redoExpected=Good(reference->Prepare(expected.get(),command(f)));
            AnimationStagedFrame rejected=Good(service->PrepareStaged(accepted.frame.get(),command(f)));
            std::shared_ptr<const AnimationFrame> reading=rejected.frame; // 读的一方自己持有
            Status finalized; std::string rejectedDifference;
            std::thread finisher([&,owned=std::move(rejected)]() mutable {
                finalized=owned.finalize();
                if (finalized.Succeeded()) rejectedDifference=difference(*rejectedExpected,*owned.frame);
                owned={}; // 拒收：收尾的一方放手
            });
            std::optional<Result<AnimationStagedFrame>> next;
            if (chain) next.emplace(service->PrepareStaged(reading.get(),command(f+1)));
            if (mode==1) next.reset(); // 作废帧未收尾即丢弃，先占回收处
            if (mode!=2) reading.reset(); // 读完放手，与收尾一方的放手竞争最后一次释放
            finisher.join();
            Require(finalized.Succeeded(),"rejected finalize failed");
            if (!rejectedDifference.empty())
                throw std::runtime_error("rejected frame "+std::to_string(f)+" differs from a single-threaded full rebuild: "+rejectedDifference);
            if (next) {
                AnimationStagedFrame chained=Good(*next); next.reset();
                Require(chained.finalize().Succeeded(),"chained finalize failed");
                check("rejected chained",f+1,*chainedExpected,*chained.frame);
            }
            AnimationStagedFrame redo=Good(service->PrepareStaged(accepted.frame.get(),command(f)));
            unfinalized+=redo.frame->timings.recycledUnfinalized;
            Require(redo.finalize().Succeeded(),"redo finalize failed");
            check("rejected redo",f,*redoExpected,*redo.frame);
            checkChanges("rejected redo",f,accepted.frame.get(),*redo.frame,true);
            reading.reset(); // 死分支的被拒帧最后放手
            accepted=std::move(redo); expected=redoExpected;
        }
        Require(unfinalized>0,"no unfinalized chained frame reached the recycle slot");
    }
    // 静止镜头的帧里多数实例不在清单上；全部列出就失去意义。
    Require(unlistedTotal>listedTotal,"change lists listed almost every instance");
    std::cout<<"resident_frames="<<path.size()<<" instances="<<count<<" view_transitions="<<transitions<<" identical=1"
        <<" change_listed="<<listedTotal<<" change_unlisted="<<unlistedTotal<<"\n";
}
void VariantActions() {
    std::vector<MdxSequence> names(5);
    names[0].name="Stand Upgrade Second"; names[1].name="Stand Upgrade Firstly";
    names[2].name="Stand Upgrade First - 2"; names[3].name="Stand Upgrade First"; names[4].name="Stand Alternate";
    Require(FindAnimationSequence(names,"Stand","first,UPGRADE")==3u &&
        FindAnimationSequence(names,"Stand","upgrade,second")==0u &&
        FindAnimationSequence(names,"Stand","alternate")==4u &&
        !FindAnimationSequence(names,"Stand","upgrade,third"),"required animation properties must match complete words");
    std::vector<MdxSequence> plain(3);
    plain[0].name="Birth"; plain[1].name="Stand Alternate"; plain[2].name="Stand";
    Require(FindAnimationSequence(plain,"Stand","upgrade,first")==2u,"missing property variants fall back to the plain Stand, not sequence 0");
    Input in;
    const std::string_view bytes(reinterpret_cast<const char*>(in.bytes.data()),in.bytes.size());
    const auto sequences=bytes.find("SEQS")+8;
    for (std::size_t i=0;i<2;++i) {
        const char* name=i==0 ? "Stand Upgrade Second" : "Stand Upgrade First";
        std::fill_n(in.bytes.begin()+static_cast<std::ptrdiff_t>(sequences+i*132),80,std::byte{});
        std::memcpy(in.bytes.data()+sequences+i*132,name,std::strlen(name));
        in.specs[i].sequenceIndex.reset(); in.specs[i].elapsedMs.reset();
        in.specs[i].model.animationProperties=i==0 ? "upgrade,first" : "upgrade,second";
    }
    constexpr std::size_t count=4096; std::vector<AnimationInstanceSpec> many(count);
    for (std::size_t i=0;i<count;++i) { many[i]=in.specs[i%2]; many[i].identity.value=i+1; many[i].hostKey="variant:"+std::to_string(i); }
    AnimationLimits limits; limits.retainUnsupportedStatic=true; limits.maxActivePoseBytes=0;
    limits.maxFrameBytes=count*(sizeof(War3RenderSkinnedModelInstanceV2)+kAnimationPoseLinkBudgetBytes+
        sizeof(AnimationInstanceState)+sizeof(AnimationPickBounds))+128*1024;
    auto shared=Good(ModelAnimationService::Create({7,33,"variant-cache"},many,[&](auto p,auto n){return in.Read(p,n);},limits));
    auto cached=Good(shared->Prepare(nullptr));
    Require(cached->sharedPoseRanges && cached->budgetStaticInstances==count && shared->Scene()->geometry.models.size()==1 &&
        in.reads==1 && cached->states[0].sequenceIndex==1 && cached->states[1].sequenceIndex==0 &&
        cached->poses[0].staticSequenceIndex==1 && cached->poses[1].staticSequenceIndex==0 &&
        cached->poses[0].matrixHash!=cached->poses[1].matrixHash && cached->poses[0].matrixHash==cached->poses[2].matrixHash &&
        cached->pickBounds[0].available && cached->pickBounds[1].available,"budget Stand cache mixed upgrade variants");
    in.specs[0].model.animationProperties="upgrade,third";
    const auto missing=ModelAnimationService::Create({7,33,"missing-variant"},in.specs,[&](auto p,auto n){return in.Read(p,n);});
    Require(!missing.Succeeded() && missing.diagnostics.front().code=="ANIMATION_REQUIRED_SEQUENCE_MISSING","missing variant was silently accepted");
}
void RequestGeometryBudget() {
    // 原创owned静态几何隔离计费边界：无MDX求值器、粒子或材质workspace。
    const auto asset=Good(CreateCheckerBlockerAsset(std::nullopt));
    std::array<AnimationInstanceSpec,2> specs;
    for (std::size_t i=0;i<specs.size();++i) {
        specs[i].identity={i+1,71}; specs[i].hostKey="geometry-budget:"+std::to_string(i);
        specs[i].model.modelPath="original-budget-owned.mdx"; specs[i].model.ownedStaticAsset=asset;
    }
    unsigned reads=0;
    const auto read=[&](std::string_view,std::uint64_t) {
        ++reads; return Result<AnimationResource>::Failure("Test","UNEXPECTED_READ","owned预算夹具不读取MDX。");
    };
    const auto probe=Good(ModelAnimationService::Create({71,1,"geometry-budget"},specs,read));
    const auto frame=Good(probe->Prepare(nullptr));
    Require(!probe->Scene()->dynamicMaterialAlphas && !probe->Scene()->dynamicMaterialStates &&
        frame->geosetIssues.empty() && frame->materialIssues.empty() && frame->collisionMatrices.empty(),
        "owned geometry budget fixture unexpectedly acquired another charged workspace");
    const auto payloadBytes=std::uint64_t(frame->instances.size())*(sizeof(War3RenderSkinnedModelInstanceV2)+
        kAnimationPoseLinkBudgetBytes+sizeof(AnimationPickBounds))+std::uint64_t(frame->states.size())*sizeof(AnimationInstanceState)+
        std::uint64_t(frame->groups.size())*sizeof(War3RenderGroupMatrixV2)+
        std::uint64_t(frame->alphas.size())*(sizeof(float)+sizeof(War3RenderMeshColorV2));
    const auto geometryBytes=std::uint64_t(probe->Scene()->requestGeometryRequired.capacity())*sizeof(std::uint8_t);
    // 本原创夹具只建立一个asset槽；空粒子owner本体也进入共用固定账。
    AnimationLimits exact; exact.maxFrameBytes=payloadBytes+geometryBytes+AnimationParticleMaterialOwnerBytes(1);
    auto narrow=exact; --narrow.maxFrameBytes;
    const auto refused=ModelAnimationService::Create({71,1,"geometry-budget"},specs,read,narrow);
    Require(!refused.Succeeded() && refused.diagnostics.front().code=="ANIMATION_FRAME_BUDGET",
        "Create admitted geometry provenance capacity one byte above the original frame budget");
    const auto accepted=Good(ModelAnimationService::Create({71,1,"geometry-budget"},specs,read,exact));
    Require(Good(accepted->Prepare(nullptr))->instances.size()==2,"exact owned geometry budget was rejected");
    const auto one=std::span(specs).first(1);
    const auto bounded=Good(ModelAnimationService::Create({71,1,"geometry-budget"},one,read,narrow));
    const auto before=Good(bounded->Prepare(nullptr)); const auto original=bounded->Scene();
    AnimationInstanceDelta delta; delta.session={71,2,"geometry-budget"}; delta.additions={specs[1]};
    const auto over=bounded->PrepareInstanceCatalog(delta,read);
    Require(!over.Succeeded() && over.diagnostics.front().code=="ANIMATION_FRAME_BUDGET" &&
        bounded->Scene()==original && Good(bounded->Prepare(before.get()))->states.size()==1,
        "Delta bypassed the shared one-byte budget gate or changed the resident catalog");
    const auto source=Good(ModelAnimationService::Create({71,1,"geometry-budget"},one,read,exact));
    const auto previous=Good(source->Prepare(nullptr)); const auto plan=Good(source->PrepareInstanceCatalog(delta,read));
    const auto result=Good(source->PrepareInstanceDelta(*previous,*plan));
    Require(result.frame->states.size()==2 && result.service->Scene()->requestGeometryRequired.size()==2 &&
        source->Scene()->requestGeometryRequired.size()==1 && !reads,
        "exact Delta/rebase budget changed assets, lost coverage or double charged the shared source table");
    // 显式合成容量输入：size仍为1，capacity超预算，检验旧新共存门读取capacity而非size。
    auto oversized=std::const_pointer_cast<AnimatedModelScene>(source->Scene());
    oversized->requestGeometryRequired.reserve(static_cast<std::size_t>(exact.maxFrameBytes));
    Require(oversized->requestGeometryRequired.capacity()>oversized->requestGeometryRequired.size(),
        "synthetic capacity fixture did not retain spare capacity");
    const auto capacityRefused=source->PrepareInstanceCatalog(delta,read);
    Require(!capacityRefused.Succeeded() && capacityRefused.diagnostics.front().code=="ANIMATION_DELTA_BUDGET",
        "Delta ignored the actual spare capacity of the retained provenance table");
    std::cout<<"geometry_provenance_budget exact="<<exact.maxFrameBytes<<" create_delta_one_byte_under_refused=1 capacity_not_size=1\n";
}
void SkinnedSceneVertexCap() {
    // 蒙皮顶点缓冲整场景一块，必须守住 D3D11 单资源 128 MiB：九个原创合成模型合计低于旧场景上限、高于蒙皮上限，
    // 世界浏览须照常显示前八个，第九个按存放顺序跳过并写明原因；整场景不能失败，也不能把超限缓冲交给后端。
    constexpr std::size_t count = 9, geosets = 7;
    std::vector<std::vector<std::byte>> models(count);
    std::vector<AnimationInstanceSpec> specs(count);
    std::uint64_t firstEight = 0, all = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const auto vertices = static_cast<std::uint32_t>(64000 - i); // 每个模型字节不同，16 MiB 单模型读取预算内
        models[i] = GeosetLimitFixture::BuildMdx(std::vector<GeosetLimitFixture::Geoset>(geosets, {vertices, 64002}));
        (i + 1 < count ? firstEight : all) += std::uint64_t(vertices) * geosets;
        specs[i].identity = {i + 1, 7}; specs[i].hostKey = "skinned-cap:" + std::to_string(i);
        specs[i].model.modelPath = "skinned-cap-" + std::to_string(i) + ".mdx";
        specs[i].model.position = {static_cast<float>(i) * 512, 0, 0};
    }
    all += firstEight;
    Require(firstEight <= kSkinnedSceneMaxVertices && all > kSkinnedSceneMaxVertices && all <= WAR3_RENDER_MODEL_MAX_VERTICES,
        "fixture must fit the old scene cap and exceed only the skinned single-resource cap");
    const auto read = [&](std::string_view path, std::uint64_t) {
        for (std::size_t i = 0; i < count; ++i) if (path == specs[i].model.modelPath) {
            auto digest = std::string(63, 'a'); digest.push_back("0123456789"[i]);
            return Result<AnimationResource>::Success({models[i], "synthetic", digest});
        }
        return Result<AnimationResource>::Failure("Test", "missing", "合成模型没有贴图文件。");
    };
    auto limits = InteractiveAnimationPreviewLimits(); limits.retainUnsupportedStatic = true;
    Require(limits.geometry.maxVertices == WAR3_RENDER_MODEL_MAX_VERTICES, "default world limits changed; fixture no longer proves the cap");
    const auto service = Good(ModelAnimationService::Create({7, 33, "skinned-cap"}, specs, read, limits));
    const auto& geometry = service->Scene()->geometry;
    const auto budgetWarning = std::any_of(geometry.warnings.begin(), geometry.warnings.end(),
        [](const auto& d) { return d.code == "WORLD_MODEL_BUDGET"; });
    Require(geometry.vertices.size() == firstEight && geometry.vertices.size() * sizeof(War3RenderSkinnedModelVertexV2) <= kGpuSingleResourceBytes,
        "skinned vertex buffer exceeded the single-resource cap or dropped models that fit");
    Require(geometry.instances.size() == count - 1 && geometry.budgetSkippedRequests == std::vector<std::uint32_t>{count - 1} && budgetWarning,
        "over-cap model was not skipped by map storage order with a WORLD_MODEL_BUDGET warning");
    // 增量追加沿用同一上限：常驻八个模型后再加第九个，不能越过单资源上限。
    const auto resident = Good(ModelAnimationService::Create({7, 33, "skinned-cap"}, std::span(specs).first(count - 1), read, limits));
    AnimationInstanceDelta delta; delta.session = {7, 34, "skinned-cap"}; delta.additions = {specs.back()};
    const auto appended = resident->PrepareInstanceCatalog(delta, read);
    Require(!appended.Succeeded() && appended.diagnostics.front().code == "ANIMATION_DELTA_ASSET_BUDGET",
        "instance delta bypassed the skinned single-resource cap");
    std::cout << "skinned_scene_cap vertices=" << geometry.vertices.size() << " cap=" << kSkinnedSceneMaxVertices
        << " requested=" << all << " skipped_request=" << geometry.budgetSkippedRequests.front() << " delta_refused=1\n";
}
void Geometry() {
    Input in; BakedModelMesh cliff;
    cliff.vertices={{-10,0,0,0,0,1,0,0},{10,0,0,0,0,1,1,0},{0,10,0,0,0,1,0,1}}; cliff.indices={0,1,2};
    auto service=in.Build(std::span(&cliff,1)); auto scene=service->Scene(); auto frame=Good(service->Prepare(nullptr));
    Require(scene->retainedStaticInstances==1 && scene->animatedInstances==2 && scene->models.size()==2,"cliff disappeared");
    Require(frame->instances.front().firstGroup==0 && frame->groups[0].values[0]==1 && frame->groups[0].values[9]==0,"cliff identity");
    Require(scene->geometry.models.back().meshCount==2,"hidden geoset missing from immutable geometry");
    Require(frame->alphas[frame->instances[1].firstAlpha+1]==0,"geoset to mesh alpha");
    AnimatedSceneDescriptor descriptor; descriptor.Refresh(*scene,*frame);
    ModelScene copy; std::uint64_t size=0;
    Require(CopySkinnedModelInput(descriptor.scene,copy,size),"production plugin input refused service packet");
    auto pick=AnimationPickingScene(*scene,*frame); Require(pick->vertices.empty() && pick->instances.size()==3,"picking copied geometry");
    Require(scene->geometry.vertices.data()==service->Scene()->geometry.vertices.data(),"static storage moved");
    auto changed=in.specs; changed[0].identity.generation=8; changed[1].identity.generation=8;
    auto newSession=Good(ModelAnimationService::Create({8,0,"new-map"},changed,[&](auto p,auto n){return in.Read(p,n);}));
    Require(!newSession->Prepare(frame.get()).Succeeded(),"map epoch reused old pose");
    // 真实服务一次打包2000个实例；跨64实例的批界不能借走上一批输出。
    Input world; std::vector<AnimationInstanceSpec> many(2000);
    for (std::size_t i=0;i<many.size();++i) { many[i]=world.specs[i%2]; many[i].identity={i+1,7}; many[i].hostKey=std::to_string(i+1); }
    auto worldService=Good(ModelAnimationService::Create({7,33,"world-synthetic"},many,[&](auto p,auto n){return world.Read(p,n);}));
    auto packed=Good(worldService->Prepare(nullptr)); auto packedAgain=Good(worldService->Prepare(packed.get()));
    Require(packed->poses.size()==2000 && world.reads==1 && packed->groups.size()==4000,"world batch dropped instances or re-read asset");
    for (std::size_t i=0;i<packed->poses.size();++i) {
        const auto& p=packed->poses[i];
        Require(p.identity.value==i+1 && p.matrixHash==packed->poses[i%2].matrixHash && p.matrixHash==packedAgain->poses[i].matrixHash,"world batch overwritten");
    }
    std::cout<<"world_instances=2000 batches=32 groups=4000 owned_packets=1 source_reads=1\n";
    std::cout<<"baked_cliff=1 animated=2 all_geosets=1 mesh_alpha_mapped=1 plugin_input=accepted map_epoch_reject=1\n";
}
struct MockBackend { unsigned staticUploads=0,updates=0; ModelScene model; SkinPose pose; };
std::int32_t WAR3_RENDER_CALL Submit(War3RendererHandle h,const War3RenderSkinnedModelSceneV2* p) {
    auto& mock=*static_cast<MockBackend*>(h); ModelScene temp; std::uint64_t bytes=0;
    if (!CopySkinnedModelInput(*p,temp,bytes)) return 1;
    mock.pose=*temp.initialSkin; mock.model=std::move(temp); ++mock.staticUploads; ++mock.updates; return 0;
}
std::int32_t WAR3_RENDER_CALL Update(War3RendererHandle h,const War3RenderSkinUpdateV2* p) {
    auto& mock=*static_cast<MockBackend*>(h); SkinPose temp;
    if (!CopySkinUpdate(*p,mock.model,temp)) return 1;
    mock.pose=std::move(temp); ++mock.updates; return 0;
}
std::int32_t WAR3_RENDER_CALL StatusMock(War3RendererHandle,War3RenderSkinStatusV2*) { return 0; }
std::int32_t WAR3_RENDER_CALL CaptureMock(War3RendererHandle,void*,std::uint64_t,War3RenderSkinnedCapturedFrameV2*) { return 1; }
std::uint32_t mockLayerCapabilities=0;
std::int32_t WAR3_RENDER_CALL LayerCapabilitiesMock(War3RendererHandle,std::uint32_t* flags) { *flags=mockLayerCapabilities; return 0; }
// 旧插件按 0.1.29 的规则把 16 当未知位整份拒绝。
std::int32_t WAR3_RENDER_CALL OldSubmit(War3RendererHandle h,const War3RenderSkinnedModelSceneV2* p) {
    for (std::uint32_t i=0;i<p->layerCount;++i) if (p->layers[i].flags & ~15u) return 1;
    return Submit(h,p);
}
void Patch(std::vector<std::byte>& bytes,std::string_view tag,std::size_t offset,std::uint32_t value) {
    const auto at=std::string_view(reinterpret_cast<const char*>(bytes.data()),bytes.size()).find(tag);
    Require(at!=std::string_view::npos && at+offset+4<=bytes.size(),"patch target");
    std::memcpy(bytes.data()+at+offset,&value,4);
}
void Billboards() {
    // 朝镜头的节点：游戏里只有一个镜头方向，画面边上的实例和中间的摆法相同；只给视点、没给朝向时才逐个转向视点。
    Input in; Patch(in.bytes,"BONE",100,0x8);
    for (auto& spec:in.specs) { spec.sequenceIndex=0; spec.elapsedMs=100; }
    in.specs[1].model.position={900,-300,0};
    auto service=in.Build();
    AnimationAdvance advance; advance.worldCamera=AnimationWorldCamera({sizeof(War3RenderCameraV2),0,0,0,1500,-1.2f,0.9f});
    const auto axis=[](const AnimationFrame& frame,std::size_t i) {
        const auto& v=frame.groups[frame.poses[i].firstGroup].values; return std::array<float,3>{v[0],v[1],v[2]};
    };
    const auto apart=[](const std::array<float,3>& a,const std::array<float,3>& b) {
        return std::max({std::abs(a[0]-b[0]),std::abs(a[1]-b[1]),std::abs(a[2]-b[2])});
    };
    const auto facing=advance.worldCamera->facing;
    auto frame=Good(service->Prepare(nullptr,advance));
    Require(apart(axis(*frame,0),facing)<1e-3f && apart(axis(*frame,1),facing)<1e-3f,"billboards were not parallel to the picture");
    // 摆放转了 90 度、放大两倍：换回世界方向仍然朝着镜头。
    AnimationEdit turn; turn.identity=in.specs[1].identity; turn.transform=std::array<float,12>{0,-2,0,900, 2,0,0,-300, 0,0,2,0};
    advance.edits={turn};
    auto turned=Good(service->Prepare(frame.get(),advance));
    const auto local=axis(*turned,1);
    Require(apart({-local[1],local[0],local[2]},facing)<1e-3f,"a turned instance changed the direction of its billboard");
    advance.worldCamera=War3RenderCore::LocalCamera(*advance.worldCamera); advance.edits.clear();
    auto single=Good(service->Prepare(frame.get(),advance));
    Require(apart(axis(*single,0),axis(*single,1))>0.1f,"an eye without a direction no longer turned each billboard");
}
std::vector<std::byte> MaterialModel() {
    auto bytes=AnimationTest::Bytes(); MdxTest::Writer material;
    const auto start=material.Begin(); material.U32(0); material.U32(0); material.Tag("LAYS"); material.U32(2);
    for (unsigned layerIndex=0;layerIndex<2;++layerIndex) {
        const auto layer=material.Begin(); material.U32(2); material.U32(0); material.U32(0);
        material.U32(UINT32_MAX); material.U32(0); material.F32(layerIndex ? 0.6f : 0.2f);
        material.Tag("KMTA"); material.U32(4); material.U32(1); material.U32(UINT32_MAX);
        for (const auto frame:{0u,1000u,2000u,3000u}) {
            material.U32(frame); const bool end=frame==1000 || frame==3000;
            material.F32(layerIndex ? (end ? 1.0f : 0.0f) : (end ? 0.0f : 1.0f));
        }
        material.EndInclusive(layer);
    }
    material.EndInclusive(start);
    const auto at=std::string_view(reinterpret_cast<const char*>(bytes.data()),bytes.size()).find("MTLS");
    Require(at!=std::string_view::npos,"material fixture chunk"); std::uint32_t oldSize=0;
    std::memcpy(&oldSize,bytes.data()+at+4,4);
    bytes.erase(bytes.begin()+at+8,bytes.begin()+at+8+oldSize);
    bytes.insert(bytes.begin()+at+8,material.bytes.begin(),material.bytes.end());
    const auto size=static_cast<std::uint32_t>(material.bytes.size()); std::memcpy(bytes.data()+at+4,&size,4); return bytes;
}
void MaterialLayers() {
    Input input; input.bytes=MaterialModel();
    for (std::size_t i=0;i<input.specs.size();++i) { input.specs[i].sequenceIndex=0; input.specs[i].elapsedMs=i*500; }
    auto service=input.Build(); const auto scene=service->Scene(); auto first=Good(service->Prepare(nullptr));
    Require(scene->dynamicMaterialAlphas && !scene->dynamicColors && first->layerSlices.size()==2 &&
        first->layerSlices[0].count==4 && first->layerSlices[1].count==4,"draw-layer mapping used mesh count or lost mode");
    const auto a=first->layerSlices[0].first,b=first->layerSlices[1].first;
    Require(first->layerAlphas[a]==1.0f && first->layerAlphas[a+1]==0.0f && first->layerAlphas[b]==0.5f &&
        first->layerAlphas[b+1]==0.5f && first->alphas[1]==0.0f && first->poses[0].materialAlphaHash!=first->poses[1].materialAlphaHash,
        "independent layers/clocks mixed, alpha premultiplied static or GEOA overridden");
    const auto parsed=Good(ParseMdx(input.bytes)); const auto reference=Good(SampleMdxLayerAlphas(parsed,{0,0,500,0}));
    Require(reference.size()==2 && std::bit_cast<std::uint32_t>(reference[0])==std::bit_cast<std::uint32_t>(first->layerAlphas[b]) &&
        std::bit_cast<std::uint32_t>(reference[1])==std::bit_cast<std::uint32_t>(first->layerAlphas[b+1]),"reference layer bits differ");
    const ModelSceneRigidPoseRequest posed{0,500,0,{}};
    const auto referenceScene=Good(BuildWorldModelScene(std::span(&input.specs[1].model,1),
        [&](auto) { return Result<std::vector<std::byte>>::Success(input.bytes); },{}, {},posed));
    Require(referenceScene.layers.size()==2 && referenceScene.layers[0].alpha==0.5f && referenceScene.layers[1].alpha==0.5f,
        "static reference baked a different material clock");
    const auto descriptor=first->DescribeMaterial();
    Require(descriptor.base.base.structSize==sizeof(descriptor) && descriptor.base.colorFormat==0 && descriptor.base.colorCount==0 &&
        descriptor.base.colors==nullptr && descriptor.layerAlphas==first->layerAlphas.data() && descriptor.instanceSlices==first->layerSlices.data(),
        "material descriptor borrowed scratch or forced dynamic RGB");
    MockBackend backend; War3RenderPluginApiV2 api{}; api.structSize=sizeof(api);api.apiVersion=WAR3_RENDER_PLUGIN_API_V2;
    api.submitSkinnedModelScene=Submit;api.updateSkinMatrices=Update;api.getSkinStatus=StatusMock;api.captureSkinnedFrameRgba=CaptureMock;
    AnimationRenderer oldRenderer(&api,&backend);const auto unsupported=oldRenderer.Submit(scene,first);
    Require(!unsupported.Succeeded() && unsupported.diagnostics[0].code=="ANIMATION_MATERIAL_ALPHA_BACKEND_UNSUPPORTED" && !backend.staticUploads,
        "old plugin silently displayed static KMTA");
    api.getSkinStatus=[](War3RendererHandle,War3RenderSkinStatusV2* status)->std::int32_t {
        if (status->structSize>=sizeof(War3RenderSkinMaterialCapabilitiesV2))
            reinterpret_cast<War3RenderSkinMaterialCapabilitiesV2*>(status)->layerAlphaFormat=WAR3_RENDER_DYNAMIC_LAYER_ALPHA_V1;
        return 0;
    };
    AnimationRenderer renderer(&api,&backend);Require(renderer.Submit(scene,first).Succeeded(),"material initial descriptor rejected");
    AnimationAdvance change;AnimationEdit edit;edit.identity=input.specs[0].identity;edit.elapsedMs=250;change.edits={edit};
    const auto next=Good(service->Prepare(first.get(),change)),repeat=Good(service->Prepare(next.get()));
    Require(next->layerAlphas[a]==0.75f && next->layerAlphas[a+1]==0.25f && next->layerAlphas[b]==0.5f &&
        first->layerAlphas[a]==1.0f && next->layerAlphas==repeat->layerAlphas && next->poses[0].materialAlphaHash==repeat->poses[0].materialAlphaHash &&
        next->timings.outputMotionHash==repeat->timings.outputMotionHash,"owned material output mutated old frame or nondeterministic");
    Require(renderer.Update(next).Succeeded() && renderer.Update(repeat).Succeeded() && backend.staticUploads==1 &&
        backend.pose.dynamicMaterialAlphas && backend.pose.layerAlphas==repeat->layerAlphas && input.reads==1,
        "material update reuploaded assets or lost owned material channels");
    const auto receipt=AnimationReceiptJson(*scene,*next,{},"material",std::string(64,'a'));
    Require(receipt.find("materialAlphaHashFNV1a")!=std::string::npos && receipt.find("materialAlphaSlice")!=std::string::npos,
        "capture omitted material pose identity");
    AnimationLimits limits;limits.retainUnsupportedStatic=true;limits.maxActivePoseBytes=512;
    std::vector<AnimationInstanceSpec> many(256,input.specs[0]);
    for (std::size_t i=0;i<many.size();++i) {many[i].identity.value=i+1;many[i].hostKey=std::to_string(i);}
    limits.maxFrameBytes=many.size()*(sizeof(War3RenderSkinnedModelInstanceV2)+kAnimationPoseLinkBudgetBytes+sizeof(AnimationInstanceState)+
        sizeof(AnimationPickBounds)+sizeof(War3RenderMaterialLayerSliceV2))+32768;
    const auto shared=Good(ModelAnimationService::Create({7,33,"shared-material"},many,[&](auto p,auto n){return input.Read(p,n);},limits));
    const auto stand=Good(shared->Prepare(nullptr));
    Require(stand->sharedPoseRanges && stand->budgetStaticInstances>0 && stand->layerSlices.size()==many.size(),"shared material fixture did not use Stand pool");
    const auto found=std::find_if(stand->poses.begin(),stand->poses.end(),[](const auto& pose){return pose.staticForBudget;});
    Require(found!=stand->poses.end() && stand->layerAlphas[found->materialAlphas.offset]==0.5f &&
        found->materialAlphaHash!=0 && found->staticElapsedMs==500,"budget reused a static/default layer instead of true Stand sample");
    auto ghost=input.specs[0];ghost.model.previewGhost=true;
    const auto ghostService=Good(ModelAnimationService::Create({7,33,"ghost"},std::span(&ghost,1),[&](auto p,auto n){return input.Read(p,n);}));
    const auto ghostFrame=Good(ghostService->Prepare(nullptr));
    Require(ghostFrame->layerAlphas.front()==0.45f,"ghost alpha scale lost or multiplied the static alpha again");
    Input plain;plain.specs[0].elapsedMs=0;const auto ordinary=plain.Build();const auto before=Good(ordinary->Prepare(nullptr));
    AnimationInstanceDelta delta;delta.session={7,34,"synthetic-source"};auto addition=input.specs[0];addition.identity={3,7};
    addition.hostKey="new-material";addition.model.modelPath="alpha.mdx";addition.elapsedMs=500;delta.additions={addition};
    const auto plan=Good(ordinary->PrepareInstanceCatalog(delta,[&](auto,auto){return Result<AnimationResource>::Success({input.bytes,"synthetic",std::string(64,'b')});}));
    const auto promoted=Good(ordinary->PrepareInstanceDelta(*before,*plan));
    Require(promoted.assetsChanged && promoted.service->Scene()->dynamicMaterialAlphas && promoted.frame->dynamicMaterialAlphas &&
        promoted.frame->layerSlices.size()==3 && promoted.frame->layerAlphas.front()==1.0f && promoted.frame->layerAlphas[1]==0.5f &&
        promoted.frame->states[0].elapsedMs==before->states[0].elapsedMs,"asset suffix did not atomically promote old static material values");
    delta={};delta.session={7,35,"synthetic-source"};delta.removals={addition.identity};
    const auto remove=Good(promoted.service->PrepareInstanceCatalog(delta,[&](auto p,auto n){return plain.Read(p,n);}));
    const auto removed=Good(promoted.service->PrepareInstanceDelta(*promoted.frame,*remove));
    Require(!removed.assetsChanged && removed.frame->dynamicMaterialAlphas && removed.frame->layerSlices.size()==2 &&
        removed.service->Scene()->vertices.data()==promoted.service->Scene()->vertices.data(),"undo removed material mode or reuploaded resident geometry");
    delta={};delta.session={7,36,"synthetic-source"};delta.removals={plain.specs[0].identity,plain.specs[1].identity};
    const auto emptyPlan=Good(removed.service->PrepareInstanceCatalog(delta,[&](auto p,auto n){return plain.Read(p,n);}));
    const auto empty=Good(removed.service->PrepareInstanceDelta(*removed.frame,*emptyPlan));
    const auto emptyDescriptor=empty.frame->DescribeMaterial();
    Require(empty.frame->instances.empty() && empty.frame->dynamicMaterialAlphas && emptyDescriptor.instanceSliceCount==0 &&
        emptyDescriptor.layerAlphaFormat==WAR3_RENDER_DYNAMIC_LAYER_ALPHA_V1,"empty roster discarded negotiated material mode");
    auto invalid=input.bytes;Patch(invalid,"KMTA",20,0x7FC00000u);AnimationLimits tolerant;tolerant.retainUnsupportedStatic=true;
    const auto invalidService=Good(ModelAnimationService::Create({7,33,"invalid-material"},input.specs,
        [&](auto,auto){return Result<AnimationResource>::Success({invalid,"synthetic",std::string(64,'c')});},tolerant));
    const auto hidden=Good(invalidService->Prepare(nullptr));
    Require(hidden->hiddenInstances==2 && hidden->poses[0].materialIssues.count==1 && hidden->poses[0].poseVersion==0 &&
        hidden->poses[0].materialAlphaHash==0 && hidden->materialIssues.front().source.materialIndex==0 &&
        hidden->materialIssues.front().source.layerIndex==0 && hidden->materialIssues.front().source.sourceByteOffset>0,
        "invalid material layer silently retained static or lost exact source");
    std::cout<<"material_alpha_independent_layers=1 owned_clock_identity=1 old_plugin_refused=1 same_static_upload=1 stand_budget=1 append_promote_undo=1\n";
}
void SingularScaleSegment(std::vector<std::byte>& bytes) {
    // 有限合法源数据：首段父缩放为零，子节点去除缩放时才发生局部求值失败。
    Patch(bytes,"KGTR",8,0); Patch(bytes,"KGTR",32,200); Patch(bytes,"KGTR",48,1000);
    Patch(bytes,"KGTR",20,0);
    for (const auto offset:{24u,28u,36u,40u,44u,52u,56u,60u,68u,72u,76u})
        Patch(bytes,"KGTR",offset,0x3F800000u);
    Patch(bytes,"BONE",100,2); Patch(bytes,"KGTR",0,0x4353474Bu);
}
void WorldIsolation() {
    Input in; SingularScaleSegment(in.bytes);
    std::vector<AnimationInstanceSpec> specs(65,in.specs[0]);
    for (std::size_t i=0;i<specs.size();++i) { specs[i].identity={i+1,7}; specs[i].elapsedMs=(i==0 || i==64)?100:500; }
    const auto read=[&](auto p,auto n){return in.Read(p,n);};
    auto strict=Good(ModelAnimationService::Create({7,33,"world"},specs,read));
    Require(!strict->Prepare(nullptr).Succeeded(),"strict sampling became tolerant");
    AnimationLimits limits; limits.retainUnsupportedStatic=true;
    auto service=Good(ModelAnimationService::Create({7,33,"world"},specs,read,limits));
    auto first=Good(service->Prepare(nullptr)); auto repeat=Good(service->Prepare(first.get()));
    Require(first->hiddenInstances==2 && first->animatedInstances==63 && first->retainedStaticInstances==0,"local failures stopped world");
    for (const auto i:{0u,64u}) {
        const auto& p=first->poses[i]; Require(p.hidden && !p.animated && p.poseVersion==0 && p.matrixHash==0 &&
            p.identity.value==i+1 && p.asset.value==1 && p.rejection.code==War3RenderCore::Code::PoseInheritanceSingular,"rejection identity lost");
        Require(std::all_of(first->alphas.begin()+p.firstAlpha,first->alphas.begin()+p.firstAlpha+p.alphaCount,[](float a){return a==0;}),"partial model hidden");
    }
    Require(first->poses[1].matrixHash==repeat->poses[1].matrixHash && first->groups.size()==repeat->groups.size(),"cross-batch pose changed");
    auto pick=AnimationPickingScene(*service->Scene(),*first);
    Require(pick->instances.size()==63 && pick->instanceRequests.front()==1 && pick->instanceRequests.back()==63,"hidden instance picked");
    MockBackend mock; War3RenderPluginApiV2 api{}; api.structSize=sizeof(api); api.apiVersion=WAR3_RENDER_PLUGIN_API_V2;
    api.submitSkinnedModelScene=Submit; api.updateSkinMatrices=Update; api.getSkinStatus=StatusMock; api.captureSkinnedFrameRgba=CaptureMock;
    AnimationRenderer renderer(&api,&mock); Require(renderer.Submit(service->Scene(),first).Succeeded(),"partial frame rejected by ABI");
    AnimationAdvance advance; AnimationEdit edit; edit.identity={1,7}; edit.elapsedMs=500; advance.edits.push_back(edit);
    auto recovered=Good(service->Prepare(first.get(),advance)); Require(renderer.Update(recovered).Succeeded(),"recovery upload failed");
    Require(!recovered->poses[0].hidden && recovered->poses[0].animated && recovered->hiddenInstances==1 && recovered->animatedInstances==64 &&
        recovered->poses[1].matrixHash==first->poses[1].matrixHash && mock.staticUploads==1 && mock.updates==2,"recovery rebuilt or mixed poses");
    const auto json=AnimationReceiptJson(*service->Scene(),*first,{},"isolated",std::string(64,'a'));
    Require(json.find("\"hiddenInstances\":2")!=std::string::npos && json.find("MDX_POSE_INHERITANCE_SINGULAR")!=std::string::npos &&
        json.find("\"animatedInstances\":63")!=std::string::npos,"receipt claimed hidden poses succeeded");
    advance.edits[0].identity.generation=8; Require(!service->Prepare(first.get(),advance).Succeeded(),"stale edit isolated");
    limits.maxFrameBytes=1; Require(!ModelAnimationService::Create({7,33,"world"},specs,read,limits).Succeeded(),"frame budget isolated");
    std::cout<<"world_isolation=65 hidden=2 cross_batch=1 recovery=1 strict_reject=1 static_uploads=1\n";
}
void AssetIsolation() {
    // 此处验证静态保留/局部GEOA/空模型；真实KMTF另由材质夹具覆盖。
    Input in; auto fixed=AnimationTest::WithoutSyntheticConstantKmtf(MdxTest::BuildTestMdx()), bad=fixed, empty=fixed;
    const auto remove=[](std::vector<std::byte>& bytes,std::string_view tag) {
        for (std::size_t at=4;at+8<=bytes.size();) { std::uint32_t size=0; std::memcpy(&size,bytes.data()+at+4,4);
            if (std::memcmp(bytes.data()+at,tag.data(),4)==0) { bytes.erase(bytes.begin()+at,bytes.begin()+at+8+size); return; } at+=8+size; }
    };
    remove(fixed,"SEQS"); Patch(fixed,"GEOA",16,2); Patch(fixed,"GEOA",24,std::bit_cast<std::uint32_t>(0.5f));
    Patch(fixed,"GEOA",28,std::bit_cast<std::uint32_t>(0.25f)); Patch(fixed,"KGAO",20,std::bit_cast<std::uint32_t>(1.0f));
    // 坏 GEOA：轨迹标签改成未知的 KGAX，记录长度不变，解析器标为未解释数据（仅含未用标志位的 GEOA 预览会放行）。
    Patch(bad,"KGAO",0,0x5841474Bu); remove(empty,"GEOS"); remove(empty,"GEOA");
    std::array<AnimationInstanceSpec,4> specs;
    const std::array paths{"same.mdx","static.mdx","bad.mdx","empty.mdx"};
    for (std::size_t i=0;i<specs.size();++i) { specs[i]=in.specs[0]; specs[i].identity={i+1,7}; specs[i].model.modelPath=paths[i]; specs[i].sequenceIndex.reset(); }
    const auto read=[&](std::string_view p,std::uint64_t n) { if (p=="same.mdx") return in.Read(p,n);
        if (p=="static.mdx" || p=="bad.mdx" || p=="empty.mdx") return Result<AnimationResource>::Success(
            {p=="static.mdx"?fixed:p=="bad.mdx"?bad:empty,"synthetic",std::string(64,'b')});
        return Result<AnimationResource>::Failure("Test","RESOURCE_NOT_FOUND","没有合成贴图"); };
    AnimationLimits limits; limits.retainUnsupportedStatic=true;
    auto service=Good(ModelAnimationService::Create({7,33,"assets"},specs,read,limits)); auto frame=Good(service->Prepare(nullptr));
    const auto scene=service->Scene();
    std::cout<<"asset_isolation_actual animated="<<frame->animatedInstances<<" retained_static="<<frame->retainedStaticInstances
        <<" skipped="<<scene->geometry.skippedInstances<<" unavailable="<<scene->unavailableInstances.size()<<'\n';
    for (const auto& unavailable:scene->unavailableInstances)
        std::cout<<"asset_isolation_unavailable id="<<unavailable.identity.value<<" code="<<unavailable.code<<'\n';
    Require(frame->animatedInstances==2 && frame->retainedStaticInstances==1 &&
        scene->geometry.skippedInstances==1 && scene->unavailableInstances.size()==1,"asset isolation counts");
    Require(scene->unavailableInstances[0].identity.value==4 && scene->unavailableInstances[0].code=="ANIMATION_EMPTY_MODEL","asset error lost");
    const auto& partialPose=frame->poses[2];
    Require(partialPose.identity.value==3 && partialPose.animated && !partialPose.hidden && partialPose.partial &&
        partialPose.geosetIssues.count==1 && frame->geosetIssues[partialPose.geosetIssues.offset].geosetIndex==1 &&
        frame->geosetIssues[partialPose.geosetIssues.offset].diagnostic.code==War3RenderCore::Code::GeoaUninterpreted &&
        frame->alphas[partialPose.firstAlpha]==1 && frame->alphas[partialPose.firstAlpha+1]==0,"local GEOA lost its cause or hid the good mesh");
    const auto& pose=frame->poses[1]; Require(!pose.animated && !pose.hidden && pose.asset.value==2,"static identity lost");
    // GEOA 的静态文件字段 +20/+24/+28 是 RGB；只有动态 KGAC 使用 BGR。
    const auto& color=frame->colors[pose.firstAlpha+1]; Require(color.rgb[0]==1.0f && color.rgb[1]==0.5f && color.rgb[2]==0.25f,"static geoset file RGB order lost");
    auto invalidStatic=specs[1]; invalidStatic.sequenceIndex=9999;
    const auto invalid=ModelAnimationService::Create({7,33,"assets"},std::span(&invalidStatic,1),read,limits);
    Require(!invalid.Succeeded() && invalid.diagnostics.front().code=="ANIMATION_SEQUENCE_INVALID","static retention swallowed invalid sequence input");
    Require(!ModelAnimationService::Create({7,33,"assets"},std::span(specs).subspan(2,1),read).Succeeded(),"strict unknown GEOA accepted");
    for (const auto code:{"WORLD_ASSET_SOURCE_CHANGED","WORLD_ANIMATION_RESOURCE_BUDGET"}) for (const bool texture:{false,true}) {
        const auto failed=ModelAnimationService::Create({7,33,"assets"},std::span(specs).first(1),[&](auto path,auto count) {
            if (texture && path=="same.mdx") return in.Read(path,count);
            return Result<AnimationResource>::Failure("Test",code,"不可降级的读取失败"); },limits);
        Require(!failed.Succeeded() && failed.diagnostics.front().code==code,"source/budget swallowed");
    }
    const auto json=AnimationReceiptJson(*scene,*frame,{},"assets",std::string(64,'a'));
    Require(json.find("\"unavailableInstances\":[{\"id\":\"4\"")!=std::string::npos &&
        json.find("\"geosetIndex\":1,\"code\":\"MDX_GEOA_UNINTERPRETED\"")!=std::string::npos,"asset and local GEOA receipt missing");
    // 原创1×1红色BLP1：156字节头+1024字节调色板+1字节索引，不给独立目标引入编码器。
    std::vector<std::byte> blp(1181); std::memcpy(blp.data(),"BLP1",4); blp[158]=std::byte{255};
    for (const auto offset:{4u,12u,16u,92u}) Patch(blp,"BLP1",offset,1);
    Patch(blp,"BLP1",28,1180);
    // 此局部门只验证解码像素/纹理数量预算；来源sampler的独立内存门由专用target覆盖。
    auto textureBudgetModel=in.bytes;
    Patch(textureBudgetModel,"TEXS",8+264,3); Patch(textureBudgetModel,"TEXS",8+268+264,3);
    const auto textureBudgetParsed=Good(ParseMdx(textureBudgetModel));
    Require(textureBudgetParsed.textures.size()==2 &&
        std::all_of(textureBudgetParsed.textures.begin(),textureBudgetParsed.textures.end(),[](const auto& texture) { return texture.flags==3; }),
        "pure decoded budget fixture must explicitly keep source legacy3 samplers");
    const auto textures=[&](std::string_view p,std::uint64_t n) {
        if (p=="same.mdx") {
            auto resource=in.Read(p,n);
            if (resource.Succeeded()) { resource.value->bytes=textureBudgetModel; resource.value->digest=Good(Sha256(textureBudgetModel)); }
            return resource;
        }
        return Result<AnimationResource>::Success({blp,"synthetic-blp","80A9D0025CFBB0DA12A0A026FBC73938B57DBF41D00190F8768201AB4C231D32"});
    };
    Require(Good(ModelAnimationService::Create({7,33,"texture-budget"},std::span(specs).first(1),textures,limits))->Scene()->geometry.textures.size()==2,
        "budget fixture did not decode real BLP textures");
    // 严格模式：贴图预算超出整体拒绝。世界浏览：超出的贴图不上传，警告写明原因，模型照常显示（不能静默变白）。
    const auto hasWarning=[](const auto& geometry,std::string_view code) {
        return std::any_of(geometry.warnings.begin(),geometry.warnings.end(),[&](const auto& d) { return d.code==code; });
    };
    bool textureBudgetCasesAccepted=true;
    for (const bool strict:{true,false}) for (const bool count:{false,true}) {
        auto bounded=limits; bounded.retainUnsupportedStatic=!strict;
        if (count) bounded.geometry.maxTextures=0; else bounded.geometry.maxTotalTextureBytes=1;
        const auto result=ModelAnimationService::Create({7,33,"texture-budget"},std::span(specs).first(1),textures,bounded);
        std::cout<<"texture_budget_case strict="<<strict<<" count="<<count<<" max_textures="<<bounded.geometry.maxTextures
            <<" max_total_texture_bytes="<<bounded.geometry.maxTotalTextureBytes
            <<" succeeded="<<result.Succeeded()<<" value_present="<<result.value.has_value()<<'\n';
        for (const auto& diagnostic:result.diagnostics)
            std::cout<<"texture_budget_diagnostic strict="<<strict<<" count="<<count<<" code="<<diagnostic.code<<" message="<<diagnostic.message<<'\n';
        if (strict) textureBudgetCasesAccepted &= !result.Succeeded() && result.diagnostics.front().code=="WORLD_MODEL_TEXTURE_BUDGET";
        else {
            const auto* budgetScene=result.Succeeded() && result.value ? (*result.value)->Scene().get() : nullptr;
            textureBudgetCasesAccepted &= budgetScene && budgetScene->geometry.textures.empty() && !budgetScene->geometry.instances.empty()
                && hasWarning(budgetScene->geometry,"WORLD_MODEL_TEXTURE_BUDGET");
        }
    }
    Require(textureBudgetCasesAccepted,"texture budget: strict must reject, browsing must keep the model and report the omitted textures");
    // 模型几何预算（只容一个模型）：世界浏览跳过超出的那个模型并写明原因，其余照常；严格模式整体拒绝。
    auto modelBudget=limits; modelBudget.geometry.maxModels=1;
    const auto modelBudgetResult=ModelAnimationService::Create({7,33,"model-budget"},std::span(specs).first(2),read,modelBudget);
    const auto* partialScene=modelBudgetResult.Succeeded() && modelBudgetResult.value ? (*modelBudgetResult.value)->Scene().get() : nullptr;
    Require(partialScene && partialScene->geometry.skippedInstances==1 && partialScene->geometry.instances.size()==1
        && hasWarning(partialScene->geometry,"WORLD_MODEL_BUDGET"),"model budget overflow failed the whole browsing scene");
    Require(partialScene->geometry.budgetSkippedRequests==std::vector<std::uint32_t>{1},
        "budget skip must name the later instance by its request (map storage) order");
    auto strictModelBudget=modelBudget; strictModelBudget.retainUnsupportedStatic=false;
    Require(!ModelAnimationService::Create({7,33,"model-budget"},std::span(specs).first(2),read,strictModelBudget).Succeeded(),
        "strict model budget overflow accepted");
    std::cout<<"world_assets=4 animated=2 retained_static=1 unavailable=1 partial_geoset=1 original_rgb=1 source_budget_fail_closed=1\n";
}
std::vector<std::byte> ParticleBytes(bool pure,bool invalidSibling=false,bool invalidBindings=false) {
    const auto source=AnimationTest::Bytes(); MdxTest::Writer w; w.Tag("MDLX");
    const auto emitterCount=invalidBindings?3u:invalidSibling?2u:1u;
    const auto u32=[&](std::size_t p) { std::uint32_t n=0; std::memcpy(&n,source.data()+p,4); return n; };
    for(std::size_t p=4;p<source.size();) {
        const auto n=u32(p+4); const std::string_view tag(reinterpret_cast<const char*>(source.data()+p),4);
        if(tag=="PIVT") { w.Tag("PIVT"); w.U32(n+12*(emitterCount+(invalidBindings?1u:0u))); w.Raw(source.data()+p+8,n);
            for(std::uint32_t i=0;i<emitterCount+(invalidBindings?1u:0u);++i) { w.F32(3.0f+static_cast<float>(i)); w.F32(2); w.F32(1); } }
        else if(!pure || (tag!="GEOS" && tag!="GEOA")) w.Raw(source.data()+p,n+8);
        p+=n+8;
    }
    w.Tag("PRE2"); const auto chunk=w.Begin();
    for(std::uint32_t emitter=0;emitter<emitterCount;++emitter) {
        const auto object=w.Begin(),node=w.Begin();
        w.Fixed("Hosted emitter",80); w.U32(2+emitter); w.U32(0); w.U32(0x1000); w.EndInclusive(node);
        for(const float v:{0.0f,0.0f,0.0f,0.0f,0.2f,100.0f,0.0f,0.0f}) w.F32(v);
        w.U32(invalidSibling&&emitter?9u:1u); w.U32(1); w.U32(1); w.U32(0); w.F32(0); w.F32(0.5f);
        for(int i=0;i<9;++i) w.F32(1);
        const unsigned char alpha[]{255,255,255}; w.Raw(alpha,3); for(int i=0;i<3;++i) w.F32(1);
        for(int i=0;i<4;++i) { w.U32(0); w.U32(0); w.U32(1); }
        w.U32(invalidBindings&&emitter==1?99u:0u); w.U32(0); w.U32(0); w.U32(0);
        w.Tag("KP2V"); w.U32(3); w.U32(0); w.U32(UINT32_MAX);
        w.U32(0); w.F32(1); w.U32(600); w.F32(0); w.U32(1000); w.F32(0);
        w.EndInclusive(object);
    }
    w.EndChunk(chunk);
    if(invalidBindings) {
        w.Tag("RIBB"); const auto ribbon=w.Begin(),object=w.Begin(),node=w.Begin();
        w.Fixed("Material rejection",80); w.U32(5); w.U32(0); w.U32(0x4000); w.EndInclusive(node);
        for(const float v:{3.0f,2.0f,0.5f,0.2f,0.4f,0.8f,2.0f}) w.F32(v);
        w.U32(0); w.U32(20); w.U32(1); w.U32(1); w.U32(0); w.F32(1);
        w.EndInclusive(object); w.EndChunk(ribbon);
    }
    return std::move(w.bytes);
}
void ParticleService() {
    AnimationRibbonMaterialTest::Run();
    AnimationRibbonRendererTest::Run();
    AnimationParticleVisibilityPreviewTest::Run();
    Input input; const auto mixed=ParticleBytes(false),pure=ParticleBytes(true),partial=ParticleBytes(false,true),bindings=ParticleBytes(false,false,true);
    auto badFilter=mixed,history=mixed,geoset=mixed; Patch(badFilter,"PRE2",140,9); SingularScaleSegment(history);
    // RIBB 记录：tag/大小/对象大小 12 字节 + 节点 96 + 7 个浮点 28 + 贴图槽/发射率/行/列 16，材质 ID 在 +152。
    // 预览近似会按首层画多层/动态/带光照的条带材质，所以隔离用例改成真正不存在的材质索引。
    auto missingRibbonMaterial=bindings; Patch(missingRibbonMaterial,"RIBB",152,99u);
    // 真实地图模型的PRE2分段时间可为1.2：粒子到不了中点，按前半段播放，不能整组跳过。
    auto lateMiddle=mixed; Patch(lateMiddle,"PRE2",160,std::bit_cast<std::uint32_t>(1.2f));
    // 原版暴雪特效常把 PRE2 静态发射率写成负数（实际靠 KP2E 关键帧发射）：不是预算越界，按不发射处理。
    auto negativeRate=mixed; Patch(negativeRate,"PRE2",128,std::bit_cast<std::uint32_t>(-25.0f));
    // GEOA 标志只用 0x2 颜色位；导出器写入的 0x1A 之类在近似预览中按颜色位求值，不隐藏网格。
    auto geoaFlags=mixed; Patch(geoaFlags,"GEOA",16,0x1Au);
    // 部分导出器在骨骼/条带上写未知节点标志（如 0x80000000）：严格拒绝，近似预览在副本上清掉后照常动画。
    auto unknownFlag=mixed;
    {
        const auto at=std::string_view(reinterpret_cast<const char*>(unknownFlag.data()),unknownFlag.size()).find("BONE");
        Require(at!=std::string_view::npos && at+104<=unknownFlag.size(),"bone fixture");
        // BONE 块：+12 节点名、+92 objectId、+100 flags（共享夹具写 "Geometry"、0、0）。
        std::uint32_t objectId=UINT32_MAX,flags=UINT32_MAX;
        std::memcpy(&objectId,unknownFlag.data()+at+92,4); std::memcpy(&flags,unknownFlag.data()+at+100,4);
        Require(!std::memcmp(unknownFlag.data()+at+12,"Geometry",8) && objectId==0 && flags==0,"bone flags offset");
        Patch(unknownFlag,"BONE",100,0x80000000u);
    }
    Patch(geoset,"GEOA",16,2); Patch(geoset,"GEOA",20,std::bit_cast<std::uint32_t>(1.0f));
    Patch(geoset,"GEOA",24,std::bit_cast<std::uint32_t>(0.5f)); Patch(geoset,"GEOA",28,std::bit_cast<std::uint32_t>(0.25f));
    Patch(geoset,"KGAO",20,std::bit_cast<std::uint32_t>(1.0f));
    MdxTest::Writer badGeoset; badGeoset.Tag("GEOA"); const auto geoChunk=badGeoset.Begin(),geoRecord=badGeoset.Begin();
    // 记录尾部带未知字节：真正未解释的 GEOA，严格与近似都隔离。仅含未用标志位的 GEOA 见下方 geoaFlags。
    badGeoset.F32(1); badGeoset.U32(1); for(int c=0;c<3;++c) badGeoset.F32(1); badGeoset.U32(0); badGeoset.U32(0x5A5A5A5Au);
    badGeoset.EndInclusive(geoRecord); badGeoset.EndChunk(geoChunk); geoset.insert(geoset.end(),badGeoset.bytes.begin(),badGeoset.bytes.end());
    std::vector<std::byte> blp(1181); std::memcpy(blp.data(),"BLP1",4); blp[158]=std::byte{255};
    for(const auto offset:{4u,12u,16u,92u}) Patch(blp,"BLP1",offset,1); Patch(blp,"BLP1",28,1180);
    const auto read=[&](std::string_view path,std::uint64_t) { return Result<AnimationResource>::Success(
        {path=="same.mdx"?mixed:path=="pure.mdx"?pure:path=="filter.mdx"?badFilter:path=="middle.mdx"?lateMiddle:path=="history.mdx"?history:path=="partial.mdx"?partial:path=="binding.mdx"?missingRibbonMaterial:path=="ribbon.mdx"?bindings:path=="geoset.mdx"?geoset:path=="rate.mdx"?negativeRate:path=="flags.mdx"?unknownFlag:path=="geoa-flags.mdx"?geoaFlags:blp,
            "original-fixture",std::string(64,'a')}); };
    for(auto& spec:input.specs) { spec.sequenceIndex=0; spec.elapsedMs=0; spec.globalMs=0; }
    AnimationLimits limits; limits.enableParticles=true;
    auto service=Good(ModelAnimationService::Create({7,33,"particles"},input.specs,read,limits));
    AnimationAdvance command; command.worldCamera=War3RenderCore::LocalCamera{{0,-100,100},{0,0,1}};
    auto first=Good(service->Prepare(nullptr,command)); Require(first->particleVertices.empty() && first->particleLinks.size()==2,"particle zero frame");
    AnimationEdit a; a.identity={1,7}; a.elapsedMs=150; a.globalMs=650;
    AnimationEdit b; b.identity={2,7}; b.elapsedMs=200; b.globalMs=700; command.edits={a,b};
    auto frame=Good(service->Prepare(first.get(),command)); auto repeated=Good(service->Prepare(frame.get()));
    Require(frame->particleLinks[0].simulated && frame->particleLinks[1].simulated && !frame->particleVertices.empty(),"particle host omitted instances");
    Require(frame->particleLinks[0].stateHash==repeated->particleLinks[0].stateHash &&
        frame->particleLinks[0].geometryHash==repeated->particleLinks[0].geometryHash,"paused particle state changed");
    Require(frame->timings.outputMotionHash==repeated->timings.outputMotionHash &&
        frame->timings.particleSimulationRequests==2 && frame->timings.particleAnchorRequests>0 &&
        frame->timings.particlesTotalNs>=frame->timings.particleSimulationNs+frame->timings.particleGeometryNs,
        "particle CPU timing omitted real work or treated paused numerical output as animation");
    a.elapsedMs=200; a.globalMs=700; command.edits={a}; auto next=Good(service->Prepare(frame.get(),command));
    Require(next->particleLinks[1].stateHash==frame->particleLinks[1].stateHash &&
        next->particleLinks[1].geometryHash==frame->particleLinks[1].geometryHash,"particle instance coupling");
    a.elapsedMs=150; a.globalMs=650; command.edits={a}; auto rewind=Good(service->Prepare(next.get(),command));
    Require(rewind->particleLinks[0].resetReason=="rewind" && rewind->particleLinks[0].stateHash==frame->particleLinks[0].stateHash,"replay changed particle state");
    a.globalMs=0; command.edits={a}; const auto bad=service->Prepare(frame.get(),command);
    Require(!bad.Succeeded() && bad.diagnostics.front().code=="PARTICLE_GLOBAL_REPLAY_UNSUPPORTED","negative global history manufactured");
    Require(Good(service->Prepare(frame.get()))->particleLinks[0].stateHash==frame->particleLinks[0].stateHash,"failed candidate changed accepted state");
    auto bounded=limits; bounded.retainUnsupportedStatic=true; bounded.particles.maxAnchorSamples=1;
    auto limited=Good(ModelAnimationService::Create({7,33,"budget"},std::span(input.specs).first(1),read,bounded));
    a.elapsedMs=20; a.globalMs=20; command.edits={a}; const auto exhausted=limited->Prepare(nullptr,command);
    Require(!exhausted.Succeeded() && exhausted.diagnostics.front().code=="PARTICLE_REPLAY_BUDGET","replay step budget was swallowed");
    std::cout<<"particle_replay_budget="<<exhausted.diagnostics.front().code<<'\n';
    bounded.particles.maxAnchorSamples=2; limited=Good(ModelAnimationService::Create({7,33,"budget"},input.specs,read,bounded));
    a.elapsedMs=b.elapsedMs=10; a.globalMs=b.globalMs=10; command.edits={a,b}; const auto sharedBudget=Good(limited->Prepare(nullptr,command));
    Require(sharedBudget->particleLinks.size()==2 && sharedBudget->particleLinks[0].simulated &&
        !sharedBudget->particleLinks[1].simulated && !sharedBudget->particleLinks[1].hidden &&
        sharedBudget->particleLinks[1].budgetLimited &&
        sharedBudget->particleLinks[1].rejectionCode=="ANIMATION_PARTICLE_ANCHOR_BUDGET" &&
        sharedBudget->budgetParticleInstances==1 && sharedBudget->hiddenInstances==0 &&
        std::none_of(sharedBudget->poses.begin(),sharedBudget->poses.end(),[](const auto& pose){ return pose.hidden; }),
        "preview particle budget was per instance, lost diagnostic or hid model geometry");
    bounded.retainUnsupportedStatic=false;
    const auto strictBudget=Good(ModelAnimationService::Create({7,33,"strict-budget"},input.specs,read,bounded))->Prepare(nullptr,command);
    Require(!strictBudget.Succeeded() && strictBudget.diagnostics.front().code=="ANIMATION_PARTICLE_ANCHOR_BUDGET",
        "strict shared anchor budget was relaxed");
    std::cout<<"particle_shared_anchor_budget=ANIMATION_PARTICLE_ANCHOR_BUDGET preview_keeps_models=1 strict_reject=1\n";
    auto spec=input.specs[0]; spec.model.modelPath="pure.mdx";
    auto only=Good(ModelAnimationService::Create({7,33,"pure"},std::span(&spec,1),read,limits)); command.edits.clear();
    auto zero=Good(only->Prepare(nullptr,command)); a.elapsedMs=150; a.globalMs=150; command.edits={a};
    auto visible=Good(only->Prepare(zero.get(),command));
    Require(only->Scene()->models.empty() && visible->instances.empty() && only->Scene()->particleInstanceCount==1 &&
        visible->particleLinks[0].particleCount>0,"pure particles require fake mesh");
    const auto& vertices=visible->particleVertices;
    Require(std::abs((vertices[0].position[0]+vertices[2].position[0])*0.5f-3.1f)<0.0001f,"parent chain/pivot transposed or doubled");
    AnimatedSceneDescriptor descriptor; descriptor.Refresh(*only->Scene(),*visible); ModelScene model; std::uint64_t bytes=0;
    Require(CopySkinnedModelInput(descriptor.scene,model,bytes),"empty model prefix refused");
    auto update=visible->Describe(); auto particles=visible->DescribeParticles(&update); ParticleFrameData packet;
    Require(CopyParticleInput(particles,static_cast<std::uint32_t>(only->Scene()->particleTextures.size()),packet),"host particle packet invalid");
    a.elapsedMs=800; a.globalMs=800; command.edits={a}; auto expired=Good(only->Prepare(visible.get(),command));
    Require(expired->particleVertices.empty() && expired->particleDraws.empty() && expired->particleLinks[0].simulated,"pure zero frame stale geometry");
    Require(!ModelAnimationService::Create({7,33,"disabled"},std::span(&spec,1),read).Succeeded(),"disabled particles faked empty success");
    auto filtered=input.specs; filtered[0].model.modelPath="filter.mdx";
    const auto strictFilter=ModelAnimationService::Create({7,33,"filter"},filtered,read,limits);
    Require(!strictFilter.Succeeded() && strictFilter.diagnostics.front().code=="PARTICLE_FILTER_UNSUPPORTED","strict invalid filter accepted");
    auto lateSpecs=input.specs; lateSpecs[0].model.modelPath="middle.mdx";
    auto late=Good(ModelAnimationService::Create({7,33,"middle"},lateSpecs,read,limits));
    AnimationEdit lateEdit; lateEdit.identity=lateSpecs[0].identity; lateEdit.elapsedMs=150; lateEdit.globalMs=650;
    AnimationAdvance lateCommand=command; lateCommand.edits={lateEdit};
    auto lateZero=Good(late->Prepare(nullptr,lateCommand)); auto lateFrame=Good(late->Prepare(lateZero.get(),lateCommand));
    Require(late->Scene()->particleCapabilities[0].available && !late->Scene()->particleCapabilities[0].skippedEmitters &&
        lateFrame->particleLinks[0].simulated && !lateFrame->particleLinks[0].partial,"PRE2 middle above 1 skipped emitter");
    auto tolerant=limits; tolerant.retainUnsupportedStatic=true;
    auto isolated=Good(ModelAnimationService::Create({7,33,"filter"},filtered,read,tolerant)); command.edits.clear();
    auto isolatedFrame=Good(isolated->Prepare(nullptr,command));
    Require(!isolatedFrame->particleLinks[0].hidden && isolatedFrame->particleLinks[0].partial &&
        !isolatedFrame->particleLinks[0].simulated && isolatedFrame->particleLinks[0].rejectionCode=="PARTICLE_FILTER_UNSUPPORTED" &&
        !isolated->Scene()->particleCapabilities[0].available && isolatedFrame->particleLinks[1].simulated &&
        isolatedFrame->animatedInstances==2,"all skipped emitters hid model geometry or lost rejection");
    auto shared=input.specs; for(auto& item:shared) item.model.modelPath="partial.mdx";
    const auto strictMixed=ModelAnimationService::Create({7,33,"partial"},shared,read,limits);
    Require(!strictMixed.Succeeded() && strictMixed.diagnostics.front().code=="PARTICLE_FILTER_UNSUPPORTED","strict mixed emitters accepted");
    auto surviving=Good(ModelAnimationService::Create({7,33,"partial"},shared,read,tolerant));
    const auto& capabilities=surviving->Scene()->particleCapabilities;
    const auto issues=capabilities[0].skippedEmitters;
    Require(capabilities[0].available && issues && issues==capabilities[1].skippedEmitters && issues->size()==1 &&
        issues->front().kind=="PRE2" && issues->front().sourceIndex==1 && issues->front().nodeId==3u &&
        issues->front().code=="PARTICLE_FILTER_UNSUPPORTED","partial emitter source identity or shared issue list lost");
    a.elapsedMs=b.elapsedMs=150; a.globalMs=b.globalMs=650; command.edits={a,b};
    auto valid=Good(surviving->Prepare(nullptr,command)),paused=Good(surviving->Prepare(valid.get()));
    Require(valid->animatedInstances==2 && !valid->instances.empty() && !valid->particleVertices.empty() &&
        valid->particleLinks[0].simulated && valid->particleLinks[0].partial && !valid->particleLinks[0].hidden &&
        valid->particleLinks[0].simulationTimeMs==150 && valid->states[0].globalMs==650 &&
        valid->particleLinks[0].stateHash==paused->particleLinks[0].stateHash,"valid emitter/frame clock was lost after sibling skip");
    auto diagnostics=Good(AnimationDiagnosticQuery::Create(surviving->Scene()));
    const auto source=Good(diagnostics->Source(0,shared[0].identity));
    Require(source.has_value() && !source->contentDigest.empty() &&
        !diagnostics->Source(0,shared[1].identity).Succeeded(),"source query lost identity or actual digest");
    auto binding=Good(diagnostics->Binding(0,shared[0].identity));
    auto pending=Good(diagnostics->Query(binding));
    Require(!pending.hasFrame && pending.partial && pending.source &&
        pending.issues.front().code=="ANIMATION_FRAME_UNAVAILABLE","pending diagnostics fabricated a frame/source");
    Require(!diagnostics->Binding(0,shared[1].identity).Succeeded() &&
        !diagnostics->SetFrame(isolatedFrame).Succeeded(),"wrong instance or scene accepted by diagnostic query");
    Require(diagnostics->SetFrame(valid).Succeeded(),"accepted service frame unavailable for diagnostics");
    binding=Good(diagnostics->Binding(0,shared[0].identity));
    const auto firstPage=Good(diagnostics->Query(binding,0,1)),lastPage=Good(diagnostics->Query(binding,1,1));
    Require(firstPage.hasFrame && firstPage.animated && !firstPage.hidden && firstPage.partial &&
        firstPage.particlesSimulated && firstPage.elapsedMs==150 && firstPage.globalMs==650 &&
        firstPage.total==2 && firstPage.truncated && !lastPage.truncated && lastPage.issues.size()==1 &&
        lastPage.issues[0].stage=="skipped-emitter" && lastPage.issues[0].kind=="PRE2" &&
        lastPage.issues[0].sourceIndex==1u && lastPage.issues[0].nodeId==3u &&
        lastPage.issues[0].code=="PARTICLE_FILTER_UNSUPPORTED","bounded instance diagnostics lost original emitter identity");
    auto wrongPose=binding; ++wrongPose.poseVersion;
    Require(!diagnostics->Query(wrongPose).Succeeded() && !diagnostics->Query(binding,0,65).Succeeded() &&
        !diagnostics->Query(binding,3,1).Succeeded(),"stale pose or unbounded diagnostic page accepted");
    Require(diagnostics->SetFrame(paused).Succeeded() && !diagnostics->Query(binding).Succeeded(),"old frame diagnostic binding survived replacement");
    for(auto& item:shared) item.model.modelPath="binding.mdx";
    const auto strictBindings=ModelAnimationService::Create({7,33,"bindings"},shared,read,limits);
    Require(!strictBindings.Succeeded() && strictBindings.diagnostics.front().code=="PARTICLE_TEXTURE_INVALID","strict binding failure changed");
    auto bindingService=Good(ModelAnimationService::Create({7,33,"bindings"},shared,read,tolerant));
    const auto bindingIssues=bindingService->Scene()->particleCapabilities[0].skippedEmitters;
    auto bindingFrame=Good(bindingService->Prepare(nullptr,command));
    Require(bindingIssues && bindingIssues==bindingService->Scene()->particleCapabilities[1].skippedEmitters && bindingIssues->size()==2 &&
        (*bindingIssues)[0].kind=="PRE2" && (*bindingIssues)[0].sourceIndex==1u && (*bindingIssues)[0].nodeId==3u &&
        (*bindingIssues)[0].code=="PARTICLE_TEXTURE_INVALID" && (*bindingIssues)[1].kind=="RIBB" &&
        (*bindingIssues)[1].sourceIndex==0u && (*bindingIssues)[1].nodeId==5u && (*bindingIssues)[1].code=="PARTICLE_MATERIAL_UNSUPPORTED" &&
        bindingFrame->animatedInstances==2 && bindingFrame->particleLinks[0].simulated && bindingFrame->particleLinks[0].partial &&
        !bindingFrame->particleLinks[0].hidden && !bindingFrame->particleVertices.empty(),"binding skip lost later emitters or model geometry");
    // 同一条带改用真实存在、但严格模式不接受的材质：预览按首层近似绘制并写明，只剩 PRE2 坏贴图被隔离。
    for(auto& item:shared) item.model.modelPath="ribbon.mdx";
    const auto strictRibbon=ModelAnimationService::Create({7,33,"ribbon-material"},shared,read,limits);
    Require(!strictRibbon.Succeeded(),"strict ribbon material approximation accepted");
    auto ribbonService=Good(ModelAnimationService::Create({7,33,"ribbon-material"},shared,read,tolerant));
    const auto ribbonIssues=ribbonService->Scene()->particleCapabilities[0].skippedEmitters;
    const auto& ribbonWarnings=ribbonService->Scene()->geometry.warnings;
    auto ribbonFrame=Good(ribbonService->Prepare(nullptr,command));
    Require(ribbonIssues && ribbonIssues->size()==1 && (*ribbonIssues)[0].kind=="PRE2" &&
        std::any_of(ribbonWarnings.begin(),ribbonWarnings.end(),[](const Diagnostic& d) {
            return d.code=="PARTICLE_RIBBON_MATERIAL_APPROXIMATE"; }) &&
        ribbonFrame->animatedInstances==2 && ribbonFrame->particleLinks[0].simulated && !ribbonFrame->particleLinks[0].hidden,
        "ribbon material approximation still isolated the ribbon or lost its note");
    std::cout<<"ribbon_material=preview_first_layer strict=reject\n";
    // 粒子贴图在所有来源都不存在：严格模式照旧拒绝；预览只停这个实例的粒子，模型和其他实例照常求值。
    const auto missingTexture=[&](std::string_view path,std::uint64_t budget) -> Result<AnimationResource> {
        if(path.ends_with(".mdx")) return read(path,budget);
        return Result<AnimationResource>::Failure("Resources","RESOURCE_NOT_FOUND","所有已注册来源均未找到资源："+std::string(path));
    };
    const auto strictMissing=ModelAnimationService::Create({7,33,"missing-texture"},input.specs,missingTexture,limits);
    Require(!strictMissing.Succeeded() && strictMissing.diagnostics.front().code=="RESOURCE_NOT_FOUND","strict missing particle texture accepted");
    auto missingService=Good(ModelAnimationService::Create({7,33,"missing-texture"},input.specs,missingTexture,tolerant));
    const auto& missingCapabilities=missingService->Scene()->particleCapabilities;
    a.elapsedMs=b.elapsedMs=150; a.globalMs=b.globalMs=650; command.edits={a,b};
    auto missingFrame=Good(missingService->Prepare(nullptr,command));
    Require(!missingCapabilities[0].available && missingCapabilities[0].rejectionCode=="PARTICLE_TEXTURE_MISSING" &&
        !missingCapabilities[1].available && missingCapabilities[1].rejectionCode=="PARTICLE_TEXTURE_MISSING" &&
        !missingFrame->instances.empty() && missingFrame->animatedInstances==2 &&
        !missingFrame->particleLinks[0].simulated && !missingFrame->particleLinks[0].hidden &&
        missingFrame->particleLinks[0].rejectionCode=="PARTICLE_TEXTURE_MISSING","missing particle texture failed whole scene or lost reason");
    std::cout<<"particle_texture_missing=PARTICLE_TEXTURE_MISSING preview_keeps_models=1 strict_reject=1\n";
    // 重制版前缀等不安全路径游戏同样打不开：近似预览按缺失只停粒子；严格模式照旧拒绝。
    const auto unsafeTexture=[&](std::string_view path,std::uint64_t budget) -> Result<AnimationResource> {
        if(path.ends_with(".mdx")) return read(path,budget);
        return Result<AnimationResource>::Failure("Resources","RESOURCE_PATH_UNSAFE","资源路径不是安全的相对虚拟路径");
    };
    const auto strictUnsafe=ModelAnimationService::Create({7,33,"unsafe-texture"},input.specs,unsafeTexture,limits);
    Require(!strictUnsafe.Succeeded() && strictUnsafe.diagnostics.front().code=="RESOURCE_PATH_UNSAFE","strict unsafe particle texture accepted");
    auto unsafeService=Good(ModelAnimationService::Create({7,33,"unsafe-texture"},input.specs,unsafeTexture,tolerant));
    auto unsafeFrame=Good(unsafeService->Prepare(nullptr,command));
    Require(unsafeService->Scene()->particleCapabilities[0].rejectionCode=="PARTICLE_TEXTURE_MISSING" &&
        unsafeFrame->animatedInstances==2 && !unsafeFrame->particleLinks[0].hidden &&
        unsafeFrame->particleLinks[0].rejectionCode=="PARTICLE_TEXTURE_MISSING","unsafe texture path failed whole preview");
    // 贴图读到但解不开：近似预览同样只停粒子，原因单列，不冒充缺失。
    const std::vector<std::byte> junk(256,std::byte{0x5A});
    const auto junkTexture=[&](std::string_view path,std::uint64_t budget) -> Result<AnimationResource> {
        if(path.ends_with(".mdx")) return read(path,budget);
        return Result<AnimationResource>::Success({junk,"original-fixture",std::string(64,'b')});
    };
    Require(!ModelAnimationService::Create({7,33,"junk-texture"},input.specs,junkTexture,limits).Succeeded(),
        "strict undecodable particle texture accepted");
    auto junkService=Good(ModelAnimationService::Create({7,33,"junk-texture"},input.specs,junkTexture,tolerant));
    auto junkFrame=Good(junkService->Prepare(nullptr,command));
    Require(junkService->Scene()->particleCapabilities[0].rejectionCode=="PARTICLE_TEXTURE_UNDECODABLE" &&
        junkFrame->animatedInstances==2 && !junkFrame->particleLinks[0].hidden &&
        junkFrame->particleLinks[0].rejectionCode=="PARTICLE_TEXTURE_UNDECODABLE","undecodable particle texture failed whole preview or lost reason");
    std::cout<<"particle_texture_unsafe=PARTICLE_TEXTURE_MISSING particle_texture_undecodable=PARTICLE_TEXTURE_UNDECODABLE\n";
    for(auto& item:shared) item.model.modelPath="rate.mdx";
    auto rateService=Good(ModelAnimationService::Create({7,33,"negative-rate"},shared,read,limits));
    auto rateFrame=Good(rateService->Prepare(nullptr,command));
    Require(rateFrame->animatedInstances==2 && rateFrame->particleLinks[0].simulated && !rateFrame->particleLinks[0].hidden &&
        rateFrame->particleLinks[0].particleCount==0 && rateFrame->particleLinks[1].particleCount==0,
        "negative static PRE2 rate rejected or emitted particles");
    for(auto& item:shared) item.model.modelPath="flags.mdx";
    const auto strictFlags=ModelAnimationService::Create({7,33,"node-flags"},shared,read,limits);
    Require(!strictFlags.Succeeded() && strictFlags.diagnostics.front().code=="MDX_POSE_NODE_FLAGS_UNSUPPORTED","strict unknown node flag accepted");
    auto flagService=Good(ModelAnimationService::Create({7,33,"node-flags"},shared,read,tolerant));
    auto flagFrame=Good(flagService->Prepare(nullptr,command));
    const auto& flagWarnings=flagService->Scene()->geometry.warnings;
    const auto masked=std::count_if(flagWarnings.begin(),flagWarnings.end(),[](const Diagnostic& d) {
        return d.code=="ANIMATION_NODE_FLAGS_MASKED" && d.message.find("0x80000000")!=std::string::npos; });
    Require(masked==1 && flagFrame->animatedInstances==2 && flagFrame->particleLinks[0].simulated &&
        !flagFrame->particleVertices.empty(),"unknown node flag preview did not animate or lost its note");
    std::cout<<"negative_pre2_rate=no_emission unknown_node_flags=strict_reject preview_masked=1\n";
    for(auto& item:shared) item.model.modelPath="geoa-flags.mdx";
    const auto strictGeoaFlags=ModelAnimationService::Create({7,33,"geoa-flags"},shared,read,limits);
    Require(!strictGeoaFlags.Succeeded() && strictGeoaFlags.diagnostics.front().code=="MDX_GEOA_UNINTERPRETED","strict unknown GEOA flags accepted");
    auto geoaService=Good(ModelAnimationService::Create({7,33,"geoa-flags"},shared,read,tolerant));
    auto geoaFrame=Good(geoaService->Prepare(nullptr,command));
    const auto& geoaWarnings=geoaService->Scene()->geometry.warnings;
    Require(std::count_if(geoaWarnings.begin(),geoaWarnings.end(),[](const Diagnostic& d) {
            return d.code=="ANIMATION_GEOA_FLAGS_MASKED" && d.message.find("0x18")!=std::string::npos; })==1 &&
        geoaFrame->animatedInstances==2 && geoaFrame->geosetIssues.empty() &&
        std::any_of(geoaFrame->alphas.begin(),geoaFrame->alphas.end(),[](float alpha) { return alpha>0; }),
        "unused GEOA flag bits hid the mesh in preview or lost the note");
    std::cout<<"geoa_unused_flags=strict_reject preview_masked=1\n";
    {
        // 预览卡二次取景只看该帧可见网格：不会比全部网格更远、朝向不变；全部隐藏时原样沿用。
        const auto fallback=FitAnimationSceneCamera(*service->Scene());
        const auto fitted=FitVisibleMeshCamera(*service->Scene(),*first,fallback);
        auto hidden=*first; std::fill(hidden.alphas.begin(),hidden.alphas.end(),0.0f);
        const auto unchanged=FitVisibleMeshCamera(*service->Scene(),hidden,fallback);
        Require(std::isfinite(fitted.distance) && fitted.distance<=fallback.distance+1e-3f &&
            fitted.yawRadians==fallback.yawRadians && fitted.pitchRadians==fallback.pitchRadians &&
            unchanged.distance==fallback.distance && unchanged.targetX==fallback.targetX &&
            unchanged.targetZ==fallback.targetZ,"visible-mesh preview framing");
        std::cout<<"visible_mesh_framing=1 hidden_meshes_keep_fallback=1\n";
    }
    for(auto& item:shared) item.model.modelPath="geoset.mdx";
    const auto strictGeoset=ModelAnimationService::Create({7,33,"geosets"},shared,read,limits);
    Require(!strictGeoset.Succeeded() && strictGeoset.diagnostics.front().code=="MDX_GEOA_UNINTERPRETED","strict GEOA gate changed");
    auto geosetService=Good(ModelAnimationService::Create({7,33,"geosets"},shared,read,tolerant));
    const auto geoScene=geosetService->Scene(); auto geoFirst=Good(geosetService->Prepare(nullptr,command));
    a.elapsedMs=250; b.elapsedMs=400; a.globalMs=750; b.globalMs=900; command.edits={a,b};
    auto geoNext=Good(geosetService->Prepare(geoFirst.get(),command)),geoRepeat=Good(geosetService->Prepare(geoNext.get()));
    Require(geoFirst->geosetIssues.size()==2 && geoNext->animatedInstances==2 && !geoNext->particleVertices.empty() &&
        geoNext->poses[0].matrixHash!=geoFirst->poses[0].matrixHash && geoNext->poses[0].matrixHash!=geoNext->poses[1].matrixHash &&
        geoNext->poses[0].matrixHash==geoRepeat->poses[0].matrixHash,"GEOA isolation froze or coupled real bones/particles");
    for(std::size_t i=0;i<geoNext->poses.size();++i) {
        const auto& pose=geoNext->poses[i]; const auto& issue=geoNext->geosetIssues[pose.geosetIssues.offset];
        Require(pose.identity==shared[i].identity && pose.asset.value==1 && pose.asset.generation==7 && pose.evaluationEpoch &&
            pose.poseVersion && pose.partial && !pose.hidden && !pose.noVisibleGeometry && pose.geosetIssues.count==1 &&
            issue.geosetIndex==0 && issue.diagnostic.code==War3RenderCore::Code::GeoaUninterpreted &&
            geoNext->particleLinks[i].simulated && !geoNext->particleLinks[i].hidden,"GEOA source or valid anchor lost");
        const auto& geosetModel=geoScene->geometry.models[geoNext->instances[i].instance.model];
        for(std::uint32_t mesh=0;mesh<geosetModel.meshCount;++mesh) {
            const bool badMesh=geoScene->geometry.meshGeosets[geosetModel.firstMesh+mesh]==0;
            const auto at=pose.firstAlpha+mesh; const auto& rgb=geoNext->colors[at].rgb;
            Require(geoNext->alphas[at]==(badMesh?0.0f:1.0f) && rgb[0]==(badMesh?0.0f:1.0f) &&
                rgb[1]==(badMesh?0.0f:0.5f) && rgb[2]==(badMesh?0.0f:0.25f),"bad GEOA mesh or good original static RGB not mapped");
        }
    }
    auto geoQuery=Good(AnimationDiagnosticQuery::Create(geoScene)); Require(geoQuery->SetFrame(geoNext).Succeeded(),"GEOA query frame");
    const auto geoPage=Good(geoQuery->Query(Good(geoQuery->Binding(0,shared[0].identity)),0,1));
    Require(geoPage.partial && geoPage.total==1 && geoPage.issues[0].geosetIndex==0u && !geoPage.issues[0].sourceIndex &&
        !geoPage.issues[0].nodeId && geoPage.issues[0].code=="MDX_GEOA_UNINTERPRETED","GEOA index became node/emitter identity");
    MockBackend geoMock; War3RenderPluginApiV2 geoApi{}; geoApi.structSize=sizeof(geoApi); geoApi.apiVersion=WAR3_RENDER_PLUGIN_API_V2;
    geoApi.submitSkinnedModelScene=Submit; geoApi.updateSkinMatrices=Update; geoApi.captureSkinnedFrameRgba=CaptureMock;
    geoApi.getSkinStatus=[](War3RendererHandle,War3RenderSkinStatusV2* status)->std::int32_t {
        const auto capacity=status->structSize; *status={}; status->structSize=sizeof(*status);
        if(capacity>=sizeof(War3RenderSkinColorCapabilitiesV2))
            reinterpret_cast<War3RenderSkinColorCapabilitiesV2*>(status)->colorFormat=WAR3_RENDER_STATIC_MESH_RGB_V1;
        if(capacity>=sizeof(War3RenderSkinMaterialCapabilitiesV2))
            reinterpret_cast<War3RenderSkinMaterialCapabilitiesV2*>(status)->layerAlphaFormat=WAR3_RENDER_DYNAMIC_LAYER_ALPHA_V1;
        if(capacity>=sizeof(War3RenderSkinMaterialStateCapabilitiesV2))
            reinterpret_cast<War3RenderSkinMaterialStateCapabilitiesV2*>(status)->materialStateFormat=WAR3_RENDER_DYNAMIC_MATERIAL_STATE_V1;
        return 0; };
    geoApi.submitParticleModelScene=[](War3RendererHandle h,const War3RenderParticleSceneV2* packet)->std::int32_t { return Submit(h,packet->models); };
    geoApi.updateParticleModelFrame=[](War3RendererHandle h,const War3RenderParticleUpdateV2* packet)->std::int32_t { return Update(h,packet->modelPose); };
    geoApi.captureParticleFrameRgba=[](War3RendererHandle,void*,std::uint64_t,War3RenderParticleCapturedFrameV2*)->std::int32_t { return 1; };
    AnimationRenderer geoRenderer(&geoApi,&geoMock);
    std::cout<<"geoa_material_mode scene_states="<<geoScene->dynamicMaterialStates<<" scene_alphas="<<geoScene->dynamicMaterialAlphas
        <<" frame_states="<<geoFirst->dynamicMaterialStates<<" frame_alphas="<<geoFirst->dynamicMaterialAlphas<<'\n';
    const auto reportGeoStatus=[&](const char* label,const Status& status) {
        std::cout<<"geoa_backend_step step="<<label<<" attempted=1 succeeded="<<status.Succeeded()
            <<" static_uploads="<<geoMock.staticUploads<<" updates="<<geoMock.updates<<'\n';
        for (const auto& diagnostic:status.diagnostics)
            std::cout<<"geoa_backend_diagnostic step="<<label<<" code="<<diagnostic.code<<" message="<<diagnostic.message<<'\n';
    };
    const auto checkGeoCopiedMaterials=[&](const AnimationFrame& expectedFrame) {
        Require(geoMock.pose.dynamicMaterialStates && !geoMock.pose.materialStates.empty() &&
            geoMock.pose.materialStates.size()==expectedFrame.materialStates.size(),
            "GEOA backend declared material states without copying a real payload");
        bool copiedSourceClamp=false;
        for (std::size_t instance=0;instance<expectedFrame.instances.size();++instance) {
            const auto modelIndex=expectedFrame.instances[instance].instance.model;
            const auto& source=*geoScene->pickModels[modelIndex].source;
            const auto& geometry=geoScene->geometry;
            const auto model=geometry.models[modelIndex];
            for (std::uint32_t meshOffset=0;meshOffset<model.meshCount;++meshOffset) {
                const auto meshIndex=model.firstMesh+meshOffset;
                const auto& mesh=geometry.meshes[meshIndex];
                const auto& material=source.materials[source.geosets[geometry.meshGeosets[meshIndex]].materialId];
                for (std::uint32_t layer=0;layer<mesh.layerCount;++layer) {
                    const auto at=expectedFrame.poses[instance].materialStates.offset+mesh.firstLayer-geoScene->modelLayerRanges[modelIndex].offset+layer;
                    const auto& actual=geoMock.pose.materialStates.at(at);
                    const auto& expectedState=expectedFrame.materialStates.at(at);
                    const auto sourceFlags=source.textures[material.layers[layer].textureId].flags;
                    Require(actual.samplerFlags==sourceFlags && actual.textureIndex==expectedState.textureIndex &&
                        actual.textureIndex!=WAR3_RENDER_MODEL_NO_TEXTURE,
                        "GEOA shared Copy validators lost the actual resident layer source sampler");
                    copiedSourceClamp |= sourceFlags==0;
                }
            }
        }
        Require(copiedSourceClamp,"GEOA source clamp layer was removed instead of transported");
    };
    const auto geoSubmitted=geoRenderer.Submit(geoScene,geoFirst); reportGeoStatus("submit",geoSubmitted);
    bool geoNextAccepted=false,geoRepeatAccepted=false;
    if (geoSubmitted.Succeeded()) {
        checkGeoCopiedMaterials(*geoFirst);
        const auto updated=geoRenderer.Update(geoNext); reportGeoStatus("next",updated); geoNextAccepted=updated.Succeeded();
        if (geoNextAccepted) {
            checkGeoCopiedMaterials(*geoNext);
            const auto geoRepeatedStatus=geoRenderer.Update(geoRepeat); reportGeoStatus("repeat",geoRepeatedStatus); geoRepeatAccepted=geoRepeatedStatus.Succeeded();
            if (geoRepeatAccepted) checkGeoCopiedMaterials(*geoRepeat);
        } else std::cout<<"geoa_backend_step step=repeat attempted=0\n";
    } else std::cout<<"geoa_backend_step step=next attempted=0\ngeoa_backend_step step=repeat attempted=0\n";
    Require(geoSubmitted.Succeeded() && geoNextAccepted && geoRepeatAccepted && geoMock.staticUploads==1 && geoMock.updates==3,
        "GEOA partial rebuilt static assets");
    auto allGeosets=geoset; Patch(allGeosets,"KGAO",0,0x5841474Bu); // 首个 GEOA 改成未知轨迹标签 KGAX
    auto allService=Good(ModelAnimationService::Create({7,33,"all-geosets"},shared,[&](auto path,auto count) {
        return path=="geoset.mdx"?Result<AnimationResource>::Success({allGeosets,"original-fixture",std::string(64,'a')}):read(path,count); },tolerant));
    auto allFrame=Good(allService->Prepare(nullptr,command));
    Require(allFrame->poses[0].partial && allFrame->poses[0].noVisibleGeometry && !allFrame->poses[0].hidden &&
        allFrame->particleLinks[0].simulated && AnimationPickingScene(*allService->Scene(),*allFrame)->instances.size()==2,"all GEOA failure hid valid particles");
    a.elapsedMs=b.elapsedMs=800; a.globalMs=b.globalMs=1300; command.edits={a,b}; allFrame=Good(allService->Prepare(allFrame.get(),command));
    Require(allFrame->particleDraws.empty() && AnimationPickingScene(*allService->Scene(),*allFrame)->instances.empty(),"invisible geometry and absent particles stayed pickable");
    command.edits.clear();
    spec=input.specs[0]; spec.model.modelPath="history.mdx"; spec.elapsedMs=500; spec.globalMs=500;
    auto strictHistory=Good(ModelAnimationService::Create({7,33,"history"},std::span(&spec,1),read,limits));
    Require(!strictHistory->Prepare(nullptr,command).Succeeded(),"invalid historical anchor accepted");
    auto local=Good(ModelAnimationService::Create({7,33,"history"},std::span(&spec,1),read,tolerant));
    auto hidden=Good(local->Prepare(nullptr,command));
    Require(hidden->particleLinks[0].hidden && hidden->poses[0].hidden && hidden->poses[0].poseVersion==0 &&
        hidden->poses[0].rejectionCode=="MDX_POSE_INHERITANCE_SINGULAR" && AnimationPickingScene(*local->Scene(),*hidden)->instances.empty(),
        "particle historical failure remained visible/pickable or lost diagnostic");
    a.sequenceIndex=1; a.elapsedMs=20; a.globalMs=20; command.edits={a}; auto recovered=Good(local->Prepare(hidden.get(),command));
    Require(!recovered->poses[0].hidden && recovered->poses[0].poseVersion && recovered->particleLinks[0].simulated &&
        recovered->particleLinks[0].resetReason=="recover","particle hidden checkpoint poisoned recovery");
    std::cout<<"particle_service=two_instances explicit_clocks replay_cancel_anchor_budget=passed pure_zero_nonzero_zero=passed\n";
}
// “不投影”位按插件能力提交：没有能力接口或没报能力时提交去掉 16 的层并给警告；报了能力原样提交、不警告。
void ShadowCastSubmission() {
    const auto cube=Good(CreateCheckerCubeAsset(128,{0,1,0.0471f},1));
    Require((cube->Meshes()[0].flags & WAR3_RENDER_MODEL_NO_SHADOW_CAST)!=0,"helper cube lost the no-shadow-cast flag");
    AnimationInstanceSpec spec; spec.identity={1,5}; spec.hostKey="editor-helper"; spec.model.modelPath="editor-helper";
    spec.model.ownedStaticAsset=cube;
    const AnimationResourceReader noRead=[](std::string_view,std::uint64_t) {
        return Result<AnimationResource>::Failure("Test","UNEXPECTED_READ","owned helper reads nothing");
    };
    auto service=Good(ModelAnimationService::Create({5,0,"shadow-cast-fixture"},std::span(&spec,1),noRead));
    const auto frame=Good(service->Prepare(nullptr));
    const auto warned=[](const Status& status) {
        return std::any_of(status.diagnostics.begin(),status.diagnostics.end(),
            [](const auto& d) { return d.code=="MODEL_NO_SHADOW_CAST_UNSUPPORTED"; });
    };
    const auto submitted=[](const MockBackend& mock) {
        std::uint32_t all=0; for (const auto& layer:mock.model.layers) all|=layer.flags; return all;
    };
    for (const int mode:{0,1,2}) { // 0 没有能力接口；1 有接口但没报这一位；2 报了
        MockBackend mock;
        War3RenderPluginApiV2 api{}; api.structSize=sizeof(api); api.apiVersion=WAR3_RENDER_PLUGIN_API_V2;
        api.submitSkinnedModelScene=mode==2 ? Submit : OldSubmit; api.updateSkinMatrices=Update;
        api.getSkinStatus=StatusMock; api.captureSkinnedFrameRgba=CaptureMock;
        if (mode) api.getModelLayerCapabilities=LayerCapabilitiesMock;
        mockLayerCapabilities=mode==2 ? WAR3_RENDER_MODEL_LAYER_CAP_NO_SHADOW_CAST|WAR3_RENDER_MODEL_LAYER_CAP_SKY
            : WAR3_RENDER_MODEL_LAYER_CAP_GROUND_DECAL_PREVIEW|WAR3_RENDER_MODEL_LAYER_CAP_SKY;
        AnimationRenderer renderer(&api,&mock);
        const auto status=renderer.Submit(service->Scene(),frame);
        Require(status.Succeeded() && mock.staticUploads==1,"helper scene was not submitted");
        const auto flags=submitted(mock);
        Require((flags & WAR3_RENDER_MODEL_UNSHADED)!=0,"helper layer lost the unshaded flag");
        if (mode==2) Require((flags & WAR3_RENDER_MODEL_NO_SHADOW_CAST)!=0 && !warned(status),"supported plugin did not get the no-shadow-cast flag");
        else Require(!(flags & WAR3_RENDER_MODEL_NO_SHADOW_CAST) && warned(status),"old plugin got the no-shadow-cast flag or no warning");
    }
    // 同一渲染器第二次去位只去位、不再警告。
    {
        War3RenderModelLayerV2 layer{0,0,WAR3_RENDER_MODEL_UNSHADED|WAR3_RENDER_MODEL_NO_SHADOW_CAST,1.0f};
        bool givenOnce=false; ModelShadowCastLayers first,second,supported;
        const auto* a=first.Prepare(&layer,1,false,givenOnce);
        Require(a!=&layer && !(a->flags & WAR3_RENDER_MODEL_NO_SHADOW_CAST) && (a->flags & WAR3_RENDER_MODEL_UNSHADED)
            && givenOnce && !first.Warning().diagnostics.empty(),"first strip did not warn");
        const auto* b=second.Prepare(&layer,1,false,givenOnce);
        Require(b!=&layer && !(b->flags & WAR3_RENDER_MODEL_NO_SHADOW_CAST) && second.Warning().diagnostics.empty(),
            "second strip warned again");
        bool untouched=false;
        Require(supported.Prepare(&layer,1,true,untouched)==&layer && !untouched && supported.Warning().diagnostics.empty(),
            "supported plugin got a copy or a warning");
    }
    std::cout<<"no_shadow_cast: old_interface=stripped+warning missing_capability=stripped+warning supported=kept warn_once=yes\n";
}
void Submission() {
    Input in; auto service=in.Build(); auto frame=Good(service->Prepare(nullptr)); MockBackend mock;
    War3RenderPluginApiV2 api{}; api.structSize=sizeof(api); api.apiVersion=WAR3_RENDER_PLUGIN_API_V2; api.submitSkinnedModelScene=Submit; api.updateSkinMatrices=Update;
    api.getSkinStatus=StatusMock; api.captureSkinnedFrameRgba=CaptureMock;
    AnimationRenderer renderer(&api,&mock); Require(renderer.Submit(service->Scene(),frame).Succeeded(),"submit bridge");
    for (unsigned i=0;i<30;++i) {
        auto next=Good(service->Prepare(frame.get())); Require(renderer.Update(next).Succeeded(),"update bridge"); frame=next;
    }
    Require(mock.staticUploads==1 && mock.updates==31 && in.reads==1,"static asset re-uploaded");
    Require(!renderer.Update(frame).Succeeded(),"stale version accepted");
    std::array<std::byte,4> pixels{}; Require(!renderer.Capture(pixels,0).Succeeded(),"fake GPU success");
    const auto planText=std::string("\xef\xbb\xbf")+
        "instance\t1\tsame.mdx\tStand\t100\t0\t0\t0\t0\t1\t1\t1\t0\n"
        "instance\t2\tsame.mdx\tWalk\t400\t200\t0\t0\t0\t1\t1\t1\t0\n"
        "capture\tfirst\ntime\t2\t433\ncapture\tstep\ncapture\trepeat\n";
    const auto plan=Good(ParseAnimationCapturePlan(planText));
    Require(plan.instances.size()==2 && plan.captures.size()==3 && plan.captures[1].edits.size()==1 && plan.captures[2].edits.empty(),"capture plan commands mixed");
    Require(!ParseAnimationCapturePlan(planText+"capture\t../escape\n").Succeeded(),"unsafe capture label");
    Require(!ParseAnimationCapturePlan(planText+"time\t999\t1\ncapture\tbad\n").Succeeded(),"unknown identity");
    Require(!ParseAnimationCapturePlan(planText+"time\t2\t500\n").Succeeded(),"unconsumed edit");
    Require(!ParseAnimationCapturePlan(planText+"capture\tfirst\n").Succeeded(),"duplicate output");
    const auto particlePlan=Good(ParseAnimationCapturePlan("particles\ttrue\n"+planText.substr(3)+"time\t1\t20\t40\ncapture\tclocks\n"));
    Require(particlePlan.particles && particlePlan.captures.back().edits[0].elapsedMs==20 && particlePlan.captures.back().edits[0].globalMs==40,"particle plan changed explicit clocks");
    Require(!Good(ParseAnimationCapturePlan("particles\tfalse\n"+planText.substr(3))).particles &&
        !ParseAnimationCapturePlan("particles\ttrue\nparticles\tfalse\n"+planText.substr(3)).Succeeded() &&
        !ParseAnimationCapturePlan(planText+"particles\ttrue\n").Succeeded(),"particle plan duplicate/late policy");
    std::cout<<"capture_plan=3 unsafe_label_unknown_id_duplicate_dangling_edit=rejected\n";
    std::cout<<"CPU_mock_static_submits="<<mock.staticUploads<<" matrix_submits="<<mock.updates<<" no_fake_capture=1 GPU_unverified=1\n";
}
}
int main(int argc,char** argv) try {
    const std::string which=argc==2?argv[1]:"";
    if(which=="instances") { Instances(); Billboards(); WorldIsolation(); ParticleService(); LargeScene(); ParallelPoses(); ParallelPoses(2600); ParallelPoses(2600,true); WorkerSharing(false); WorkerSharing(true); ResidentFrames(); VariantActions(); ViewAdmission(); MaterialLayers(); AnimationMaterialTextureTest::Run(); } else if(which=="geometry") { Geometry(); AssetIsolation(); RequestGeometryBudget(); ModelPreviewReplacementTest::Run(); }
    else if(which=="submission") { Submission(); ShadowCastSubmission(); }
    else if(which=="skinned-cap") SkinnedSceneVertexCap();
    else if(which=="particle-continuity") AnimationParticleContinuityTest::Run();
    else if(which=="instance-delta") AnimationInstanceDeltaTest::Run();
    else return 2;
    std::cout<<"PASS "<<which<<'\n'; return 0;
} catch(const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
