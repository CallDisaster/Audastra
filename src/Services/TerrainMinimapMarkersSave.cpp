#include "War3MapCore/Services/TerrainMinimapMarkersSave.h"

#include "War3MapCore/Services/TerrainMinimapMarkers.h"
#include "War3MapCore/Services/TerrainPathingSave.h"
#include "War3MapCore/MapData/MapDataEditSession.h"
#include "War3MapCore/Resources/ImportTable.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <iterator>
#include <new>
#include <optional>
#include <ranges>

namespace War3Map::Services {
namespace {
bool IsMmp(std::string_view name) {
    constexpr std::string_view expected = "war3map.mmp";
    return name.size() == expected.size() && std::equal(name.begin(), name.end(), expected.begin(),
        [](unsigned char a, char b) { return std::tolower(a) == b; });
}
bool IsProvenance(std::string_view name) {
    const auto key = Resources::CanonicalImportPath(name);
    return key.Succeeded() && key.value && *key.value == "AUDASTRA\\MINIMAP-MARKERS.BIN";
}
// 决定图标的地图文件分两种：地面（大小和边距，决定落在图上哪里），以及单位、物编和表格（决定有哪些图标）。
enum class MarkerInput { None, Ground, Objects };
MarkerInput InputKind(std::string_view name) {
    const auto key = Resources::CanonicalImportPath(name);
    if (!key.Succeeded() || !key.value) return MarkerInput::None;
    const std::string_view path = *key.value;
    if (path == "WAR3MAP.W3E" || path == "WAR3MAP.W3I") return MarkerInput::Ground;
    static constexpr std::array<std::string_view, 4> files{"WAR3MAPUNITS.DOO", "WAR3MAP.W3U", "WAR3MAP.W3A", "WAR3MAP.W3T"};
    static constexpr std::array<std::string_view, 3> folders{"UNITS\\", "UI\\", "REPLACEABLETEXTURES\\TEAMCOLOR\\"};
    return std::ranges::find(files, path) != files.end()
        || std::ranges::any_of(folders, [&](std::string_view folder) { return path.starts_with(folder); })
        ? MarkerInput::Objects : MarkerInput::None;
}
struct MarkerChanges {
    bool ground = false, objects = false;
};
// 这次保存到底动没动它们；内容和原来一样不算动。
MarkerChanges ChangedInputs(const MapArchiveSession& source, std::span<const MemberReplacement> replacements,
    std::span<const std::string> removals) {
    MarkerChanges changes;
    const auto note = [&](MarkerInput kind) {
        if (kind == MarkerInput::Ground) changes.ground = true;
        if (kind == MarkerInput::Objects) changes.objects = true;
    };
    for (const auto& name : removals) note(InputKind(name));
    for (const auto& member : replacements) {
        const auto kind = InputKind(member.name);
        if (kind == MarkerInput::None) continue;
        const std::array<std::string, 1> name{member.name};
        const auto original = source.CaptureExactMembers(name);
        if (!original.Succeeded() || !original.value || original.value->empty() || !original.value->front().present
            || original.value->front().bytes != member.data) note(kind);
    }
    return changes;
}
// 换了主地形，游戏资源可能从别的包里读。它写在 W3E 的第 9 个字节。
bool TilesetChanged(const MapArchiveSession& source, std::span<const MemberReplacement> replacements) {
    constexpr std::size_t kTileset = 8;
    for (const auto& member : replacements) {
        const auto key = Resources::CanonicalImportPath(member.name);
        if (!key.Succeeded() || !key.value || *key.value != "WAR3MAP.W3E") continue;
        const std::array<std::string, 1> name{member.name};
        const auto original = source.CaptureExactMembers(name);
        if (!original.Succeeded() || !original.value || original.value->empty()) return true;
        const auto& before = original.value->front().bytes;
        if (before.size() <= kTileset || member.data.size() <= kTileset || before[kTileset] != member.data[kTileset]) return true;
    }
    return false;
}
// 算出来的和地图里现有的一样，就不用写。
bool AlreadyInMap(const MapArchiveSession& source, const TerrainMinimapMarkers& owner) {
    const std::array<std::string, 2> names{"war3map.mmp", kMinimapMarkerProvenance};
    const auto stored = source.CaptureExactMembers(names);
    if (!stored.Succeeded() || !stored.value || stored.value->size() != names.size()) return false;
    const auto &markers = (*stored.value)[0], &provenance = (*stored.value)[1];
    return markers.present && markers.bytes == owner.Bytes()
        && (owner.ProvenanceBytes().empty() ? !provenance.present : provenance.present && provenance.bytes == owner.ProvenanceBytes());
}
bool CanPreserveUnverifiedMarkers(const Diagnostic& diagnostic) {
    constexpr std::string_view codes[]{
        "MINIMAP_MARKER_PROVENANCE", "MINIMAP_MARKER_VERSION", "MINIMAP_MARKER_NEGATIVE_COUNT",
        "MINIMAP_MARKER_TRUNCATED", "MINIMAP_MARKER_TRAILING_DATA", "MINIMAP_MARKER_BYTE_LIMIT",
        "MINIMAP_MARKER_COUNT_LIMIT", "MINIMAP_MARKER_ALLOCATION", "MINIMAP_MARKER_BUDGET"
    };
    return diagnostic.severity != DiagnosticSeverity::Error ||
        std::find(std::begin(codes), std::end(codes), diagnostic.code) != std::end(codes);
}
bool Unsupported(const Diagnostic& diagnostic) {
    constexpr std::string_view codes[]{
        "TERRAIN_MMP_BUDGET", "TERRAIN_MMP_ALLOCATION", "TERRAIN_MMP_GAME_ROOT", "TERRAIN_MMP_SOURCE_MISSING",
        "TERRAIN_MMP_TERRAIN_LAYOUT", "TERRAIN_MMP_UNITS_LAYOUT", "TERRAIN_MMP_TABLE_HEADER", "TERRAIN_MMP_TABLE_COLUMN",
        "TERRAIN_MMP_TABLE_ID", "TERRAIN_MMP_OBJECT_LAYOUT", "TERRAIN_MMP_OBJECT_VALUE", "TERRAIN_MMP_OBJECT_UNKNOWN",
        "TERRAIN_MMP_OBJECT_TYPE", "TERRAIN_MMP_METADATA", "TERRAIN_MMP_INHERITANCE", "TERRAIN_MMP_RACE_UNSUPPORTED",
        "TERRAIN_MMP_ABILITY_LIST", "TERRAIN_MMP_ABILITY_UNKNOWN", "TERRAIN_MMP_PROFILE_MISSING", "TERRAIN_MMP_PROFILE_DUPLICATE",
        "TERRAIN_MMP_CAMERA_CONFIG", "TERRAIN_MMP_START_OWNER", "TERRAIN_MMP_TEAM_COLOR_CONFIG", "TERRAIN_MMP_TEAM_COLOR_IMAGE",
        "NATIVE_MMP_PLAYABLE_LAYOUT", "NATIVE_MMP_CAMERA_CONFIG", "NATIVE_MMP_CAMERA_BOUNDS", "NATIVE_MMP_PLAYABLE_EMPTY",
        "NATIVE_MMP_FRAME", "NATIVE_MMP_BUDGET", "NATIVE_MMP_WORLD_RECTANGLE", "NATIVE_MMP_PIXEL_RECTANGLE",
        "NATIVE_MMP_POSITION", "NATIVE_MMP_POSITION_OVERFLOW", "NATIVE_MMP_TYPE", "NATIVE_MMP_COLOR_IMAGE", "NATIVE_MMP_ALLOCATION",
        "PLACEMENT_VERSION_UNSUPPORTED", "PLACEMENT_LAYOUT_UNSUPPORTED", "PLACEMENT_BYTE_LIMIT",
        "PLACEMENT_RECORD_LIMIT", "PLACEMENT_MEMORY_LIMIT", "EXACT_MEMBER_LIMIT"
    };
    return diagnostic.severity != DiagnosticSeverity::Error
        || std::find(std::begin(codes), std::end(codes), diagnostic.code) != std::end(codes);
}
}

void TerrainMinimapMarkers::KeepInPlan(MapData::TerrainSavePlan& plan) { plan.KeepMarkers(); }

Status TerrainMinimapMarkers::AdmitToPlan(MapData::TerrainSavePlan& plan,
    const MapData::MapDataEditSession& edits) const {
    if (sourceSha256_ != plan.SourceSha256())
        return Status::Failure("Terrain.MinimapMarkers", "TERRAIN_MMP_SOURCE_STALE", "图标与地形保存计划来源不同。");
    const auto terrain = std::find_if(inputs_.begin(), inputs_.end(), [](const auto& input) { return input.name == "WAR3MAP.W3E"; });
    if (verifyGeneration_ && (terrain == inputs_.end() || terrain->sha256 != plan.Members()[0].outputSha256))
        return Status::Failure("Terrain.MinimapMarkers", "TERRAIN_MMP_DEPENDENCY_STALE", "图标未绑定地形计划的最终W3E。");
    if (plan.cumulativeBytes_ > plan.maximumBytes_ || bytes_.size() > plan.maximumBytes_ - plan.cumulativeBytes_
        || provenance_.size() > plan.maximumBytes_ - plan.cumulativeBytes_ - bytes_.size())
        return Status::Failure("Terrain.MinimapMarkers", "TERRAIN_MMP_BUDGET", "图标输出超过地形保存计划剩余预算。");
    if (provenance_.empty()) return plan.AdmitGeneratedMarkers(edits, bytes_);
    if (std::any_of(plan.replacements_.begin(), plan.replacements_.end(), [](const auto& member) { return IsProvenance(member.name); }))
        return Status::Failure("Terrain.MinimapMarkers", "TERRAIN_MMP_FINAL_CONFLICT", "同次地形计划不能重复封存图标归属。");
    try {
        MemberReplacement companion{kMinimapMarkerProvenance, provenance_};
        plan.replacements_.reserve(plan.replacements_.size() + 2);
        const auto admitted = plan.AdmitGeneratedMarkers(edits, bytes_);
        if (!admitted.Succeeded()) return admitted;
        plan.replacements_.push_back(std::move(companion));
        plan.cumulativeBytes_ += provenance_.size();
        return Status::Ok();
    } catch (const std::bad_alloc&) {
        return Status::Failure("Terrain.MinimapMarkers", "TERRAIN_MMP_ALLOCATION", "无法冻结图标归属输出。");
    }
}

Result<MinimapMarkerPlan> PlanMinimapMarkers(const MapArchiveSession& source, const std::filesystem::path& gameRoot,
    std::span<const MemberReplacement> replacements, std::span<const std::string> removals) {
    using Output = Result<MinimapMarkerPlan>;
    if (std::any_of(removals.begin(), removals.end(), IsMmp)
        || std::any_of(replacements.begin(), replacements.end(), [](const auto& member) { return IsMmp(member.name); }))
        return Output::Failure("Terrain.MinimapMarkers", "TERRAIN_MMP_FINAL_CONFLICT", "自动图标不能和手动MMP输出或删除混用。");
    const auto pending = std::find_if(replacements.begin(), replacements.end(),
        [](const auto& member) { return IsProvenance(member.name); });
    if (std::any_of(removals.begin(), removals.end(), IsProvenance) ||
        (pending != replacements.end() && (pending->data.empty() ||
            std::any_of(std::next(pending), replacements.end(), [](const auto& m) { return IsProvenance(m.name); }))))
        return Output::Failure("Terrain.MinimapMarkers", "TERRAIN_MMP_FINAL_CONFLICT", "图标归属不能删除、清空或重复替换。");
    const auto staged = pending == replacements.end() ? std::span<const std::byte>{} :
        std::span<const std::byte>(pending->data);
    MinimapMarkerPlan plan;
    auto read = MinimapMarkerEdits::Read(source, staged);
    if (!read.Succeeded() || !read.value) {
        if (read.diagnostics.empty())
            return Output::Failure("Terrain.MinimapMarkers", "TERRAIN_MMP_CAPTURE_EMPTY", "图标捕获未返回结果或诊断。");
        if (!staged.empty() || !std::all_of(read.diagnostics.begin(), read.diagnostics.end(), CanPreserveUnverifiedMarkers))
            return {{}, std::move(read.diagnostics)};
        for (const auto& diagnostic : read.diagnostics)
            plan.notes.push_back({DiagnosticSeverity::Warning, "Terrain.MinimapMarkers",
                "TERRAIN_MMP_PRESERVED_UNVERIFIED", "保留原小地图图标：" + diagnostic.code + "：" + diagnostic.message});
        return Output::Success(std::move(plan));
    }
    auto& edits = *read.value;
    const auto changes = ChangedInputs(source, replacements, removals);
    std::optional<std::array<MapData::NativeMinimapMarkerFrame, 2>> moved; // 原来的范围、现在的范围
    bool changed = changes.objects;
    if (changes.ground) {
        const auto from = TerrainMinimapMarkers::Frame(source, gameRoot);
        const auto to = TerrainMinimapMarkers::Frame(source, gameRoot, replacements, removals);
        const bool known = from.Succeeded() && from.value && to.Succeeded() && to.value;
        if (known && !(*from.value == *to.value)) moved = {*from.value, *to.value};
        // 只刷了地面、改了地图描述，范围没变，图标就不会变。
        changed = changed || moved || !known || TilesetChanged(source, replacements);
    }
    if (!changed && !edits.HasPending() && edits.HasMember()) return Output::Success(std::move(plan));
    bool adopted = false;
    if (!edits.UsesGenerator()) {
        // 照原来的地图算一遍：一模一样，就说明是编辑器自动生成的，可以接着更新。
        const auto before = TerrainMinimapMarkers::Capture(source, gameRoot);
        adopted = before.Succeeded() && before.value && edits.Adopt((*before.value)->Bytes());
    }
    if (moved) edits.Reframe(moved->front(), moved->back());
    if (!edits.UsesGenerator() && !edits.HasPending() && !moved) {
        plan.notes.push_back({DiagnosticSeverity::Info, "Terrain.MinimapMarkers",
            "TERRAIN_MMP_PRESERVED_LEGACY", "小地图上的图标不是按单位自动生成的，原样留着。要改成自动的："
            "世界页小地图的“图层”→“编辑图标”→“恢复自动图标”。"});
        return Output::Success(std::move(plan));
    }
    std::shared_ptr<const TerrainMinimapMarkers> generated;
    if (edits.UsesGenerator()) {
        auto captured = TerrainMinimapMarkers::Capture(source, gameRoot, replacements, removals);
        if (captured.Succeeded() && captured.value) generated = std::move(*captured.value);
        else {
            if (captured.diagnostics.empty())
                return Output::Failure("Terrain.MinimapMarkers", "TERRAIN_MMP_CAPTURE_EMPTY", "图标捕获未返回结果或诊断。");
            if (!std::all_of(captured.diagnostics.begin(), captured.diagnostics.end(), Unsupported))
                return {{}, std::move(captured.diagnostics)};
            for (const auto& diagnostic : captured.diagnostics) {
                plan.notes.push_back({DiagnosticSeverity::Warning, "Terrain.MinimapMarkers",
                    "TERRAIN_MMP_PRESERVED_UNSUPPORTED", "保留自动图标，不重建：" + diagnostic.code + "：" + diagnostic.message});
            }
            if (!edits.HasPending() && (!moved || edits.Empty())) return Output::Success(std::move(plan));
        }
    }
    const bool untouched = !edits.HasPending() && !edits.HasStoredProvenance();
    if (untouched && (adopted || !edits.UsesGenerator())) {
        // 别的编辑器存的图，作者也没动过图标：照原版那样只写 war3map.mmp，不往地图里多放文件。
        plan.owner = generated;
        if (!plan.owner) {
            auto kept = TerrainMinimapMarkers::Keep(source, edits);
            if (!kept.Succeeded() || !kept.value) return {{}, std::move(kept.diagnostics)};
            plan.owner = std::move(*kept.value);
        }
    } else {
        const bool replacesPending = edits.HasPending();
        auto composed = TerrainMinimapMarkers::Compose(source, std::move(edits), generated);
        if (!composed.Succeeded() || !composed.value) return {{}, std::move(composed.diagnostics)};
        plan.owner = std::move(*composed.value);
        if (untouched) plan.withoutProvenance = generated;
        if (replacesPending) return Output::Success(std::move(plan)); // 暂存的那份得换成正式的，不能省
    }
    if (AlreadyInMap(source, *plan.owner)) { plan.owner.reset(); plan.withoutProvenance.reset(); }
    return Output::Success(std::move(plan));
}

Status PrepareTerrainMinimapMarkers(MapSaveTask& task, const std::filesystem::path& gameRoot,
    const MapData::MapDataEditSession* edits, std::shared_ptr<const MapData::TerrainSavePlan>& plan) {
    if (!task.archive || (task.executed && !task.InFinalDerivedStage()))
        return Status::Failure("Terrain.MinimapMarkers", "TERRAIN_MMP_SAVE_STAGE", "图标只能在冻结来源的同次最终保存阶段准备。");
    if (task.sourceSha256 != task.archive->SourceSha256())
        return Status::Failure("Terrain.MinimapMarkers", "TERRAIN_MMP_SOURCE_STALE", "图标任务与冻结归档来源不同。");
    if (task.minimapMarkers) return Status::Failure("Terrain.MinimapMarkers", "TERRAIN_MMP_FINAL_CONFLICT", "同次保存不能重复准备图标。");
    auto planned = PlanMinimapMarkers(*task.archive, gameRoot, task.replacements, task.removals);
    if (!planned.Succeeded() || !planned.value) return {std::move(planned.diagnostics)};
    task.diagnostics.insert(task.diagnostics.end(), planned.value->notes.begin(), planned.value->notes.end());
    auto owner = std::move(planned.value->owner);
    if (!owner) {
        if (plan) {
            auto kept = std::make_shared<MapData::TerrainSavePlan>(*plan);
            TerrainMinimapMarkers::KeepInPlan(*kept);
            plan = std::move(kept);
        }
        return Status::Ok();
    }
    const bool staged = std::any_of(task.replacements.begin(), task.replacements.end(),
        [](const auto& member) { return IsProvenance(member.name); });
    if (!plan && planned.value->withoutProvenance) {
        // 首次登记自动图标是可选的；旧对象无法描述通行依赖时，不把新成员带进普通保存。
        // 最终保存仍按真实输出清单复核通行，实际图标仍按生成来源和回读核对。
        const std::array metadata{MemberReplacement{kMinimapMarkerProvenance, owner->ProvenanceBytes()}};
        const auto admissible = TerrainPathingSave::VerifyUnchangedFinalInputs(*task.archive, nullptr,
            gameRoot, {}, metadata, {});
        if (!admissible.Succeeded()) {
            const bool unavailable = std::all_of(admissible.diagnostics.begin(), admissible.diagnostics.end(),
                [](const auto& note) { return note.severity != DiagnosticSeverity::Error
                    || note.code == "TERRAIN_NATIVE_DEPENDENCY_TYPE" || note.code == "TERRAIN_FINAL_INPUTS_CHANGED"; });
            if (!unavailable) return admissible;
            task.diagnostics.push_back({DiagnosticSeverity::Warning, "Terrain.MinimapMarkers",
                "TERRAIN_MMP_PROVENANCE_DEFERRED", "无法确认首次登记不影响静态通行，本次仅重建小地图图标。"});
            owner = std::move(planned.value->withoutProvenance);
        }
    }
    auto nextPlan = plan;
    if (plan) {
        if (!edits) return Status::Failure("Terrain.MinimapMarkers", "TERRAIN_MMP_SAVE_STAGE", "地形计划缺少当前会话。");
        auto candidate = std::make_shared<MapData::TerrainSavePlan>(*plan);
        const auto admitted = owner->AdmitToPlan(*candidate, *edits);
        if (!admitted.Succeeded()) {
            if (staged || admitted.diagnostics.empty()
                || !std::all_of(admitted.diagnostics.begin(), admitted.diagnostics.end(), Unsupported)) return admitted;
            for (const auto& diagnostic : admitted.diagnostics)
                task.diagnostics.push_back({DiagnosticSeverity::Warning, "Terrain.MinimapMarkers",
                    "TERRAIN_MMP_PRESERVED_UNSUPPORTED", "保留原小地图图标：" + diagnostic.code + "：" + diagnostic.message});
            return Status::Ok();
        }
        nextPlan = std::move(candidate);
    }
    // 原版 MMP 和归属一起安装、一起回读。
    std::erase_if(task.replacements, [](const auto& member) { return IsProvenance(member.name); });
    task.replacements.push_back({"war3map.mmp", owner->Bytes()});
    if (!owner->ProvenanceBytes().empty())
        task.replacements.push_back({kMinimapMarkerProvenance, owner->ProvenanceBytes()});
    // 刚算出来的不再马上重算一遍；写文件之前保存服务会按最终内容核对（VerifyFrozenOutput）。
    task.minimapMarkers = std::move(owner); plan = std::move(nextPlan);
    return Status::Ok();
}

} // namespace War3Map::Services
