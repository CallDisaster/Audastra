#include "War3MapCore/ObjectData/ObjectReferenceIndex.h"

#include "War3MapCore/MapDocument.h"
#include "War3MapCore/ObjectData/ObjectFieldSchema.h"
#include "War3MapCore/ObjectData/ProfileList.h"
#include "War3MapCore/Text/TextUtil.h"

#include <algorithm>
#include <array>
#include <bit>
#include <map>
#include <set>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace War3Map::ObjectData {
namespace {

constexpr std::array<ObjectType, 7> kAllTypes{
    ObjectType::Unit, ObjectType::Ability, ObjectType::Item, ObjectType::Buff,
    ObjectType::Upgrade, ObjectType::Doodad, ObjectType::Destructable,
};

ReferenceInputState Convert(MapDataState state) {
    switch (state) {
    case MapDataState::Missing: return ReferenceInputState::Missing;
    case MapDataState::Ready: return ReferenceInputState::Ready;
    case MapDataState::Partial: return ReferenceInputState::Partial;
    case MapDataState::Invalid: return ReferenceInputState::Invalid;
    case MapDataState::Ambiguous: return ReferenceInputState::Ambiguous;
    case MapDataState::Unreadable: return ReferenceInputState::Unreadable;
    }
    return ReferenceInputState::Invalid;
}

// 只看写着物体编号的那部分读全了没有：两个实例共用一个创建编号，不影响认出放的是什么；
// 地图设置看那几张表，文件里写明省掉了的就是没有。
ReferenceInputState StateOf(const MapDocument& map, const MapMemberState& member) {
    const auto& settings = map.Settings();
    const bool seen = member.kind == MapDataKind::Settings
        ? settings && (settings->custom || settings->OmitsCustomTables()) : member.OnlyRepeatedIdentity();
    return member.state == MapDataState::Partial && seen ? ReferenceInputState::Ready : Convert(member.state);
}

bool IsEmptyRawcode(std::string_view value) {
    return value.empty() || value == "_" || value == "-"
        || value == std::string_view{"\0\0\0\0", 4};
}

void MarkPartial(ReferenceInputCoverage& coverage, std::string detail) {
    if (coverage.state == ReferenceInputState::Ready) coverage.state = ReferenceInputState::Partial;
    if (coverage.detail.empty()) coverage.detail = std::move(detail);
}

struct ReferenceOwner {
    std::optional<ObjectKey> object;
    std::string fieldId;
    std::optional<std::size_t> placement;
};

void Append(std::vector<IndexedObjectReference>& output,
    ReferenceInputCoverage& coverage,
    std::string_view rawcode,
    std::vector<ObjectType> types,
    bool exactType,
    IndexedReferenceOrigin origin,
    const std::string& memberName,
    std::string location,
    const ReferenceOwner& owner = {}) {
    if (IsEmptyRawcode(rawcode)) return;
    if (rawcode.size() != 4 || types.empty()) {
        MarkPartial(coverage, "发现未能确定的对象 ID；此来源不能视为引用扫描完整。");
        return;
    }
    std::sort(types.begin(), types.end());
    types.erase(std::unique(types.begin(), types.end()), types.end());
    output.push_back({std::string(rawcode), std::move(types), exactType,
        origin, memberName, std::move(location), owner.object, owner.fieldId, owner.placement});
}

std::string ModificationLocation(const ObjectModification& modification) {
    std::string location = "field[" + modification.key.fieldId;
    if (modification.key.level) location += ",level=" + std::to_string(*modification.key.level);
    if (modification.key.dataIndex) location += ",data=" + std::to_string(*modification.key.dataIndex);
    if (modification.key.variation) location += ",variation=" + std::to_string(*modification.key.variation);
    location += ']';
    if (modification.sourceLine != 0) location += ":line=" + std::to_string(modification.sourceLine);
    return location;
}

// 字段的定义。地图里写的是四位编号；LNI 里写的是字段名（abilList），同名的技能数据还要看物体从哪个原版来。
// 按名字查要把定义过一遍，查过的记下来。
class FieldDefinitions {
public:
    FieldDefinitions(const ObjectFieldSchema* schema, ObjectType type) : schema_(schema), type_(type) {}
    const ObjectFieldDefinition* Of(const ObjectRecord& record, const std::string& field) {
        if (schema_ == nullptr) return nullptr;
        if (const auto* native = schema_->FindNative(type_, field); native != nullptr || field.size() == 4) return native;
        ObjectFieldContext context;
        context.rawcode = record.parentRawcode.value_or(record.key.rawcode);
        const auto [known, added] = byName_.try_emplace({context.rawcode, field}, nullptr);
        if (added) known->second = schema_->MatchSourceField(type_, field, context).definition;
        return known->second;
    }

private:
    const ObjectFieldSchema* schema_;
    ObjectType type_;
    std::map<std::pair<std::string, std::string>, const ObjectFieldDefinition*> byName_;
};

// 字段里写的是哪几类物体的编号，空的就不是引用。科技的“效果代码”在字段表里只写着是文字，
// 装的却是技能（改它的等级或数值）或者单位（改最多能造几个）。
std::vector<ObjectType> Targets(const ObjectFieldDefinition& definition) {
    if (Text::LowerAscii(definition.effectType) == "code") return {ObjectType::Unit, ObjectType::Ability};
    return definition.referenceTypes;
}

// 地图和 LNI 里的引用字段存成一段文字，几个编号用逗号隔开。不是四个字节的不会是物体编号，留空占着位置。
std::vector<std::string> RawcodesIn(std::string_view text) {
    auto ids = SlkText::SplitProfileList(text);
    for (auto& id : ids) {
        id = SlkText::DecodeProfileItem(id);
        if (id.size() != 4) id.clear();
    }
    return ids;
}

void IndexObjectSource(std::vector<IndexedObjectReference>& output,
    ReferenceInputCoverage& coverage,
    const ObjectRecordSource& source,
    const ObjectFieldSchema* schema) {
    FieldDefinitions definitions(schema, source.type);
    std::set<std::string> seenObjects;
    for (const ObjectRecord& record : source.records) {
        const std::string objectLocation = "object[" + std::string(ToString(record.key.type))
            + ':' + record.key.rawcode + ']';
        if (record.key.type != source.type || record.key.rawcode.size() != 4) {
            MarkPartial(coverage, "对象记录类型或 ID 与输入来源不一致。");
            continue;
        }
        if (!seenObjects.insert(record.key.rawcode).second) {
            MarkPartial(coverage, "同一物编来源包含重复对象 ID；不能认定覆盖完整。");
        }
        if (record.parentRawcode) {
            Append(output, coverage, *record.parentRawcode, {source.type}, true,
                IndexedReferenceOrigin::ObjectParent, coverage.memberName,
                objectLocation + ".parent", {record.key, {}, {}});
        }
        for (const ObjectModification& modification : record.modifications) {
            std::vector<std::string> ids;
            const auto* text = std::get_if<std::string>(&modification.value);
            if (text != nullptr) ids = RawcodesIn(*text);
            else if (const auto* scalar = std::get_if<RawcodeValue>(&modification.value)) ids.push_back(scalar->value);
            else if (const auto* list = std::get_if<RawcodeListValue>(&modification.value)) ids = list->values;
            if (std::ranges::all_of(ids, [](const std::string& id) { return id.empty(); })) continue;
            const ObjectFieldDefinition* definition = definitions.Of(record, modification.key.fieldId);
            auto types = definition != nullptr ? Targets(*definition) : std::vector<ObjectType>{};
            const bool knownType = !types.empty();
            if (text != nullptr && definition != nullptr && !knownType) continue; // 名字、说明这些文字不是引用
            if (!knownType) types.assign(kAllTypes.begin(), kAllTypes.end());
            // 认不出来的字段（没选游戏目录时每个都是）按可能引用列出来，哪一类都有可能。
            if (!knownType && text == nullptr) {
                MarkPartial(coverage, "存在目标类型未知的 Rawcode 字段；按所有对象类型保守索引。");
            }
            const std::string location = objectLocation + '.' + ModificationLocation(modification);
            const ReferenceOwner owner{record.key, modification.key.fieldId, {}};
            const bool several = std::holds_alternative<RawcodeListValue>(modification.value) || ids.size() > 1;
            for (std::size_t i = 0; i < ids.size(); ++i) {
                Append(output, coverage, ids[i], types, knownType && types.size() == 1,
                    IndexedReferenceOrigin::ObjectField, coverage.memberName,
                    several ? location + ".value[" + std::to_string(i) + ']' : location, owner);
            }
        }
    }
}

// 有的地方几类物体都能写：放置的单位和物品在同一个文件里，科技需求可以是单位也可以是科技。
// 候选的几类都读全了、只有一类里定义了这个自定义编号时，指的就是它；字段本身认不出来的不算。
void ResolveTypes(std::vector<IndexedObjectReference>& references,
    std::span<const ObjectRecordSource> sources, const std::map<ObjectType, std::size_t>& sourceCounts) {
    const auto bit = [](ObjectType type) { return 1U << static_cast<unsigned>(type); };
    struct Defined { unsigned any = 0, custom = 0; };
    std::unordered_map<std::string, Defined> defined;
    unsigned complete = 0;
    for (const ObjectRecordSource& source : sources) {
        if (sourceCounts.at(source.type) == 1
            && (source.state == ReferenceInputState::Ready || source.state == ReferenceInputState::Missing)) complete |= bit(source.type);
        for (const ObjectRecord& record : source.records) {
            auto& known = defined[record.key.rawcode];
            known.any |= bit(source.type);
            if (record.parentRawcode) known.custom |= bit(source.type);
        }
    }
    for (IndexedObjectReference& reference : references) {
        if (reference.exactType || reference.targetTypes.size() == kAllTypes.size()) continue;
        const auto known = defined.find(reference.rawcode);
        if (known == defined.end()) continue;
        unsigned candidates = 0;
        for (const ObjectType type : reference.targetTypes) candidates |= bit(type);
        const unsigned only = known->second.any & candidates;
        if ((candidates & ~complete) != 0 || !std::has_single_bit(only) || (known->second.custom & only) == 0) continue;
        reference.targetTypes = {static_cast<ObjectType>(std::countr_zero(only))};
        reference.exactType = true;
    }
}

void IndexItemSets(std::vector<IndexedObjectReference>& output,
    ReferenceInputCoverage& coverage,
    const std::vector<MapData::PlacementItemSet>& sets,
    const std::string& placementLocation,
    std::size_t placement) {
    for (std::size_t set = 0; set < sets.size(); ++set) {
        for (std::size_t item = 0; item < sets[set].items.size(); ++item) {
            Append(output, coverage, sets[set].items[item].rawcode, {ObjectType::Item}, true,
                IndexedReferenceOrigin::PlacedDropItem, coverage.memberName,
                placementLocation + ".itemSet[" + std::to_string(set) + "].item["
                    + std::to_string(item) + ']', {{}, {}, placement});
        }
    }
}

void IndexPlacements(std::vector<IndexedObjectReference>& output,
    ReferenceInputCoverage& coverage,
    const MapData::UnitPlacements& placements) {
    for (std::size_t i = 0; i < placements.units.size(); ++i) {
        const MapData::UnitPlacement& unit = placements.units[i];
        const std::string location = "placement[" + std::to_string(i) + "]";
        if (std::holds_alternative<MapData::RandomUnset>(unit.random)) {
            // war3mapUnits.doo 同时包含单位和物品，无显式种类标志。
            Append(output, coverage, unit.rawcode, {ObjectType::Unit, ObjectType::Item}, false,
                IndexedReferenceOrigin::PlacedUnitOrItem, coverage.memberName, location + ".type", {{}, {}, i});
        } else if (const auto* custom = std::get_if<MapData::RandomCustomTable>(&unit.random)) {
            // 随机单位的占位 rawcode 不是实际对象类型。
            for (std::size_t choice = 0; choice < custom->choices.size(); ++choice) {
                Append(output, coverage, custom->choices[choice].rawcode, {ObjectType::Unit}, true,
                    IndexedReferenceOrigin::RandomUnitChoice, coverage.memberName,
                    location + ".random.choice[" + std::to_string(choice) + ']', {{}, {}, i});
            }
        }
        IndexItemSets(output, coverage, unit.itemSets, location, i);
        for (std::size_t item = 0; item < unit.inventory.size(); ++item) {
            Append(output, coverage, unit.inventory[item].rawcode, {ObjectType::Item}, true,
                IndexedReferenceOrigin::PlacedInventoryItem, coverage.memberName,
                location + ".inventory[" + std::to_string(item) + ']', {{}, {}, i});
        }
        for (std::size_t ability = 0; ability < unit.abilities.size(); ++ability) {
            Append(output, coverage, unit.abilities[ability].rawcode, {ObjectType::Ability}, true,
                IndexedReferenceOrigin::PlacedAbility, coverage.memberName,
                location + ".ability[" + std::to_string(ability) + ']', {{}, {}, i});
        }
    }
}

void IndexPlacements(std::vector<IndexedObjectReference>& output,
    ReferenceInputCoverage& coverage,
    const MapData::DoodadPlacements& placements) {
    for (std::size_t i = 0; i < placements.doodads.size(); ++i) {
        const MapData::DoodadPlacement& doodad = placements.doodads[i];
        const std::string location = "placement[" + std::to_string(i) + "]";
        Append(output, coverage, doodad.rawcode, {ObjectType::Doodad, ObjectType::Destructable}, false,
            IndexedReferenceOrigin::PlacedDoodadOrDestructable, coverage.memberName, location + ".type", {{}, {}, i});
        IndexItemSets(output, coverage, doodad.itemSets, location, i);
    }
    for (std::size_t i = 0; i < placements.specialDoodads.size(); ++i) {
        Append(output, coverage, placements.specialDoodads[i].rawcode,
            {ObjectType::Doodad, ObjectType::Destructable}, false,
            IndexedReferenceOrigin::SpecialDoodadOrDestructable, coverage.memberName,
            "special[" + std::to_string(i) + "].type", {{}, {}, i});
    }
}

// 地图设置里的科技可用性和随机表。
void IndexSettings(std::vector<IndexedObjectReference>& output,
    ReferenceInputCoverage& coverage,
    const MapData::MapCustomSettings& settings) {
    const auto add = [&](const MapData::SettingsRawcode& id, std::vector<ObjectType> types,
                         IndexedReferenceOrigin origin, std::string location, const std::string& table = {}) {
        const bool exact = types.size() == 1;
        Append(output, coverage, std::string(reinterpret_cast<const char*>(id.data()), id.size()), std::move(types), exact,
            origin, coverage.memberName, std::move(location), {{}, table, {}});
    };
    const auto at = [](std::string name, auto index) { return std::move(name) + '[' + std::to_string(index) + ']'; };
    for (std::size_t i = 0; i < settings.upgrades.size(); ++i)
        add(settings.upgrades[i].id, {ObjectType::Upgrade}, IndexedReferenceOrigin::Technology, at("upgrades", i));
    for (std::size_t i = 0; i < settings.techRestrictions.size(); ++i)
        add(settings.techRestrictions[i].id, {ObjectType::Unit, ObjectType::Item, ObjectType::Ability},
            IndexedReferenceOrigin::Technology, at("tech_restrictions", i));
    for (const auto& table : settings.randomUnits) {
        for (std::size_t row = 0; row < table.rows.size(); ++row) {
            const auto& ids = table.rows[row].ids;
            for (std::size_t column = 0; column < ids.size(); ++column) {
                const bool item = column < table.columnTypes.size() && table.columnTypes[column] == 2;
                add(ids[column], {item ? ObjectType::Item : ObjectType::Unit}, IndexedReferenceOrigin::RandomUnitTable,
                    at(at(at("random_units", table.number) + ".row", row), column), table.name);
            }
        }
    }
    for (const auto& table : settings.randomItems) {
        for (std::size_t set = 0; set < table.sets.size(); ++set) {
            for (std::size_t item = 0; item < table.sets[set].size(); ++item) {
                add(table.sets[set][item].id, {ObjectType::Item}, IndexedReferenceOrigin::RandomItemTable,
                    at(at(at("random_items", table.number) + ".set", set), item), table.name);
            }
        }
    }
}

} // namespace

