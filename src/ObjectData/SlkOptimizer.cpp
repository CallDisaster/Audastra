#include "War3MapCore/ObjectData/SlkOptimizer.h"

#include "QuotedNumbers.h"
#include "SlkConversion.h"
#include "War3MapCore/MapData/MapAuxiliary.h"
#include "War3MapCore/ObjectData/StandardObjectCatalog.h"
#include "War3MapCore/Parallel.h"
#include "War3MapCore/Text/TextUtil.h"

#include <algorithm>
#include <array>
#include <bit>
#include <deque>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <tuple>
#include <unordered_map>

namespace War3Map::ObjectData {
namespace {

using namespace SlkText;
using War3Map::Text::LowerAscii;

constexpr std::array<std::pair<ObjectType, const char*>, 7> kObjectFiles{{
    {ObjectType::Unit, "war3map.w3u"}, {ObjectType::Item, "war3map.w3t"}, {ObjectType::Ability, "war3map.w3a"},
    {ObjectType::Buff, "war3map.w3h"}, {ObjectType::Upgrade, "war3map.w3q"}, {ObjectType::Doodad, "war3map.w3d"},
    {ObjectType::Destructable, "war3map.w3b"}}};

// 自定义物体的 profile 节追加到按类型固定的一个文件里；新 ID 不与任何已有节同名。
std::string ProfileOutput(ObjectType type) {
    switch (type) {
    case ObjectType::Unit: return "Units\\CampaignUnitStrings.txt";
    case ObjectType::Item: return "Units\\ItemStrings.txt";
    case ObjectType::Ability: return "Units\\CampaignAbilityStrings.txt";
    case ObjectType::Buff: return "Units\\CommonAbilityStrings.txt";
    case ObjectType::Upgrade: return "Units\\CampaignUpgradeStrings.txt";
    default: return {};
    }
}

std::string MemberName(std::string path) {
    std::replace(path.begin(), path.end(), '/', '\\');
    return path;
}
std::string Lower(std::string_view path) { return LowerAscii(MemberName(std::string(path))); }
std::string TextOf(const std::vector<std::byte>& bytes) { return {reinterpret_cast<const char*>(bytes.data()), bytes.size()}; }
std::vector<std::byte> BytesOf(std::string_view text) {
    return {reinterpret_cast<const std::byte*>(text.data()), reinterpret_cast<const std::byte*>(text.data() + text.size())};
}

Status Fail(std::string code, std::string message) { return Status::Failure("Object.SlkOptimizer", std::move(code), std::move(message)); }

// 有说明文件的几类：同一个编号的说明都在一个库里，不分类别，也不分大小写。
bool HasProfile(ObjectType type) { return type != ObjectType::Doodad && type != ObjectType::Destructable; }

// 一次读取视图：地图同名成员优先于游戏文件，与游戏加载顺序一致。
class SourceView {
public:
    SourceView(const SlkOptimizerInput& input, const std::map<std::string, std::vector<std::byte>>* overlay)
        : input_(input), overlay_(overlay) {}

    std::optional<std::vector<std::byte>> Member(const std::string& name) const {
        if (overlay_) if (const auto found = overlay_->find(Lower(name)); found != overlay_->end()) return found->second;
        return input_.mapMember(MemberName(name));
    }
    std::optional<std::string> Read(const std::string& path) const {
        if (const auto member = Member(path)) return TextOf(*member);
        const auto game = input_.gameFile(path);
        return game.Succeeded() ? std::optional(TextOf(*game.value)) : std::nullopt;
    }

private:
    const SlkOptimizerInput& input_;
    const std::map<std::string, std::vector<std::byte>>* overlay_;
};

// 游戏把全部说明文件当成一个库：节名和键不分大小写，同名的节合在一起，同一个键再写一遍是接着往后加几项。
class Profiles {
public:
    struct Line {
        std::string path;
        const ProfileEntry* entry = nullptr;
    };

