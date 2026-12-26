#include "War3MapCore/ObjectData/UnsetFields.h"

#include "War3MapCore/Text/TextUtil.h"

#include <algorithm>
#include <set>
#include <string>
#include <tuple>

namespace War3Map::ObjectData {
namespace {

constexpr std::uint32_t kOriginalAbilityLevels = 4;

using Address = std::tuple<std::string, std::uint32_t, std::uint32_t, std::uint32_t>;
Address AddressOf(const ModificationKey& key) {
    return {key.fieldId, key.level.value_or(0), key.dataIndex.value_or(0), key.variation.value_or(0)};
}

// 对象现在的值里和“该列哪些字段”有关的几项。
class CurrentValues {
public:
    explicit CurrentValues(std::span<const LevelFieldValue> known) : known_(known) {}

    [[nodiscard]] std::int32_t Number(std::string_view sourceField, std::int32_t fallback) const {
        const auto* value = Find(sourceField);
        const auto* number = value ? std::get_if<std::int32_t>(value) : nullptr;
        return number ? *number : fallback;
    }
    [[nodiscard]] std::string Text(std::string_view sourceField) const {
        const auto* value = Find(sourceField);
        const auto* text = value ? std::get_if<std::string>(value) : nullptr;
        return text ? *text : std::string{};
    }

private:
    [[nodiscard]] const Value* Find(std::string_view sourceField) const {
        const auto found = std::find_if(known_.begin(), known_.end(), [&](const LevelFieldValue& field) {
            return field.definition && field.definition->repeat == 0 && War3Map::Text::LowerAscii(field.definition->sourceField) == sourceField;
        });
        return found == known_.end() ? nullptr : &found->value;
    }
    std::span<const LevelFieldValue> known_;
};

} // namespace

std::optional<Value> UnsetValue(const StandardObjectEntry& base, const ObjectFieldDefinition& field, std::uint32_t level) {
    if (!field.nativeValueType) return std::nullopt;
    if (field.objectType == ObjectType::Ability && field.repeat > 0 && level > kOriginalAbilityLevels && Text::LowerAscii(field.sourceTable) != "profile")
        if (auto value = ParseSourceValue(field, base.Field(SourceKeyOf(field, kOriginalAbilityLevels)))) return value;
    switch (*field.nativeValueType) {
    case NativeValueType::Int32: return Value{std::int32_t{0}};
    case NativeValueType::Real:
    case NativeValueType::Unreal: return Value{0.0F};
    case NativeValueType::String: return Value{std::string{}};
    }
    return std::nullopt;
}

std::vector<LevelFieldValue> FindUnsetFields(const ObjectFieldSchema& schema, std::string_view id,
    const StandardObjectEntry& base, std::span<const LevelFieldValue> known) {
    const auto type = base.key.type;
    const CurrentValues now(known);
    // 世界编辑器按种类分别列：单位分普通、建筑和英雄，又是建筑又是英雄的两样都要用得上；技能先看是不是物品技能，再看是不是英雄技能。
    const bool ability = type == ObjectType::Ability, unit = type == ObjectType::Unit;
    const bool item = type == ObjectType::Item || (ability && now.Number("item", 0) != 0);
    const bool building = unit && now.Number("isbldg", base.category == "building") != 0;
    const bool hero = unit ? IsHeroId(id) : ability && now.Number("hero", 0) != 0;
    const auto listed = [&](const ObjectFieldDefinition& field) {
        if (item) return field.useItem;
        if (!building && !hero) return field.useUnit;
        return (!building || field.useBuilding) && (!hero || field.useHero);
    };
    const auto count = ability ? "levels" : type == ObjectType::Upgrade ? "maxlevel" : type == ObjectType::Doodad ? "numvar" : nullptr;
    const std::uint32_t levels = count ? LevelCountValue(Value{now.Number(count, 1)}).value_or(1) : 1;
    std::set<Address> present;
    for (const auto& field : known) present.insert(AddressOf(field.key));

    ObjectFieldContext context;
    context.rawcode = base.key.rawcode;
    context.baseCode = std::string(base.Field("code"));
    std::vector<LevelFieldValue> unset;
    for (const auto& field : schema.Definitions()) {
        if (field.objectType != type || !listed(field)) continue;
        // 科技的“基础值”“增量”“代码”跟着那一项效果走：没有选效果、或者效果用不到它时不列。
        if (const auto part = Text::LowerAscii(field.effectType); part == "base" || part == "mod" || part == "code")
            if (!schema.UpgradeEffectUses(now.Text("effect" + std::to_string(field.effectIndex)), part)) continue;
        const bool repeated = field.repeat > 0;
        for (std::uint32_t level = repeated ? 1 : 0; level <= (repeated ? levels : 0); ++level) {
            ModificationKey key{field.fieldId, {}, {}, {}};
            if (type == ObjectType::Ability || type == ObjectType::Upgrade || type == ObjectType::Doodad) {
                key.dataIndex = static_cast<std::uint32_t>(std::max(0, field.data));
                (type == ObjectType::Doodad ? key.variation : key.level) = level;
            }
            if (present.contains(AddressOf(key))) continue;
            const auto match = schema.MatchNativeField(type, key, context);
            if (!match.safeToEdit) break; // 用不上的数据字段、还不会写回的类型各级都一样；装饰物的变化编号超出范围后也不用再看
            if (auto value = UnsetValue(base, field, level)) unset.push_back({match.modification, &field, std::move(*value)});
        }
    }
    return unset;
}

} // namespace War3Map::ObjectData
