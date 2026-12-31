#pragma once

#include "War3MapCore/MapArchiveSession.h"
#include "War3MapCore/MapData/TerrainPathingResources.h"
#include "War3MapCore/Workspace.h"

#include <array>
#include <span>

namespace War3Map { class MapDocument; }
namespace War3Map::Services { class TerrainMinimapSave; class TerrainPathingSave; class TerrainMinimapMarkers; class TerrainShadowBake; }

namespace War3Map::MapData {

class MapDataEditSession;
class TerrainPathingResources;

enum class TerrainSaveSourceState { Present, Missing, Unknown };
enum class TerrainSaveMemberAction { Preserve, WriteEdited, Reject };

struct TerrainSaveMemberPlan {
    std::string name;
    TerrainSaveSourceState sourceState = TerrainSaveSourceState::Unknown;
    std::optional<std::size_t> sourceBytes, outputBytes;
    std::optional<std::string> sourceSha256, outputSha256;
    // WriteEdited且output身份为空表示本计划已核准的明确删除，不等于Preserve。
    TerrainSaveMemberAction action = TerrainSaveMemberAction::Preserve;
    std::string reasonCode, reason;
};

struct TerrainSavePlanLimits {
    // 五个地形成员、十个范围/摆放/物编依赖、基线序列化核对与W3E/WPM
    // 输出的累计工作字节预算；只能收紧。
    std::size_t maximumBytes = 64u * 1024u * 1024u;
};

// Prepare验证通行不变、荒芜及本工程限制；PrepareForSave还从实际资源
// 判断等价替换，或按原版规则重算旧、新两份通行，只写进这次修改影响到的位；来源里规则解释不了的位照原样保留。
// SHD、MMP默认保留；小地图由Services自动生成或准确保护作者原图。
// 归档 Prepare 在同一已核来源的只读租约内按五个明确名字捕获，不依赖 listfile。
// 目录 Prepare 只使用已冻结快照；实际保存仍须执行 MapSaveService 的源租约检查。
// 调用方须串行排除会话写入。Result 成功表示计划完整，SaveGate 才表示地形门通过。
class TerrainSavePlan {
public:
    TerrainSavePlan(const TerrainSavePlan&) = default;
    TerrainSavePlan(TerrainSavePlan&&) noexcept = default;
    TerrainSavePlan& operator=(const TerrainSavePlan&) = default;
    TerrainSavePlan& operator=(TerrainSavePlan&&) noexcept = default;

    [[nodiscard]] static bool HasTerrainChanges(const MapDataEditSession& edits) noexcept;
    [[nodiscard]] static Result<TerrainSavePlan> Prepare(const MapArchiveSession& source,
        const MapDataEditSession& edits, const TerrainSavePlanLimits& limits = {});
    // 正常保存使用实际地图/游戏表验证或重建通行；缺少或改变的来源仍拒绝。
    [[nodiscard]] static Result<TerrainSavePlan> PrepareForSave(const MapArchiveSession& source,
        const MapDataEditSession& edits, const std::filesystem::path& gameRoot,
        const TerrainSavePlanLimits& limits = {});
    // 目录来源使用已捕获的完整快照；不读取或信任快照之外的磁盘内容。
    [[nodiscard]] static Result<TerrainSavePlan> Prepare(const WorkspaceSnapshot& source,
        const MapDataEditSession& edits, const TerrainSavePlanLimits& limits = {});
    [[nodiscard]] static Result<TerrainSavePlan> PrepareForSave(const WorkspaceSnapshot& source,
        const MapDataEditSession& edits, const std::filesystem::path& gameRoot,
        const TerrainSavePlanLimits& limits = {});

