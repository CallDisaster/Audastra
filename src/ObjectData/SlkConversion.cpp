#include "SlkConversion.h"

#include "War3MapCore/Text/TextUtil.h"

#include <algorithm>
#include <bit>
#include <set>
#include <tuple>

namespace War3Map::ObjectData::SlkText {
namespace {

using namespace GameRead;
using War3Map::Text::LowerAscii;

constexpr const char* kNoCell = "表格里没有对应的列或行";
constexpr const char* kNoNumber = "数字没有读回来一样的写法";
constexpr const char* kOtherType = "存法和字段类型对不上";

struct CellText {
    std::string token;
    bool missing = false;         // 写成没有这一格
    const char* reason = nullptr; // 写不进去的原因
};

class Mover {
public:
    Mover(const Object& before, EmptyCells& empty)
        : before_(before), source_(before.Source()), fields_(*source_.fields), tables_(*source_.tables), empty_(empty) {}

    Conversion Run() {
        if (std::ranges::any_of(source_.own, [](const auto& own) { return own.modification.valueWasOpaque; })) return Refuse("有的修改读不出来");
        if (before_.Uncertain()) return Refuse("有一处文字说不准是什么");
        if (!Sort()) return Refuse("同一个字段写了两遍");
        for (const auto* row : source_.rows) result_.rows.push_back(row ? *row : SlkRow{});
        for (const auto& [number, values] : cells_) Cells(fields_.All()[number], values);
        if (source_.custom) Named();
        Keys();
        if (!refused_.empty()) return Refuse(std::move(refused_));
        Section section;
        const auto after = Converted(before_, result_, section);
        std::size_t checked = 0;
        if (auto difference = Difference(before_, after, checked)) return Refuse("搬进表格以后有一处读出来不一样（" + *difference + "）");
        return std::move(result_);
    }

private:
    Conversion Refuse(std::string why) {
        Conversion refused;
        refused.refused = std::move(why);
        return refused;
    }
    void Keep(const OwnValue* own, std::string why) { result_.kept.emplace_back(own, std::move(why)); }

    // 每条修改归到表格的一个字段或说明文件的一个键；游戏问不到的单独放着。
    bool Sort() {
        std::set<std::tuple<std::string, std::uint32_t, std::uint32_t>> seen;
        for (const auto& own : source_.own) {
            const auto& key = own.modification.key;
            const auto level = key.level.value_or(key.variation.value_or(0));
            if (!seen.emplace(key.fieldId, level, key.dataIndex.value_or(0)).second) return false;
            const auto* field = fields_.Find(key.fieldId);
            // 老图里有不分等级就存下来的，等级和数据位置要和字段定义都对得上，游戏才读得到。
            const bool asked = field && before_.Applies(*field) && key.dataIndex.value_or(0) == field->data
                && (field->repeat == 0) == (level == 0) && level <= before_.Levels(*field)
                && (field->profile || before_.ColumnField(fields_.ColumnName(*field, std::min(level, fields_.TableLevels(*field)))).field == field);
            if (!asked) result_.unread.push_back(&own);
            else if (field->profile) owners_[Fields::KeyName(*field, level)].push_back(&own);
            else cells_[field->number].emplace(level, &own);
        }
        return true;
    }

    CellText Cell(const ReadValue& value, std::size_t table, int x) {
        switch (value.kind) {
        case ReadValue::Kind::Integer: return {std::to_string(static_cast<std::int32_t>(value.bits))};
        case ReadValue::Kind::Real:
            if (auto text = GameNumbers::RealText(std::bit_cast<float>(value.bits))) return {std::move(*text)};
            return {{}, false, kNoNumber};
        case ReadValue::Kind::Text: break;
        default: return {{}, false, kOtherType};
        }
        const auto& text = value.text;
        if (text.empty() || text == "_") {
            const auto style = empty_.Of(table, x);
            if (style == EmptyCells::Style::Never) return {{}, false, "清空了的文字"};
            return style == EmptyCells::Style::Missing ? CellText{{}, true} : CellText{"\"_\""};
        }
        // 开头像数字的，游戏在表格里会当成数。
        if (GameNumbers::ReadCell(text).kind != GameNumbers::Cell::Kind::Text) return {{}, false, "文字开头像数字"};
        if (auto token = StringToken(text)) return {std::move(*token)};
        return {{}, false, "文字里有引号、分号或换行"};
    }