ObjectReferenceIndex ObjectReferenceIndex::Build(
    std::span<const ObjectRecordSource> objectSources,
    const MapDocument& map,
    const ObjectFieldSchema* schema) {
    ObjectReferenceIndex result;
    std::map<ObjectType, std::size_t> sourceCounts;
    for (const ObjectRecordSource& source : objectSources) ++sourceCounts[source.type];
    for (const ObjectType type : kAllTypes) {
        if (!sourceCounts.contains(type)) {
            result.coverage_.push_back({std::string(ToString(type)), ReferenceInputState::Missing,
                "未提供此类物编输入，零命中不能证明没有引用。"});
        }
    }
    for (const ObjectRecordSource& source : objectSources) {
        std::string name = source.memberName;
        if (name.empty()) name = "<unknown:" + std::string(ToString(source.type)) + '>';
        ReferenceInputCoverage coverage{name, source.state, {}};
        if (source.memberName.empty() || sourceCounts[source.type] != 1) {
            coverage.state = ReferenceInputState::Ambiguous;
            coverage.detail = "物编来源身份缺失或同类存在多个输入；不能认定覆盖完整。";
        }
        IndexObjectSource(result.references_, coverage, source, schema);
        result.coverage_.push_back(std::move(coverage));
    }
    for (const auto kind : {MapDataKind::Units, MapDataKind::Doodads, MapDataKind::Settings}) {
        const MapMemberState& member = map.Member(kind);
        ReferenceInputCoverage coverage{member.memberName, StateOf(map, member), {}};
        if (kind == MapDataKind::Units && map.Units()) {
            IndexPlacements(result.references_, coverage, *map.Units());
        } else if (kind == MapDataKind::Doodads && map.Doodads()) {
            IndexPlacements(result.references_, coverage, *map.Doodads());
        } else if (kind == MapDataKind::Settings && map.Settings() && map.Settings()->custom) {
            IndexSettings(result.references_, coverage, *map.Settings()->custom);
        }
        if (coverage.state != ReferenceInputState::Ready && coverage.detail.empty()) {
            coverage.detail = "成员缺失、部分或解析失败；不能据此判断无引用。";
        }
        result.coverage_.push_back(std::move(coverage));
    }
    ResolveTypes(result.references_, objectSources, sourceCounts);
    std::sort(result.references_.begin(), result.references_.end(),
        [](const IndexedObjectReference& left, const IndexedObjectReference& right) {
            return std::tie(left.memberName, left.location, left.rawcode, left.origin)
                < std::tie(right.memberName, right.location, right.rawcode, right.origin);
        });
    std::sort(result.coverage_.begin(), result.coverage_.end(),
        [](const ReferenceInputCoverage& left, const ReferenceInputCoverage& right) {
            return left.memberName < right.memberName;
        });
    return result;
}

ObjectReferenceMatches ObjectReferenceIndex::Find(const ObjectKey& target) const {
    ObjectReferenceMatches result;
    for (const IndexedObjectReference& reference : references_) {
        if (reference.rawcode != target.rawcode
            || std::find(reference.targetTypes.begin(), reference.targetTypes.end(), target.type)
                == reference.targetTypes.end()) continue;
        if (reference.exactType) result.definite.push_back(reference);
        else result.possible.push_back(reference);
    }
    return result;
}

} // namespace War3Map::ObjectData