    explicit Profiles(const SourceView& view) {
        for (const auto& path : StandardObjectCatalog::GameProfileFiles())
            if (auto text = view.Read(path)) files_.emplace_back(MemberName(path), ParseRawProfile(std::move(*text)));
    }
    const std::pair<std::string, RawProfileFile>* File(const std::string& path) const {
        const auto found = std::ranges::find(files_, Lower(path), [](const auto& file) { return Lower(file.first); });
        return found == files_.end() ? nullptr : &*found;
    }
    // 一节里的一个键写在哪几行，按游戏读到的先后。
    std::vector<Line> Lines(const std::string& lowerId, const std::string& lowerKey) const {
        std::vector<Line> lines;
        for (const auto& [path, file] : files_) {
            const auto found = file.sectionsByLowerId.find(lowerId);
            if (found == file.sectionsByLowerId.end()) continue;
            for (const auto index : found->second) for (const auto& entry : file.sections[index].entries)
                if (LowerAscii(entry.key) == lowerKey) lines.push_back({path, &entry});
        }
        return lines;
    }
    const GameRead::Section& Of(std::string_view id) {
        const auto lowerId = LowerAscii(id);
        const auto [at, added] = sections_.try_emplace(lowerId);
        if (added) for (const auto& [path, file] : files_) {
            const auto found = file.sectionsByLowerId.find(lowerId);
            if (found == file.sectionsByLowerId.end()) continue;
            for (const auto index : found->second) for (const auto& entry : file.sections[index].entries) {
                auto items = SplitGameItems(entry.value);
                if (items.empty()) continue;
                auto& key = at->second.try_emplace(LowerAscii(entry.key), GameRead::SectionKey{entry.key, {}}).first->second;
                std::ranges::move(items, std::back_inserter(key.items));
            }
        }
        return at->second;
    }
    std::set<std::string> SectionIds() const {
        std::set<std::string> ids;
        for (const auto& [path, file] : files_) for (const auto& [id, indices] : file.sectionsByLowerId) ids.insert(id);
        return ids;
    }
    const std::vector<std::pair<std::string, RawProfileFile>>& Files() const { return files_; }

private:
    std::vector<std::pair<std::string, RawProfileFile>> files_; // 游戏读入的先后
    std::map<std::string, GameRead::Section> sections_;
};

// 物编里的文字：完整的 TRIGSTR 引用按地图字符串表展开，每条引用只查一次；夹在文字中间的引用无法确定，返回空。
class ObjectTexts {
public:
    explicit ObjectTexts(const MapData::StringTableDocument* strings) : strings_(strings) {}
    std::optional<std::string> operator()(const Value& value) const {
        const auto* text = std::get_if<std::string>(&value);
        if (!text) return std::nullopt;
        if (text->find("TRIGSTR_") == std::string::npos) return *text;
        if (!strings_) return std::nullopt;
        const auto [at, added] = resolved_.try_emplace(*text);
        if (added)
            if (auto resolved = strings_->Resolve(*text); resolved.Succeeded() && resolved.value->find("TRIGSTR_") == std::string::npos)
                at->second = std::move(*resolved.value);
        return at->second;
    }

private:
    const MapData::StringTableDocument* strings_;
    mutable std::unordered_map<std::string, std::optional<std::string>> resolved_;
};

// 物编文件里引用字符串表的文字直接写成原文，返回有没有改动。游戏给一项文字留 1024 个字节（含结尾的 0），放不下的照旧引用。
Result<bool> WriteTexts(NativeObjectDocument& document, const ObjectTexts& texts) {
    constexpr std::size_t maximum = 1023;
    std::vector<std::tuple<ObjectKey, ModificationKey, std::string>> changes;
    for (const auto& record : document.Objects()) for (const auto& modification : record.modifications) {
        const auto* text = std::get_if<std::string>(&modification.value);
        if (!text || !text->starts_with("TRIGSTR_")) continue;
        // 同一个字段写了两遍的，只按字段说不清改的是哪一个。
        if (std::ranges::count(record.modifications, modification.key, &ObjectModification::key) != 1) continue;
        if (auto written = texts(modification.value); written && written->size() <= maximum)
            changes.emplace_back(record.key, modification.key, std::move(*written));
    }
    for (auto& [object, key, text] : changes)
        if (auto status = document.SetModification(object, key, std::move(text)); !status.Succeeded()) return {std::nullopt, std::move(status.diagnostics)};
    return Result<bool>::Success(!changes.empty());
}

Result<SlkTables> LoadTables(const SourceView& view, const CatalogSourceSpec& spec) {
    SlkTables tables;
    for (const auto& path : spec.slkFiles) {
        auto text = view.Read(path);
        if (!text) return {std::nullopt, Fail("SLK_TABLE_MISSING", "无法读取物编表 " + path + "。").diagnostics};
        auto parsed = ParseRawSlk(std::move(*text));
        if (!parsed.Succeeded())
            return {std::nullopt, Fail("SLK_TABLE_INVALID", "物编表 " + path + " 无法解析：" + parsed.diagnostics.front().message).diagnostics};
        tables.emplace_back(path, std::move(*parsed.value));
    }
    return Result<SlkTables>::Success(std::move(tables));
}

std::vector<const SlkRow*> RowsOf(const SlkTables& tables, const std::string& id) {
    std::vector<const SlkRow*> rows;
    for (const auto& [path, table] : tables) {
        const auto row = table.rows.find(id);
        rows.push_back(row == table.rows.end() ? nullptr : &table.cells.at(row->second));
    }
    return rows;
}

// 两行的差别：现在应当是什么样，去掉了的格子写成空的。
SlkRow ChangedCells(const SlkRow& before, const SlkRow& after) {
    SlkRow changed;
    for (const auto& [x, token] : before) if (!after.contains(x) && !token.empty()) changed[x] = {};
    for (const auto& [x, token] : after) if (const auto old = before.find(x); old == before.end() || old->second != token) changed[x] = token;
    return changed;
}

// 提示文字里的 <编号,列名>：游戏显示时换成那个技能或科技的数。
using QuotedColumns = std::map<std::string, std::set<std::string>>;
void FindQuoted(std::string_view text, QuotedColumns& quoted) {
    for (auto at = text.find('<'); at != std::string_view::npos; at = text.find('<', at + 1)) {
        const auto comma = text.find(',', at + 1);
        if (comma == std::string_view::npos) return;
        if (comma != at + 5) continue;
        const auto end = text.find_first_of(",>", comma + 1);
        if (end == std::string_view::npos) return;
        quoted[std::string(text.substr(at + 1, 4))].emplace(text.substr(comma + 1, end - comma - 1));
    }
}

// 能写进表格的编号。开头像数字的，游戏在表格里会当成数，整行都认不出来。
bool ValidId(std::string_view id) {
    return id.size() == 4 && GameNumbers::ReadCell(id).kind == GameNumbers::Cell::Kind::Text && std::ranges::all_of(id, [](unsigned char c) {
        return c > 32 && c < 127 && c != '"' && c != ';' && c != ',' && c != '[' && c != ']';
    });
}

// 搬进表格的一个物体。
struct Moved {
    std::string id;
    bool custom = false;
    std::unique_ptr<GameRead::Section> section; // 沿用原版的说明里，引用的数写好了的一份
    std::unique_ptr<GameRead::Object> before;
    Conversion conversion;
};

// 一类物体：物编文件、原版的表格和字段，搬进表格的物体。
struct Family {
    ObjectType type = ObjectType::Unit;
    std::string objectFile;
    const CatalogSourceSpec* spec = nullptr;
    std::unique_ptr<NativeObjectDocument> document;
    bool editable = false;
    bool changed = false;               // 物编文件要重新写出
    SlkTables tables;
    std::unique_ptr<GameRead::Fields> fields;
    std::unique_ptr<EmptyCells> empty;
    std::vector<Moved> moved;
    std::vector<std::unique_ptr<GameRead::Object>> stayed; // 看过以后留在物编文件里的
    std::set<std::string> originals;    // 留在物编文件里的自定义物体照着做的原版物体：表格里的这几行不能动
};

class Optimizer {
public:
    explicit Optimizer(const SlkOptimizerInput& input)
        : input_(input), before_(input, nullptr), profiles_(before_), specs_(StandardObjectCatalog::DefaultSources()) {}

