#pragma once

// 游戏怎样读一个物体：物编文件里改过的值、原版表格里的一行、说明文件里的一节，三处按固定的规矩合起来。
// SLK 优化照这些规矩把物体搬进表格，再拿搬之前和搬之后各读一遍来比，游戏读得到的每一个值都要一样。
// 规矩是从 1.27a 的 Game.dll 里看来的，也在运行着的游戏里把两张图几万个值逐个读出来对过。

#include "GameNumbers.h"
#include "SlkTableText.h"
#include "War3MapCore/ObjectData/NativeObjectCodec.h"
#include "War3MapCore/ObjectData/ObjectFieldSchema.h"

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace War3Map::ObjectData::GameRead {

enum class ValueKind : std::uint8_t { Text, Integer, Real };

// 字段表里的一行，换成读的时候要用的样子。
struct Field {
    std::uint32_t number = 0;         // 在 Fields 里的第几个
    const ObjectFieldDefinition* definition = nullptr;
    std::string base;                 // 小写：表格的列名（带上数据字母）或说明文件里的键
    ValueKind kind = ValueKind::Text; // 游戏按什么存、按什么取
    bool profile = false;             // 在说明文件里，不在表格里
    bool numbers = false;             // 一串用逗号分开的整数
    std::uint32_t repeat = 0;         // 大于 0：每级（每种变化）一个
    std::uint32_t data = 0;
    int index = -1;                   // 说明文件里的第几项
    bool append = false;              // 每级单独一个键：Requires、Requires1……
    // 说明文件里整行都归它，不只是其中一项。
    [[nodiscard]] bool Whole() const noexcept { return index < 0 && (repeat == 0 || append); }
};

struct FieldAt {
    const Field* field = nullptr;
    std::uint32_t level = 0;
};

// 说明文件里的一个键怎样读：先数有几项再逐项读；只读第一项，没有时用游戏自己的；按固定的几项读数，不数。
struct KeyReading {
    enum class How : std::uint8_t { List, First, Numbers } how = How::List;
    std::uint32_t count = 0; // Numbers：固定读几项
};
[[nodiscard]] KeyReading ReadingOf(ObjectType type, std::string_view lowerKey);
// 只读第一项的那些键；没有这个键和有一项空文字，游戏的做法不一样。
[[nodiscard]] std::span<const std::string_view> FirstOnlyKeys(ObjectType type);

// 一种物体的全部字段，先后和字段表里一样：同一列有几个字段时，游戏认排在前面的。
class Fields {
public:
    Fields(const ObjectFieldSchema& schema, ObjectType type);
    [[nodiscard]] ObjectType Type() const noexcept { return type_; }
    [[nodiscard]] const Field* Find(std::string_view fieldId) const;
    [[nodiscard]] const std::vector<FieldAt>* Column(const std::string& lowerName) const;
    [[nodiscard]] const std::vector<const Field*>* Key(const std::string& lowerBase) const;
    [[nodiscard]] std::span<const Field> All() const noexcept { return fields_; }
    // 表格里按级数分列的最多有几级；再往上的，游戏都拿最后一列。
    [[nodiscard]] std::uint32_t TableLevels(const Field& field) const noexcept;
    [[nodiscard]] std::string ColumnName(const Field& field, std::uint32_t level) const;
    [[nodiscard]] static std::string KeyName(const Field& field, std::uint32_t level);

private:
    ObjectType type_;
    std::vector<Field> fields_;
    std::unordered_map<std::string, const Field*> byId_;
    std::unordered_map<std::string, std::vector<FieldAt>> columns_;
    std::unordered_map<std::string, std::vector<const Field*>> keys_;
};

// 说明文件里的一节：几个文件里同名的节、同名的键，各项接在一起。
struct SectionKey {
    std::string name; // 原大小写
    std::vector<std::string> items;
    bool operator==(const SectionKey&) const = default;
};
using Section = std::map<std::string, SectionKey, std::less<>>; // 小写键

// 物编文件里改过的一个值。
struct OwnValue {
    ObjectModification modification;
    NativeValueType stored = NativeValueType::Int32;
    std::optional<std::string> text; // 文字：游戏里的原文（引用已换成原文，最多 1023 个字节）；说不准时为空
};

// 读到的一个值。Unknown：说不准游戏怎样读，只有两边一模一样才算一样。
struct ReadValue {
    enum class Kind : std::uint8_t { None, Text, Integer, Real, Unknown } kind = Kind::None;
    std::string text;
    std::uint32_t bits = 0;
    bool operator==(const ReadValue&) const = default;
    [[nodiscard]] static ReadValue OfText(std::string text) { return {Kind::Text, std::move(text), 0}; }
    [[nodiscard]] static ReadValue OfInteger(std::int32_t value) { return {Kind::Integer, {}, static_cast<std::uint32_t>(value)}; }
    [[nodiscard]] static ReadValue OfReal(std::optional<float> value, std::string_view source);
};
[[nodiscard]] std::string Describe(const ReadValue& value);

struct ObjectSource {
    const Fields* fields = nullptr;
    const std::vector<std::pair<std::string, SlkText::RawSlkTable>>* tables = nullptr;
    std::string id;
    std::string original;             // 照着哪个原版物体做的；原版物体是它自己
    bool custom = false;              // 在物编文件里是自定义物体：没改过的值读原始物体的
    std::vector<OwnValue> own;        // 物编文件里改过的值，先后不变
    std::vector<const SlkText::SlkRow*> rows; // 与 tables 同序；自定义物体给原始物体的那一行，没有时为空
    const Section* section = nullptr;         // 同上
};

class Object {
public:
    explicit Object(ObjectSource source);
    Object(const Object&) = delete;
    Object& operator=(const Object&) = delete;
    Object(Object&&) = default;
    Object& operator=(Object&&) = default;
    [[nodiscard]] const ObjectSource& Source() const noexcept { return source_; }
    // 按级数重复的字段，游戏一共会问几级。
    [[nodiscard]] std::uint32_t Levels(const Field& field) const noexcept;
    [[nodiscard]] bool Applies(const Field& field) const;
    [[nodiscard]] const OwnValue* Own(const Field& field, std::uint32_t level) const;
    [[nodiscard]] const OwnValue* Own(const FieldAt& at) const { return at.field ? Own(*at.field, at.level) : nullptr; }

    // 表格：列名对到的字段（排在前面、适用的那个），一格的值，以及不管改没改过、表格里原来的值。x 是这个字段在表格里的那一列。
    [[nodiscard]] FieldAt ColumnField(const std::string& lowerName) const;
    [[nodiscard]] ReadValue Column(std::size_t table, int x, const std::string& lowerName) const;
    [[nodiscard]] ReadValue Read(const FieldAt& at, std::size_t table, int x) const;
    [[nodiscard]] ReadValue Cell(const Field& field, std::size_t table, int x) const;

    // 说明文件：一个键有几项、第几项是什么，以及写成什么样游戏才读得到一样的（写不出来时为空）。
    [[nodiscard]] FieldAt KeyField(const std::string& lowerKey, std::size_t index) const;
    [[nodiscard]] std::size_t Count(const std::string& lowerKey) const;
    [[nodiscard]] ReadValue Item(const std::string& lowerKey, std::size_t index) const;
    [[nodiscard]] std::optional<std::string> Written(const std::string& lowerKey, std::size_t index) const;
    // 会读到的全部键。
    [[nodiscard]] std::vector<std::string> KeyNames() const;
    // 有一项文字说不准是什么，数不出有几项。
    [[nodiscard]] bool Uncertain() const noexcept { return uncertain_; }

    // 别处的提示文字用 <编号,列名> 引用这个物体时换成的数。
    [[nodiscard]] ReadValue Quoted(std::string_view column) const;

private:
    [[nodiscard]] ValueKind KindOf(const std::string& lowerKey) const;
    [[nodiscard]] ReadValue OwnRead(const OwnValue& own, const Field& field, std::size_t index) const;
    [[nodiscard]] const std::vector<std::string>* Items(std::string_view lowerKey) const;
    [[nodiscard]] bool CountsAsLevels(const std::string& lowerKey) const;
    void IndexOwn();
    void SpreadTargets();
    void CountOwnKeys();

    ObjectSource source_;
    std::unordered_map<std::uint64_t, const OwnValue*> read_; // 字段和等级 → 游戏认的那条修改
    std::string code_;         // 技能：表格里 code 一列
    std::uint32_t levels_ = 0;
    std::unordered_map<std::string, std::size_t> counts_;
    bool uncertain_ = false;
};

// 两边读出来有没有不一样的地方；有时写明第一处。checked 加上比过的个数。
[[nodiscard]] std::optional<std::string> Difference(const Object& before, const Object& after, std::size_t& checked);

} // namespace War3Map::ObjectData::GameRead
