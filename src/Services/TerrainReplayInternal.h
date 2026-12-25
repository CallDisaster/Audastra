#pragma once

#include "War3MapCore/MapData/TerrainSavePlan.h"
#include "War3MapCore/MapData/TerrainWorkBudget.h"
#include "War3MapCore/Services/TerrainPathingSave.h"
#include "War3MapCore/Services/TerrainSessionResources.h"

#include <algorithm>

// 仅Services实现使用。回调由同一来源工厂封闭构造，不暴露给协议或工程数据。
namespace War3Map::Services::TerrainReplayDetail {

using MemberReader = std::function<Result<std::vector<ArchiveExactMember>>(
    std::span<const std::string>, const ArchiveExactMemberLimits&)>;

struct ResourceSource {
    std::function<Result<MapData::TerrainPathingResources>(const MapData::TerrainGridSnapshot&,
        const MapData::TerrainGridSnapshot&, const MapData::DoodadPlacements&, bool, std::size_t)> water;
    std::function<Result<MapData::TerrainPathingResources>(const MapData::TerrainGridSnapshot&,
        const MapData::TerrainGridSnapshot&, const std::vector<std::byte>*, std::size_t)> native;
    std::function<Status(const MapData::TerrainPathingResources&, std::size_t)> verify;
    std::function<Result<MapData::TerrainResizeResources>(const MapData::MapDataEditSession&,
        const MapData::TerrainResizeLimits&)> resize;
    std::function<Status(const MapData::TerrainResizeResources&, const MapData::TerrainResizeLimits&)> verifyResize;
    std::function<Result<TerrainSessionResources>(const MapData::MapDataEditSession&, std::size_t)> current;

    // 仅本内部结构可把真实工厂绑定的reader与冻结typed会话交给当前结构桥。
    [[nodiscard]] static Result<TerrainSessionResources> CaptureCurrent(const MemberReader& reader,
        const MapData::MapDataEditSession& session, const std::filesystem::path& gameRoot, std::size_t maximumBytes);
};

struct Accounting {
    TerrainReplayLimits limits;
    std::size_t ownedResources = 0, work = 0, historyBytes = 0;
    // 读一次规则的额度和落笔时一样：带着摆放一起解析，比保存计划的额度大得多。给小了，落得下的笔划重开时就恢复不了。
    [[nodiscard]] std::size_t CaptureBytes() const noexcept {
        return std::min(MapData::TerrainParsePeakBytes(MapData::TerrainSavePlanLimits{}.maximumBytes), limits.maximumResourceBytes - ownedResources);
    }
    // 解析用的内存读完就放，和已经留下的合起来不超过总额就行；留到最后核对的才逐笔相加。
    [[nodiscard]] bool Retain(std::size_t capture, std::size_t owned) noexcept {
        const auto left = limits.maximumResourceBytes - ownedResources;
        if (capture > left || owned > left) return false;
        ownedResources += owned; return true;
    }
};

// 重放停下来，只是因为哪一层的额度用完：草稿还能完整打开，只是没有撤销。混着别的错误，就是历史和地图对不上，不能放过。
// 每一层都有自己的额度，错误码大多以 _BUDGET 或 _BUDGET_EXCEEDED 结尾，按结尾认；逐个列名字总会漏，漏了工程就打不开。
// 还有几种 _MEMORY_LIMIT、_BYTE_LIMIT，一张图正常走不到，还没有算进来。
[[nodiscard]] inline bool OnlyOutOfBudget(std::span<const Diagnostic> diagnostics) {
    bool found = false;
    for (const auto& item : diagnostics) {
        if (item.severity != DiagnosticSeverity::Error) continue;
        found = item.code.ends_with("_BUDGET") || item.code.ends_with("_BUDGET_EXCEEDED") || item.code == "EXACT_MEMBER_LIMIT";
        if (!found) return false;
    }
    return found;
}

struct DraftPreparation {
    TerrainReplayLimits remaining;
    std::size_t descriptionBytes = 0, descriptionWork = 0;
    std::vector<MapData::TerrainStrokeIntent> intents;
};

[[nodiscard]] Result<DraftPreparation> PrepareDraft(const MapDocument& original,
    const MapData::MapDataEditSession& expected, const MapData::TerrainStrokeJournal& journal,
    const TerrainReplayLimits& limits);
[[nodiscard]] Status FinishDraft(TerrainReplayCandidate& candidate,
    const MapData::MapDataEditSession& expected, const DraftPreparation& preparation);
[[nodiscard]] bool SourceMatches(const MapDocument& original, std::span<const std::byte> terrain,
    std::span<const std::byte> pathing, std::span<const ArchiveExactMember> actual);
// 核对每笔规则捕获时的来源现在还是原样；sessions与owners逐项对应。
// 几十笔悬崖和水通常读的是同一份规则，来源逐项相同的只核一次。
[[nodiscard]] Status VerifyOwners(const ResourceSource& source, std::span<const MapData::TerrainPathingResources> owners,
    std::span<const std::shared_ptr<const TerrainSessionResources>> sessions);
[[nodiscard]] Result<std::vector<MapData::TerrainPathingResources>> Replay(const ResourceSource& source,
    MapData::MapDataEditSession& candidate, const MapData::TerrainGridSnapshot& sourceTerrain,
    std::size_t pathingBytes, std::span<const MapData::TerrainStrokeIntent> strokes,
    const std::filesystem::path& gameRoot, Accounting& accounting, const std::string& sourceSha,
    const MapData::TerrainStrokeJournal* journal,
    std::vector<MapData::MapDataEditSession::EditReceipt>* receipts,
    std::vector<MapData::TerrainResizeResources>* resizeOwners = nullptr,
    std::vector<std::shared_ptr<const TerrainSessionResources>>* sessionOwners = nullptr);
[[nodiscard]] Result<TerrainReplayCandidate> CreateReplay(const ResourceSource& source,
    const MapDocument& original, std::span<const std::byte> terrain, std::span<const std::byte> pathing,
    std::span<const MapData::TerrainStrokeIntent> strokes, const std::filesystem::path& gameRoot,
    const TerrainReplayLimits& limits, const std::string& sha, const MemberReader& reader,
    const MapData::TerrainStrokeJournal* journal = nullptr, Accounting* accounting = nullptr,
    bool atHistoryOrigin = false);

} // namespace War3Map::Services::TerrainReplayDetail