    Result<SlkOptimizerResult> Run() {
        for (const auto step : {&Optimizer::Open, &Optimizer::Move, &Optimizer::Write, &Optimizer::Verify})
            if (auto status = (this->*step)(); !status.Succeeded()) return {std::nullopt, std::move(status.diagnostics)};
        return Result<SlkOptimizerResult>::Success(std::move(result_));
    }

private:
    // 读物编文件，引用字符串表的文字换成原文。
    Status Open() {
        for (const auto* family : {"unit", "item", "ability", "buff", "upgrade", "doodad", "destructable", "misc", "txt"})
            if (before_.Member(std::string("table\\") + family + ".ini"))
                return Fail("SLK_LNI_UNSUPPORTED", "地图含 LNI 物编（table 目录），SLK 优化只处理已保存的物编文件，不能忽略它的内容。");
        if (const auto wts = before_.Member("war3map.wts"))
            if (auto parsed = MapData::ParseStringTable(*wts); parsed.Succeeded()) strings_ = std::move(*parsed.value);
        texts_ = std::make_unique<ObjectTexts>(strings_ ? &*strings_ : nullptr);
        for (const auto& [type, objectFile] : kObjectFiles) {
            const auto bytes = before_.Member(objectFile);
            if (!bytes) continue;
            stringsBefore_.Read(TextOf(*bytes));
            auto parsed = NativeObjectCodec(type).Parse(*bytes);
            auto* document = dynamic_cast<NativeObjectDocument*>(parsed.document.get());
            if (!parsed.Succeeded() || !document || !document->IsStructurallySafe())
                return Fail("SLK_OBJECT_INVALID", std::string(objectFile) + " 无法完整解析，不能做 SLK 优化。");
            parsed.document.release();
            auto& family = families_.emplace_back();
            family.type = type;
            family.objectFile = objectFile;
            family.spec = &*std::ranges::find(specs_, type, &CatalogSourceSpec::type);
            family.document.reset(document);
            // 第 3 版地图的外观字段另存在 war3mapSkin.*，只搬走一半会让物体丢名字和图标，因此整类保留。
            family.editable = document->Version() != 3 && document->IsEditable();
            if (!family.editable) {
                const auto customs = document->CustomObjectCount();
                result_.keptCustomObjects += customs;
                if (customs > 0) result_.notes.push_back(family.objectFile + " 的格式版本不支持结构修改，" + std::to_string(customs) + " 个自定义物体保留在物编文件里。");
                continue;
            }
            auto written = WriteTexts(*document, *texts_);
            if (!written.Succeeded()) return {std::move(written.diagnostics)};
            family.changed = *written.value;
        }
        return Status::Ok();
    }

