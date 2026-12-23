#include "War3MapCore/MapData/TerrainSavePlan.h"

#include "War3MapCore/Hash.h"
#include "War3MapCore/MapData/MapDataEditSession.h"
#include "War3MapCore/MapData/TerrainPathingResources.h"
#include "War3MapCore/MapData/TerrainNativeUnitsProof.h"
#include "War3MapCore/MapData/TerrainNativeDoodadsProof.h"
#include "War3MapCore/MapData/TerrainWorkBudget.h"
#include "War3MapCore/Resources/ImportTable.h"

#include <algorithm>
#include <cmath>
#include <new>

namespace War3Map::MapData {
namespace {
constexpr auto kSubsystem = "Terrain.SavePlan";
Status Reject(const char* code, std::string message) {
    return Status::Failure(kSubsystem, code, std::move(message));
}
bool SameSha(std::span<const std::byte> bytes, const std::optional<std::string>& expected) {
    const auto actual = Sha256(bytes);
    return expected && actual.Succeeded() && actual.value && *actual.value == *expected;
}
// 一格通行的新值，不含作者自己画的限制。was、now 是按原版规则算出的旧值和新值，limits 是已经存在来源里的作者限制。
// 来源和旧值对得上时就是新值；对不上的那几位（老版本编辑器的规则、别的工具画的）不是这次改的，照来源留着。
constexpr std::byte MergeCell(std::byte file, std::byte was, std::byte now, std::byte limits) noexcept {
    const auto explained = ~(file ^ was) | (limits & ~was);
    return (now & explained) | (file & ~explained);
}
// 原版改一个顶点，就把它碰到的几块（4×4 地格一块）整块重算：56F2F0 取顶点四周 ±1 世界单位所在的块，
// 抬高、水面、悬崖、贴图和荒芜都走这一处。
class RefreshedBlocks {
public:
    RefreshedBlocks(const TerrainGridSnapshot& before, const TerrainGridSnapshot& after)
        : pathWidth_(std::size_t{after.header.width - 1} * 4), columns_((std::size_t{after.header.width} + 2) / 4),
          rows_((std::size_t{after.header.height} + 2) / 4), refreshed_(columns_ * rows_) {
        for (std::size_t i = 0; i < after.vertices.size(); ++i) {
            const auto& a = before.vertices[i]; const auto& b = after.vertices[i];
            if (a.groundHeightRaw == b.groundHeightRaw && a.waterHeightAndFlagsRaw == b.waterHeightAndFlagsRaw
                && a.textureAndFlagsRaw == b.textureAndFlagsRaw && a.variationRaw == b.variationRaw
                && a.cliffAndLayerRaw == b.cliffAndLayerRaw && a.textureFlagsExtensionRaw == b.textureFlagsExtensionRaw) continue;
            const auto x = i % after.header.width, y = i / after.header.width;
            for (auto row = y ? (y - 1) / 4 : 0; row <= std::min(y / 4, rows_ - 1); ++row)
                for (auto column = x ? (x - 1) / 4 : 0; column <= std::min(x / 4, columns_ - 1); ++column)
                    refreshed_[row * columns_ + column] = true;
        }
    }
    [[nodiscard]] bool Contains(std::size_t cell) const {
        return refreshed_[cell / pathWidth_ / 16 * columns_ + cell % pathWidth_ / 16];
    }
private:
    std::size_t pathWidth_, columns_, rows_;
    std::vector<bool> refreshed_;
};
// 来源里和重建对不上的格子：有几格，第一格在哪里。只写进日志，不拦着保存。
struct ForeignCells {
    std::size_t count = 0, first = 0;
    std::byte file{}, was{}, limits{};
    void Add(std::size_t cell, std::byte fileValue, std::byte wasValue, std::byte limitValue) {
        if (count++) return;
        first = cell; file = fileValue; was = wasValue; limits = limitValue;
    }
    void Report(const TerrainHeader& header, std::vector<Diagnostic>& notes) const {
        if (!count) return;
        const auto width = std::size_t{header.width - 1} * 4, x = first % width, y = first / width;
        const auto value = [](std::byte bits) { return std::to_string(std::to_integer<unsigned>(bits)); };
        notes.push_back({DiagnosticSeverity::Info, std::string(kSubsystem), "TERRAIN_PATHING_SOURCE_KEPT",
            "来源里有 " + std::to_string(count) + " 格通行和按现在的规则算出来的不一样，这些格子只写进这次修改影响到的位，其余照来源保留。第一格("
            + std::to_string(x) + "," + std::to_string(y) + ")，世界中心=("
            + std::to_string(static_cast<double>(header.offset[0]) + (static_cast<double>(x) + .5) * 32) + ","
            + std::to_string(static_cast<double>(header.offset[1]) + (static_cast<double>(y) + .5) * 32) + ")，来源="
            + value(file) + "，重建=" + value(was) + "，已保存的限制=" + value(limits) + "。", {}});
    }
};
std::optional<TerrainCellRect> NativeDirtyCells(const TerrainGridSnapshot& before, const TerrainGridSnapshot& after) {
    const auto& a = before.header; const auto& b = after.header;
    if (a.version != b.version || a.mainTileset != b.mainTileset || a.usesCustomTileset != b.usesCustomTileset
        || a.width != b.width || a.height != b.height || a.offset != b.offset
        || a.groundTilesets != b.groundTilesets || a.cliffTilesets != b.cliffTilesets
        || a.width < 2 || a.height < 2 || before.vertices.size() != after.vertices.size()) return {};
    std::uint32_t x0 = a.width, y0 = a.height, x1 = 0, y1 = 0;
    bool changed = false;
    for (std::size_t i = 0; i < before.vertices.size(); ++i) {
        const auto& old = before.vertices[i]; const auto& next = after.vertices[i];
        // R/S分类会消费更远的邻域；没有局部影响范围证明时保持原全量路径。
        if (old.IsRamp() || next.IsRamp()) return {};
        if (old.groundHeightRaw == next.groundHeightRaw && old.waterHeightAndFlagsRaw == next.waterHeightAndFlagsRaw
            && old.textureAndFlagsRaw == next.textureAndFlagsRaw && old.variationRaw == next.variationRaw
            && old.cliffAndLayerRaw == next.cliffAndLayerRaw && old.extendedTextureLayout == next.extendedTextureLayout
            && old.textureFlagsExtensionRaw == next.textureFlagsExtensionRaw) continue;
        changed = true;
        const auto x = std::uint32_t(i % a.width), y = std::uint32_t(i / a.width);
        x0 = std::min(x0, x); y0 = std::min(y0, y); x1 = std::max(x1, x); y1 = std::max(y1, y);
    }
    if (!changed) return {};
    // 无R/S时生成器只读每个地格四角；一个变化顶点影响其西南/东南/西北/东北四格。
    return TerrainCellRect{x0 ? x0 - 1 : 0, y0 ? y0 - 1 : 0,
        std::min(x1 + 1, a.width - 1), std::min(y1 + 1, a.height - 1)};
}
}

Result<std::vector<std::byte>> TerrainSavePlan::RebuildPathing(const MapDataEditSession& edits,
    const MapArchiveSession* source, const WorkspaceSnapshot* workspace, const std::filesystem::path& gameRoot,
    const TerrainSavePlanLimits& limits, std::size_t& total, const NativeResourceCapture* nativeCapture) {
    using Output = Result<std::vector<std::byte>>;
    std::optional<TerrainNativeUnitsProof> unitsProof;
    std::optional<TerrainNativeDoodadsProof> doodadsProof;
    // DOO/Units 完整往返核对是计划之外单独记账的短暂解析峰值（TerrainWorkBudget.h）：两份证明
    // 同时存活，共用一份峰值额度；不占计划额度，计划额度仍是各成员的读取上限。
    const auto parsePeakBudget = TerrainParsePeakBytes(limits.maximumBytes);
    std::size_t parsePeak = 0;
    const auto& sourceDoodads = edits.original_[MapDataEditSession::Index(MapDataKind::Doodads)];
    const auto& currentDoodads = edits.current_[MapDataEditSession::Index(MapDataKind::Doodads)];
    if (sourceDoodads != currentDoodads && sourceDoodads && currentDoodads) {
        if (total > limits.maximumBytes)
            return Output::Failure(kSubsystem, "TERRAIN_SAVE_PLAN_BUDGET", "地形计划没有剩余普通DOO核对预算。");
        const auto required = TerrainNativeDoodadsProof::RequiredWorkingBytes(
            sourceDoodads->size(), currentDoodads->size(), parsePeakBudget - parsePeak);
        if (!required.Succeeded() || !required.value) return {{}, required.diagnostics};
        parsePeak += *required.value;
        auto proof = TerrainNativeDoodadsProof::Prepare(edits, sourceSha256_, *required.value);
        if (!proof.Succeeded() || !proof.value) return {{}, std::move(proof.diagnostics)};
        doodadsProof = std::move(*proof.value);
    }
    const auto& sourceUnits = edits.original_[MapDataEditSession::Index(MapDataKind::Units)];
    const auto& currentUnits = edits.current_[MapDataEditSession::Index(MapDataKind::Units)];
    if (sourceUnits != currentUnits) {
        if (!sourceUnits || !currentUnits)
            return Output::Failure(kSubsystem, "TERRAIN_NATIVE_UNITS_EXISTENCE", "地形组合保存不能新增或删除整个Units成员；已存在成员内的实例可编辑。");
        if (total > limits.maximumBytes)
            return Output::Failure(kSubsystem, "TERRAIN_SAVE_PLAN_BUDGET", "地形计划没有剩余Units核对预算。");
        auto required = TerrainNativeUnitsProof::RequiredWorkingBytes(
            sourceUnits->size(), currentUnits->size(), parsePeakBudget - parsePeak);
        if (!required.Succeeded() || !required.value) return {{}, std::move(required.diagnostics)};
        parsePeak += *required.value; // 在parser、writer及其歧义试读分配前预收。
        auto proof = TerrainNativeUnitsProof::Prepare(*sourceUnits, *currentUnits, sourceSha256_,
            edits.SessionIdentity(), edits.Revision(), edits.TerrainSourceRevision(), *required.value);
        if (!proof.Succeeded() || !proof.value) return {{}, std::move(proof.diagnostics)};
        unitsProof = std::move(*proof.value);
    }
    const auto shape = edits.VerifyTerrainCandidateForSave(edits.terrain_, edits.pathing_,
        edits.current_[MapDataEditSession::Index(MapDataKind::Doodads)], nullptr, nullptr, nullptr, true,
        unitsProof ? &*unitsProof : nullptr, doodadsProof ? &*doodadsProof : nullptr);
    if (!shape.Succeeded()) return {{}, shape.diagnostics};
    // 扩裁仍先消费同一套完整摆放证明；不能把typed形状证明当作任意DOO/Units授权。
    if (edits.HasTerrainResizeChanges()) return RebuildResizePathing(edits, limits, total, parsePeakBudget - parsePeak, nativeCapture);
    if ((!source && !workspace && !nativeCapture) || total > limits.maximumBytes)
        return Output::Failure(kSubsystem, "TERRAIN_PATHING_REBUILD_SOURCE", "通行重建缺少唯一来源或剩余预算。");
    // 占地资源的物编与摆放按每字节 32 到 64 倍估算解析工作，大图装不进计划额度：这份工作也记在解析峰值里，
    // 真正读进来的来源字节仍占计划额度。
    const auto captureBudget = parsePeakBudget - parsePeak;
    auto captured = nativeCapture ? (*nativeCapture)(*edits.terrainOriginal_, *edits.terrain_,
        currentDoodads ? &*currentDoodads : nullptr, captureBudget) : source
        ? TerrainPathingResources::CaptureNative(*source, *edits.terrainOriginal_, *edits.terrain_, gameRoot, captureBudget)
        : TerrainPathingResources::CaptureNative(*workspace, *edits.terrainOriginal_, *edits.terrain_, gameRoot, captureBudget);
    if (!captured.Succeeded() || !captured.value) return {{}, std::move(captured.diagnostics)};
    // G0始终核会话真实旧W3I和窄域字段/范围事务。双阶段G1另外来自最终成员，
    // 两者最终全文和可玩区必须相同，不能因切换owner而跳过原始字段门。
    auto& resource = *captured.value;
    auto& sourceResource = resource.nativeSourceResources_ ? *resource.nativeSourceResources_ : resource;
    const auto settings = sourceResource.BindNativeSettingsOutput(edits);
    if (!settings.Succeeded()) return {{}, settings.diagnostics};
    if (resource.nativeSourceResources_) {
        const auto finalSettings = std::find_if(resource.dependencies_.begin(), resource.dependencies_.end(),
            [](const auto& dependency) { return dependency.name == "war3map.w3i"; });
        const auto& expectedBounds = sourceResource.nativeAfterBounds_ ? sourceResource.nativeAfterBounds_ : sourceResource.nativeBounds_;
        if (finalSettings == resource.dependencies_.end() || !finalSettings->mapPresent
            || !sourceResource.nativeSettingsOutputSha_ || finalSettings->sha256 != *sourceResource.nativeSettingsOutputSha_
            || finalSettings->bytes != sourceResource.nativeSettingsOutputBytes_ || !expectedBounds || !resource.nativeBounds_
            || resource.nativeBounds_->left != expectedBounds->left || resource.nativeBounds_->bottom != expectedBounds->bottom
            || resource.nativeBounds_->right != expectedBounds->right || resource.nativeBounds_->top != expectedBounds->top)
            return Output::Failure(kSubsystem, "TERRAIN_PATHING_RESOURCE_CHANGED", "最终W3I全文或可玩区不等于来源绑定的完整会话事务。");
    }
    const auto reserve = [&](std::size_t bytes) {
        if (bytes > limits.maximumBytes - total) return false;
        total += bytes;
        return true;
    };
    if (captured.value->CaptureBudgetBytes() > captureBudget || !reserve(captured.value->SourceBytes()))
        return Output::Failure(kSubsystem, "TERRAIN_SAVE_PLAN_BUDGET", "完整通行规则超过保存计划预算。");
    if (!edits.pathingOriginal_) {
        if (members_[1].sourceState != TerrainSaveSourceState::Missing || members_[1].sourceBytes
            || members_[1].sourceSha256 || edits.pathing_ || edits.pathingProtected_
            || edits.pathingRestrictions_ || edits.originalPathingRestrictions_)
            return Output::Failure(kSubsystem, "TERRAIN_PATHING_REBUILD_SOURCE", "缺失WPM生成必须绑定真实absence和无草稿/限制状态。");
        const auto width = std::size_t(edits.terrain_->header.width - 1) * 4;
        const auto height = std::size_t(edits.terrain_->header.height - 1) * 4;
        if (!width || !height || width > 8192 || height > 8192 || width > (limits.maximumBytes - total) / height)
            return Output::Failure(kSubsystem, "TERRAIN_SAVE_PLAN_BUDGET", "缺失WPM网格超出完整生成预算。");
        const auto cells = width * height;
        // 生成、输出、保护层及后续独立回读临时副本在分配前预收。
        if (!reserve(16) || cells > (limits.maximumBytes - total) / 5 || !reserve(cells * 5))
            return Output::Failure(kSubsystem, "TERRAIN_SAVE_PLAN_BUDGET", "缺失WPM输出和回读超过保存计划预算。");
        auto generated = captured.value->GenerateNative(*edits.terrain_, TerrainNativeStage::After, limits.maximumBytes - total);
        if (!generated.Succeeded() || !generated.value) return {{}, std::move(generated.diagnostics)};
        if (generated.value->size() != cells)
            return Output::Failure(kSubsystem, "TERRAIN_PATHING_REBUILD_SHAPE", "缺失WPM生成结果与实际地形网格不一致。");
        std::vector<std::byte> output(16 + cells), protectedSource(cells);
        const auto integer = [&](std::size_t at, std::uint32_t value) {
            for (unsigned i = 0; i < 4; ++i) output[at + i] = static_cast<std::byte>((value >> (i * 8)) & 255);
        };
        integer(0, 0x5733504d); integer(4, 0); integer(8, static_cast<std::uint32_t>(width)); integer(12, static_cast<std::uint32_t>(height));
        for (std::size_t i = 0; i < cells; ++i) {
            output[16 + i] = (*generated.value)[i];
            protectedSource[i] = (*generated.value)[i] & std::byte{kPathingRestrictionBits};
        }
        nativePathingProtected_ = std::move(protectedSource);
        pathingResources_ = std::make_shared<const TerrainPathingResources>(std::move(*captured.value));
        return Output::Success(std::move(output));
    }
    const auto& oldWpm = *edits.pathingOriginal_;
    const auto& savedIntent = *edits.originalPathingRestrictions_;
    const auto& intent = *edits.pathingRestrictions_;
    const auto cells = oldWpm.size() - 16;
    const auto budget = [] { return Output::Failure(kSubsystem, "TERRAIN_SAVE_PLAN_BUDGET", "通行重算超过保存计划预算。"); };
    const auto generate = [&](const TerrainGridSnapshot& terrain, TerrainNativeStage stage, bool withoutSpecials) {
        auto grid = resource.GenerateNativeForCache(terrain, stage, limits.maximumBytes - total, withoutSpecials);
        if (grid.Succeeded() && grid.value && grid.value->size() != cells)
            return Output::Failure(kSubsystem, "TERRAIN_PATHING_REBUILD_SHAPE", "原版通行重算与来源WPM大小不一致。");
        return grid.Succeeded() && grid.value && !reserve(cells) ? budget() : grid;
    };
    if (savedIntent.size() != cells || intent.size() != cells)
        return Output::Failure(kSubsystem, "TERRAIN_PATHING_REBUILD_SHAPE", "限制意图与来源WPM大小不一致。");
    std::optional<TerrainCellRect> dirty;
    if (!nativeDependenciesChanged_ && !resource.nativeSourceResources_ && !resource.RequiresFullNativeRegion()
        && sourceDoodads == currentDoodads && sourceUnits == currentUnits
        && edits.original_[MapDataEditSession::Index(MapDataKind::Settings)] == edits.current_[MapDataEditSession::Index(MapDataKind::Settings)]
        && (!resource.nativeAfterStaticAttributes_ || *resource.nativeAfterStaticAttributes_ == resource.nativeStaticAttributes_))
        dirty = NativeDirtyCells(*edits.terrainOriginal_, *edits.terrain_);
    // 区域临时输出也预收；不足时保留原全量算法及预算资格，不新增拒绝。
    if (dirty) {
        const auto cropBytes = std::size_t(dirty->x1 - dirty->x0) * (dirty->y1 - dirty->y0) * 16;
        const auto remaining = limits.maximumBytes - total;
        if (remaining < 16 || cells > (remaining - 16) / 5 || cropBytes > remaining - 16 - cells * 5) dirty.reset();
        else total += cropBytes;
    }
    const auto file = [&](std::size_t i) { return oldWpm[i + 16] & std::byte{0xee}; };
    auto before = generate(*edits.terrainOriginal_, TerrainNativeStage::Before, false);
    if (!before.Succeeded() || !before.value) return before;
    const auto& was = *before.value;
    // 原版打开地图时先算好通行再放特殊地形，之后只重算被改过的块：没改过的块里没有特殊地形的那一份。
    // 存下来的图因此可能整张、也可能只有一部分带着它，按格子认。
    std::vector<std::byte> cachedWas, cachedNow;
    if (sourceResource.nativeSpecialCount_[0]) {
        bool matches = true;
        for (std::size_t i = 0; i < cells && matches; ++i) matches = file(i) == (was[i] | savedIntent[i]);
        if (!matches) {
            for (auto* grid : {&cachedWas, &cachedNow}) {
                const bool first = grid == &cachedWas;
                auto cached = generate(first ? *edits.terrainOriginal_ : *edits.terrain_, first ? TerrainNativeStage::Before : TerrainNativeStage::After, true);
                if (!cached.Succeeded() || !cached.value) return cached;
                *grid = std::move(*cached.value);
            }
        }
    }
    Output after;
    if (dirty) {
        auto crop = captured.value->GenerateNativeRegion(*edits.terrain_, TerrainNativeStage::After, *dirty, limits.maximumBytes - total);
        if (!crop.Succeeded() || !crop.value) return {{}, std::move(crop.diagnostics)};
        const auto fullWidth = std::size_t(edits.terrain_->header.width - 1) * 4;
        const auto rowBytes = std::size_t(dirty->x1 - dirty->x0) * 4, rows = std::size_t(dirty->y1 - dirty->y0) * 4;
        if (crop.value->size() != rowBytes * rows)
            return Output::Failure(kSubsystem, "TERRAIN_PATHING_REBUILD_SHAPE", "区域原生通行与完整网格不一致。");
        if (!reserve(cells)) return budget();
        after = Output::Success(std::vector<std::byte>(was));
        for (std::size_t row = 0; row < rows; ++row)
            std::copy_n(crop.value->begin() + row * rowBytes, rowBytes,
                after.value->begin() + (dirty->y0 * 4 + row) * fullWidth + dirty->x0 * 4);
    } else after = generate(*edits.terrain_, TerrainNativeStage::After, false);
    if (!after.Succeeded() || !after.value) return after;
    const auto& now = *after.value;
    if (!reserve(cells) || !reserve(oldWpm.size())) return budget();
    std::optional<RefreshedBlocks> refreshed;
    if (!cachedWas.empty()) refreshed.emplace(*edits.terrainOriginal_, *edits.terrain_);
    ForeignCells foreign;
    std::vector<std::byte> output(oldWpm);
    std::vector<std::byte> protectedSource(cells);
    for (std::size_t i = 0; i < cells; ++i) {
        auto from = was[i], to = now[i];
        if (!cachedWas.empty() && file(i) != (from | savedIntent[i]) && file(i) == (cachedWas[i] | savedIntent[i])) {
            from = cachedWas[i];
            if (!refreshed->Contains(i)) to = cachedNow[i];
        }
        if (file(i) != (from | savedIntent[i])) foreign.Add(i, file(i), from, savedIntent[i]);
        const auto native = MergeCell(file(i), from, to, savedIntent[i]);
        output[i + 16] = (oldWpm[i + 16] & std::byte{0x11}) | native | intent[i];
        protectedSource[i] = native & std::byte{kPathingRestrictionBits};
    }
    foreign.Report(edits.terrainOriginal_->header, diagnostics_);
    auto draftSha = Sha256(*edits.pathing_);
    auto intentSha = Sha256(intent);
    if (!draftSha.Succeeded() || !draftSha.value) return {{}, std::move(draftSha.diagnostics)};
    if (!intentSha.Succeeded() || !intentSha.value) return {{}, std::move(intentSha.diagnostics)};
    pathingDraftSha256_ = std::move(*draftSha.value);
    pathingIntentSha256_ = std::move(*intentSha.value);
    nativePathingProtected_ = std::move(protectedSource);
    pathingResources_ = std::make_shared<const TerrainPathingResources>(std::move(*captured.value));
    return Output::Success(std::move(output));
}

Result<std::vector<std::byte>> TerrainSavePlan::RebuildResizePathing(const MapDataEditSession& edits,
    const TerrainSavePlanLimits& limits, std::size_t& total, std::size_t captureBudget, const NativeResourceCapture* nativeCapture) {
    using Output = Result<std::vector<std::byte>>;
    const auto proof = edits.VerifyTerrainResizeForSave();
    if (!proof.Succeeded()) return {{}, proof.diagnostics};
    if (!nativeCapture || total >= limits.maximumBytes)
        return Output::Failure(kSubsystem, "TERRAIN_RESIZE_NATIVE_SOURCE", "扩裁保存需要可信Services分别捕获物理旧来源与完整最终成员。");
    const auto& doodads = edits.current_[MapDataEditSession::Index(MapDataKind::Doodads)];
    auto captured = (*nativeCapture)(*edits.terrainOriginal_, *edits.terrain_,
        doodads ? &*doodads : nullptr, captureBudget);
    if (!captured.Succeeded() || !captured.value) return {{}, std::move(captured.diagnostics)};
    auto& resources = *captured.value;
    if (!resources.nativeSourceResources_)
        return Output::Failure(kSubsystem, "TERRAIN_RESIZE_NATIVE_SOURCE", "扩裁保存缺少独立G0，不能使用最终覆盖结果解释物理旧WPM。");
    auto& originalResources = *resources.nativeSourceResources_;
    const auto settings = originalResources.BindNativeResizeSettingsOutput(edits);
    if (!settings.Succeeded()) return {{}, settings.diagnostics};
    const auto finalSettings = std::find_if(resources.dependencies_.begin(), resources.dependencies_.end(),
        [](const auto& dependency) { return dependency.name == "war3map.w3i"; });
    const auto& expectedBounds = originalResources.nativeAfterBounds_ ? originalResources.nativeAfterBounds_ : originalResources.nativeBounds_;
    if (finalSettings == resources.dependencies_.end() || !finalSettings->mapPresent
        || !originalResources.nativeSettingsOutputSha_ || finalSettings->sha256 != *originalResources.nativeSettingsOutputSha_
        || finalSettings->bytes != originalResources.nativeSettingsOutputBytes_ || !expectedBounds || !resources.nativeBounds_
        || resources.nativeBounds_->left != expectedBounds->left || resources.nativeBounds_->bottom != expectedBounds->bottom
        || resources.nativeBounds_->right != expectedBounds->right || resources.nativeBounds_->top != expectedBounds->top)
        return Output::Failure(kSubsystem, "TERRAIN_PATHING_RESOURCE_CHANGED", "扩裁最终W3I或可玩区不是typed会话完整输出。");
    const auto reserve = [&](std::size_t count) {
        if (total > limits.maximumBytes || count > limits.maximumBytes - total) return false;
        total += count; return true;
    };
    if (resources.CaptureBudgetBytes() > captureBudget || !reserve(resources.SourceBytes()))
        return Output::Failure(kSubsystem, "TERRAIN_SAVE_PLAN_BUDGET", "扩裁G0/G1实际资源超过保存预算。");
    const auto& oldWpm = *edits.pathingOriginal_;
    const auto& savedIntent = *edits.originalPathingRestrictions_;
    const auto& currentWpm = *edits.pathing_;
    const auto& intent = *edits.pathingRestrictions_;
    const auto oldCells = oldWpm.size() - 16, newCells = currentWpm.size() - 16;
    if (savedIntent.size() != oldCells || intent.size() != newCells)
        return Output::Failure(kSubsystem, "TERRAIN_PATHING_REBUILD_SHAPE", "扩裁前后的限制意图与通行网格不属于同一形状。");
    const auto generate = [&](bool old, bool withoutSpecials) {
        auto grid = resources.GenerateNativeForCache(old ? *edits.terrainOriginal_ : *edits.terrain_,
            old ? TerrainNativeStage::Before : TerrainNativeStage::After, limits.maximumBytes - total, withoutSpecials);
        if (grid.Succeeded() && grid.value && grid.value->size() != (old ? oldCells : newCells))
            return Output::Failure(kSubsystem, "TERRAIN_PATHING_REBUILD_SHAPE", "扩裁通行重算与对应网格不属于同一形状。");
        if (grid.Succeeded() && grid.value && !reserve(grid.value->size()))
            return Output::Failure(kSubsystem, "TERRAIN_SAVE_PLAN_BUDGET", "扩裁通行重算超过保存预算。");
        return grid;
    };
    auto before = generate(true, false), after = generate(false, false);
    if (!before.Succeeded() || !before.value) return before;
    if (!after.Succeeded() || !after.value) return after;
    // 没有特殊地形的那一份，含义见 RebuildPathing。
    std::vector<std::byte> cachedWas, cachedNow;
    if (originalResources.nativeSpecialCount_[0]) {
        auto first = generate(true, true), second = generate(false, true);
        if (!first.Succeeded() || !first.value) return first;
        if (!second.Succeeded() || !second.value) return second;
        cachedWas = std::move(*first.value); cachedNow = std::move(*second.value);
    }
    if (!reserve(newCells) || !reserve(currentWpm.size()))
        return Output::Failure(kSubsystem, "TERRAIN_SAVE_PLAN_BUDGET", "扩裁新通行输出及保存基线超过预算。");
    // 扩裁不移动世界坐标：新格子按原点之差找到旧格子。裁掉又扩回来的地方在历史层里已经清空，算新地面。
    const auto& oldHeader = edits.terrainOriginal_->header; const auto& newHeader = edits.terrain_->header;
    const auto& kept = edits.TerrainHistoryPathing();
    if (kept.size() != currentWpm.size())
        return Output::Failure(kSubsystem, "TERRAIN_PATHING_REBUILD_SHAPE", "扩裁历史通行层与新形状不符。");
    const auto oldWidth = std::int64_t(oldHeader.width - 1) * 4, oldHeight = std::int64_t(oldHeader.height - 1) * 4;
    const auto newWidth = std::int64_t(newHeader.width - 1) * 4;
    const auto west = std::llround((double(newHeader.offset[0]) - oldHeader.offset[0]) / 32);
    const auto south = std::llround((double(newHeader.offset[1]) - oldHeader.offset[1]) / 32);
    ForeignCells foreign;
    // typed命令已按世界格迁移header、0x11、P、savedS和S；先核完整分层后才消费。
    std::vector<std::byte> output(currentWpm), protectedSource(newCells);
    for (std::size_t i = 0; i < newCells; ++i) {
        const auto x = std::int64_t(i) % newWidth + west, y = std::int64_t(i) / newWidth + south;
        auto native = (*after.value)[i];
        if (x >= 0 && y >= 0 && x < oldWidth && y < oldHeight) {
            const auto old = static_cast<std::size_t>(y * oldWidth + x);
            if (kept[i + 16] == oldWpm[old + 16]) {
                const auto file = oldWpm[old + 16] & std::byte{0xee}, limit = savedIntent[old];
                auto from = (*before.value)[old];
                if (!cachedWas.empty() && file != (from | limit) && file == (cachedWas[old] | limit)) {
                    from = cachedWas[old];
                    if (cachedNow[i] == from) native = from;
                }
                if (file != (from | limit)) foreign.Add(old, file, from, limit);
                native = MergeCell(file, from, native, limit);
            }
        }
        output[i + 16] = (currentWpm[i + 16] & std::byte{0x11}) | native | intent[i];
        protectedSource[i] = native & std::byte{kPathingRestrictionBits};
    }
    foreign.Report(oldHeader, diagnostics_);
    auto draftSha = Sha256(currentWpm), intentSha = Sha256(intent);
    if (!draftSha.Succeeded() || !draftSha.value) return {{}, std::move(draftSha.diagnostics)};
    if (!intentSha.Succeeded() || !intentSha.value) return {{}, std::move(intentSha.diagnostics)};
    pathingDraftSha256_ = std::move(*draftSha.value); pathingIntentSha256_ = std::move(*intentSha.value);
    nativePathingProtected_ = std::move(protectedSource);
    pathingResources_ = std::make_shared<const TerrainPathingResources>(std::move(resources));
    return Output::Success(std::move(output));
}

Status TerrainSavePlan::InstallPathingOutput(const MapDataEditSession& edits,
    std::vector<MemberReplacement>& replacements) const {
    if (!RebuiltPathing()) return Status::Ok();
    if (!saveGate_.Succeeded()) return saveGate_;
    const bool missingPathing = members_[1].sourceState == TerrainSaveSourceState::Missing;
    if (sessionIdentity_ != edits.SessionIdentity() || revision_ != edits.Revision()
        || terrainSourceRevision_ != edits.TerrainSourceRevision()
        || (missingPathing ? edits.pathing_.has_value() || edits.pathingOriginal_.has_value()
            : !edits.pathing_ || !SameSha(*edits.pathing_, pathingDraftSha256_)))
        return Reject("TERRAIN_SAVE_PLAN_STALE", "安装通行输出时原会话、修订或草稿已改变。");
    const auto output = std::find_if(replacements_.begin(), replacements_.end(),
        [](const auto& value) { return value.name == "war3map.wpm"; });
    if (output == replacements_.end())
        return Reject("TERRAIN_PATHING_REBUILD_OUTPUT", "通行重建计划没有实际输出。");
    auto existing = replacements.end();
    for (auto it = replacements.begin(); it != replacements.end(); ++it) {
        const auto key = Resources::CanonicalImportPath(it->name);
        if (!key.Succeeded() || !key.value) return {key.diagnostics};
        // CanonicalImportPath 统一为大写，不能漏掉已有草稿或大小写别名。
        if (*key.value != "WAR3MAP.WPM") continue;
        if (existing != replacements.end() || !edits.pathing_ || it->data != *edits.pathing_)
            return Reject("TERRAIN_PATHING_REBUILD_CONFLICT", "最终列表存在重复或非当前草稿的WPM，拒绝覆盖。");
        existing = it;
    }
    if (existing == replacements.end() && edits.pathing_ != edits.pathingOriginal_)
        return Reject("TERRAIN_PATHING_REBUILD_CONFLICT", "最终列表遗漏当前通行修改，不能以重建掩盖遗漏。");
    const MemberReplacement* shadowOutput = nullptr;
    std::size_t shadowIndex = replacements.size();
    if (edits.HasTerrainResizeChanges()) {
        const auto shadow = std::find_if(replacements_.begin(), replacements_.end(),
            [](const auto& value) { return value.name == "war3map.shd"; });
        if (shadow != replacements_.end()) {
            shadowOutput = &*shadow;
            const auto* draft = edits.TerrainHistoryShadow();
            if (!draft || !draft->present)
                return Reject("TERRAIN_RESIZE_SHADOW_SHAPE", "扩裁阴影输出缺少同一typed草稿。");
            for (std::size_t i = 0; i < replacements.size(); ++i) {
                const auto key = Resources::CanonicalImportPath(replacements[i].name);
                if (!key.Succeeded() || !key.value) return {key.diagnostics};
                if (*key.value != "WAR3MAP.SHD") continue;
                if (shadowIndex != replacements.size() || replacements[i].data != draft->bytes)
                    return Reject("TERRAIN_RESIZE_SHADOW_CONFLICT", "最终列表含重复或非typed迁移的SHD，未安装任何派生输出。");
                shadowIndex = i;
            }
        }
    }
    const auto pathingIndex = existing == replacements.end() ? replacements.size()
        : static_cast<std::size_t>(existing - replacements.begin());
    const auto originalSize = replacements.size();
    // 所有正文复制和vector扩容在赋值前完成；其后仅noexcept move，WPM/SHD一起发布。
    try {
        MemberReplacement next = *output;
        std::optional<MemberReplacement> shadow;
        if (shadowOutput) shadow = *shadowOutput;
        replacements.reserve(originalSize + (pathingIndex == originalSize ? 1 : 0)
            + (shadow && shadowIndex == originalSize ? 1 : 0));
        if (pathingIndex == originalSize) replacements.push_back(std::move(next));
        else replacements[pathingIndex] = std::move(next);
        if (shadow) {
            if (shadowIndex == originalSize) replacements.push_back(std::move(*shadow));
            else replacements[shadowIndex] = std::move(*shadow);
        }
    } catch (const std::bad_alloc&) {
        return Reject("TERRAIN_SAVE_PLAN_ALLOCATION", "准备通行替换失败，未改变保存列表。");
    }
    return Status::Ok();
}

Status TerrainSavePlan::CommitSaved(MapDataEditSession& edits, const MapDocument& saved) const {
    if (!saveGate_.Succeeded()) return saveGate_;
    const auto commitBaseline = [&](std::optional<std::vector<std::byte>> pathing,
        std::shared_ptr<const std::vector<std::byte>> protectedPathing) -> Status {
        std::optional<ArchiveExactMember> shadow;
        if (edits.resizeState_) {
            const auto written = std::find_if(replacements_.begin(), replacements_.end(),
                [](const auto& value) { return value.name == "war3map.shd"; });
            if (written != replacements_.end()) {
                if (sessionIdentity_ != edits.SessionIdentity() || revision_ != edits.Revision()
                    || terrainSourceRevision_ != edits.TerrainSourceRevision())
                    return Reject("TERRAIN_PATHING_COMMIT_STALE", "提交实际写出阴影时原会话、修订或地形来源已改变。");
                shadow = ArchiveExactMember{"war3map.shd", true, written->data};
            } else if (const auto* currentShadow = edits.TerrainHistoryShadow()) shadow = *currentShadow;
            else return Reject("TERRAIN_RESIZE_SHADOW_SOURCE", "提交扩裁基线前缺少真实写出阴影或明确absence。");
        }
        // 显式Bake也可能发生在WPM没有净变化的重复保存里。两条提交路径
        // 都安装同一计划已核过的SHD，不能用是否重建WPM决定阴影基线。
        edits.CommitSavedBaseline(saved, std::move(pathing), std::move(protectedPathing), std::move(shadow));
        return Status::Ok();
    };
    if (!RebuiltPathing()) {
        try { return commitBaseline(edits.pathing_, edits.pathingProtected_); }
        catch (const std::bad_alloc&) {
            return Reject("TERRAIN_SAVE_PLAN_ALLOCATION", "准备保存基线失败，原编辑状态保留。");
        }
    }
    const bool missingPathing = members_[1].sourceState == TerrainSaveSourceState::Missing;
    // 已有WPM沿用worker重建会话到前台的完整原字/草稿/意图核对。
    // 缺失来源没有旧WPM可比，额外要求本次冻结会话身份，不能扩大到既有路径。
    if (missingPathing && (sessionIdentity_ != edits.SessionIdentity() || revision_ != edits.Revision()
        || terrainSourceRevision_ != edits.TerrainSourceRevision()))
        return Reject("TERRAIN_PATHING_COMMIT_STALE", "缺失来源的通行提交不属于同一会话及修订，编辑基线保持不变。");
    const bool pathingMatches = missingPathing
        ? !members_[1].sourceBytes && !members_[1].sourceSha256 && !edits.pathingOriginal_ && !edits.pathing_
            && !edits.pathingProtected_ && !edits.originalPathingRestrictions_ && !edits.pathingRestrictions_
        : edits.pathingOriginal_ && edits.pathing_ && edits.pathingRestrictions_
            && SameSha(*edits.pathingOriginal_, members_[1].sourceSha256)
            && SameSha(*edits.pathing_, pathingDraftSha256_) && SameSha(*edits.pathingRestrictions_, pathingIntentSha256_);
    if (!edits.terrainOriginal_ || !edits.terrain_ || !pathingMatches)
        return Reject("TERRAIN_PATHING_COMMIT_STALE", "保存后的通行基线与前台来源、草稿或限制意图不一致。");
    const auto& doodads = edits.current_[MapDataEditSession::Index(MapDataKind::Doodads)];
    if (!doodads || doodads->size() != invariantMembers_[2].outputBytes
        || !SameSha(*doodads, invariantMembers_[2].outputSha256)
        || !saved.Doodads() || saved.Doodads()->OriginalBytes() != *doodads)
        return Reject("TERRAIN_PATHING_COMMIT_STALE", "保存后的DOO与冻结输出或前台完整特殊集合不一致，编辑基线保持不变。");
    const auto& units = edits.current_[MapDataEditSession::Index(MapDataKind::Units)];
    const auto& unitsOutput = invariantMembers_[1];
    if ((units.has_value() != unitsOutput.outputSha256.has_value())
        || (units && (units->size() != unitsOutput.outputBytes || !SameSha(*units, unitsOutput.outputSha256)
            || !saved.Units() || saved.Units()->OriginalBytes() != *units))
        || (!units && saved.Member(MapDataKind::Units).state != MapDataState::Missing))
        return Reject("TERRAIN_PATHING_COMMIT_STALE", "保存后的Units与冻结完整输出或前台成员不同，编辑基线保持不变。");
    const auto original = SerializeMapTerrain(*edits.terrainOriginal_);
    const auto current = SerializeMapTerrain(*edits.terrain_);
    if (!original.Succeeded() || !original.value) return {original.diagnostics};
    if (!current.Succeeded() || !current.value) return {current.diagnostics};
    if (!SameSha(*original.value, members_[0].sourceSha256) || !SameSha(*current.value, members_[0].outputSha256))
        return Reject("TERRAIN_PATHING_COMMIT_STALE", "保存后的通行基线与前台原始或当前地形不一致。");
    const auto output = std::find_if(replacements_.begin(), replacements_.end(),
        [](const auto& value) { return value.name == "war3map.wpm"; });
    if (output == replacements_.end() || !SameSha(output->data, members_[1].outputSha256))
        return Reject("TERRAIN_PATHING_REBUILD_OUTPUT", "保存后的通行计划缺少一致的实际输出。");
    try {
        auto protectedSource = std::make_shared<const std::vector<std::byte>>(nativePathingProtected_);
        std::optional<std::vector<std::byte>> pathing(output->data);
        return commitBaseline(std::move(pathing), std::move(protectedSource));
    } catch (const std::bad_alloc&) {
        return Reject("TERRAIN_SAVE_PLAN_ALLOCATION", "准备新通行基线失败，原编辑状态保留。");
    }
}

} // namespace War3Map::MapData
