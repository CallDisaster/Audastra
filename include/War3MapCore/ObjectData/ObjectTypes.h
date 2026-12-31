#pragma once

#include "War3MapCore/Types.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace War3Map::ObjectData {

enum class ObjectType : std::uint8_t {
    Unit,
    Ability,
    Item,
    Buff,
    Upgrade,
    Doodad,
    Destructable,
};

[[nodiscard]] std::string_view ToString(ObjectType type) noexcept;
[[nodiscard]] std::string_view LniFileName(ObjectType type) noexcept;
[[nodiscard]] std::optional<ObjectType> ObjectTypeFromLniFileName(
    std::string_view fileName) noexcept;
[[nodiscard]] std::string_view NativeFileName(ObjectType type) noexcept;
[[nodiscard]] std::optional<ObjectType> ObjectTypeFromNativeFileName(
    std::string_view fileName) noexcept;

struct ObjectKey {
    ObjectType type = ObjectType::Unit;
    std::string rawcode;

    [[nodiscard]] bool operator==(const ObjectKey&) const noexcept = default;
};

// 字段编号在物编文件里占四个字节。原版有一个只有三个字母（诅咒的“丢失几率”，编号是 Crs），后面补零；再短的没有。
[[nodiscard]] inline bool IsFieldId(std::string_view id) noexcept {
    return (id.size() == 3 || id.size() == 4) && id.find('\0') == std::string_view::npos;
}

struct ModificationKey {
    std::string fieldId;
    std::optional<std::uint32_t> level;
    std::optional<std::uint32_t> dataIndex;
    std::optional<std::uint32_t> variation;

    [[nodiscard]] bool operator==(const ModificationKey&) const noexcept = default;
};
// 同一个字段地址。LNI 文档和 native 文件对“没有等级”的写法不同（空或 0），跨来源比较时按同一个地址算。
[[nodiscard]] inline bool SameFieldAddress(const ModificationKey& left, const ModificationKey& right) noexcept {
    return left.fieldId == right.fieldId && left.level.value_or(0) == right.level.value_or(0)
        && left.dataIndex.value_or(0) == right.dataIndex.value_or(0) && left.variation.value_or(0) == right.variation.value_or(0);
}
// 很老的地图里，技能的“目标允许”不写等级，游戏载入时把它补到每一级；同一级有两条的，游戏认前面那条。
[[nodiscard]] inline bool CoversEveryLevel(ObjectType type, const ModificationKey& key) noexcept {
    return type == ObjectType::Ability && key.fieldId == "atar" && key.level.value_or(0) == 0;
}

struct RawcodeValue {
    std::string value;
    [[nodiscard]] bool operator==(const RawcodeValue&) const noexcept = default;
};

struct RawcodeListValue {
    std::vector<std::string> values;
    [[nodiscard]] bool operator==(const RawcodeListValue&) const noexcept = default;
};

struct EnumValue {
    std::string value;
    [[nodiscard]] bool operator==(const EnumValue&) const noexcept = default;
};

struct AssetPathValue {
    std::string value;
    [[nodiscard]] bool operator==(const AssetPathValue&) const noexcept = default;
};

struct LocalizedStringValue {
    std::string value;
    [[nodiscard]] bool operator==(const LocalizedStringValue&) const noexcept = default;
};

struct UnknownBytesValue {
    std::vector<std::byte> bytes;
    [[nodiscard]] bool operator==(const UnknownBytesValue&) const noexcept = default;
};

using Value = std::variant<
    std::int32_t,
    float,
    std::string,
    bool,
    RawcodeValue,
    RawcodeListValue,
    EnumValue,
    AssetPathValue,
    LocalizedStringValue,
    UnknownBytesValue>;

[[nodiscard]] std::string_view ValueKindName(const Value& value) noexcept;
[[nodiscard]] std::string ValueToDisplayString(const Value& value);
// 新填的文字要存成的样子：换行写成原版物编认得的那一种（Text::kEditorLineBreak）。和原来的值一样的原样留着，别的值不动。
[[nodiscard]] Value WithEditorLineBreaks(Value typed, const Value* before = nullptr);

struct ObjectModification {
    ModificationKey key;
    Value value;
    std::string sourceKey;
    std::string originalValueToken;
    bool valueWasOpaque = false;
    std::size_t sourceLine = 0;
    std::optional<OriginSpan> origin;
};

struct ObjectRecord {
    StableId stableId = 0;
    ObjectKey key;
    std::optional<std::string> parentRawcode;
    std::vector<ObjectModification> modifications;
    std::size_t sectionLine = 0;
};

// 单位是不是英雄：游戏（IsHeroUnitId）和世界编辑器都只看它自己编号的第一个字母是不是大写，和照谁做的无关。
[[nodiscard]] constexpr bool IsHeroId(std::string_view rawcode) noexcept {
    return !rawcode.empty() && rawcode.front() >= 'A' && rawcode.front() <= 'Z';
}

// 记录是不是“原版对象在本图的修改”（没有父对象或父对象是自己）。
// 自定义对象沿父链遇到这种记录时不继承它的修改：游戏与原版编辑器都以原版未修改数据为底，
// 再叠加自定义对象自己的修改。
[[nodiscard]] inline bool IsStandardObjectOverride(const ObjectRecord& record) noexcept {
    return !record.parentRawcode || *record.parentRawcode == record.key.rawcode;
}

enum class ObjectChangeKind : std::uint8_t {
    Added,
    Removed,
    Modified,
};

struct ObjectChange {
    ObjectChangeKind kind = ObjectChangeKind::Modified;
    ObjectKey object;
    std::optional<ModificationKey> modification;
    std::optional<Value> before;
    std::optional<Value> after;
};

struct ObjectSemanticDiff {
    std::vector<ObjectChange> changes;

    [[nodiscard]] bool Empty() const noexcept {
        return changes.empty();
    }
};

[[nodiscard]] StableId MakeObjectStableId(const ObjectKey& key) noexcept;
[[nodiscard]] ObjectSemanticDiff DiffObjects(
    std::span<const ObjectRecord> before,
    std::span<const ObjectRecord> after);

} // namespace War3Map::ObjectData