    Status Move() {
        // 字段定义只读了原版的；图里带着自己的一份时，哪个字段写在哪一列说不准。
        for (const auto& source : ObjectFieldSchema::DefaultSources())
            if (before_.Member(source.metadataFile)) {
                result_.notes.push_back("图里带着自己的字段定义表 " + MemberName(source.metadataFile) + "，物体都留在物编文件里。");
                for (const auto& family : families_) if (family.editable) result_.keptCustomObjects += family.document->CustomObjectCount();
                return Status::Ok();
            }
        for (const auto& family : families_) for (const auto& record : family.document->Objects()) {
            ++uses_[UseKey(family.type, record.key.rawcode)];
            for (const auto& modification : record.modifications) if (const auto text = (*texts_)(modification.value)) FindQuoted(*text, quoted_);
        }
        for (const auto& [path, file] : profiles_.Files())
            for (const auto& section : file.sections) for (const auto& entry : section.entries) FindQuoted(entry.value, quoted_);
        for (const auto& spec : specs_) if (HasProfile(spec.type))
            if (auto text = before_.Read(spec.slkFiles.front()))
                if (const auto table = ParseRawSlk(std::move(*text)); table.Succeeded())
                    for (const auto& [id, row] : table.value->rows) ++rows_[LowerAscii(id)];

        for (auto& family : families_) {
            const auto objects = family.document->Objects();
            if (!family.editable || std::ranges::all_of(objects, [](const auto& record) { return !record.parentRawcode && record.modifications.empty(); })) continue;
            auto tables = LoadTables(before_, *family.spec);
            if (!tables.Succeeded()) return {std::move(tables.diagnostics)};
            family.tables = std::move(*tables.value);
            family.fields = std::make_unique<GameRead::Fields>(*input_.schema, family.type);
            family.empty = std::make_unique<EmptyCells>(family.tables);
            std::vector<const ObjectRecord*> moving;
            for (const auto& record : objects) if (record.parentRawcode) moving.push_back(&record);
            auto reasons = MoveAll(family, moving);
            for (std::size_t index = 0; index < moving.size(); ++index) {
                if (reasons[index].empty()) { ++result_.convertedObjects; continue; }
                ++result_.keptCustomObjects;
                family.originals.insert(*moving[index]->parentRawcode);
                result_.notes.push_back(moving[index]->key.rawcode + "：" + reasons[index] + "，保留在物编文件里。");
            }
            // 改过的原版物体：直接改表格里它自己的那一行。装饰物和可破坏物很少，照旧留着。
            if (!HasProfile(family.type) || input_.keepOriginals) continue;
            moving.clear();
            // 编号在原版表里找不到的，改了游戏也用不上。
            for (const auto& record : objects)
                if (!record.parentRawcode && !record.modifications.empty() && !family.originals.contains(record.key.rawcode)
                    && family.tables.front().second.rows.contains(record.key.rawcode)) moving.push_back(&record);
            reasons = MoveAll(family, moving);
            for (std::size_t index = 0; index < moving.size(); ++index) {
                if (reasons[index].empty()) ++result_.convertedOriginals;
                else result_.notes.push_back(moving[index]->key.rawcode + "：" + reasons[index] + "，改过的值保留在物编文件里。");
            }
        }
        WriteNumbers();
        for (const auto& [reason, tally] : kept_)
            result_.notes.push_back("留在物编文件的修改（" + reason + "）：" + std::to_string(tally.first) + " 项，例如 " + tally.second + "。");
        if (unread_.first > 0)
            result_.notes.push_back("游戏不读的修改没有带上：" + std::to_string(unread_.first) + " 项，例如 " + unread_.second + "。");
        return Status::Ok();
    }

    std::string UseKey(ObjectType type, const std::string& id) const {
        return HasProfile(type) ? LowerAscii(id) : std::string(ToString(type)) + ":" + id;
    }

