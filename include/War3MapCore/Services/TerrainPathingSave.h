#pragma once

#include "War3MapCore/MapData/TerrainPatchCodec.h"
#include "War3MapCore/MapData/TerrainSavePlan.h"
#include "War3MapCore/MapData/TerrainResizeResources.h"

#include <optional>

namespace War3Map::Services {

class TerrainSessionResources;
class PreparedTerrainEdit;
struct TerrainRealtimeBinding;

struct TerrainReplayLimits {
    // 只能收紧。资源owner保留到最终复核；工作与历史按序列累计，候选另核临时峰值。
    // 资源算的是留到最后的那些，加上正在读的一笔解析时的峰值（TerrainParsePeakBytes，和落笔时一样）。
    // 工作量是保守计数：扩裁过的图每一笔都要把整份摆放按几十倍算一遍，几万个装饰物、上百笔就是几十 GiB。
    // 这两项只防失控，没扩裁过的图画得出来的都要放得下；扩裁过的，每一笔都留着一份解析好的摆放（按表的 32 倍计），
    // 几万个装饰物的图画到一百笔上下会用完资源。候选不是：装饰物很多、又一直跟着地面走的长历史，会先把它用完。
    // 哪一项用完都不丢内容：工程照样完整打开，只是地形的撤销记录没有了。
    std::size_t maximumResourceBytes = std::size_t{8} << 30;
    std::size_t maximumWork = std::size_t{64} << 30;
    std::size_t maximumCandidateBytes = 512u * 1024u * 1024u;
};

struct TerrainReplayCandidate {
    std::unique_ptr<MapData::MapDataEditSession> session;
    std::vector<MapData::TerrainPathingResources> waterOwners;
    std::vector<MapData::MapDataEditSession::EditReceipt> receipts;
    std::size_t currentIndex = 0;
    std::optional<std::size_t> savedIndex = 0;
    std::vector<MapData::TerrainResizeResources> resizeOwners;
    // 仅内部CreateReplay/History使用，与waterOwners逐项对应；公共工厂最终
    // 复核后清空，不让借用历史读取视图的闭包越过本次恢复调用的生命周期。
    std::vector<std::shared_ptr<const TerrainSessionResources>> sessionOwners;
};

// Qt、CLI和MCP共用的薄适配：Core捕获实际来源，ObjectData读取严格typed覆盖，
// 仍由同一个TerrainSavePlan逐格验证旧WPM、安装输出和核对最终回读。
class TerrainPathingSave {
public:
    // 仅宿主绑定真实来源；闭包只持有不可变来源和配置，不借用Qt工程。
    static void BindRealtimePathing(MapData::MapDataEditSession& edits,
        std::shared_ptr<const MapArchiveSession> source, const std::filesystem::path& gameRoot,
        std::size_t maximumBytes = 64u * 1024u * 1024u,
        std::vector<MemberReplacement> finalMembers = {});
    static void BindRealtimePathing(MapData::MapDataEditSession& edits,
        const WorkspaceSnapshot& source, const std::filesystem::path& gameRoot,
        std::size_t maximumBytes = 64u * 1024u * 1024u,
        std::vector<MemberReplacement> finalMembers = {});
    // 仅用于尚未发布的目录重放候选：重放的整个笔画序列是外层事务，查询层随候选发布。
    // 不消费编辑修订或改变保存资格；源漂移/预算失败时外层须丢弃整个候选。
    [[nodiscard]] static Status RefreshRealtimePathing(MapData::MapDataEditSession& candidate,
        const WorkspaceSnapshot& source, const std::filesystem::path& gameRoot,
        std::size_t maximumBytes = 64u * 1024u * 1024u);
    [[nodiscard]] static Result<PreparedTerrainEdit> WithRealtimeCandidate(
        const PreparedTerrainEdit& prepared, const MapData::MapDataEditSession& current,
        const MapData::MapDataEditSession& candidate, std::size_t maximumBytes = 64u * 1024u * 1024u);
    // worker入口，输入必须是GUI已经冻结的会话。只准备候选，不修改活动会话。
    [[nodiscard]] static Result<std::shared_ptr<const MapArchiveSession>> CaptureRealtimeReadSource(
        const MapData::MapDataEditSession& frozen);
    [[nodiscard]] static bool NeedsRealtimePathing(const MapData::MapDataEditSession& current,
        const PreparedTerrainEdit& prepared) noexcept;
    [[nodiscard]] static Result<MapData::MapDataEditSession::PreparedTerrainEdit> CompleteRealtimeTerrainEdit(
        const MapData::MapDataEditSession& frozen, const MapData::MapDataEditSession::PreparedTerrainEdit& geometry,
        std::shared_ptr<const MapArchiveSession> readSource = {}, std::size_t additionalOwnedBytes = 0);
    [[nodiscard]] static Result<PreparedTerrainEdit> CompleteRealtimeTerrainEdit(
        const MapData::MapDataEditSession& frozen, const PreparedTerrainEdit& geometry,
        std::shared_ptr<const MapArchiveSession> readSource = {}, std::size_t additionalOwnedBytes = 0);
    // 既有槽替换与Ground表尾追加调用Core同一命令；实际source、规则winner和当前DOO捕获成功才记录FTJ6。
    // 调用方应在worker冻结来源和修订；此函数会读取来源与游戏表，不宜在GUI线程调用。
    [[nodiscard]] static Result<MapData::TerrainStrokeResult> EditTextureSlot(const MapArchiveSession& source,
        MapData::MapDataEditSession& edits, MapData::TerrainTextureTable table, std::uint32_t slot,
        const std::string& rawcode, const std::filesystem::path& gameRoot, std::size_t maximumBytes = 64u * 1024u * 1024u);
    [[nodiscard]] static Result<MapData::TerrainStrokeResult> EditTextureSlot(const WorkspaceSnapshot& source,
        MapData::MapDataEditSession& edits, MapData::TerrainTextureTable table, std::uint32_t slot,
        const std::string& rawcode, const std::filesystem::path& gameRoot, std::size_t maximumBytes = 64u * 1024u * 1024u);
    [[nodiscard]] static Result<MapData::MapDataEditSession::PreparedTerrainEdit> PrepareTextureSlot(const MapArchiveSession& source,
        const MapData::MapDataEditSession& edits, MapData::TerrainTextureTable table, std::uint32_t slot,
        const std::string& rawcode, const std::filesystem::path& gameRoot, std::size_t maximumBytes = 64u * 1024u * 1024u);
    [[nodiscard]] static Result<MapData::MapDataEditSession::PreparedTerrainEdit> PrepareTextureSlot(const WorkspaceSnapshot& source,
        const MapData::MapDataEditSession& edits, MapData::TerrainTextureTable table, std::uint32_t slot,
        const std::string& rawcode, const std::filesystem::path& gameRoot, std::size_t maximumBytes = 64u * 1024u * 1024u);
    // journal持typed意图/身份和有界普通DOO中段；实际来源、资源及私有special谱系仍从owned replay重建。
    [[nodiscard]] static Result<MapData::TerrainStrokeJournal> CaptureJournal(const MapArchiveSession& source,
        const MapData::MapDataEditSession& edits);
    [[nodiscard]] static Result<MapData::TerrainStrokeJournal> CaptureJournal(const WorkspaceSnapshot& source,
        const MapData::MapDataEditSession& edits);
    // Prepare冻结前缀和无Undo历史的只读基线；worker实际读取source后补齐来源身份。
    [[nodiscard]] static Result<MapData::TerrainStrokeJournal> CaptureJournal(const MapArchiveSession& source,
        const MapData::MapDataEditSession& frozenBaseline, MapData::TerrainStrokeJournal prefix);
    [[nodiscard]] static Result<MapData::TerrainStrokeJournal> CaptureJournal(const WorkspaceSnapshot& source,
        const MapData::MapDataEditSession& frozenBaseline, MapData::TerrainStrokeJournal prefix);
    [[nodiscard]] static Result<TerrainReplayCandidate> RestoreJournal(const MapArchiveSession& source,
        const MapDocument& original, std::span<const std::byte> terrain, std::span<const std::byte> pathing,
        const MapData::TerrainStrokeJournal& journal, const MapData::MapDataEditSession& expectedDraft,
        const std::filesystem::path& gameRoot, const TerrainReplayLimits& limits = {});
    [[nodiscard]] static Result<TerrainReplayCandidate> RestoreJournal(const WorkspaceSnapshot& source,
        const MapDocument& original, std::span<const std::byte> terrain, std::span<const std::byte> pathing,
        const MapData::TerrainStrokeJournal& journal, const MapData::MapDataEditSession& expectedDraft,
        const std::filesystem::path& gameRoot, const TerrainReplayLimits& limits = {});
    // 从实际来源重新构造独立候选；失败不返回部分会话，不接收活动会话。
    // 1..128笔/累计4096点；每笔水刷均重新捕获实际资源和当前DOO，不接受输出身份。
    [[nodiscard]] static Result<TerrainReplayCandidate> ReplayStrokes(
        const MapArchiveSession& source, const MapDocument& original,
        std::span<const std::byte> terrain, std::span<const std::byte> pathing, std::span<const MapData::TerrainStrokeIntent> strokes,
        const std::filesystem::path& gameRoot, const TerrainReplayLimits& limits = {});
    [[nodiscard]] static Result<TerrainReplayCandidate> ReplayStrokes(
        const WorkspaceSnapshot& source, const MapDocument& original,
        std::span<const std::byte> terrain, std::span<const std::byte> pathing, std::span<const MapData::TerrainStrokeIntent> strokes,
        const std::filesystem::path& gameRoot, const TerrainReplayLimits& limits = {});
    // 有最终成员时分别从真实source解释旧WPM、从canonical最终覆盖视图重建新WPM。
    // 删除在地图层明确缺失后才回退游戏；重复/覆盖删除冲突拒绝。最终列表须完整包含会话W3E/DOO修改。
    [[nodiscard]] static Result<MapData::TerrainSavePlan> PrepareForSave(const MapArchiveSession& source,
        const MapData::MapDataEditSession& edits, const std::filesystem::path& gameRoot,
        const MapData::TerrainSavePlanLimits& limits = {},
        std::span<const MemberReplacement> finalMembers = {}, std::span<const std::string> finalRemovals = {});
    [[nodiscard]] static Result<MapData::TerrainSavePlan> PrepareForSave(const WorkspaceSnapshot& source,
        const MapData::MapDataEditSession& edits, const std::filesystem::path& gameRoot,
        const MapData::TerrainSavePlanLimits& limits = {},
        std::span<const MemberReplacement> finalMembers = {}, std::span<const std::string> finalRemovals = {});
    // 所有保存入口在最终成员冻结后调用，独立于小地图保留策略。没有地形净差时，
    // 只按真实source/final静态通行依赖决定是否重建；nullopt表示本次已证无相关变化。
    // 不创建临时编辑会话；相关变化必须提供原宿主已附入真实W3E/WPM的冻结会话。
    [[nodiscard]] static Result<std::optional<MapData::TerrainSavePlan>> PrepareFinalForSave(
        const MapArchiveSession& source, const MapData::MapDataEditSession* frozenEdits,
        const std::filesystem::path& gameRoot, const MapData::TerrainSavePlanLimits& limits = {},
        std::span<const MemberReplacement> finalMembers = {}, std::span<const std::string> finalRemovals = {});
    [[nodiscard]] static Result<std::optional<MapData::TerrainSavePlan>> PrepareFinalForSave(
        const WorkspaceSnapshot& source, const MapData::MapDataEditSession* frozenEdits,
        const std::filesystem::path& gameRoot, const MapData::TerrainSavePlanLimits& limits = {},
        std::span<const MemberReplacement> finalMembers = {}, std::span<const std::string> finalRemovals = {});
    // nullopt的写前复核：用同一实际来源重新检查最终列表。出现相关差就拒绝，
    // 不在写前临时重建；后续MMP/MapBLP/SHD的独立派生输出不会改变静态通行依赖。
    [[nodiscard]] static Status VerifyUnchangedFinalInputs(const MapArchiveSession& source,
        const MapData::MapDataEditSession* frozenEdits, const std::filesystem::path& gameRoot,
        const MapData::TerrainSavePlanLimits& limits = {},
        std::span<const MemberReplacement> finalMembers = {}, std::span<const std::string> finalRemovals = {});
    [[nodiscard]] static Status VerifyUnchangedFinalInputs(const WorkspaceSnapshot& source,
        const MapData::MapDataEditSession* frozenEdits, const std::filesystem::path& gameRoot,
        const MapData::TerrainSavePlanLimits& limits = {},
        std::span<const MemberReplacement> finalMembers = {}, std::span<const std::string> finalRemovals = {});
    [[nodiscard]] static Result<MapData::TerrainPathingResources> CaptureNative(const MapArchiveSession& source,
        const MapData::TerrainGridSnapshot& before, const MapData::TerrainGridSnapshot& after,
        const std::filesystem::path& gameRoot, std::size_t maximumBytes, const std::vector<std::byte>* currentDoodads = nullptr);
    [[nodiscard]] static Result<MapData::TerrainPathingResources> CaptureNative(const WorkspaceSnapshot& source,
        const MapData::TerrainGridSnapshot& before, const MapData::TerrainGridSnapshot& after,
        const std::filesystem::path& gameRoot, std::size_t maximumBytes, const std::vector<std::byte>* currentDoodads = nullptr);
    [[nodiscard]] static Result<MapData::TerrainPathingResources> CaptureWaterBrushRules(const MapArchiveSession& source,
        const MapData::TerrainGridSnapshot& sourceTerrain, const MapData::TerrainGridSnapshot& currentTerrain,
        const MapData::DoodadPlacements& currentDoodads, const std::filesystem::path& gameRoot,
        bool enforceWaterLimits, std::size_t maximumBytes);
    [[nodiscard]] static Result<MapData::TerrainPathingResources> CaptureWaterBrushRules(const WorkspaceSnapshot& source,
        const MapData::TerrainGridSnapshot& sourceTerrain, const MapData::TerrainGridSnapshot& currentTerrain,
        const MapData::DoodadPlacements& currentDoodads, const std::filesystem::path& gameRoot,
        bool enforceWaterLimits, std::size_t maximumBytes);
    [[nodiscard]] static Result<TerrainPatch> Seal(const MapDocument& original,
        std::span<const std::byte> terrain, std::span<const std::byte> pathing,
        const WorkspaceSnapshot& source, const MapData::MapDataEditSession& current,
        std::span<const MapData::TerrainStrokeIntent> strokes, const std::filesystem::path& gameRoot = {});

private:
    static void InstallRealtimeBinding(MapData::MapDataEditSession& edits,
        std::shared_ptr<const TerrainRealtimeBinding> binding);
    using HistoryMemberReader = std::function<Result<std::vector<ArchiveExactMember>>(
        std::span<const std::string>, const ArchiveExactMemberLimits&)>;
    [[nodiscard]] static Result<TerrainReplayCandidate> RestoreHistoryJournal(
        const MapDocument& original, std::span<const std::byte> terrain, std::span<const std::byte> pathing,
        const MapData::TerrainStrokeJournal& journal, const MapData::MapDataEditSession& expectedDraft,
        const std::filesystem::path& gameRoot, const TerrainReplayLimits& limits,
        const std::string& sourceSha, const HistoryMemberReader& physicalReader);
    // 仅本类实际source/final探测结果能进入此分支；外部接口不接收相关性布尔。
    [[nodiscard]] static Result<MapData::TerrainSavePlan> PrepareWithDependencyDelta(const MapArchiveSession& source,
        const MapData::MapDataEditSession& edits, const std::filesystem::path& gameRoot,
        const MapData::TerrainSavePlanLimits& limits, std::span<const MemberReplacement> finalMembers,
        std::span<const std::string> finalRemovals, bool nativeDependenciesChanged);
    [[nodiscard]] static Result<MapData::TerrainSavePlan> PrepareWithDependencyDelta(const WorkspaceSnapshot& source,
        const MapData::MapDataEditSession& edits, const std::filesystem::path& gameRoot,
        const MapData::TerrainSavePlanLimits& limits, std::span<const MemberReplacement> finalMembers,
        std::span<const std::string> finalRemovals, bool nativeDependenciesChanged);
    using RealtimePlanFactory = std::function<Result<MapData::TerrainSavePlan>(
        const MapData::MapDataEditSession&, const MapData::TerrainSavePlanLimits&)>;
    using RealtimeVerifier = std::function<Status(const MapData::TerrainSavePlan&,
        const MapData::TerrainSavePlanLimits&)>;
    [[nodiscard]] static Result<std::shared_ptr<const std::vector<std::byte>>> CaptureRealtimeLayer(
        const MapData::MapDataEditSession& edits, const RealtimePlanFactory& plan,
        const RealtimeVerifier& verify, std::size_t maximumBytes, std::size_t& retained,
        std::function<Status()>& verifySources);
    static void BindRealtimeBuilder(MapData::MapDataEditSession& edits,
        RealtimePlanFactory plan, RealtimeVerifier verify, std::size_t maximumBytes);
    [[nodiscard]] static Result<MapData::MapDataEditSession::RealtimePathingResult> PrepareRealtimePathing(
        const MapData::MapDataEditSession& edits, const MapData::MapDataEditSession::PreparedTerrainEdit& prepared,
        const RealtimePlanFactory& plan, const RealtimeVerifier& verify, std::size_t maximumBytes);
};

} // namespace War3Map::Services
