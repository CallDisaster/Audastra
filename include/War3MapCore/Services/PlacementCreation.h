#pragma once

#include "War3MapCore/MapData/PlacementEditing.h"
#include "War3MapCore/MapData/TerrainPathingResources.h"
#include "War3MapCore/MapData/TerrainPointQuery.h"
#include "War3MapCore/Services/ObjectCommands.h"

#include <functional>

namespace War3Map::Trigger { class TriggerDocument; }

namespace War3Map::Services {

using NewPlacementRecord = std::variant<MapData::UnitPlacement, MapData::DoodadPlacement>;

// 编辑器既有的经典格式默认字段；界面预览与正式新建共用，不从模型外观猜地图记录。
// 调用方须先确认 type 是 Unit/Item/Doodad/Destructable，坐标为地图记录中的绝对高度。
[[nodiscard]] NewPlacementRecord MakeDefaultPlacement(ObjectData::ObjectType type, const std::string& rawcode,
    std::int32_t owner, const std::array<float, 3>& position);

// 物编给新摆放定的姿势。写了固定朝向的可破坏物（多数桥、门）只有那一个朝向，游戏不理会地图里存的值；
// 装饰物的固定朝向只用来定新摆放的角度，游戏是否理会地图里存的值还没有核实。
// 允许的缩放范围不含 1 时取离 1 最近的边界。
struct PlacementTypePose {
    float facingRadians = 4.71238898f;
    bool fixedFacing = false;
    float scale = 1;
    float scaleMinimum = 1, scaleMaximum = 1; // 物编允许的缩放范围
    bool randomScale = false;                 // 物编的“可以放置随机比例”，且范围不是一个数
    std::uint32_t variations = 1;             // 装饰物和可破坏物有几种变化
    [[nodiscard]] bool operator==(const PlacementTypePose&) const = default;
};
[[nodiscard]] PlacementTypePose ReadPlacementTypePose(std::span<const ObjectFieldRow> fields);
[[nodiscard]] PlacementTypePose ReadPlacementTypePose(const ObjectCommandContext& context, const std::string& rawcode);

// 新放一个装饰物或可破坏物时的样子。随机的取法和原版编辑器一样：朝向取整度数，大小在物编允许的范围里取、三轴相同。
struct PlacementLook {
    std::uint32_t variation = 0; // 第几种变化，从 0 数起
    float facingRadians = 4.71238898f;
    float scale = 1;
    [[nodiscard]] bool operator==(const PlacementLook&) const = default;
};
struct RandomPlacementParts { bool variation = true, facing = true, scale = true; };
// 不随机的部分：变化用给的那一种（超出时取最后一种），朝向和大小按物编。固定朝向、不许随机大小的类型始终按物编。
[[nodiscard]] PlacementLook ChoosePlacementLook(const PlacementTypePose& pose, const RandomPlacementParts& random,
    std::uint32_t variation, std::uint64_t seed);

struct PlacementCreateRequest {
    ObjectData::ObjectType type = ObjectData::ObjectType::Unit;
    std::string rawcode;
    MapData::TerrainStrokePoint point;
    float heightOffset = 0; // 相对当前原始地面的地图记录偏移；不是物编 moveHeight。
    std::optional<float> facingRadians;         // 空则按物编；固定朝向的类型始终按物编
    std::optional<std::array<float, 3>> scale;  // 空则按物编
    std::int32_t variation = 0;
    std::optional<std::int32_t> owner, heroLevel, hitPointsPercent, mana;
    // 本步接受独立内联掉落组；不猜或创建 W3I 的随机掉落表。
    std::vector<MapData::PlacementItemSet> itemSets;
};

// 工具按“离地多高”放东西时取地高。平地直接算；坡道的地高还要看游戏规则里的最高悬崖层，落在坡道上才去读，
// 读过就记住，一次调用里的多个点共用。规则读不到时样本照旧标成近似，由调用方拒绝，不拿近似值当地面。
class PlacementGround {
public:
    using ReadRules = std::function<Result<MapData::TerrainPathingResources>(std::uint8_t tileset)>;
    explicit PlacementGround(ReadRules read) : read_(std::move(read)) {}
    [[nodiscard]] Result<MapData::TerrainPointSample> Sample(const MapData::MapDataEditSession& session,
        const MapData::TerrainStrokePoint& point);
private:
    ReadRules read_;
    bool tried_ = false;
    std::optional<std::uint8_t> level_;
};

// 物编来源里是否有这个类型（同一父链/标准来源验证）；新建摆放与散布共用。
[[nodiscard]] Status PlacementTypeExists(const ObjectCommandContext& context, const std::string& rawcode);

// 共用编号的摆放换成新编号（规则见 MapData::RenumberRepeatedPlacements），返回换了几个。
// 触发器的语句和手写代码按 gg_unit_、gg_item_、gg_dest_ 名字用到的那一个保留原来的编号。
[[nodiscard]] Result<std::size_t> RenumberRepeatedPlacements(MapData::MapDataEditSession& session, const Trigger::TriggerDocument* triggers);

// source 来自可信宿主当前物编目录；sample 来自同修订 InspectTerrainPoint，必须和请求点相同。
// drops 只在确有掉落时提供，借用真实 Item 目录，不能用调用方声称“类型存在”的布尔值替代。
[[nodiscard]] Result<NewPlacementRecord> PreparePlacementCreation(const PlacementCreateRequest& request,
    const ObjectCommandContext& source, const MapData::TerrainPointSample& sample,
    const ObjectCommandContext* drops = nullptr);

} // namespace War3Map::Services