    // 搬走的物体，说明文字里引用了还留在物编文件里的技能时，先把数写好。
    void WriteNumbers() {
        std::map<std::string, const GameRead::Object*, std::less<>> slow;
        for (const auto& family : families_) if (family.type == ObjectType::Ability) {
            for (const auto& object : family.stayed) slow.emplace(object->Source().id, object.get());
            for (const auto& moved : family.moved) if (!moved.conversion.kept.empty()) slow.emplace(moved.id, moved.before.get());
        }
        if (slow.empty()) return;
        const GameRead::QuotedNumber number = [&slow](const std::string& id, const std::string& column) -> std::optional<float> {
            const auto found = slow.find(id);
            const auto value = found == slow.end() ? GameRead::ReadValue{} : found->second->Quoted(column);
            return value.kind == GameRead::ReadValue::Kind::Real ? std::optional(std::bit_cast<float>(value.bits)) : std::nullopt;
        };
        std::vector<std::pair<Family*, Moved*>> all;
        for (auto& family : families_) if (HasProfile(family.type)) for (auto& moved : family.moved) all.emplace_back(&family, &moved);
        std::vector<std::optional<Moved>> written(all.size()); // 都算完再换：上面还指着原来的
        ParallelForIndex(all.size(), [&](std::size_t index) { written[index] = NumbersWritten(*all[index].first, *all[index].second, number); });
        std::size_t objects = 0;
        for (std::size_t index = 0; index < all.size(); ++index) if (written[index]) { *all[index].second = std::move(*written[index]); ++objects; }
        if (objects > 0) result_.notes.push_back("说明文字里引用的技能数值先写成了数字：" + std::to_string(objects) + " 个物体的说明，显示的和原来一样，载入时不用现查。");
    }

    // 说明里的数写好以后重新换算的一份；没有要写的、换算不成一样的，给空。
    static std::optional<Moved> NumbersWritten(const Family& family, const Moved& moved, const GameRead::QuotedNumber& number) {
        const auto& before = moved.before->Source();
        std::map<const GameRead::OwnValue*, std::string> changed;
        for (const auto& own : before.own) {
            if (!own.text || own.text->find('<') == std::string::npos) continue;
            const auto* field = family.fields->Find(own.modification.key.fieldId);
            if (!field || !field->profile || !GameRead::ShowsNumbers(family.type, field->base)) continue;
            if (auto text = GameRead::WithNumbers(*own.text, number); text != *own.text) changed.emplace(&own, std::move(text));
        }
        // 写不进说明文件的文字留在物编文件里，不动它。
        if (std::ranges::any_of(moved.conversion.kept, [&](const auto& kept) { return changed.contains(kept.first); })) return std::nullopt;
        Moved again;
        again.id = moved.id;
        again.custom = moved.custom;
        // 自定义物体没改过的说明沿用原版那一节。
        if (moved.custom && before.section) for (const auto& [key, line] : *before.section) {
            if (!GameRead::ShowsNumbers(family.type, key)) continue;
            for (std::size_t index = 0; index < line.items.size(); ++index) {
                auto text = GameRead::WithNumbers(line.items[index], number);
                if (text == line.items[index]) continue;
                if (!again.section) again.section = std::make_unique<GameRead::Section>(*before.section);
                again.section->find(key)->second.items[index] = std::move(text);
            }
        }
        if (changed.empty() && !again.section) return std::nullopt;
        auto source = before;
        for (std::size_t index = 0; index < source.own.size(); ++index)
            if (const auto found = changed.find(&before.own[index]); found != changed.end()) source.own[index].text = std::move(found->second);
        if (again.section) source.section = again.section.get();
        again.before = std::make_unique<GameRead::Object>(std::move(source));
        again.conversion = Convert(*again.before, *family.empty);
        if (!again.conversion.refused.empty() || again.conversion.kept.size() != moved.conversion.kept.size()) return std::nullopt;
        return again;
    }

    // 搬一批物体，返回每个不能搬的原因，能搬的是空的。换算一个物体和别的不相干，分给几个核一起做；前后都照物编文件里的先后。
    std::vector<std::string> MoveAll(Family& family, const std::vector<const ObjectRecord*>& records) {
        std::vector<std::string> reasons(records.size());
        std::vector<GameRead::ObjectSource> sources(records.size());
        std::vector<Moved> moving(records.size());
        for (std::size_t index = 0; index < records.size(); ++index) reasons[index] = CannotMove(family, *records[index], sources[index]);
        ParallelForIndex(records.size(), [&](std::size_t index) {
            if (!reasons[index].empty()) return;
            auto& moved = moving[index];
            moved.id = sources[index].id;
            moved.custom = sources[index].custom;
            moved.before = std::make_unique<GameRead::Object>(std::move(sources[index]));
            moved.conversion = Convert(*moved.before, *family.empty);
        });
        for (std::size_t index = 0; index < records.size(); ++index) if (reasons[index].empty()) reasons[index] = Settle(family, std::move(moving[index]));
        return reasons;
    }