    // 写进有这一列的每一张表；写不进去时返回原因。
    const char* Put(const Field& field, std::uint32_t level) {
        std::vector<std::tuple<std::size_t, int, CellText>> cells;
        const auto name = fields_.ColumnName(field, level);
        for (std::size_t table = 0; table < tables_.size(); ++table) {
            const auto column = tables_[table].second.columns.find(name);
            if (column == tables_[table].second.columns.end()) continue;
            if (!source_.rows[table]) return kNoCell;
            auto cell = Cell(before_.Read({&field, level}, table, column->second), table, column->second);
            if (cell.reason) return cell.reason;
            cells.emplace_back(table, column->second, std::move(cell));
        }
        for (auto& [table, x, cell] : cells) {
            if (cell.missing) result_.rows[table].erase(x);
            else result_.rows[table][x] = std::move(cell.token);
        }
        return cells.empty() ? kNoCell : nullptr;
    }

    void Cells(const Field& field, const std::map<std::uint32_t, const OwnValue*>& values) {
        const auto columns = fields_.TableLevels(field);
        const OwnValue* last = nullptr; // 写进最后一列的那一级
        for (const auto& [level, own] : values) {
            if (field.repeat > 0 && level > columns) break;
            if (const auto* reason = Put(field, level)) Keep(own, reason);
            else if (level == columns) last = own;
        }
        if (field.repeat == 0 || before_.Levels(field) <= columns) return;
        // 第五级往上没有自己的列，没改过的都跟着第四级那一格。
        const auto name = fields_.ColumnName(field, columns);
        std::size_t table = 0;
        while (table < tables_.size() && (!source_.rows[table] || !tables_[table].second.columns.contains(name))) ++table;
        if (table == tables_.size()) {
            for (auto above = values.upper_bound(columns); above != values.end(); ++above) Keep(above->second, kNoCell);
            return;
        }
        const auto x = tables_[table].second.columns.at(name);
        auto shown = before_.Cell(field, table, x);
        if (const auto written = before_.Read({&field, columns}, table, x); last && written != shown) {
            auto level = columns + 1;
            while (level <= before_.Levels(field) && values.contains(level)) ++level;
            if (level <= before_.Levels(field)) {
                if (const auto old = source_.rows[table]->find(x); old != source_.rows[table]->end()) result_.rows[table][x] = old->second;
                else result_.rows[table].erase(x);
                Keep(last, "第四级和第五级往上不一样");
            } else shown = written;
        }
        for (auto above = values.upper_bound(columns); above != values.end(); ++above)
            if (before_.Read({&field, above->first}, table, x) != shown) Keep(above->second, "第五级往上没有自己的列");
    }

    // 自定义单位的名字编号是游戏自己起的，写进表格才读得到一样的；编号换成自己的。
    void Named() {
        for (std::size_t table = 0; table < tables_.size(); ++table) {
            if (!source_.rows[table]) continue;
            result_.rows[table][1] = "\"" + source_.id + "\"";
            const auto name = tables_[table].second.columns.find("name");
            if (fields_.Type() == ObjectType::Unit && name != tables_[table].second.columns.end() && !before_.ColumnField("name").field)
                result_.rows[table][name->second] = "\"custom_" + source_.id + "\"";
        }
    }

    void Keys() {
        std::set<std::string> names;
        for (const auto& [name, owners] : owners_) names.insert(name);
        for (auto& name : before_.KeyNames()) if (source_.custom || name == "requirescount") names.insert(std::move(name));
        if (source_.custom) for (const auto name : FirstOnlyKeys(fields_.Type())) names.insert(std::string(name));
        for (const auto& name : names) Key(name);
    }