    [[nodiscard]] const std::string& SourceSha256() const noexcept { return sourceSha256_; }
    [[nodiscard]] std::uint64_t SessionIdentity() const noexcept { return sessionIdentity_; }
    [[nodiscard]] std::uint64_t Revision() const noexcept { return revision_; }
    [[nodiscard]] std::uint64_t TerrainSourceRevision() const noexcept { return terrainSourceRevision_; }
    // 固定顺序 W3E / WPM / SHD / MMP / war3mapMap.blp；Missing 与 Unknown 不混用。
    [[nodiscard]] const std::array<TerrainSaveMemberPlan, 5>& Members() const noexcept { return members_; }
    [[nodiscard]] std::span<const MemberReplacement> Replacements() const noexcept { return replacements_; }
    [[nodiscard]] const Status& SaveGate() const noexcept { return saveGate_; }
    [[nodiscard]] bool RebuiltPathing() const noexcept { return !nativePathingProtected_.empty(); }
    // 在最终派生阶段把本会话草稿WPM换成唯一已验证输出；不能覆盖调用者夹带的WPM。
    [[nodiscard]] Status InstallPathingOutput(const MapDataEditSession& edits,
        std::vector<MemberReplacement>& replacements) const;
    // 回读成功且前台修订核对通过后调用，一次提交整个新基线。
    // worker拥有独立会话，因此这里逐字核对来源、当前W3E/WPM和完整限制意图。
    [[nodiscard]] Status CommitSaved(MapDataEditSession& edits, const MapDocument& saved) const;
    [[nodiscard]] const std::vector<Diagnostic>& Diagnostics() const noexcept { return diagnostics_; }
    [[nodiscard]] bool RequiresNativeVerification() const noexcept { return terrainChanged_ || nativeDependenciesChanged_; }