    // 不用换算就知道不能搬的，返回原因；能搬的把读它要用的都备好。
    std::string CannotMove(Family& family, const ObjectRecord& record, GameRead::ObjectSource& source) {
        const auto& id = record.key.rawcode;
        const bool custom = record.parentRawcode.has_value();
        const auto& original = custom ? *record.parentRawcode : id;
        if (!ValidId(id)) return "ID 不能写入表格";
        // 物编文件里只有编号的自定义技能，游戏当它不存在；写进表格反而有了。
        if (custom && family.type == ObjectType::Ability && record.modifications.empty()) return "什么都没改过的自定义技能，游戏本来就不认";
        // 说明文件里的一节谁都能读到：编号一样或只差大小写的，改了一个会连累另一个。
        const auto rows = HasProfile(family.type) ? rows_.find(LowerAscii(id)) : rows_.end();
        if (uses_.at(UseKey(family.type, id)) > 1 || (rows != rows_.end() && rows->second > (custom ? 0 : 1))) return "还有一个物体的 ID 一样或只差大小写";
        if (!family.tables.front().second.rows.contains(original)) return "父物体不在原版表中";
        if (custom && std::ranges::any_of(family.tables, [&](const auto& table) { return table.second.rows.contains(id); })) return "表中已有同 ID 的行";
        if (custom && HasProfile(family.type) && !profiles_.Of(id).empty()) return "说明文件里已有同名的节";

        source.fields = family.fields.get();
        source.tables = &family.tables;
        source.id = id;
        source.original = original;
        source.custom = custom;
        source.own = OwnValues(*family.document, record);
        if (source.own.size() != record.modifications.size()) return "有的修改缺少存储类型";
        source.rows = RowsOf(family.tables, original);
        if (HasProfile(family.type)) source.section = &profiles_.Of(original);
        return {};
    }

    // 换算好的一个物体收下来；换算不成的留在物编文件里，返回原因。
    std::string Settle(Family& family, Moved moved) {
        const auto& id = moved.id;
        const auto stay = [&](std::string why) { family.stayed.push_back(std::move(moved.before)); return why; };
        if (!moved.conversion.refused.empty()) return stay(std::move(moved.conversion.refused));
        if (const auto columns = quoted_.find(id); columns != quoted_.end()) {
            GameRead::Section section;
            const auto after = Converted(*moved.before, moved.conversion, section);
            for (const auto& column : columns->second)
                if (moved.before->Quoted(column) != after.Quoted(column)) return stay("有提示文字引用了它的 " + column + "，搬进表格以后显示的数会不一样");
        }
        for (const auto& [own, reason] : moved.conversion.kept) {
            auto& tally = kept_[reason];
            if (tally.first++ == 0) tally.second = id + "." + own->modification.key.fieldId;
        }
        for (const auto* own : moved.conversion.unread) if (unread_.first++ == 0) unread_.second = id + "." + own->modification.key.fieldId;
        result_.residualFields += moved.conversion.kept.size();
        family.moved.push_back(std::move(moved));
        return {};
    }

    std::vector<GameRead::OwnValue> OwnValues(const NativeObjectDocument& document, const ObjectRecord& record) const {
        std::vector<GameRead::OwnValue> values;
        const auto types = document.ModificationValueTypes(record.key);
        if (types.size() != record.modifications.size()) return values;
        for (std::size_t index = 0; index < types.size(); ++index) {
            GameRead::OwnValue own{record.modifications[index], types[index], {}};
            // 游戏给一项文字留 1024 个字节，再长的截断。
            if (auto text = (*texts_)(own.modification.value)) own.text = text->substr(0, 1023);
            values.push_back(std::move(own));
        }
        return values;
    }

    Status Write() {
        struct ProfileEdit { std::map<std::size_t, std::string> lines; std::vector<ProfileSection> sections; };
        std::map<std::string, ProfileEdit> edits; // 文件 → 要换的行和新的节
        for (auto& family : families_) {
            for (const auto& moved : family.moved)
                if (auto status = Shorten(family, moved); !status.Succeeded()) return status;
            if (family.changed || !family.moved.empty()) {
                auto encoded = NativeObjectCodec(family.type).Serialize(*family.document);
                if (!encoded.Succeeded()) return {std::move(encoded.diagnostics)};
                result_.replacements.push_back({family.objectFile, std::move(*encoded.value)});
            }
            for (std::size_t index = 0; index < family.tables.size(); ++index) {
                const auto& [path, table] = family.tables[index];
                std::map<int, SlkRow> changed;
                std::vector<SlkRow> rows;
                for (const auto& moved : family.moved) {
                    const auto& row = moved.conversion.rows[index];
                    if (row.empty()) continue;
                    if (moved.custom) rows.push_back(row);
                    else if (auto cells = ChangedCells(*moved.before->Source().rows[index], row); !cells.empty()) changed[table.rows.at(moved.id)] = std::move(cells);
                }
                if (rows.empty() && changed.empty()) continue;
                auto text = RewriteSlk(table, changed, rows);
                if (!text.Succeeded()) return {std::move(text.diagnostics)};
                result_.replacements.push_back({MemberName(path), BytesOf(*text.value)});
            }
            if (family.moved.empty() || !HasProfile(family.type)) continue;
            // 首选文件不存在时退回能读到的第一个。
            const auto* output = profiles_.File(ProfileOutput(family.type));
            if (!output && profiles_.Files().empty()) return Fail("SLK_PROFILE_MISSING", "无法读取 " + ProfileOutput(family.type) + "，不能写入物体的说明。");
            if (!output) output = &profiles_.Files().front();
            for (const auto& moved : family.moved) {
                ProfileSection section{moved.id, {}};
                for (const auto& [name, entry] : moved.conversion.keys) {
                    const auto lines = moved.custom ? std::vector<Profiles::Line>{} : profiles_.Lines(LowerAscii(moved.id), name);
                    // 写在几处的只留第一处，别处的去掉，不然游戏会接着往后加。
                    for (std::size_t line = 0; line < lines.size(); ++line)
                        edits[lines[line].path].lines[lines[line].entry->begin] = line == 0 && !entry.value.empty() ? entry.key + "=" + entry.value : std::string{};
                    if (lines.empty() && !entry.value.empty()) section.entries.push_back(entry);
                }
                if (moved.custom || !section.entries.empty()) edits[output->first].sections.push_back(std::move(section));
            }
        }
        for (const auto& [path, edit] : edits)
            result_.replacements.push_back({path, BytesOf(RewriteProfile(profiles_.File(path)->second, edit.lines, edit.sections))});
        return Status::Ok();
    }