    void Key(const std::string& name) {
        const SectionKey* old = nullptr;
        if (source_.section) if (const auto found = source_.section->find(name); found != source_.section->end()) old = &found->second;
        const auto oldCount = old ? old->items.size() : 0;
        const auto owners = owners_.find(name);
        const auto reading = ReadingOf(fields_.Type(), name);
        std::size_t count = before_.Count(name);
        if (reading.how == KeyReading::How::First) count = before_.Item(name, 0).kind == ReadValue::Kind::None ? 0 : 1;
        if (reading.how == KeyReading::How::Numbers)
            count = owners == owners_.end() && !old && name != "requirescount" ? 0 : std::max<std::size_t>(reading.count, oldCount);
        std::vector<std::string> tokens;
        const auto add = [&tokens](const std::optional<std::string>& text) {
            auto token = text ? GameItemToken(*text) : std::nullopt;
            if (token) tokens.push_back(std::move(*token));
            return token.has_value();
        };
        std::size_t written = 0;
        while (written < count && add(before_.Written(name, written))) ++written;
        if (written < count) {
            // 有一项写不出来：这个键改过的都留在物编文件里，这里照原来的写，没改过的几项不变。
            if (owners == owners_.end()) { refused_ = "说明文件里的 " + name + " 写不出一样的"; return; }
            for (const auto* own : owners->second) Keep(own, "写不进说明文件的文字或数字");
            tokens.clear();
            std::size_t needed = 0; // 末尾只是替改过的几项占位的，不用写
            for (std::size_t index = 0; index < count; ++index) {
                const auto at = before_.KeyField(name, index);
                const bool mine = before_.Own(at) != nullptr;
                if (mine && index >= oldCount && at.field->Whole()) break;
                const auto text = !mine ? before_.Written(name, index)
                    : std::optional(index < oldCount ? old->items[index] : at.field->kind == ValueKind::Text ? std::string{} : std::string("0"));
                if (!add(text)) { refused_ = "说明文件里的 " + name + " 写不出一样的"; return; }
                if (!mine || index < oldCount) needed = tokens.size();
            }
            tokens.resize(needed);
        }
        if (tokens.empty() && source_.custom) return;
        ProfileEntry entry{old ? old->name : Title(name), {}};
        for (std::size_t index = 0; index < tokens.size(); ++index) entry.value += (index ? "," : "") + tokens[index];
        if (!source_.custom && SplitGameItems(entry.value) == (old ? old->items : std::vector<std::string>{})) return; // 原来那几行不用动
        result_.keys[name] = std::move(entry);
    }

    std::string Title(const std::string& name) const {
        if (const auto at = before_.KeyField(name, 0); at.field) return at.field->definition->sourceField + name.substr(at.field->base.size());
        return name == "requirescount" ? "Requirescount" : name;
    }

    const Object& before_;
    const ObjectSource& source_;
    const Fields& fields_;
    const SlkTables& tables_;
    EmptyCells& empty_;
    Conversion result_;
    std::string refused_;
    std::map<std::uint32_t, std::map<std::uint32_t, const OwnValue*>> cells_; // 字段 → 等级 → 修改
    std::map<std::string, std::vector<const OwnValue*>> owners_;              // 说明文件的键 → 改过它的修改
};

} // namespace

EmptyCells::Style EmptyCells::Of(std::size_t table, int x) {
    const std::lock_guard lock(mutex_);
    const auto [at, added] = known_.try_emplace({table, x}, Style::Never);
    if (!added) return at->second;
    const auto& source = (*tables_)[table].second;
    for (const auto& [id, y] : source.rows) {
        const auto& row = source.cells.at(y);
        const auto cell = row.find(x);
        const auto text = cell == row.end() ? std::string{} : DecodeToken(cell->second);
        if (text == "_") return at->second = Style::Underscore;
        if (text.empty()) at->second = Style::Missing;
    }
    return at->second;
}

Conversion Convert(const GameRead::Object& before, EmptyCells& empty) { return Mover(before, empty).Run(); }

GameRead::Object Converted(const GameRead::Object& before, const Conversion& conversion, GameRead::Section& section) {
    auto source = before.Source();
    section = before.Source().custom || !source.section ? GameRead::Section{} : *source.section;
    for (const auto& [name, entry] : conversion.keys) {
        section.erase(name);
        if (auto items = SplitGameItems(entry.value); !items.empty()) section.emplace(name, GameRead::SectionKey{entry.key, std::move(items)});
    }
    source.section = &section;
    source.original = source.id;
    source.custom = false;
    source.own.clear();
    for (const auto& [own, why] : conversion.kept) source.own.push_back(*own);
    for (std::size_t table = 0; table < source.rows.size(); ++table) if (source.rows[table]) source.rows[table] = &conversion.rows[table];
    return GameRead::Object(std::move(source));
}

} // namespace War3Map::ObjectData::SlkText