    // 准备阶段检查原会话、修订和来源。最终列表可包含其它领域成员，但五个地形成员
    // 必须精确符合本计划，不能在脚本模板、导入或删除阶段夹带派生数据覆盖。
    [[nodiscard]] Status VerifyForSave(const MapDataEditSession& edits, std::string_view sourceSha256,
        std::span<const MemberReplacement> replacements, std::span<const std::string> removals = {}) const;
    // 后台执行只消费冻结身份，不借用活跃编辑会话；应在最终成员列表形成后、发布前调用。
    [[nodiscard]] Status VerifyFrozenOutput(std::string_view sourceSha256,
        std::span<const MemberReplacement> replacements, std::span<const std::string> removals = {}) const;
    // 仅写前复核真实G0；不能对原地保存后的新归档调用，也不以G1输出代替旧来源。
    [[nodiscard]] Status VerifySourceInputs(const MapArchiveSession& source,
        const TerrainSavePlanLimits& limits = {}) const;
    [[nodiscard]] Status VerifySourceInputs(const WorkspaceSnapshot& source,
        const TerrainSavePlanLimits& limits = {}) const;
    // 按明确名字独立回读五个成员的存在性和原字身份，包括未列在 listfile 中的成员。
    // limits仍是五成员累计读取字节帽，默认64MiB保持旧行为；共享保存单元可显式
    // 收紧并在其外层预收3×读取容量及固定散列/元数据工作。不表示native验证。
    [[nodiscard]] Status VerifyReadback(const MapArchiveSession& saved,
        const TerrainSavePlanLimits& limits = {}) const;

private:
    friend class Services::TerrainMinimapSave;
    friend class Services::TerrainPathingSave;
    friend class Services::TerrainMinimapMarkers;
    friend class Services::TerrainShadowBake;
    // 仅Services工厂可提供。只在既有原版重建分支按剩余额度捕获，
    // 不接受协议布尔、外部对象结论或任意输出字节。
    using NativeResourceCapture = std::function<Result<TerrainPathingResources>(
        const TerrainGridSnapshot&, const TerrainGridSnapshot&, const std::vector<std::byte>*, std::size_t)>;
    TerrainSavePlan() = default;
    // 仅可信恢复工厂核计划/epoch克隆共存峰值；共享owner保守重复计，溢出饱和。
    [[nodiscard]] std::size_t OwnedCapacityBytes() const noexcept;
    // 仅可信Services冷恢复工厂：历史固定结构与当前真实资源分开捕获。
    // 结果仍须对实际保存站逐成员/absence/P复核，不能用结构摘要冒充归档身份。
    [[nodiscard]] static Result<TerrainSavePlan> PrepareHistory(
        const MapDataEditSession& edits, const std::string& structuralSha,
        const TerrainPathingResources::HeightSourceReader& historyReader,
        const std::filesystem::path& gameRoot, const TerrainSavePlanLimits& limits,
        const NativeResourceCapture& nativeCapture);
    [[nodiscard]] static Result<TerrainSavePlan> PrepareArchive(const MapArchiveSession& source,
        const MapDataEditSession& edits, const TerrainSavePlanLimits& limits,
        const std::filesystem::path* gameRoot, const NativeResourceCapture* nativeCapture = nullptr,
        std::span<const MemberReplacement> finalMembers = {}, std::span<const std::string> finalRemovals = {},
        bool nativeDependenciesChanged = false);
    [[nodiscard]] static Result<TerrainSavePlan> PrepareWorkspace(const WorkspaceSnapshot& source,
        const MapDataEditSession& edits, const TerrainSavePlanLimits& limits,
        const std::filesystem::path* gameRoot, const NativeResourceCapture* nativeCapture = nullptr,
        std::span<const MemberReplacement> finalMembers = {}, std::span<const std::string> finalRemovals = {},
        bool nativeDependenciesChanged = false);
    [[nodiscard]] Status VerifyMissingMinimapEligibility(const MapDataEditSession& edits) const;
    [[nodiscard]] Status AdmitMissingMinimap(const MapDataEditSession& edits, std::vector<std::byte> generatedBytes);
    // 正常保存的自动小地图重建：仍受同一正式地形保存门和会话绑定约束，
    // 但允许源图已有非空 BLP，输出会精确替换该成员；不改变 WPM/SHD/MMP 资格。
    [[nodiscard]] Status AdmitGeneratedMinimap(const MapDataEditSession& edits, std::vector<std::byte> generatedBytes);
    [[nodiscard]] Status AdmitGeneratedMarkers(const MapDataEditSession& edits, std::vector<std::byte> generatedBytes);
    void KeepMarkers(); // 图标已经核对过、这次不写：不再提醒“没有重建”
    [[nodiscard]] Status AdmitGeneratedShadow(const MapDataEditSession& edits, std::span<const std::byte> generatedBytes);
    [[nodiscard]] static Result<TerrainSavePlan> Complete(TerrainSavePlan plan,
        const MapDataEditSession& edits, const TerrainSavePlanLimits& limits, std::size_t sourceBytes,
        const MapArchiveSession* source = nullptr, const std::filesystem::path* gameRoot = nullptr,
        const WorkspaceSnapshot* workspace = nullptr, const NativeResourceCapture* nativeCapture = nullptr,
        std::span<const MemberReplacement> finalMembers = {}, std::span<const std::string> finalRemovals = {});
    [[nodiscard]] Result<std::vector<std::byte>> RebuildPathing(const MapDataEditSession& edits,
        const MapArchiveSession* source, const WorkspaceSnapshot* workspace,
        const std::filesystem::path& gameRoot, const TerrainSavePlanLimits& limits, std::size_t& bytes,
        const NativeResourceCapture* nativeCapture);
    [[nodiscard]] Result<std::vector<std::byte>> RebuildResizePathing(const MapDataEditSession& edits,
        const TerrainSavePlanLimits& limits, std::size_t& bytes, std::size_t captureBudget, const NativeResourceCapture* nativeCapture);
    std::string sourceSha256_;
    std::uint64_t sessionIdentity_ = 0, revision_ = 0, terrainSourceRevision_ = 0;
    bool terrainChanged_ = false;
    // 仅Services可信工厂在实际source/final依赖比较后设置；不伪造笔刷或W3E净差。
    bool nativeDependenciesChanged_ = false;
    bool pathingInvariant_ = false;
    std::shared_ptr<const TerrainPathingResources> pathingResources_;
    std::vector<std::byte> nativePathingProtected_;
    std::string pathingDraftSha256_, pathingIntentSha256_;
    std::array<TerrainSaveMemberPlan, 5> members_;
    // 通行不变时冻结W3I、两DOO、七类native物编；普通DOO只允许已核对的Z变化。
    // 源身份与输出身份分别保存，最终列表与回读不能漏掉Z更新或夹带占地/范围变化。
    // 原十项索引保持；末两项冻结空间来源及absence，不能在扩裁发布时换入不同区域/镜头。
    std::array<TerrainSaveMemberPlan, 12> invariantMembers_;
    std::vector<MemberReplacement> replacements_;
    Status saveGate_;
    std::vector<Diagnostic> diagnostics_;
    std::size_t cumulativeBytes_ = 0, maximumBytes_ = 0;
};

} // namespace War3Map::MapData