    // 物编文件里去掉搬走的；写不进表格的修改挂在同 ID 的原版物体下面。
    Status Shorten(Family& family, const Moved& moved) {
        const ObjectKey key{family.type, moved.id};
        auto status = moved.custom ? family.document->DeleteCustomObject(key) : family.document->RemoveOriginalObjectOverrides(key);
        if (!status.Succeeded() || moved.conversion.kept.empty()) return status;
        status = family.document->AddOriginalObject(moved.id);
        for (const auto& [own, reason] : moved.conversion.kept) {
            if (!status.Succeeded()) return status;
            status = family.document->AddModification(key, own->modification.key, own->stored, own->modification.value);
        }
        return status;
    }

    // 写出来的文件盖在图上重新读一遍：搬走的逐个值比，没动的要和原来一样。
    Status Verify() {
        if (result_.replacements.empty()) return Status::Ok();
        std::map<std::string, std::vector<std::byte>> overlay;
        for (const auto& replacement : result_.replacements) overlay[Lower(replacement.name)] = replacement.bytes;
        const SourceView view(input_, &overlay);
        Profiles profiles(view);
        std::set<std::string> movedIds;
        for (const auto& family : families_) if (HasProfile(family.type)) for (const auto& moved : family.moved) movedIds.insert(LowerAscii(moved.id));
        auto ids = profiles_.SectionIds();
        ids.merge(profiles.SectionIds());
        for (const auto& id : ids)
            if (!movedIds.contains(id) && profiles_.Of(id) != profiles.Of(id)) return Fail("SLK_VERIFY_ORIGINAL_PROFILE", "SLK 优化改变了 " + id + " 的说明。");
        for (const auto& family : families_) {
            const auto bytes = view.Member(family.objectFile);
            if (!family.editable || !bytes) continue;
            stringsAfter_.Read(TextOf(*bytes));
            if (!family.changed && family.moved.empty()) continue;
            if (auto status = VerifyFamily(family, *bytes, view, profiles); !status.Succeeded()) return status;
        }
        for (const auto& family : families_) if (!family.editable) if (const auto bytes = view.Member(family.objectFile)) stringsAfter_.Read(TextOf(*bytes));
        std::ranges::set_difference(stringsBefore_.ids, stringsAfter_.ids, std::inserter(result_.writtenStrings, result_.writtenStrings.end()));
        return Status::Ok();
    }

