#pragma once

#include "War3MapCore/MapData/MapDataEditSession.h"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace War3Map::MapData {

// 世界视图、物体列表与未来 CLI/Agent 共用的摆放编辑。只经 MapDataEditSession 提交，一次调用是一个事务。
enum class PlacementFile : std::uint8_t { Units, Doodads }; // war3mapUnits.doo（单位/物品）或 war3map.doo

// 稳定标识：文件 + 序号 + rawcode + 创建编号必须同时吻合；删除/插入导致序号错位时判为过期，
// 不按 rawcode 或位置猜测替代对象。
struct PlacementId {
    PlacementFile file = PlacementFile::Units;
    std::uint32_t index = 0;
    std::string rawcode;
    std::int32_t creationId = 0;
    [[nodiscard]] bool operator==(const PlacementId&) const = default;
};
[[nodiscard]] PlacementId MakePlacementId(PlacementFile file, std::uint32_t index, const UnitPlacement& unit);
[[nodiscard]] PlacementId MakePlacementId(PlacementFile file, std::uint32_t index, const DoodadPlacement& doodad);

// 当前文档中的摆放（只读）；标识过期或文件不可用时失败。
[[nodiscard]] Result<PlacementTransform> FindPlacement(const MapDocument& document, const PlacementId& id);

struct PlacementMove {
    PlacementId id;
    std::array<float, 3> position{};
    std::optional<float> rotation; // 弧度；空表示不变
    std::optional<std::array<float, 3>> scale; // 三轴缩放；空表示不变，只用于装饰物/可破坏物
    std::optional<std::int32_t> variation;     // 第几种变化，从 0 数起；空表示不变，只用于装饰物/可破坏物
};
// 新建与变换共用的单轴缩放范围 (0, 1000]。
[[nodiscard]] bool ValidPlacementScale(float value) noexcept;

// 移动一个或多个摆放（可跨两个文件，仍为一个事务）。坐标须有限且 |v| <= 1e6。
// 起始位置（sloc）的坐标联动由 EditUnits 同一规则写入玩家设置。
[[nodiscard]] Status MovePlacements(MapDataEditSession& session, std::span<const PlacementMove> moves);
// 删除摆放；起始位置受 EditUnits 规则保护，不能删除。标识重复或过期时整体拒绝。
[[nodiscard]] Status DeletePlacements(MapDataEditSession& session, std::span<const PlacementId> ids);

// 新增摆放：rawcode、坐标等由调用方按物编默认值填好；创建编号取该文件现有最大值 + 1。
// 返回新摆放的标识（追加在文件末尾）。
[[nodiscard]] Result<PlacementId> AddUnitPlacement(MapDataEditSession& session, UnitPlacement placement);
[[nodiscard]] Result<PlacementId> AddDoodadPlacement(MapDataEditSession& session, DoodadPlacement placement);
// 一批同类完整记录只提交一次；创建编号由共用算法分配，忽略输入中的 creationId。
// 类型存在、贴地与地图边界由拥有真实物编/地形来源的上层命令验证。
using PlacementCreationRecords = std::variant<std::vector<UnitPlacement>, std::vector<DoodadPlacement>>;
[[nodiscard]] Result<std::vector<PlacementId>> AddPlacements(
    MapDataEditSession& session, const PlacementCreationRecords& records);
// 外部摆放清单的导入批次：单位与装饰物在同一修订中追加（一步撤销），两个文件各自续接创建编号。
// 记录校验与 AddPlacements 相同；两类合计 1..PlacementBatchMaximumRecords 条。
inline constexpr std::size_t PlacementBatchMaximumRecords = 100000;
[[nodiscard]] Result<std::vector<PlacementId>> AddPlacementBatch(MapDataEditSession& session,
    std::span<const UnitPlacement> units, std::span<const DoodadPlacement> doodads);

