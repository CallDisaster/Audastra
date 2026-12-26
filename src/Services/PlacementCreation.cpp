#include "War3MapCore/Services/PlacementCreation.h"
#include "War3MapCore/Services/DoodadScatter.h"
#include "War3MapCore/MapData/GeneratedObjectSymbol.h"
#include "War3MapCore/Script/MapScript.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <set>
#include <type_traits>

namespace War3Map::Services {
namespace {
using ObjectData::ObjectType;
Result<NewPlacementRecord> Failure(const char* code, const char* text) {
    return Result<NewPlacementRecord>::Failure("Placement.Create", code, text);
}
}

namespace {
Result<std::vector<ObjectFieldRow>> TypeFields(const ObjectCommandContext& context, const std::string& rawcode) {
    using Fields = Result<std::vector<ObjectFieldRow>>;
    if (context.document && !context.document->IsStructurallySafe())
        return Fields::Failure("Placement.Create", "PLACEMENT_OBJECT_SOURCE_UNSAFE", "该类物编尚未完整读取，不能确认新建类型。");
    auto fields = ReadObjectFields(context, rawcode); // 同一父链/标准来源验证，不另写继承解析。
    if (!fields.Succeeded() && fields.diagnostics.empty())
        return Fields::Failure("Placement.Create", "PLACEMENT_OBJECT_UNAVAILABLE", "不能确认物体类型及其父链。");
    return fields;
}
}

Result<MapData::TerrainPointSample> PlacementGround::Sample(const MapData::MapDataEditSession& session,
    const MapData::TerrainStrokePoint& point) {
    auto sample = session.InspectTerrainPoint(point, level_);
    if (!sample.Succeeded() || !sample.value || !sample.value->groundHeightApproximate || tried_ || !read_ || !session.Terrain())
        return sample;
    tried_ = true;
    auto rules = read_(session.Terrain()->header.mainTileset);
    if (rules.Succeeded() && rules.value) level_ = rules.value->HeightMaximumCliffLevel();
    if (level_) return session.InspectTerrainPoint(point, level_);
    for (auto& reason : rules.diagnostics) { // 样本本身能用，只是高度不准：读不到的原因当提醒带上
        reason.severity = DiagnosticSeverity::Warning;
        sample.diagnostics.push_back(std::move(reason));
    }
    return sample;
}

Status PlacementTypeExists(const ObjectCommandContext& context, const std::string& rawcode) {
    return {TypeFields(context, rawcode).diagnostics};
}

PlacementTypePose ReadPlacementTypePose(std::span<const ObjectFieldRow> fields) {
    PlacementTypePose pose;
    const auto number = [&](std::string_view destructable, std::string_view doodad) -> std::optional<double> {
        for (const auto& row : fields) {
            if (row.key.fieldId != destructable && row.key.fieldId != doodad) continue;
            if (!row.value) return std::nullopt;
            const auto value = std::visit([](const auto& stored) -> std::optional<double> {
                if constexpr (std::is_arithmetic_v<std::decay_t<decltype(stored)>>) return static_cast<double>(stored);
                else return std::nullopt;
            }, *row.value);
            return value && std::isfinite(*value) ? value : std::nullopt;
        }
        return std::nullopt;
    };
    if (const auto degrees = number("bfxr", "dfxr"); degrees && *degrees >= 0) {
        pose.facingRadians = static_cast<float>(std::fmod(*degrees, 360.0) * std::numbers::pi / 180);
        pose.fixedFacing = true;
    }
    const auto low = number("bmis", "dmis"), high = number("bmas", "dmas");
    if (low && high && *low > 0 && *low <= *high)
        if (const auto scale = static_cast<float>(std::clamp(1.0, *low, *high)); MapData::ValidPlacementScale(scale)) {
            pose.scale = scale;
            pose.scaleMinimum = static_cast<float>(*low); pose.scaleMaximum = static_cast<float>(*high);
            pose.randomScale = pose.scaleMinimum < pose.scaleMaximum && MapData::ValidPlacementScale(pose.scaleMaximum)
                && number("bcpr", "dcpr").value_or(0) != 0;
        }
    pose.variations = static_cast<std::uint32_t>(std::clamp(number("bvar", "dvar").value_or(1), 1.0, 64.0));
    return pose;
}

PlacementTypePose ReadPlacementTypePose(const ObjectCommandContext& context, const std::string& rawcode) {
    const auto fields = TypeFields(context, rawcode);
    return fields.Succeeded() ? ReadPlacementTypePose(*fields.value) : PlacementTypePose{};
}

PlacementLook ChoosePlacementLook(const PlacementTypePose& pose, const RandomPlacementParts& random, std::uint32_t variation,
    std::uint64_t seed) {
    ScatterRandom source(seed); // 每一项都取一个数：开关其中一项不影响另外两项
    const auto kind = source.Uniform(), degrees = source.Uniform(), size = source.Uniform();
    PlacementLook look;
    look.variation = std::min(random.variation ? static_cast<std::uint32_t>(kind * pose.variations) : variation, pose.variations - 1);
    look.facingRadians = random.facing && !pose.fixedFacing
        ? static_cast<float>(std::floor(degrees * 360.0) * std::numbers::pi / 180) : pose.facingRadians;
    look.scale = random.scale && pose.randomScale
        ? std::lerp(pose.scaleMinimum, pose.scaleMaximum, static_cast<float>(size)) : pose.scale;
    return look;
}

NewPlacementRecord MakeDefaultPlacement(ObjectType type, const std::string& rawcode,
    std::int32_t owner, const std::array<float, 3>& position) {
    constexpr float facing = 4.71238898f;
    if (type == ObjectType::Doodad || type == ObjectType::Destructable) {
        MapData::DoodadPlacement doodad;
        doodad.rawcode = rawcode; doodad.position = position; doodad.rotation = facing; doodad.scale = {1, 1, 1};
        doodad.flags = 2; doodad.lifePercent = 100; doodad.droppedItemTable = -1;
        return doodad;
    }
    MapData::UnitPlacement unit;
    unit.rawcode = rawcode; unit.position = position; unit.rotation = facing; unit.scale = {1, 1, 1};
    unit.flags = 2; unit.owner = type == ObjectType::Item ? 15 : owner;
    unit.hitPoints = -1; unit.mana = -1; unit.droppedItemTable = -1; unit.gold = 12500;
    unit.targetAcquisition = -1; unit.heroLevel = 1; unit.random = MapData::RandomAnyUnit{1, 0};
    unit.teamColor = -1; unit.waygateRegionId = -1;
    return unit;
}

Result<NewPlacementRecord> PreparePlacementCreation(const PlacementCreateRequest& request,
    const ObjectCommandContext& source, const MapData::TerrainPointSample& sample,
    const ObjectCommandContext* drops) {
    const auto type = request.type;
    if (type != ObjectType::Unit && type != ObjectType::Item && type != ObjectType::Doodad && type != ObjectType::Destructable)
        return Failure("PLACEMENT_OBJECT_KIND", "只有单位、物品、装饰物和可破坏物可以新建放置。");
    if (source.type != type) return Failure("PLACEMENT_OBJECT_KIND", "对象目录类型与本次新建类型不同。");
    if (!std::isfinite(request.point.x) || !std::isfinite(request.point.y)
        || sample.point.x != request.point.x || sample.point.y != request.point.y || !std::isfinite(sample.groundHeight))
        return Failure("PLACEMENT_TERRAIN_BINDING", "新建坐标没有同一点的当前地形采样，不能猜测地高或边界。");
    if (sample.groundHeightApproximate)
        return Failure("PLACEMENT_TERRAIN_APPROXIMATE", "这个点在坡道上，准确的地高要按游戏目录里的地形规则算，现在读不到，没有新建任何对象。请先设好 Warcraft III 目录，或换一个不在坡道上的位置。");
    const double z = double(sample.groundHeight) + request.heightOffset;
    if (!std::isfinite(z) || std::abs(z) > 1e6 || std::abs(request.point.x) > 1e6 || std::abs(request.point.y) > 1e6)
        return Failure("PLACEMENT_COORDINATE_INVALID", "新建坐标超出有限世界坐标范围。");
    if ((request.facingRadians && (!std::isfinite(*request.facingRadians) || *request.facingRadians < 0
            || *request.facingRadians >= 6.28318530718f))
        || (request.scale && !std::all_of(request.scale->begin(), request.scale->end(), MapData::ValidPlacementScale))
        || request.variation < 0)
        return Failure("PLACEMENT_TRANSFORM_INVALID", "朝向须为 [0,2π) 弧度、缩放须为 (0,1000]，变化须非负。");
    const bool unit = type == ObjectType::Unit;
    const bool item = type == ObjectType::Item;
    if (request.owner && (*request.owner < 0 || *request.owner > 15 || (!unit && !item) || (item && *request.owner != 15)))
        return Failure("PLACEMENT_OWNER_INVALID", "单位玩家须为 0..15；物品固定为玩家 15；地物没有所属玩家。");
    if ((request.heroLevel && (!unit || *request.heroLevel < 1)) || (request.mana && (!unit || *request.mana < -1)))
        return Failure("PLACEMENT_UNIT_FIELD_INVALID", "英雄等级与绝对魔法值只用于单位，等级须至少为 1，魔法为 -1 或非负整数。");
    if (request.hitPointsPercent && (*request.hitPointsPercent < (unit ? -1 : 0) || *request.hitPointsPercent > 100 || item))
        return Failure("PLACEMENT_LIFE_INVALID", "单位生命为默认 -1 或 0..100%；地物为 0..100%；物品不接受该字段。");
    const auto fields = TypeFields(source, request.rawcode);
    if (!fields.Succeeded()) return {std::nullopt, fields.diagnostics};
    if (request.rawcode == "sloc" && unit)
        return Failure("MAP_PLACEMENT_START_CREATE_UNSUPPORTED", "起始位置需要单独同步玩家设置。");
    if (request.itemSets.size() > 32 || (!request.itemSets.empty() && type != ObjectType::Unit && type != ObjectType::Destructable))
        return Failure("PLACEMENT_DROPS_INVALID", "内联掉落只用于单位和可破坏物，每次最多 32 组。");
    if (!request.itemSets.empty()) {
        if (!drops || drops->type != ObjectType::Item)
            return Failure("PLACEMENT_DROPS_SOURCE", "内联掉落需要真实的物品目录。");
        std::size_t total = 0; std::set<std::string> checked;
        for (const auto& set : request.itemSets) {
            if (set.items.empty() || set.items.size() > 32 || set.items.size() > 128 - total)
                return Failure("PLACEMENT_DROPS_INVALID", "每个掉落组须含 1..32 条物品，全记录最多 128 条。");
            total += set.items.size(); int chance = 0;
            for (const auto& choice : set.items) {
                if (choice.chance < 0 || choice.chance > 100 || chance > 100 - choice.chance)
                    return Failure("PLACEMENT_DROPS_INVALID", "每组掉落的概率须为 0..100 整数且总和不超过 100。");
                chance += choice.chance;
                if (checked.insert(choice.rawcode).second) {
                    const auto exists = PlacementTypeExists(*drops, choice.rawcode);
                    if (!exists.Succeeded()) return {std::nullopt, exists.diagnostics};
                }
            }
        }
    }
    auto record = MakeDefaultPlacement(type, request.rawcode, request.owner.value_or(0),
        {static_cast<float>(request.point.x), static_cast<float>(request.point.y), static_cast<float>(z)});
    const auto pose = ReadPlacementTypePose(*fields.value);
    std::visit([&](auto& value) {
        value.rotation = pose.fixedFacing ? pose.facingRadians : request.facingRadians.value_or(pose.facingRadians);
        value.scale = request.scale.value_or(std::array{pose.scale, pose.scale, pose.scale}); value.variation = request.variation;
        value.itemSets = request.itemSets;
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, MapData::UnitPlacement>) {
            if (request.heroLevel) value.heroLevel = *request.heroLevel;
            if (request.hitPointsPercent) value.hitPoints = *request.hitPointsPercent;
            if (request.mana) value.mana = *request.mana;
        } else if (request.hitPointsPercent) value.lifePercent = static_cast<std::uint8_t>(*request.hitPointsPercent);
    }, record);
    return Result<NewPlacementRecord>::Success(std::move(record));
}

Result<std::size_t> RenumberRepeatedPlacements(MapData::MapDataEditSession& session, const Trigger::TriggerDocument* triggers) {
    std::set<std::string> names;
    if (triggers) {
        for (const auto& argument : triggers->argumentNodes) Script::CollectPlacedNames(argument.value.text, names);
        for (const auto& trigger : triggers->triggers) Script::CollectPlacedNames(trigger.customText.text, names);
        Script::CollectPlacedNames(triggers->wct.customCode.text, names);
    }
    const auto used = [&names](const MapData::PlacementId& id, std::string_view kind) {
        const auto name = MapData::GeneratedObjectSymbol(kind, id.rawcode, id.creationId);
        return name.Succeeded() && name.value && names.contains(*name.value);
    };
    return MapData::RenumberRepeatedPlacements(session, [&](const MapData::PlacementId& id) {
        return id.file == MapData::PlacementFile::Doodads ? used(id, "dest") : used(id, "unit") || used(id, "item");
    });
}

} // namespace War3Map::Services
