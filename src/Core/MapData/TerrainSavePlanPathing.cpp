#include "War3MapCore/MapData/TerrainSavePlan.h"

#include "War3MapCore/Hash.h"
#include "War3MapCore/MapData/MapDataEditSession.h"
#include "War3MapCore/MapData/TerrainPathingResources.h"
#include "War3MapCore/MapData/TerrainNativeUnitsProof.h"
#include "War3MapCore/MapData/TerrainNativeDoodadsProof.h"
#include "War3MapCore/MapData/TerrainWorkBudget.h"
#include "War3MapCore/Resources/ImportTable.h"

#include <algorithm>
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
enum class SourceCellContext { Unexplained, ResizeUnexplained, RecognizedCache };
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
std::string UnexplainedCell(const TerrainHeader& header, std::size_t index, std::byte actual,
    std::byte generated, std::byte saved, SourceCellContext context = SourceCellContext::Unexplained) {
    const auto width = (header.width - 1) * 4;
    const auto x = index % width, y = index / width;
    const auto source = actual & std::byte{0xee};
    const bool cache = context == SourceCellContext::RecognizedCache;
    return std::string(cache ? "载入缓存与即时重建差异格(" : context == SourceCellContext::ResizeUnexplained ? "扩裁物理源通行格(" : "源通行格(")
        + std::to_string(x) + "," + std::to_string(y)
        + (cache ? ")，世界中心=(" : ")无法由当前原版规则及已保存限制解释，世界中心=(")
        + std::to_string(static_cast<double>(header.offset[0]) + (x + .5) * 32) + ","
        + std::to_string(static_cast<double>(header.offset[1]) + (y + .5) * 32)
        + ")，源位=" + std::to_string(std::to_integer<unsigned>(source))
        + "，重建位=" + std::to_string(std::to_integer<unsigned>(generated))
        + "，保存限制位=" + std::to_string(std::to_integer<unsigned>(saved))
        + "，差异位=" + std::to_string(std::to_integer<unsigned>(source ^ (generated | saved)))
        + (cache ? "；已匹配载入缓存，本次修改保留原图。" : "；保留原图，请核对外部通行修改或尚未支持的对象规则。");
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
    const auto loadedSpecialCacheEligible = [&] {
        // 55C860先建地形缓存再载入special；5F34F0仅置模型脏位。
        // 这里只解释原版载入态，禁止把special实时查询值无条件删除。
        if (sourceDoodads != currentDoodads || sourceUnits != currentUnits || resource.nativeAfterBounds_
            || sourceResource.nativeAfterBounds_ || !sourceResource.nativeSpecialCount_[0]
            || sourceResource.nativeSpecialCount_[0] != resource.nativeSpecialCount_[1]
            || sourceResource.nativeSpecialAttributes_[0] != resource.nativeSpecialAttributes_[1]) return false;
        if (edits.original_[MapDataEditSession::Index(MapDataKind::Settings)]
            != edits.current_[MapDataEditSession::Index(MapDataKind::Settings)]) return false;
        if (resource.nativeSourceResources_) {
            if (sourceResource.dependencies_.size() != resource.dependencies_.size()) return false;
            if (!std::equal(sourceResource.dependencies_.begin(), sourceResource.dependencies_.end(),
                resource.dependencies_.begin(), [](const auto& a, const auto& b) {
                    // W3E仅允许下面逐字段证明的贴图变化；两阶段全文身份仍由生成器核验。
                    return a.name == b.name && (a.name == "war3map.w3e" || a.sha256 == b.sha256)
                        && a.bytes == b.bytes && a.mapPresent == b.mapPresent && a.mapOnly == b.mapOnly
                        && a.gameArchive == b.gameArchive && a.gameAbsent == b.gameAbsent;
                })) return false;
        }
        const auto& a = *edits.terrainOriginal_;
        const auto& b = *edits.terrain_;
        const auto& ah = a.header; const auto& bh = b.header;
        if (ah.version != 11 || bh.version != 11 || ah.width != bh.width || ah.height != bh.height
            || ah.offset != bh.offset || ah.mainTileset != bh.mainTileset
            || ah.usesCustomTileset != bh.usesCustomTileset || ah.groundTilesets != bh.groundTilesets
            || ah.cliffTilesets != bh.cliffTilesets || a.vertices.size() != b.vertices.size()) return false;
        const auto& special = sourceResource.nativeSpecialAttributes_[0];
        const auto pathWidth = (ah.width - 1) * 4, pathHeight = (ah.height - 1) * 4;
        if (special.size() != cells || cells != std::size_t{pathWidth} * pathHeight) return false;
        std::size_t changes = 0;
        for (std::size_t i = 0; i < a.vertices.size(); ++i) {
            const auto& x = a.vertices[i]; const auto& y = b.vertices[i];
            if (x.groundHeightRaw != y.groundHeightRaw || x.waterHeightAndFlagsRaw != y.waterHeightAndFlagsRaw
                || x.cliffAndLayerRaw != y.cliffAndLayerRaw || ((x.textureAndFlagsRaw ^ y.textureAndFlagsRaw) & 0xf0)
                || ((x.variationRaw ^ y.variationRaw) & 0xe0) || x.extendedTextureLayout || y.extendedTextureLayout
                || x.textureFlagsExtensionRaw || y.textureFlagsExtensionRaw) return false;
            if (x.textureAndFlagsRaw == y.textureAndFlagsRaw && x.variationRaw == y.variationRaw) continue;
            if (++changes > 4096) return false; // 最多4096*1024覆盖检查，不另分配整图工作区。
            const auto vx = static_cast<std::uint32_t>(i % ah.width), vy = static_cast<std::uint32_t>(i / ah.width);
            // 55EE30→572800(a4=0)取顶点±1世界单位的chunk；572480每chunk四地格。
            const auto x0 = (vx ? (vx - 1) / 4 : 0) * 16;
            const auto y0 = (vy ? (vy - 1) / 4 : 0) * 16;
            const auto x1 = std::min(pathWidth, (vx / 4 + 1) * 16);
            const auto y1 = std::min(pathHeight, (vy / 4 + 1) * 16);
            for (auto py = y0; py < y1; ++py) for (auto px = x0; px < x1; ++px)
                if (special[std::size_t{py} * pathWidth + px] & 1) return false;
        }
        return true;
    };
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
        if (remaining < 16 || cells > (remaining - 16) / 4 || cropBytes > remaining - 16 - cells * 4) dirty.reset();
        else total += cropBytes;
    }
    std::vector<std::byte> unchangedNative;
    // 先完整验证原图；不通过 source & ~S 反推原版贡献，S可以与地形贡献重叠。
    {
        auto original = captured.value->GenerateNative(*edits.terrainOriginal_, TerrainNativeStage::Before, limits.maximumBytes - total);
        if (!original.Succeeded() || !original.value) return {{}, std::move(original.diagnostics)};
        if (original.value->size() != cells || savedIntent.size() != cells || intent.size() != cells)
            return Output::Failure(kSubsystem, "TERRAIN_PATHING_REBUILD_SHAPE", "原版通行重算与来源WPM或限制意图大小不一致。");
        if (!reserve(original.value->size()))
            return Output::Failure(kSubsystem, "TERRAIN_SAVE_PLAN_BUDGET", "旧通行重算超过保存计划预算。");
        const auto explainsSource = [&](const std::vector<std::byte>& generated) {
            for (std::size_t i = 0; i < cells; ++i)
                if ((oldWpm[i + 16] & std::byte{0xee}) != (generated[i] | savedIntent[i])) return false;
            return true;
        };
        if (!explainsSource(*original.value) && sourceResource.nativeSpecialCount_[0]) {
            const bool cacheEditEligible = loadedSpecialCacheEligible();
            std::size_t firstDifference = 0;
            while (firstDifference < cells && (oldWpm[firstDifference + 16] & std::byte{0xee})
                == ((*original.value)[firstDifference] | savedIntent[firstDifference])) ++firstDifference;
            const auto immediate = (*original.value)[firstDifference];
            original.value.reset(); // 重用已计费峰值，不能同时保留两份全图。
            original = resource.GenerateNativeForCache(*edits.terrainOriginal_, TerrainNativeStage::Before,
                limits.maximumBytes - total, true);
            if (!original.Succeeded() || !original.value) return {{}, std::move(original.diagnostics)};
            if (original.value->size() != cells)
                return Output::Failure(kSubsystem, "TERRAIN_PATHING_REBUILD_SHAPE", "载入缓存与完整源WPM形状不一致。");
            // 完整逐格验证同一来源和savedS；任意额外位继续走原拒绝。
            if (explainsSource(*original.value)) {
                if (!cacheEditEligible)
                    return Output::Failure(kSubsystem, "TERRAIN_PATHING_SPECIAL_CACHE_EDIT_UNSUPPORTED",
                        "整份源通行已匹配原版特殊地形初次载入缓存，但本次修改超出已支持的远区纯贴图更新范围，保留原图。"
                        + UnexplainedCell(edits.terrainOriginal_->header, firstDifference,
                            oldWpm[firstDifference + 16], immediate, savedIntent[firstDifference], SourceCellContext::RecognizedCache));
                resource.nativeLoadedSpecialCache_ = true;
            } else {
                // 缓存资格失败时仍定位即时重建的首个差异，不把缓存缺少的特殊贡献当成根因。
                return Output::Failure(kSubsystem, "TERRAIN_PATHING_SOURCE_UNEXPLAINED",
                    UnexplainedCell(edits.terrainOriginal_->header, firstDifference,
                        oldWpm[firstDifference + 16], immediate, savedIntent[firstDifference]));
            }
        }
        for (std::size_t i = 0; i < cells; ++i) {
            const auto expected = (*original.value)[i] | savedIntent[i];
            if ((oldWpm[i + 16] & std::byte{0xee}) != expected)
                return Output::Failure(kSubsystem, "TERRAIN_PATHING_SOURCE_UNEXPLAINED",
                    UnexplainedCell(edits.terrainOriginal_->header, i, oldWpm[i + 16], (*original.value)[i], savedIntent[i]));
        }
        if (dirty) unchangedNative = std::move(*original.value);
    }
    auto generated = Output::Success(std::move(unchangedNative));
    if (dirty) {
        auto crop = captured.value->GenerateNativeRegion(*edits.terrain_, TerrainNativeStage::After, *dirty, limits.maximumBytes - total);
        if (!crop.Succeeded() || !crop.value) return {{}, std::move(crop.diagnostics)};
        const auto fullWidth = std::size_t(edits.terrain_->header.width - 1) * 4;
        const auto rowBytes = std::size_t(dirty->x1 - dirty->x0) * 4, rows = std::size_t(dirty->y1 - dirty->y0) * 4;
        if (crop.value->size() != rowBytes * rows || generated.value->size() != cells)
            return Output::Failure(kSubsystem, "TERRAIN_PATHING_REBUILD_SHAPE", "区域原生通行与完整网格不一致。");
        for (std::size_t row = 0; row < rows; ++row)
            std::copy_n(crop.value->begin() + row * rowBytes, rowBytes,
                generated.value->begin() + (dirty->y0 * 4 + row) * fullWidth + dirty->x0 * 4);
    } else generated = captured.value->GenerateNative(*edits.terrain_, TerrainNativeStage::After, limits.maximumBytes - total);
    if (!generated.Succeeded() || !generated.value) return {{}, std::move(generated.diagnostics)};
    if (generated.value->size() != cells)
        return Output::Failure(kSubsystem, "TERRAIN_PATHING_REBUILD_SHAPE", "新通行重算与来源网格大小不一致。");
    if (!reserve(generated.value->size()) || !reserve(cells) || !reserve(oldWpm.size()))
        return Output::Failure(kSubsystem, "TERRAIN_SAVE_PLAN_BUDGET", "通行输出与保存后基线超过保存计划预算。");
    std::vector<std::byte> output(oldWpm);
    std::vector<std::byte> protectedSource(cells);
    for (std::size_t i = 0; i < cells; ++i) {
        output[i + 16] = (oldWpm[i + 16] & std::byte{0x11}) | (*generated.value)[i] | intent[i];
        protectedSource[i] = (*generated.value)[i] & std::byte{kPathingRestrictionBits};
    }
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
    {
        auto generated = resources.GenerateNative(*edits.terrainOriginal_, TerrainNativeStage::Before, limits.maximumBytes - total);
        if (!generated.Succeeded() || !generated.value) return {{}, std::move(generated.diagnostics)};
        if (generated.value->size() != oldCells || savedIntent.size() != oldCells)
            return Output::Failure(kSubsystem, "TERRAIN_PATHING_REBUILD_SHAPE", "扩裁G0与物理旧WPM或savedS不属于同一形状。");
        if (!reserve(generated.value->size()))
            return Output::Failure(kSubsystem, "TERRAIN_SAVE_PLAN_BUDGET", "扩裁旧通行核对超过保存预算。");
        for (std::size_t i = 0; i < oldCells; ++i) {
            if ((oldWpm[i + 16] & std::byte{0xee}) != ((*generated.value)[i] | savedIntent[i]))
                return Output::Failure(kSubsystem, "TERRAIN_PATHING_SOURCE_UNEXPLAINED",
                    UnexplainedCell(edits.terrainOriginal_->header, i, oldWpm[i + 16], (*generated.value)[i], savedIntent[i], SourceCellContext::ResizeUnexplained));
        }
    }
    auto generated = resources.GenerateNative(*edits.terrain_, TerrainNativeStage::After, limits.maximumBytes - total);
    if (!generated.Succeeded() || !generated.value) return {{}, std::move(generated.diagnostics)};
    if (generated.value->size() != newCells || intent.size() != newCells)
        return Output::Failure(kSubsystem, "TERRAIN_PATHING_REBUILD_SHAPE", "扩裁G1与新WPM或当前意图不属于同一形状。");
    if (!reserve(generated.value->size()) || !reserve(newCells) || !reserve(currentWpm.size()))
        return Output::Failure(kSubsystem, "TERRAIN_SAVE_PLAN_BUDGET", "扩裁新通行输出及保存基线超过预算。");
    // typed命令已按世界格迁移header、0x11、P、savedS和S；先核完整分层后才消费。
    // 禁止按当前数组索引读取不同shape的物理旧WPM。
    std::vector<std::byte> output(currentWpm), protectedSource(newCells);
    for (std::size_t i = 0; i < newCells; ++i) {
        output[i + 16] = (currentWpm[i + 16] & std::byte{0x11}) | (*generated.value)[i] | intent[i];
        protectedSource[i] = (*generated.value)[i] & std::byte{kPathingRestrictionBits};
    }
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