// 共用一个编号的几件东西。原版编辑器和脚本都按编号认，分不清是哪一件，所以有重复的表只能看。
struct RepeatedPlacement {
    std::int32_t creationId = 0;
    std::vector<PlacementId> rows; // 表里的先后
};
[[nodiscard]] std::vector<RepeatedPlacement> FindRepeatedPlacements(const MapDocument& document, PlacementFile file);
// 单位表或装饰物表已经读全，只差编号重复。
[[nodiscard]] bool OnlyRepeatedPlacements(const MapMemberState& member);
// 编辑、检查面板和地形工具遇到这样的表时说同一句话：为什么不能改、怎么解决。
[[nodiscard]] Status RepeatedPlacementStatus(MapDataKind kind);
// 每组留下一件，其余换成没用过的编号：两个文件一次提交、一步撤销，返回换了几件。
// inUse 回答“触发器按名字用到了这一件吗”。同一种东西名字相同，脚本里后创建的那件才是触发器拿到的，所以留最后一件；
// 种类不同时留被用到的那件，两件以上都被用到就不改，说明是哪个编号。
[[nodiscard]] Result<std::size_t> RenumberRepeatedPlacements(MapDataEditSession& session,
    const std::function<bool(const PlacementId&)>& inUse = {});

// 按同一世界坐标偏移复制最多 4096 个单位/物品/装饰物/可破坏物，可跨两个文件。
// 所有身份、坐标、创建编号及起始位置规则先校验，再一次提交；返回标识与请求顺序一致。
// sloc 不可复制。其余完整字段（所属玩家、随机单位、掉落、物品和技能等）原样保留。
[[nodiscard]] Result<std::vector<PlacementId>> CopyPlacements(MapDataEditSession& session,
    std::span<const PlacementId> ids, std::array<float, 3> offset);
// 一起编辑时把别人增删改过的行写进来：source 是会话当前的快照，units / doodads 是改好的整张表（空指针表示不动），
// lineage 写明原来每一行去了哪里。起始位置等规则与其他摆放编辑相同。
[[nodiscard]] Status ReplacePlacementRows(MapDataEditSession& session, const MapDocument& source,
    const UnitPlacements* units, const DoodadPlacements* doodads, std::vector<PlacementRowLineage> lineage);

namespace detail {
// UI、保存与 prepared facade 共用唯一摆放算法；仅在来源/预算预检后构造副本。
struct PlacementEditCandidate {
    std::optional<UnitPlacements> units;
    std::optional<DoodadPlacements> doodads;
    std::vector<PlacementRowLineage> lineage;
    std::vector<PlacementId> newIds;
};
[[nodiscard]] Result<PlacementEditCandidate> PreparePlacementMoves(
    const MapDocument& document, std::span<const PlacementMove> moves);
[[nodiscard]] Result<PlacementEditCandidate> PreparePlacementCopies(
    const MapDocument& document, std::span<const PlacementId> ids, std::array<float, 3> offset);
[[nodiscard]] Result<PlacementEditCandidate> PreparePlacementCreations(
    const MapDocument& document, const PlacementCreationRecords& records);
[[nodiscard]] Result<PlacementEditCandidate> PreparePlacementBatch(const MapDocument& document,
    std::span<const UnitPlacement> units, std::span<const DoodadPlacement> doodads);
[[nodiscard]] Result<PlacementEditCandidate> PreparePlacementDeletions(
    const MapDocument& document, std::span<const PlacementId> ids);
}

// 区域与镜头：序号与名称（区域另核创建编号）同时吻合才修改，否则判为过期。
struct RegionId {
    std::uint32_t index = 0;
    std::string name;
    std::int32_t creationNumber = 0;
    [[nodiscard]] bool operator==(const RegionId&) const = default;
};
struct CameraId {
    std::uint32_t index = 0;
    std::string name;
    [[nodiscard]] bool operator==(const CameraId&) const = default;
};
[[nodiscard]] RegionId MakeRegionId(std::uint32_t index, const RegionRecord& region);
[[nodiscard]] CameraId MakeCameraId(std::uint32_t index, const CameraRecord& camera);
// 新区域用的创建编号；用尽时为空。
[[nodiscard]] std::optional<std::int32_t> NextRegionNumber(const MapDocument& document);
// 创建者显式提供完整经典记录；不推断原版默认镜头/区域属性。名称与创建编号须唯一。
[[nodiscard]] Result<RegionId> AddRegion(MapDataEditSession& session, RegionRecord record);
[[nodiscard]] Result<CameraId> AddCamera(MapDataEditSession& session, CameraRecord record);
// 区域边界须有限、|v| <= 1e6、left < right、bottom < top；不做网格吸附（由调用方决定）。
[[nodiscard]] Status SetRegionBounds(MapDataEditSession& session, const RegionId& id,
    float left, float bottom, float right, float top);
// 只改镜头目标点 XY，其余镜头参数不变。
[[nodiscard]] Status SetCameraTarget(MapDataEditSession& session, const CameraId& id, float x, float y);

} // namespace War3Map::MapData
