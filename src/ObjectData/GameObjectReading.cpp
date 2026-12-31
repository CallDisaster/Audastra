#include "GameObjectReading.h"

#include "War3MapCore/Text/TextUtil.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <set>

namespace War3Map::ObjectData::GameRead {
namespace {

using War3Map::Text::LowerAscii;
using namespace std::string_view_literals;

// 游戏按整数存的字段类型；real、unreal 是小数，其余都是文字。
constexpr std::array kIntegerTypes{"int"sv, "bool"sv, "defensetypeint"sv, "attackbits"sv, "detectiontype"sv, "deathtype"sv, "teamcolor"sv,
    "morphflags"sv, "silenceflags"sv, "stackflags"sv, "interactionflags"sv, "pickflags"sv, "versionflags"sv, "fullflags"sv, "channeltype"sv,
    "spelldetail"sv, "techavail"sv, "channelflags"sv};

constexpr std::array kUnitFirst{"description"sv, "scorescreenicon"sv, "movementsoundlabel"sv, "buildingsoundlabel"sv, "randomsoundlabel"sv};
constexpr std::array kAbilityFirst{"buffart"sv, "bulletart"sv, "effectsound"sv, "effectsoundlooped"sv, "unart"sv, "researchart"sv,
    "placementmodel"sv, "placementtexture"sv, "globalmessage"sv, "globalsound"sv, "scriptname"sv};
constexpr std::array kUnitNumbers{"loopingsoundfadein"sv, "loopingsoundfadeout"sv, "revive"sv};
constexpr std::array kAbilityNumbers{"missilearc"sv, "missilespeed"sv, "missilehoming"sv, "spelldetail"sv};

bool HasProfile(ObjectType type) { return type != ObjectType::Doodad && type != ObjectType::Destructable; }
bool UnitLike(ObjectType type) { return type == ObjectType::Unit || type == ObjectType::Item; }
template<class List> bool Has(const List& list, std::string_view text) { return std::ranges::find(list, text) != list.end(); }

// 整行归一个字段的，游戏不管引号，见到逗号就分开；空的和单独一个下划线都是没有。
std::vector<std::string> SplitParts(std::string_view text) {
    std::vector<std::string> parts;
    if (text == "_") return parts;
    for (std::size_t at = 0; at < text.size();) {
        const auto end = std::min(text.find(',', at), text.size());
        parts.emplace_back(text.substr(at, end - at));
        at = end + 1;
    }
    return parts;
}

std::string Join(const std::vector<std::string>& items) {
    std::string joined;
    for (std::size_t index = 0; index < items.size(); ++index) joined += (index ? "," : "") + items[index];
    return joined.substr(0, 1023);
}

// 单位的护甲和每级护甲，字段表里写的是整数，游戏却按小数取。
bool Armour(ObjectType type, const Field& field) {
    return type == ObjectType::Unit && (field.definition->fieldId == "udef" || field.definition->fieldId == "udup");
}

ReadValue Number(ValueKind kind, const std::string* text) {
    if (kind == ValueKind::Integer) return ReadValue::OfInteger(text ? GameNumbers::ReadInteger(*text) : 0);
    return ReadValue::OfReal(text ? GameNumbers::ReadReal(*text) : std::optional(0.0f), text ? std::string_view(*text) : std::string_view());
}

} // namespace

ReadValue ReadValue::OfReal(std::optional<float> value, std::string_view source) {
    // 算不准的只比写法。
    if (!value) return {Kind::Unknown, std::string(source), 0};
    return {Kind::Real, {}, *value == 0 ? 0u : std::bit_cast<std::uint32_t>(*value)};
}

std::string Describe(const ReadValue& value) {
    switch (value.kind) {
    case ReadValue::Kind::Text: return "“" + value.text.substr(0, 60) + "”";
    case ReadValue::Kind::Integer: return std::to_string(static_cast<std::int32_t>(value.bits));
    case ReadValue::Kind::Real: return std::to_string(std::bit_cast<float>(value.bits));
    case ReadValue::Kind::Unknown: return value.text;
    default: return "无";
    }
}

KeyReading ReadingOf(ObjectType type, std::string_view key) {
    if (key == "buttonpos" || key == "unbuttonpos" || key == "researchbuttonpos") return {KeyReading::How::Numbers, 2};
    if (key.ends_with("count") || (UnitLike(type) ? Has(kUnitNumbers, key) : Has(kAbilityNumbers, key))) return {KeyReading::How::Numbers, 1};
    return {Has(FirstOnlyKeys(type), key) ? KeyReading::How::First : KeyReading::How::List, 0};
}

std::span<const std::string_view> FirstOnlyKeys(ObjectType type) {
    if (!HasProfile(type)) return {};
    if (UnitLike(type)) return kUnitFirst;
    return kAbilityFirst;
}

Fields::Fields(const ObjectFieldSchema& schema, ObjectType type) : type_(type) {
    std::vector<const ObjectFieldDefinition*> ordered;
    for (const auto& definition : schema.Definitions()) if (definition.objectType == type) ordered.push_back(&definition);
    std::ranges::stable_sort(ordered, {}, &ObjectFieldDefinition::order);
    fields_.reserve(ordered.size());
    for (const auto* definition : ordered) {
        Field field;
        field.number = static_cast<std::uint32_t>(fields_.size());
        field.definition = definition;
        field.base = LowerAscii(definition->sourceField);
        const auto valueType = LowerAscii(definition->valueType);
        if (Has(kIntegerTypes, valueType)) field.kind = ValueKind::Integer;
        else if (valueType == "real" || valueType == "unreal") field.kind = ValueKind::Real;
        field.numbers = valueType == "intlist";
        field.profile = LowerAscii(definition->sourceTable) == "profile";
        field.repeat = static_cast<std::uint32_t>(std::max(0, definition->repeat));
        field.data = static_cast<std::uint32_t>(std::max(0, definition->data));
        field.index = definition->index;
        field.append = definition->appendIndex != 0;
        if (field.data > 0 && field.data <= 26) field.base += static_cast<char>('a' + field.data - 1);
        fields_.push_back(std::move(field));
    }
    for (const auto& field : fields_) {
        byId_.emplace(field.definition->fieldId, &field);
        if (field.profile) { keys_[field.base].push_back(&field); continue; }
        if (field.repeat == 0) columns_[field.base].push_back({&field, 0});
        for (std::uint32_t level = 1; field.repeat > 0 && level <= TableLevels(field); ++level)
            columns_[ColumnName(field, level)].push_back({&field, level});
    }
}

const Field* Fields::Find(std::string_view fieldId) const {
    const auto found = byId_.find(std::string(fieldId));
    return found == byId_.end() ? nullptr : found->second;
}
const std::vector<FieldAt>* Fields::Column(const std::string& lowerName) const {
    const auto found = columns_.find(lowerName);
    return found == columns_.end() ? nullptr : &found->second;
}
const std::vector<const Field*>* Fields::Key(const std::string& lowerBase) const {
    const auto found = keys_.find(lowerBase);
    return found == keys_.end() ? nullptr : &found->second;
}
std::uint32_t Fields::TableLevels(const Field& field) const noexcept { return type_ == ObjectType::Doodad ? field.repeat : 4; }
std::string Fields::ColumnName(const Field& field, std::uint32_t level) const {
    if (field.repeat == 0) return field.base;
    return field.base + (type_ == ObjectType::Doodad && level < 10 ? "0" : "") + std::to_string(level);
}
std::string Fields::KeyName(const Field& field, std::uint32_t level) {
    return field.append && level > 1 ? field.base + std::to_string(level - 1) : field.base;
}

Object::Object(ObjectSource source) : source_(std::move(source)) {
    IndexOwn();
    const auto type = source_.fields->Type();
    const auto& columns = source_.tables->front().second.columns;
    if (const auto column = columns.find("code"); type == ObjectType::Ability && column != columns.end() && source_.rows.front())
        if (const auto cell = source_.rows.front()->find(column->second); cell != source_.rows.front()->end()) code_ = SlkText::DecodeToken(cell->second);
    // 技能和科技自己有几级：改过的算改过的，没改过的看表格。
    if (type == ObjectType::Ability || type == ObjectType::Upgrade) {
        const std::string name = type == ObjectType::Ability ? "levels" : "maxlevel";
        const auto column = columns.find(name);
        const auto value = Column(0, column == columns.end() ? 0 : column->second, name);
        if (value.kind == ReadValue::Kind::Integer) levels_ = static_cast<std::uint32_t>(std::clamp(static_cast<std::int32_t>(value.bits), 0, 100000));
    }
    if (type == ObjectType::Ability) SpreadTargets();
    CountOwnKeys();
}

// 编号、等级、数据位置都对得上的才认；写了几遍的认第一遍。
void Object::IndexOwn() {
    read_.clear();
    for (const auto& own : source_.own) {
        const auto& key = own.modification.key;
        const auto* field = source_.fields->Find(key.fieldId);
        if (field && key.dataIndex.value_or(0) == field->data)
            read_.try_emplace(std::uint64_t{field->number} << 32 | key.level.value_or(key.variation.value_or(0)), &own);
    }
}

// 很老的地图里“目标允许”不写等级。游戏载入时把它算作第一级，再给往后的每一级各补一条。
void Object::SpreadTargets() {
    auto& own = source_.own;
    const auto count = own.size();
    bool found = false;
    for (std::size_t index = 0; index < count; ++index) {
        if (!CoversEveryLevel(ObjectType::Ability, own[index].modification.key)) continue;
        found = true;
        own[index].modification.key.level = 1;
        for (std::uint32_t level = 2; level <= levels_; ++level) {
            auto next = own[index];
            next.modification.key.level = level;
            own.push_back(std::move(next));
        }
    }
    if (found) IndexOwn();
}

std::uint32_t Object::Levels(const Field& field) const noexcept { return field.repeat == 0 ? 0 : std::max(field.repeat, levels_); }

bool Object::Applies(const Field& field) const {
    if (source_.fields->Type() != ObjectType::Ability) return true;
    const auto& definition = *field.definition;
    if (definition.useSpecific.empty() && definition.notSpecific.empty()) return true;
    // 自己的编号、照着做的那个技能的编号和它的 code 一列，有一个对得上就算。
    const auto named = [&](const std::vector<std::string>& ids) {
        return Has(ids, source_.id) || Has(ids, source_.original) || (!code_.empty() && Has(ids, code_));
    };
    return (definition.useSpecific.empty() || named(definition.useSpecific)) && (definition.notSpecific.empty() || !named(definition.notSpecific));
}

const OwnValue* Object::Own(const Field& field, std::uint32_t level) const {
    const auto found = read_.find(std::uint64_t{field.number} << 32 | level);
    return found == read_.end() ? nullptr : found->second;
}

ReadValue Object::OwnRead(const OwnValue& own, const Field& field, std::size_t index) const {
    const auto& value = own.modification.value;
    const auto unknown = [&] {
        return ReadValue{ReadValue::Kind::Unknown, "#" + std::to_string(static_cast<int>(own.stored)) + ":" + ValueToDisplayString(value), 0};
    };
    if (own.modification.valueWasOpaque) return unknown();
    if (field.kind == ValueKind::Text) {
        if (own.stored != NativeValueType::String || !own.text) return unknown();
        if (!field.profile || (!field.Whole() && !field.numbers)) return ReadValue::OfText(*own.text);
        const auto parts = SplitParts(*own.text);
        if (field.numbers) return ReadValue::OfInteger(index < parts.size() ? std::atoi(parts[index].c_str()) : 0);
        return ReadValue::OfText(index < parts.size() ? parts[index] : std::string{});
    }
    const bool armour = Armour(source_.fields->Type(), field);
    if (const auto* integer = std::get_if<std::int32_t>(&value); integer && own.stored == NativeValueType::Int32) {
        if (field.kind == ValueKind::Integer && !armour) return ReadValue::OfInteger(*integer);
        // 超过 24 位的整数换成小数时，两条路的舍入不一样。
        const bool unreal = LowerAscii(field.definition->valueType) == "unreal" || armour;
        if (unreal && std::abs(static_cast<long long>(*integer)) <= (1 << 24)) return ReadValue::OfReal(static_cast<float>(*integer), {});
    }
    if (const auto* real = std::get_if<float>(&value)) {
        const auto expected = armour || LowerAscii(field.definition->valueType) == "unreal" ? NativeValueType::Unreal : NativeValueType::Real;
        if ((field.kind == ValueKind::Real || armour) && own.stored == expected) return ReadValue::OfReal(*real, {});
    }
    return unknown();
}

FieldAt Object::ColumnField(const std::string& lowerName) const {
    if (const auto* fields = source_.fields->Column(lowerName))
        for (const auto& at : *fields) if (Applies(*at.field)) return at;
    return {};
}

ReadValue Object::Column(std::size_t table, int x, const std::string& lowerName) const {
    if (const auto at = ColumnField(lowerName); at.field) return Read(at, table, x);
    // 自定义单位的名字编号是游戏自己起的。
    if (source_.custom && source_.fields->Type() == ObjectType::Unit && lowerName == "name") return ReadValue::OfText("custom_" + source_.id);
    if (!source_.rows[table]) return {};
    const auto cell = source_.rows[table]->find(x);
    return cell == source_.rows[table]->end() ? ReadValue{} : ReadValue::OfText(SlkText::DecodeToken(cell->second));
}

ReadValue Object::Read(const FieldAt& at, std::size_t table, int x) const {
    const auto* own = Own(at);
    return own ? OwnRead(*own, *at.field, 0) : Cell(*at.field, table, x);
}

ReadValue Object::Cell(const Field& field, std::size_t table, int x) const {
    std::string text;
    if (source_.rows[table])
        if (const auto found = source_.rows[table]->find(x); found != source_.rows[table]->end()) text = SlkText::DecodeToken(found->second);
    const auto cell = GameNumbers::ReadCell(text);
    if (field.kind == ValueKind::Real || Armour(source_.fields->Type(), field)) return ReadValue::OfReal(GameNumbers::CellReal(cell), text);
    if (field.kind == ValueKind::Integer) return ReadValue::OfInteger(GameNumbers::CellInteger(cell));
    return cell.kind == GameNumbers::Cell::Kind::Text ? ReadValue::OfText(std::move(text)) : ReadValue{};
}

const std::vector<std::string>* Object::Items(std::string_view lowerKey) const {
    if (!source_.section) return nullptr;
    const auto found = source_.section->find(lowerKey);
    return found == source_.section->end() ? nullptr : &found->second.items;
}

ValueKind Object::KindOf(const std::string& lowerKey) const {
    const auto kind = [](const Field& field) { return field.numbers ? ValueKind::Integer : field.kind; };
    if (const auto* fields = source_.fields->Key(lowerKey)) return kind(*fields->front());
    const auto digits = lowerKey.find_last_not_of("0123456789") + 1;
    if (digits < lowerKey.size())
        if (const auto* fields = source_.fields->Key(lowerKey.substr(0, digits)); fields && fields->front()->append) return kind(*fields->front());
    return lowerKey.ends_with("count") ? ValueKind::Integer : ValueKind::Text;
}

// 改过的科技，几级需求按它有几级算，不看说明文件里写的。
bool Object::CountsAsLevels(const std::string& lowerKey) const {
    return lowerKey == "requirescount" && source_.fields->Type() == ObjectType::Upgrade && !source_.own.empty();
}

FieldAt Object::KeyField(const std::string& lowerKey, std::size_t index) const {
    const auto matches = [&](const Field& field, std::uint32_t level) {
        return level <= std::max(1u, Levels(field)) && Applies(field) && (field.repeat > 0 && !field.append || field.index < 0 || static_cast<std::size_t>(field.index) == index);
    };
    if (const auto* fields = source_.fields->Key(lowerKey))
        for (const auto* field : *fields) {
            const auto level = field->repeat == 0 ? 0u : field->append ? 1u : static_cast<std::uint32_t>(index) + 1;
            if (matches(*field, level)) return {field, level};
        }
    // Requires3 这样带数字的键：归每级单独一个键的字段。
    const auto digits = lowerKey.find_last_not_of("0123456789") + 1;
    if (digits < lowerKey.size() && lowerKey.size() - digits < 6 && lowerKey[digits] != '0')
        if (const auto* fields = source_.fields->Key(lowerKey.substr(0, digits)))
            for (const auto* field : *fields) {
                const auto level = static_cast<std::uint32_t>(std::atoi(lowerKey.c_str() + digits)) + 1;
                if (field->append && field->repeat > 0 && matches(*field, level)) return {field, level};
            }
    return {};
}

void Object::CountOwnKeys() {
    if (!HasProfile(source_.fields->Type())) return;
    // 改过一个字段，它每一级的键都重新数一遍：改过的，加上原来就有文字的。
    std::set<const Field*> counted;
    for (const auto& own : source_.own) {
        const auto* field = source_.fields->Find(own.modification.key.fieldId);
        if (!field || !field->profile || !counted.insert(field).second) continue;
        const auto levels = Levels(*field);
        for (std::uint32_t level = levels ? 1 : 0; level <= levels; ++level) {
            const auto name = Fields::KeyName(*field, level);
            auto& count = counts_.try_emplace(name, 0).first->second;
            const auto* value = Own(*field, level);
            const auto* items = Items(name);
            if (field->Whole()) {
                if (field->kind != ValueKind::Text) continue; // 按固定的几项读的数，不看有几项
                if (value && !value->text) uncertain_ = true;
                count = SplitParts(value ? value->text.value_or("") : items ? Join(*items) : std::string{}).size();
                continue;
            }
            const auto index = field->repeat > 0 && !field->append ? level - 1 : static_cast<std::uint32_t>(field->index);
            bool filled = value != nullptr;
            if (!filled && items && index < items->size()) {
                const auto& item = (*items)[index];
                filled = field->kind == ValueKind::Text ? !item.empty() : Number(field->kind, &item) != Number(field->kind, nullptr);
            }
            if (filled) count = std::max<std::size_t>(count, index + 1);
        }
    }
}

std::size_t Object::Count(const std::string& lowerKey) const {
    if (const auto found = counts_.find(lowerKey); found != counts_.end()) return found->second;
    const auto* items = Items(lowerKey);
    return items ? items->size() : 0;
}

ReadValue Object::Item(const std::string& lowerKey, std::size_t index) const {
    const auto kind = KindOf(lowerKey);
    if (CountsAsLevels(lowerKey)) return ReadValue::OfInteger(static_cast<std::int32_t>(levels_));
    if (kind == ValueKind::Text)
        if (const auto count = Count(lowerKey); count > 0) index = std::min(index, count - 1);
    const auto at = KeyField(lowerKey, index);
    if (const auto* own = Own(at)) return OwnRead(*own, *at.field, index);
    const auto* items = Items(lowerKey);
    if (at.field && source_.custom) {
        const bool whole = at.field->Whole();
        if (kind != ValueKind::Text) {
            const std::size_t place = whole ? 0 : index;
            return Number(kind, items && place < items->size() ? &(*items)[place] : nullptr);
        }
        if (!items) return ReadValue::OfText({});
        if (!whole) return ReadValue::OfText(index < items->size() ? (*items)[index] : std::string{});
        const auto parts = SplitParts(Join(*items));
        return ReadValue::OfText(index < parts.size() ? parts[index] : std::string{});
    }
    const auto* item = items && index < items->size() ? &(*items)[index] : nullptr;
    if (kind != ValueKind::Text) return Number(kind, item);
    return item ? ReadValue::OfText(*item) : ReadValue{};
}

std::optional<std::string> Object::Written(const std::string& lowerKey, std::size_t index) const {
    const auto value = Item(lowerKey, index);
    if (value.kind == ReadValue::Kind::Text) return value.text;
    if (value.kind == ReadValue::Kind::None) return std::string{};
    const auto at = KeyField(lowerKey, index);
    if (Own(at) || CountsAsLevels(lowerKey)) {
        if (value.kind == ReadValue::Kind::Integer) return std::to_string(static_cast<std::int32_t>(value.bits));
        return value.kind == ReadValue::Kind::Real ? GameNumbers::RealText(std::bit_cast<float>(value.bits)) : std::nullopt;
    }
    // 没改过的数照原来的写法。
    if (at.field && source_.custom && at.field->Whole()) index = 0;
    const auto* items = Items(lowerKey);
    return items && index < items->size() ? (*items)[index] : "0";
}

std::vector<std::string> Object::KeyNames() const {
    std::vector<std::string> names;
    if (source_.section) for (const auto& [key, value] : *source_.section) names.push_back(key);
    for (const auto& [key, count] : counts_) if (!source_.section || !source_.section->contains(key)) names.push_back(key);
    if (CountsAsLevels("requirescount")) names.emplace_back("requirescount");
    return names;
}

ReadValue Object::Quoted(std::string_view column) const {
    const auto type = source_.fields->Type();
    if (type != ObjectType::Ability && type != ObjectType::Upgrade) return {};
    // 改过的值不分大小写都认；技能第五级往上没有自己的列，改过的也认。
    if (type == ObjectType::Ability && !source_.own.empty()) {
        const auto lower = LowerAscii(column);
        auto at = ColumnField(lower);
        const auto digits = lower.find_last_not_of("0123456789") + 1;
        if (!at.field && digits < lower.size() && lower.size() - digits < 6 && lower[digits] != '0')
            if (const auto level = static_cast<std::uint32_t>(std::atoi(lower.c_str() + digits)); level > 4)
                if (at = ColumnField(lower.substr(0, digits) + "4"); at.field) at.level = level;
        if (at.field && at.level <= std::max(1u, Levels(*at.field)))
            if (const auto* own = Own(at)) {
                auto value = OwnRead(*own, *at.field, 0);
                if (value.kind == ReadValue::Kind::Integer) value = ReadValue::OfReal(GameNumbers::FromInteger(static_cast<std::int32_t>(value.bits)), {});
                return value;
            }
    }
    // 表格里的列名要一字不差。科技只看表格：自定义科技在表格里没有自己的一行，是 0。
    if (type == ObjectType::Upgrade && source_.custom) return ReadValue::OfReal(0.0f, {});
    std::string name(column);
    const auto digits = name.find_last_not_of("0123456789") + 1;
    if (type == ObjectType::Ability && digits < name.size() && std::atoi(name.c_str() + digits) > 4) name = name.substr(0, digits) + "4";
    const auto& table = source_.tables->front().second;
    const auto x = table.columns.find(LowerAscii(name));
    if (x == table.columns.end() || !source_.rows.front() || SlkText::DecodeToken(table.cells.at(1).at(x->second)) != name) return ReadValue::OfReal(0.0f, {});
    const auto cell = source_.rows.front()->find(x->second);
    const auto text = cell == source_.rows.front()->end() ? std::string{} : SlkText::DecodeToken(cell->second);
    return ReadValue::OfReal(GameNumbers::CellReal(GameNumbers::ReadCell(text)), text);
}

std::optional<std::string> Difference(const Object& before, const Object& after, std::size_t& checked) {
    const auto& fields = *before.Source().fields;
    const auto differs = [&](const std::string& name, const ReadValue& old, const ReadValue& now) -> std::optional<std::string> {
        ++checked;
        if (old == now) return std::nullopt;
        return name + "：" + Describe(old) + " → " + Describe(now);
    };
    // 清空了的文字写进表格是没有这一格，或者原版自己用的下划线；只在原版也有这种格子的列里才这样写。
    const auto column = [&](const std::string& name, const ReadValue& old, const ReadValue& now) -> std::optional<std::string> {
        const auto empty = [](const ReadValue& value) {
            return value.kind == ReadValue::Kind::None || (value.kind == ReadValue::Kind::Text && (value.text.empty() || value.text == "_"));
        };
        if (empty(old) && empty(now)) { ++checked; return std::nullopt; }
        return differs(name, old, now);
    };
    const auto& tables = *before.Source().tables;
    for (std::size_t table = 0; table < tables.size(); ++table)
        for (const auto& [name, x] : tables[table].second.columns) {
            if (x == 1) continue;
            // 有的字段只认原来那个技能的编号，搬走以后对不上了：游戏照样按同一种类型去读这一格。
            const auto was = before.ColumnField(name).field, now = after.ColumnField(name).field;
            if (auto found = column(name, !was && now ? before.Cell(*now, table, x) : before.Column(table, x, name),
                    was && !now ? after.Cell(*was, table, x) : after.Column(table, x, name))) return found;
        }
    // 技能第五级往上没有自己的列：改过的留在物编文件里，没改过的跟着第四级。
    // 只认原来那个技能的编号的字段，搬走以后留在物编文件里的也读不到了，全跟着第四级那一格。
    for (const auto& field : fields.All()) {
        const auto columns = fields.TableLevels(field);
        if (field.profile || field.repeat == 0 || before.Levels(field) <= columns) continue;
        const auto last = fields.ColumnName(field, columns);
        if (before.ColumnField(last).field != &field) continue;
        const bool stillAsked = after.ColumnField(last).field == &field;
        for (std::size_t table = 0; table < tables.size(); ++table) {
            const auto x = tables[table].second.columns.find(last);
            if (x == tables[table].second.columns.end()) continue;
            for (auto level = columns + 1; level <= before.Levels(field); ++level)
                if (auto found = column(field.base + std::to_string(level), before.Read({&field, level}, table, x->second),
                        stillAsked ? after.Read({&field, level}, table, x->second) : after.Cell(field, table, x->second))) return found;
            break;
        }
    }
    if (!HasProfile(fields.Type())) return std::nullopt;
    std::set<std::string> keys;
    for (auto& name : before.KeyNames()) keys.insert(std::move(name));
    for (auto& name : after.KeyNames()) keys.insert(std::move(name));
    for (const auto name : FirstOnlyKeys(fields.Type())) keys.insert(std::string(name));
    for (const auto& key : keys) {
        const auto reading = ReadingOf(fields.Type(), key);
        std::size_t count = reading.count;
        if (reading.how == KeyReading::How::First) count = 1;
        if (reading.how == KeyReading::How::List) {
            count = before.Count(key);
            if (auto found = differs(key + " 的项数", ReadValue::OfInteger(static_cast<std::int32_t>(count)),
                    ReadValue::OfInteger(static_cast<std::int32_t>(after.Count(key))))) return found;
        }
        for (std::size_t index = 0; index < count; ++index)
            if (auto found = differs(key + (count > 1 ? " 第 " + std::to_string(index + 1) + " 项" : ""), before.Item(key, index), after.Item(key, index))) return found;
    }
    return std::nullopt;
}

} // namespace War3Map::ObjectData::GameRead
