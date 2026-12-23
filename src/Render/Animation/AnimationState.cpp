#include "AnimationInternal.h"
#include "AnimationVisibility.h"
#include "AnimationWorkers.h"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <functional>
#include <limits>
#include <set>
#include <stdexcept>

namespace War3Map::Render {
namespace {
using Code = War3RenderCore::Code;
// 只放模型内容/当前采样的错误。来源、身份、容量、版本、宿主相机及请求错误不能降级。
constexpr Code kLocalDataErrors[]{
    Code::PoseModelUnsupported, Code::PoseSequenceUnsupported, Code::PoseNodeInvalid,
    Code::PoseNodeUnavailable, Code::PoseParentInvalid, Code::PoseParentUnavailable,
    Code::PosePivotUnavailable, Code::PoseNodeFlagsUnsupported, Code::PoseInterpolationUnsupported,
    Code::PoseGlobalSequenceInvalid, Code::PoseKeysInvalid, Code::PoseBoundaryUnsupported,
    Code::PoseNumberInvalid, Code::PoseRotationInvalid, Code::PoseCameraFlagsUnsupported,
    Code::SkinTopologyIncomplete, Code::SkinModelUnsupported, Code::SkinGeometryUnsupported,
    Code::SkinMatrixUnsupported, Code::SkinNormalInvalid, Code::GeoaUninterpreted,
    Code::GeoaNumberInvalid, Code::GeoaInterpolationUnsupported, Code::GeoaGlobalSequenceUnsupported,
    Code::GeoaSequenceUnsupported, Code::GeoaKeysInvalid, Code::GeoaBoundaryUnsupported,
    Code::PoseInheritanceSingular, Code::GeoaColorInvalid,
    Code::PoseZeroGlobalKeysUnsupported, Code::GeoaZeroGlobalKeysUnsupported,
    Code::PoseGlobalSpanUnsupported, Code::GeoaGlobalSpanUnsupported,
    Code::MaterialAlphaUninterpreted, Code::MaterialAlphaNumberInvalid, Code::MaterialAlphaInterpolationUnsupported,
    Code::MaterialAlphaGlobalSequenceUnsupported, Code::MaterialAlphaKeysInvalid, Code::MaterialAlphaBoundaryUnsupported,
    Code::MaterialAlphaGlobalSpanUnsupported,
    Code::MaterialTextureUninterpreted, Code::MaterialTextureInterpolationUnsupported,
    Code::MaterialTextureGlobalSequenceUnsupported, Code::MaterialTextureKeysInvalid,
    Code::MaterialTextureReferenceInvalid, Code::MaterialTextureGlobalSpanUnsupported
};
}
bool AnimationLocalDataFailure(Code code) noexcept {
    return std::find(std::begin(kLocalDataErrors), std::end(kLocalDataErrors), code) != std::end(kLocalDataErrors);
}
bool AnimationLocalDataFailure(std::string_view code) noexcept {
    constexpr std::string_view particleErrors[]{"PARTICLE_MAGIC", "PARTICLE_VERSION_UNSUPPORTED", "PARTICLE_TRUNCATED",
        "PARTICLE_SIZE_INVALID", "PARTICLE_NODE_SIZE", "PARTICLE_TRACK_DUPLICATE", "PARTICLE_TRACK_UNSUPPORTED",
        "PARTICLE_INTERPOLATION_UNSUPPORTED", "PARTICLE_FILTER_UNSUPPORTED", "PARTICLE_KEYS_INVALID", "PARTICLE_NUMBER_INVALID",
        "PARTICLE_TRACK_NUMBER", "PARTICLE_COLOR_INVALID",
        "PARTICLE_PARAMETER_UNSUPPORTED", "PARTICLE_ATLAS_INVALID", "PARTICLE_ATLAS_RANGE", "PARTICLE_SLOT_INVALID",
        "PARTICLE_GLOBAL_INVALID", "PARTICLE_MATERIAL_UNSUPPORTED", "PARTICLE_ANCHOR_UNAVAILABLE", "PARTICLE_TEXTURE_INVALID"};
    if (std::find(std::begin(particleErrors), std::end(particleErrors), code) != std::end(particleErrors)) return true;
    return std::any_of(std::begin(kLocalDataErrors), std::end(kLocalDataErrors), [&](Code value) {
        return code == War3RenderCore::CodeName(value);
    });
}
bool AnimationResourceUnavailable(std::string_view code) noexcept {
    return code == "RESOURCE_NOT_FOUND" || code == "file-not-found" || code == "WORLD_ASSET_MISSING" ||
        code == "missing" || code == "MISSING" || code == "RESOURCE_PATH_UNSAFE" || code == "IMPORT_PATH_UNSAFE";
}
Status AnimationFailure(std::string code, std::string message) {
    return Status::Failure("Render.Animation", std::move(code), std::move(message));
}
std::uint64_t NextAnimationSerial() {
    static std::atomic<std::uint64_t> value{1};
    auto old = value.load(std::memory_order_relaxed);
    do {
        if (old == UINT64_MAX) throw std::overflow_error("ANIMATION_VERSION_EXHAUSTED");
    } while (!value.compare_exchange_weak(old, old + 1, std::memory_order_relaxed));
    return old;
}
std::string AnimationPathKey(std::string_view path) {
    std::string key(path);
    for (auto& c : key) c = c == '/' ? '\\' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return key;
}
std::optional<std::uint32_t> FindAnimationSequence(std::span<const MdxSequence> sequences, std::string_view action,
    std::string_view requiredProperties) {
    const auto wanted = AnimationPathKey(action);
    if (wanted.empty()) return std::nullopt;
    if (!requiredProperties.empty()) {
        const auto words=[](std::string_view value) {
            std::set<std::string> result; std::string word;
            const auto flush=[&] { if (!word.empty()) { result.insert(std::move(word)); word.clear(); } };
            for (const unsigned char c:value) {
                if (c==',' || c=='-' || std::isspace(c)) flush();
                else word.push_back(static_cast<char>(std::tolower(c)));
            }
            flush(); return result;
        };
        auto required=words(action); const auto properties=words(requiredProperties);
        required.insert(properties.begin(),properties.end());
        std::optional<std::uint32_t> selected; std::size_t bestExtra=SIZE_MAX;
        for (std::uint32_t i=0;i<sequences.size();++i) {
            const auto candidate=words(sequences[i].name);
            if (!std::includes(candidate.begin(),candidate.end(),required.begin(),required.end())) continue;
            const auto extra=candidate.size()-required.size();
            if (!selected || extra<bestExtra) { selected=i; bestExtra=extra; }
        }
        // 模型缺少带附加属性的动作时只回到普通 Stand/Stand N，不能退成第 0 个动作，也不换成其他形态。
        if (selected) return selected;
    }
    const bool plainOnly = !requiredProperties.empty();
    std::optional<std::uint32_t> numbered, qualified;
    for (std::uint32_t i = 0; i < sequences.size(); ++i) {
        const auto name = AnimationPathKey(sequences[i].name);
        if (name == wanted) return i;
        if (!name.starts_with(wanted) || name.size() <= wanted.size()) continue;
        const auto tail = name[wanted.size()];
        if (tail != '-' && !std::isspace(static_cast<unsigned char>(tail))) continue;
        auto suffix = std::string_view(name).substr(wanted.size());
        while (!suffix.empty() && (suffix.front() == '-' || std::isspace(static_cast<unsigned char>(suffix.front()))))
            suffix.remove_prefix(1);
        if (!suffix.empty() && std::isdigit(static_cast<unsigned char>(suffix.front()))) {
            if (!numbered) numbered = i;
        } else if (!qualified) qualified = i;
    }
    return numbered ? numbered : (plainOnly ? std::nullopt : qualified);
}
Status CheckAnimationState(const AnimationInstanceState& s) {
    constexpr auto maxTime = std::uint64_t{1} << 53; // double 速度乘法前的整数精确范围
    if (!s.identity.value || !s.identity.generation || s.elapsedMs > maxTime || s.globalMs > maxTime ||
        !std::isfinite(s.speed) || s.speed < 0 || s.speed > 16 ||
        !std::isfinite(s.fractionalMs) || s.fractionalMs < 0 || s.fractionalMs >= 1)
        return AnimationFailure("ANIMATION_STATE_INVALID", "实例身份、时间或播放速度无效。");
    for (const auto f : s.transform) if (!std::isfinite(f) || std::abs(f) > 1e7f)
        return AnimationFailure("ANIMATION_TRANSFORM_INVALID", "实例变换包含非有限或超范围数值。");
    for (const auto f : s.tint) if (!(f >= 0 && f <= 1))
        return AnimationFailure("ANIMATION_COLOR_INVALID", "实例颜色须在 0..1 范围内。");
    return {};
}
Status AdvanceAnimationStates(std::vector<AnimationInstanceState>& states, const AnimatedModelScene& scene,
    const AnimationAdvance& a, std::uint32_t workers, std::span<const AnimationInstanceState> source,
    std::vector<std::uint32_t>* edited) {
    if (edited) edited->clear();
    if (a.worldView) if (auto status=CheckAnimationView(*a.worldView); !status.Succeeded()) return status;
    const bool fused = !source.empty();
    if (fused && source.size() != states.size())
        return AnimationFailure("ANIMATION_ADVANCE_BUDGET", "推进来源与目标实例表长度不同。");
    if (a.deltaMs > 1000 || states.size() != scene.specs.size() || a.edits.size() > states.size())
        return AnimationFailure("ANIMATION_ADVANCE_BUDGET", "推进时间、编辑数或实例表不符合本场景预算。");
    const auto applyEdit = [&](AnimationInstanceState& s, const AnimationEdit& edit, std::size_t i) {
        if (edit.sequenceIndex) {
            s.sequenceIndex = *edit.sequenceIndex;
            const auto& sequence = scene.sequences[i][s.sequenceIndex];
            s.elapsedMs = sequence.end >= sequence.start ?
                (static_cast<std::uint64_t>(sequence.end) - sequence.start) / 2 : 0;
            s.fractionalMs = 0;
        }
        if (edit.elapsedMs) { s.elapsedMs = *edit.elapsedMs; s.fractionalMs = 0; }
        if (edit.globalMs) s.globalMs = *edit.globalMs;
        if (edit.speed) s.speed = *edit.speed;
        if (edit.playing) s.playing = *edit.playing;
        if (edit.transform) s.transform = *edit.transform;
        if (edit.tint) s.tint = *edit.tint;
    };
    // 编辑按原顺序逐条核对身份、重复与动作序号，报错与逐条套用时相同；每个实例至多一条编辑，套用互不影响。
    // 不合并复制时当场套用；合并复制时只记下位置，由各分段复制本实例之后再套用。
    const std::span<const AnimationInstanceState> base = fused ? source : std::span<const AnimationInstanceState>(states);
    std::vector<std::int32_t> editAt;
    if (fused && !a.edits.empty()) editAt.assign(states.size(), -1);
    std::set<std::pair<std::uint64_t, std::uint64_t>> seen;
    for (std::size_t k = 0; k < a.edits.size(); ++k) {
        const auto& edit = a.edits[k];
        const auto found = std::find_if(base.begin(), base.end(), [&](const auto& s) { return s.identity == edit.identity; });
        if (found == base.end() || !seen.emplace(edit.identity.value, edit.identity.generation).second)
            return AnimationFailure("ANIMATION_INSTANCE_STALE", "编辑指向未知、过期或重复的实例身份。");
        const auto i = static_cast<std::size_t>(found - base.begin());
        if (edit.sequenceIndex && *edit.sequenceIndex >= scene.sequences[i].size())
            return AnimationFailure("ANIMATION_SEQUENCE_INVALID", "动作序号不在该模型的 SEQS 中。");
        if (fused) editAt[i] = static_cast<std::int32_t>(k);
        else applyEdit(states[i], edit, i);
        if (edited) edited->push_back(static_cast<std::uint32_t>(i));
    }
    if (edited) std::sort(edited->begin(), edited->end()); // 身份不重复已在上面核对，序号也不重复。
    const auto advanceOne = [&](std::size_t i) -> Status {
        auto& s = states[i];
        if (fused) {
            s = source[i];
            if (!editAt.empty() && editAt[i] >= 0) applyEdit(s, a.edits[static_cast<std::size_t>(editAt[i])], i);
        }
        if (s.identity != scene.specs[i].identity) return AnimationFailure("ANIMATION_INSTANCE_STALE", "实例表身份已变化。");
        if (a.restartFinished && !s.playing && s.sequenceIndex < scene.sequences[i].size()) {
            const auto& seq = scene.sequences[i][s.sequenceIndex];
            if (seq.flags == 1 && seq.end >= seq.start && s.elapsedMs >= static_cast<std::uint64_t>(seq.end) - seq.start) {
                s.elapsedMs = 0; s.fractionalMs = 0;
            }
        }
        if (a.playAll) s.playing = *a.playAll;
        if (auto status = CheckAnimationState(s); !status.Succeeded()) return status;
        if (!(s.playing || a.stepPaused) || !a.deltaMs) return {};
        const auto scaled = static_cast<double>(a.deltaMs) * s.speed + s.fractionalMs;
        const auto whole = static_cast<std::uint64_t>(scaled);
        s.fractionalMs = scaled - static_cast<double>(whole);
        s.elapsedMs += whole; s.globalMs += whole;
        if (s.sequenceIndex < scene.sequences[i].size()) {
            const auto& seq = scene.sequences[i][s.sequenceIndex];
            if (seq.flags == 1 && seq.end >= seq.start && s.elapsedMs >= static_cast<std::uint64_t>(seq.end) - seq.start) {
                s.elapsedMs = static_cast<std::uint64_t>(seq.end) - seq.start;
                s.playing = false; s.fractionalMs = 0;
            }
        }
        // 推进只改时间与播放标志：身份、变换与颜色已在上面核对过，这里只复核时间字段（报错与整份复核相同）。
        constexpr auto maxTime = std::uint64_t{1} << 53;
        if (s.elapsedMs > maxTime || s.globalMs > maxTime || !std::isfinite(s.speed) || s.speed < 0 || s.speed > 16 ||
            !std::isfinite(s.fractionalMs) || s.fractionalMs < 0 || s.fractionalMs >= 1)
            return AnimationFailure("ANIMATION_STATE_INVALID", "实例身份、时间或播放速度无效。");
        return {};
    };
    // 各实例的推进互不依赖：按固定分段并行。出错时返回序号最小的实例，与逐个推进相同；
    // 出错的整帧会被丢弃，其余分段多推进的状态不会发布。结果与线程数无关。
    constexpr std::size_t chunk = 2048;
    const auto count = states.size();
    const auto tasks = static_cast<std::uint32_t>((count + chunk - 1) / chunk);
    std::vector<std::optional<Status>> failures(tasks);
    const std::function<void(std::uint32_t)> advance = [&](std::uint32_t task) {
        const auto end = std::min(count, (std::size_t(task) + 1) * chunk);
        for (std::size_t i = std::size_t(task) * chunk; i < end; ++i) {
            try {
                if (auto status = advanceOne(i); !status.Succeeded()) { failures[task] = std::move(status); return; }
            } catch (...) {
                failures[task] = Status{}; // 诊断分配失败：下方按位置报告，不在任务里再抛。
                return;
            }
        }
    };
    RunAnimationTasksWith(workers, tasks, advance);
    for (auto& failure : failures) if (failure) {
        if (failure->Succeeded()) return AnimationFailure("ANIMATION_ADVANCE_FAILED", "实例状态推进时内存不足，未发布半帧。");
        return std::move(*failure);
    }
    return {};
}
War3RenderCameraV2 FitAnimationSceneCamera(const AnimatedModelScene& scene) {
    std::array<float,3> low{1e30f,1e30f,1e30f}, high{-1e30f,-1e30f,-1e30f};
    for (const auto& instance:scene.geometry.instances) {
        const auto& box=scene.geometry.modelBounds.at(instance.model);
        for (unsigned corner=0;corner<8;++corner) {
            const float p[3]{box[(corner&1)?3:0],box[(corner&2)?4:1],box[(corner&4)?5:2]};
            for (std::size_t r=0;r<3;++r) {
                const auto v=instance.transform[r*4]*p[0]+instance.transform[r*4+1]*p[1]+instance.transform[r*4+2]*p[2]+instance.transform[r*4+3];
                low[r]=std::min(low[r],v); high[r]=std::max(high[r],v);
            }
        }
    }
    if (low[0]>high[0]) throw std::invalid_argument("ANIMATION_CAMERA_EMPTY_SCENE");
    const auto extent=std::max({high[0]-low[0],high[1]-low[1],high[2]-low[2],20.0f});
    return {sizeof(War3RenderCameraV2),(low[0]+high[0])*0.5f,(low[1]+high[1])*0.5f,(low[2]+high[2])*0.5f,
        std::clamp(extent*2.4f,80.0f,100000.0f),-1.1f,0.5f};
}
War3RenderCameraV2 FitParticleOnlyModelCamera(const MdxModel& model) {
    std::array<float,3> low{0,0,0}, high{0,0,0};
    const auto finite=[](const std::array<float,3>& v) { return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]); };
    const bool declared=finite(model.minimum) && finite(model.maximum) &&
        std::max({model.maximum[0]-model.minimum[0],model.maximum[1]-model.minimum[1],model.maximum[2]-model.minimum[2]})>=1.0f &&
        model.minimum[0]<=model.maximum[0] && model.minimum[1]<=model.maximum[1] && model.minimum[2]<=model.maximum[2];
    if (declared) { low=model.minimum; high=model.maximum; }
    else {
        bool any=false;
        for (const auto& pivot:model.pivots) {
            if (!finite(pivot)) continue;
            for (std::size_t r=0;r<3;++r) {
                low[r]=any?std::min(low[r],pivot[r]):pivot[r]; high[r]=any?std::max(high[r],pivot[r]):pivot[r];
            }
            any=true;
        }
    }
    const auto extent=std::clamp(std::max({high[0]-low[0],high[1]-low[1],high[2]-low[2],150.0f}),150.0f,40000.0f);
    return {sizeof(War3RenderCameraV2),(low[0]+high[0])*0.5f,(low[1]+high[1])*0.5f,(low[2]+high[2])*0.5f,
        std::clamp(extent*2.4f,80.0f,100000.0f),-1.1f,0.5f};
}
War3RenderCameraV2 FitVisibleMeshCamera(const AnimatedModelScene& scene, const AnimationFrame& frame,
    const War3RenderCameraV2& fallback) {
    std::array<float,3> low{1e30f,1e30f,1e30f}, high{-1e30f,-1e30f,-1e30f};
    bool any=false;
    const auto& indices=scene.geometry.indices;
    for (std::size_t i=0;i<frame.instances.size() && i<frame.poses.size();++i) {
        const auto& instance=frame.instances[i];
        if (frame.poses[i].hidden || instance.instance.model>=scene.models.size()) continue;
        const auto& model=scene.models[instance.instance.model].model;
        const auto& m=instance.instance.transform;
        for (std::uint32_t local=0;local<model.meshCount;++local) {
            const auto alpha=static_cast<std::size_t>(instance.firstAlpha)+local;
            const auto meshIndex=static_cast<std::size_t>(model.firstMesh)+local;
            if (alpha>=frame.alphas.size() || !(frame.alphas[alpha]>0) || meshIndex>=scene.meshes.size()) continue;
            const auto& mesh=scene.meshes[meshIndex].mesh;
            if (static_cast<std::uint64_t>(mesh.firstIndex)+mesh.indexCount>indices.size()) continue;
            for (std::uint32_t k=0;k<mesh.indexCount;++k) {
                const auto vertex=static_cast<std::size_t>(mesh.baseVertex)+indices[mesh.firstIndex+k];
                if (vertex>=scene.vertices.size()) continue;
                const auto& v=scene.vertices[vertex].vertex;
                if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) continue;
                for (std::size_t r=0;r<3;++r) {
                    const auto w=m[r*4]*v.x+m[r*4+1]*v.y+m[r*4+2]*v.z+m[r*4+3];
                    low[r]=std::min(low[r],w); high[r]=std::max(high[r],w);
                }
                any=true;
            }
        }
    }
    if (!any) return fallback;
    const auto extent=std::max({high[0]-low[0],high[1]-low[1],high[2]-low[2],20.0f});
    return {sizeof(War3RenderCameraV2),(low[0]+high[0])*0.5f,(low[1]+high[1])*0.5f,(low[2]+high[2])*0.5f,
        std::clamp(extent*2.4f,80.0f,100000.0f),fallback.yawRadians,fallback.pitchRadians};
}
Result<War3RenderCameraV2> SingleModelPreviewCamera(const AnimatedModelScene& scene,
    const AnimationResourceReader& read, std::string_view modelPath) {
    using Out=Result<War3RenderCameraV2>;
    if (!scene.unavailableInstances.empty()) {
        const auto& code=scene.unavailableInstances.front().code;
        return Out::Failure("Render.Animation", code.empty() ? "ANIMATION_GEOMETRY_UNAVAILABLE" : code.c_str(),
            "模型没有准入预览，原始诊断代码保留。");
    }
    if (!scene.geometry.instances.empty()) return Out::Success(FitAnimationSceneCamera(scene));
    if (!scene.particleInstanceCount) return Out::Failure("Render.Animation", "ANIMATION_EMPTY_MODEL", "模型没有可显示的网格或粒子。");
    // 场景只保留了可运行的发射器，没有网格包围盒；取景所需的 MODL 范围与轴心回到原模型读取。
    auto bytes=read(modelPath, 16ull*1024*1024);
    MdxModel parsed;
    if (bytes.Succeeded()) if (auto model=ParseMdx(bytes.value->bytes); model.Succeeded()) parsed=std::move(*model.value);
    return Out::Success(FitParticleOnlyModelCamera(parsed));
}
AnimationCamera AnimationWorldCamera(const War3RenderCameraV2& c) {
    const auto horizontal = c.distance * std::cos(c.pitchRadians);
    const auto flat = std::cos(c.pitchRadians);
    return {War3RenderCore::LocalCamera{{c.targetX + horizontal * std::cos(c.yawRadians), c.targetY + horizontal * std::sin(c.yawRadians),
        c.targetZ + c.distance * std::sin(c.pitchRadians)}, {0, 0, 1}},
        {flat * std::cos(c.yawRadians), flat * std::sin(c.yawRadians), std::sin(c.pitchRadians)}};
}
bool AnimationInstanceCameraFailure(std::string_view code) noexcept {
    return code == "ANIMATION_CAMERA_SINGULAR" || code == "ANIMATION_CAMERA_INVALID" ||
        code == War3RenderCore::CodeName(Code::PoseCameraInvalid);
}
Result<War3RenderCore::LocalCamera> ToAnimationLocalCamera(const AnimationCamera& c,
    const std::array<float, 12>& m, bool boundedPreview) {
    // 通用 3x3 逆；非均匀缩放的相机方向由同一逆变换处理，不拿世界视点共用给所有实例。
    const double a=m[0], b=m[1], d=m[2], e=m[4], f=m[5], g=m[6], h=m[8], i=m[9], j=m[10];
    const double determinant=a*(f*j-g*i)-b*(e*j-g*h)+d*(e*i-f*h);
    if (!std::isfinite(determinant) || std::abs(determinant) < 1e-15)
        return Result<War3RenderCore::LocalCamera>::Failure("Render.Animation", "ANIMATION_CAMERA_SINGULAR",
            "实例变换不可逆，无法建立模型局部相机。");
    const double inv[9]{(f*j-g*i)/determinant,(d*i-b*j)/determinant,(b*g-d*f)/determinant,
        (g*h-e*j)/determinant,(a*j-d*h)/determinant,(d*e-a*g)/determinant,
        (e*i-f*h)/determinant,(b*h-a*i)/determinant,(a*f-b*e)/determinant};
    const bool parallel = c.HasFacing();
    double eye[3]{}, up[3]{};
    for (std::size_t r=0;r<3;++r)
        for (std::size_t k=0;k<3;++k) {
            eye[r] += inv[r*3+k]*(parallel ? static_cast<double>(c.facing[k]) : static_cast<double>(c.eye[k])-m[k*4+3]);
            up[r] += inv[r*3+k]*c.up[k];
        }
    if (parallel) {
        // 离原点一千的节点看过去也只差 0.2 度；坐标仍在核心接受的范围内。
        constexpr double kFarEye = 300000.0;
        const double length = std::hypot(eye[0], eye[1], eye[2]);
        for (auto& value : eye) value *= kFarEye / length;
    }
    if (boundedPreview) {
        // 核心只接受局部视点坐标不超过 400000、向上分量不超过 10000。缩放很小的摆放（常见的“缩到看不见”）
        // 会把世界视点放大到范围之外。朝向相机的节点只用到方向：向上向量单位化、视点沿原方向收回，结果不变。
        constexpr double kMaxLocalEye = 399000.0;
        const double upLength = std::hypot(up[0], up[1], up[2]);
        if (std::isfinite(upLength) && upLength > 1e-12) for (auto& value : up) value /= upLength;
        const double reach = std::max({std::abs(eye[0]), std::abs(eye[1]), std::abs(eye[2])});
        if (std::isfinite(reach) && reach > kMaxLocalEye) for (auto& value : eye) value *= kMaxLocalEye / reach;
    }
    War3RenderCore::LocalCamera out;
    for (std::size_t r=0;r<3;++r) {
        out.eye[r]=static_cast<float>(eye[r]); out.up[r]=static_cast<float>(up[r]);
        if (!std::isfinite(out.eye[r]) || !std::isfinite(out.up[r]))
            return Result<War3RenderCore::LocalCamera>::Failure("Render.Animation", "ANIMATION_CAMERA_INVALID", "局部相机数值无效。");
    }
    return Result<War3RenderCore::LocalCamera>::Success(out);
}
std::uint64_t AnimationBitsHash(const void* data, std::size_t bytes) noexcept {
    auto hash = std::uint64_t{14695981039346656037ull};
    const auto* p = static_cast<const unsigned char*>(data);
    for (std::size_t i = 0; i < bytes; ++i) { hash ^= p[i]; hash *= 1099511628211ull; }
    return hash;
}
Status FillAnimationLayerAlphas(const AnimatedModelScene& scene, std::uint32_t model,
    War3RenderCore::Range32 range, std::span<float> output, std::span<const float> evaluated) {
    if (!scene.dynamicMaterialAlphas) return Status::Ok();
    if (model>=scene.modelLayerRanges.size() || range.offset>output.size() || range.count>output.size()-range.offset)
        return AnimationFailure("ANIMATION_LAYER_ALPHA_MAPPING","层透明度 owned 范围没有对应的实际模型。 ");
    const auto source=scene.modelLayerRanges[model];
    if (source.count!=range.count || source.offset>scene.geometry.layers.size() || source.count>scene.geometry.layers.size()-source.offset ||
        scene.drawLayerBindings.size()!=scene.geometry.layers.size())
        return AnimationFailure("ANIMATION_LAYER_ALPHA_MAPPING","模型 draw 层与冻结材质映射数量不同。 ");
    for (std::uint32_t i=0;i<range.count;++i) {
        const auto layer=source.offset+i; const auto& binding=scene.drawLayerBindings[layer];
        float alpha=scene.geometry.layers[layer].alpha;
        if (!evaluated.empty() && binding.materialLayer!=War3RenderCore::NoIndex) {
            if (binding.materialLayer>=evaluated.size())
                return AnimationFailure("ANIMATION_LAYER_ALPHA_MAPPING","当前姿势缺少原 material/layer 输出。 ");
            alpha=evaluated[binding.materialLayer]*binding.previewAlphaScale;
        }
        if (!std::isfinite(alpha)) return AnimationFailure("ANIMATION_LAYER_ALPHA_INVALID","材质层透明度不是有限值，未发布半帧。 ");
        output[range.offset+i]=alpha;
    }
    return Status::Ok();
}
Status FillAnimationMaterialStates(const AnimatedModelScene& scene, std::uint32_t model,
    War3RenderCore::Range32 range, std::span<War3RenderMaterialStateV2> output, std::span<const std::uint32_t> evaluated,
    std::span<const War3RenderCore::UvTransform> uvTransforms) {
    if (!scene.dynamicMaterialStates) return Status::Ok();
    if (!uvTransforms.empty() && uvTransforms.size()!=evaluated.size())
        return AnimationFailure("ANIMATION_TEXTURE_MAPPING","贴图坐标输出与贴图ID输出层数不同，未发布半帧。");
    if (model>=scene.modelLayerRanges.size() || range.offset>output.size() || range.count>output.size()-range.offset)
        return AnimationFailure("ANIMATION_TEXTURE_MAPPING","通用材质owned范围没有对应实际模型。");
    const auto source=scene.modelLayerRanges[model];
    if (source.count!=range.count || source.offset>scene.geometry.layers.size() || source.count>scene.geometry.layers.size()-source.offset ||
        scene.drawLayerBindings.size()!=scene.geometry.layers.size() || scene.geometry.modelTextureBindings.size()!=scene.models.size())
        return AnimationFailure("ANIMATION_TEXTURE_MAPPING","draw层与冻结常驻纹理映射数量不同。");
    const auto& textures=scene.geometry.modelTextureBindings[model];
    for (std::uint32_t i=0;i<range.count;++i) {
        const auto layer=source.offset+i; const auto& binding=scene.drawLayerBindings[layer];
        War3RenderMaterialStateV2 value{scene.geometry.layers[layer].textureIndex,binding.staticSamplerFlags,{1,0,0,0,1,0}};
        if (!evaluated.empty() && binding.materialLayer!=War3RenderCore::NoIndex) {
            if (binding.materialLayer>=evaluated.size() || !textures || evaluated[binding.materialLayer]>=textures->size() ||
                !(*textures)[evaluated[binding.materialLayer]].reachable)
                return AnimationFailure("ANIMATION_TEXTURE_MAPPING","当前姿势TEXS ID没有真实常驻绑定，未发布半帧。");
            const auto& texture=(*textures)[evaluated[binding.materialLayer]];
            value.textureIndex=texture.textureIndex; value.samplerFlags=texture.samplerFlags;
            if (!uvTransforms.empty()) {
                const auto& uv=uvTransforms[binding.materialLayer];
                if (!std::all_of(uv.begin(),uv.end(),[](float x) { return std::isfinite(x); }))
                    return AnimationFailure("ANIMATION_TEXTURE_MAPPING","贴图坐标变换不是有限值，未发布半帧。");
                std::copy(uv.begin(),uv.end(),value.uvTransform);
            }
        }
        if (value.samplerFlags>3 || (value.textureIndex!=WAR3_RENDER_MODEL_NO_TEXTURE && value.textureIndex>=scene.geometry.textures.size()))
            return AnimationFailure("ANIMATION_TEXTURE_MAPPING","材质常驻索引或sampler flags不属于当前静态资产。");
        output[range.offset+i]=value;
    }
    return Status::Ok();
}
bool AnimationHasVisibleLayers(const AnimatedModelScene& scene, const AnimationFrame& frame,
    const AnimationPoseLink& pose, std::uint32_t model) noexcept {
    if (!scene.dynamicMaterialAlphas)
        return std::any_of(frame.alphas.begin()+pose.firstAlpha,frame.alphas.begin()+pose.firstAlpha+pose.alphaCount,
            [](float alpha) { return alpha>0; });
    if (model>=scene.models.size() || model>=scene.modelLayerRanges.size() ||
        pose.materialAlphas.offset>frame.layerAlphas.size() || pose.materialAlphas.count>frame.layerAlphas.size()-pose.materialAlphas.offset)
        return false;
    const auto& meshes=scene.models[model].model; const auto layers=scene.modelLayerRanges[model];
    for (std::uint32_t mesh=0;mesh<meshes.meshCount;++mesh) {
        if (frame.alphas[pose.firstAlpha+mesh]<=0) continue;
        const auto& source=scene.geometry.meshes[meshes.firstMesh+mesh];
        if (source.firstLayer<layers.offset || source.firstLayer-layers.offset>pose.materialAlphas.count ||
            source.layerCount>pose.materialAlphas.count-(source.firstLayer-layers.offset)) return false;
        for (std::uint32_t k=0;k<source.layerCount;++k)
            if (frame.layerAlphas[pose.materialAlphas.offset+source.firstLayer-layers.offset+k]>0) return true;
    }
    return false;
}
} // namespace War3Map::Render