    Status VerifyFamily(const Family& family, const std::vector<std::byte>& bytes, const SourceView& view, Profiles& profiles) {
        auto parsed = NativeObjectCodec(family.type).Parse(bytes);
        const auto* document = dynamic_cast<const NativeObjectDocument*>(parsed.document.get());
        if (!parsed.Succeeded() || !document) return Fail("SLK_VERIFY_OBJECT", family.objectFile + " 回读失败。");
        std::map<std::string, const ObjectRecord*> left; // 搬走的物体还留在物编文件里的几项
        for (const auto& moved : family.moved) left[moved.id] = nullptr;
        for (const auto& record : document->Objects()) {
            const auto moved = left.find(record.key.rawcode);
            if (moved == left.end()) continue;
            if (moved->second || record.parentRawcode) return Fail("SLK_VERIFY_OBJECT", record.key.rawcode + " 在物编文件里重复出现，或者仍是自定义物体。");
            moved->second = &record;
        }

        // 没搬的物体：父物体与全部修改逐项不变，引用字符串表的文字换成了原文。
        const auto originalBytes = before_.Member(family.objectFile);
        const auto original = NativeObjectCodec(family.type).Parse(*originalBytes);
        for (const auto& record : dynamic_cast<const NativeObjectDocument&>(*original.document).Objects()) {
            if (left.contains(record.key.rawcode)) continue;
            const auto now = std::ranges::find_if(document->Objects(), [&](const auto& candidate) {
                return candidate.key == record.key && candidate.parentRawcode == record.parentRawcode;
            });
            if (now == document->Objects().end() || !std::ranges::equal(record.modifications, now->modifications, [&](const auto& a, const auto& b) {
                    return a.key == b.key && (a.value == b.value || ((*texts_)(a.value) && (*texts_)(a.value) == (*texts_)(b.value)));
                })) return Fail("SLK_VERIFY_UNCHANGED_OBJECT", record.key.rawcode + " 的物编修改在优化后不一致。");
        }
        if (family.moved.empty()) return Status::Ok();

        auto tables = LoadTables(view, *family.spec);
        if (!tables.Succeeded()) return {std::move(tables.diagnostics)};
        for (std::size_t index = 0; index < family.tables.size(); ++index) {
            auto expected = family.tables[index].second.cells;
            for (const auto& moved : family.moved)
                if (!moved.custom && !moved.conversion.rows[index].empty()) expected.at(family.tables[index].second.rows.at(moved.id)) = moved.conversion.rows[index];
            for (const auto& [row, cells] : expected) {
                const auto now = tables.value->at(index).second.cells.find(row);
                if (now == tables.value->at(index).second.cells.end() || !ChangedCells(now->second, cells).empty())
                    return Fail("SLK_VERIFY_ORIGINAL_ROW", "SLK 优化改变了 " + family.tables[index].first + " 的已有行 " + std::to_string(row) + "。");
            }
        }
        std::vector<GameRead::ObjectSource> sources;
        for (const auto& moved : family.moved) {
            auto& source = sources.emplace_back();
            source.fields = family.fields.get();
            source.tables = &*tables.value;
            source.id = source.original = moved.id;
            source.rows = RowsOf(*tables.value, moved.id);
            if (HasProfile(family.type)) source.section = &profiles.Of(moved.id);
            if (const auto* record = left.at(moved.id)) {
                source.own = OwnValues(*document, *record);
                if (source.own.size() != record->modifications.size()) return Fail("SLK_VERIFY_OBJECT", moved.id + " 的修改回读后缺少存储类型。");
            }
        }
        std::vector<std::optional<std::string>> differences(sources.size());
        std::vector<std::size_t> checked(sources.size());
        ParallelForIndex(sources.size(), [&](std::size_t index) {
            const GameRead::Object after(std::move(sources[index]));
            differences[index] = GameRead::Difference(*family.moved[index].before, after, checked[index]);
        });
        for (std::size_t index = 0; index < sources.size(); ++index) {
            result_.verifiedValues += checked[index];
            if (differences[index]) return Fail("SLK_VERIFY_VALUE", "SLK 优化回读不一致，已停止：" + family.moved[index].id + " 的 " + *differences[index]);
        }
        return Status::Ok();
    }

    const SlkOptimizerInput& input_;
    const SourceView before_;
    Profiles profiles_;
    std::vector<CatalogSourceSpec> specs_;
    std::optional<MapData::StringTableDocument> strings_;
    std::unique_ptr<ObjectTexts> texts_;
    std::deque<Family> families_;
    std::map<std::string, int> uses_;            // 一个编号在物编文件里有几个物体
    std::map<std::string, int> rows_;            // 一个编号在几类表格里有几行，不分大小写
    QuotedColumns quoted_;
    std::map<std::string, std::pair<std::size_t, std::string>> kept_; // 写不进表格的原因 → 几项，例如哪一项
    std::pair<std::size_t, std::string> unread_;
    MapData::StringReferences stringsBefore_, stringsAfter_;
    SlkOptimizerResult result_;
};

} // namespace

std::vector<std::string> SlkOptimizerMemberNames() {
    std::vector<std::string> names;
    const auto add = [&names](std::string name) {
        name = MemberName(std::move(name));
        if (std::none_of(names.begin(), names.end(), [&](const auto& item) { return LowerAscii(item) == LowerAscii(name); })) names.push_back(name);
    };
    for (const auto& [type, file] : kObjectFiles) add(file);
    add("war3map.wts");
    for (const auto* family : {"unit", "item", "ability", "buff", "upgrade", "doodad", "destructable", "misc", "txt"})
        add(std::string("table\\") + family + ".ini");
    for (const auto& spec : StandardObjectCatalog::DefaultSources()) for (const auto& path : spec.slkFiles) add(path);
    for (const auto& path : StandardObjectCatalog::GameProfileFiles()) add(path);
    for (const auto& source : ObjectFieldSchema::DefaultSources()) add(source.metadataFile);
    return names;
}

Result<SlkOptimizerResult> OptimizeObjectDataToSlk(const SlkOptimizerInput& input) {
    if (!input.mapMember || !input.gameFile || !input.schema)
        return {std::nullopt, Fail("SLK_INPUT", "SLK 优化缺少地图、游戏数据或字段定义。").diagnostics};
    return Optimizer(input).Run();
}

} // namespace War3Map::ObjectData
