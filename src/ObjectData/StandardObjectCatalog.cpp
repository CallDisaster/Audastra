#include "War3MapCore/ObjectData/StandardObjectCatalog.h"

#include "War3MapCore/Game/WorldEditStrings.h"
#include "War3MapCore/Game/GameDataSource.h"
#include "War3MapCore/Parallel.h"
#include "War3MapCore/Text/SlkCells.h"
#include "War3MapCore/Text/TextUtil.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <deque>
#include <map>
#include <set>

namespace War3Map::ObjectData {
namespace {
using namespace std::string_view_literals;

using Fields = std::unordered_map<std::string, std::string>;
using Rows = std::map<std::string, Fields>;

std::string DecodeToken(std::string_view text) {
    text = War3Map::Text::TrimCWhitespace(text);
    if (text.size() >= 2 && text.front() == '"' && text.back() == '"') {
        text.remove_prefix(1);
        text.remove_suffix(1);
    }
    std::string result;
    result.reserve(text.size());
    for (std::size_t index = 0; index < text.size(); ++index) {
        result.push_back(text[index]);
        if (text[index] == '"' && index + 1 < text.size() && text[index + 1] == '"') ++index;
    }
    return result;
}

std::vector<std::string_view> SplitQuoted(std::string_view text, char separator) {
    std::vector<std::string_view> result;
    bool quoted = false;
    std::size_t start = 0;
    for (std::size_t index = 0; index < text.size(); ++index) {
        if (text[index] == '"') {
            if (quoted && index + 1 < text.size() && text[index + 1] == '"') ++index;
            else quoted = !quoted;
        } else if (!quoted && text[index] == separator) {
            result.push_back(text.substr(start, index - start));
            start = index + 1;
        }
    }
    result.push_back(text.substr(start));
    return result;
}

std::string FirstValue(std::string_view text) {
    const auto parts = SplitQuoted(text, ',');
    return parts.empty() ? std::string{} : DecodeToken(parts.front());
}

bool Present(std::string_view text) {
    return !text.empty() && text != "_" && text != "-";
}

std::string Get(const Fields& fields, std::string_view key) {
    const auto found = fields.find(War3Map::Text::LowerAscii(key));
    return found == fields.end() ? std::string{} : found->second;
}

std::string IndexKey(ObjectType type, std::string_view rawcode) {
    return std::string(ToString(type)) + ':' + std::string(rawcode);
}

std::string_view Text(const std::vector<std::byte>& bytes) {
    if (bytes.empty()) return {};
    std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
    return text;
}

// 只处理目录使用的 SYLK C/X/Y/K 记录；F/P/B 等格式记录不影响语义单元格。
Result<Rows> ParseSlk(std::string_view text, std::set<std::string>* repeatedRows = nullptr) {
    auto parsed = War3Map::Text::ParseSlkCells(text, War3Map::Text::SlkCellMode::CatalogStrict);
    if (!parsed.Succeeded() || !parsed.value) {
        Result<Rows> failed;
        failed.diagnostics = std::move(parsed.diagnostics);
        return failed;
    }
    auto& cells = *parsed.value;
    std::map<int, std::string> headers;
    for (const auto& [column, name] : cells.at(1)) headers.emplace(column, War3Map::Text::LowerAscii(name));
    Rows rows;
    for (auto& [rowIndex, row] : cells) {
        if (rowIndex == 1) continue;
        const auto id = row.find(1);
        if (id == row.end() || id->second.size() != 4) continue;
        if (repeatedRows && rows.contains(id->second)) repeatedRows->insert(id->second);
        auto& fields = rows[id->second];
        for (auto& [column, value] : row) {
            const auto header = headers.find(column);
            if (header != headers.end()) fields[header->second] = std::move(value);
        }
    }
    return Result<Rows>::Success(std::move(rows));
}

// 读 profile 文件时，会让“字段完整”说不准的地方。
struct ProfileCoverage {
    bool complete = true;                    // 文件读到了，每一行都知道属于哪一节
    std::set<std::string> uncertainSections; // 节或键重复，或节里有认不出的行
};
// 节名和键名统一为小写。同一个键先写的算数，空着的那一遍不算，与原版读这些文件的结果相同。
Result<Rows> ParseProfile(std::string_view text, bool rejectInvalid, std::string_view path,
    ProfileCoverage* coverage = nullptr) {
    Rows rows;
    std::string section;
    std::size_t lineNumber = 0;
    for (std::size_t start = 0; start < text.size();) {
        ++lineNumber;
        const auto end = text.find('\n', start);
        auto line = War3Map::Text::TrimCWhitespace(text.substr(start, end == std::string_view::npos ? text.size() - start : end - start));
        start = end == std::string_view::npos ? text.size() : end + 1;
        if (line.empty() || line.starts_with("//") || line.front() == ';') continue;
        if (line.front() == '[') {
            const auto closing = line.find(']');
            if (rejectInvalid && closing == std::string_view::npos)
                return Result<Rows>::Failure("Object.Catalog", "OBJECT_CATALOG_PROFILE_SYNTAX",
                    std::string(path) + " 第 " + std::to_string(lineNumber) + " 行的 section 头缺少右方括号 ]。");
            section = closing == std::string_view::npos ? std::string{}
                : War3Map::Text::LowerAscii(War3Map::Text::TrimCWhitespace(line.substr(1, closing - 1)));
            if (coverage) {
                if (closing == std::string_view::npos || section.empty()) coverage->complete = false;
                if (!rows.try_emplace(section).second) coverage->uncertainSections.insert(section);
                if (closing != std::string_view::npos) {
                    const auto tail = War3Map::Text::TrimCWhitespace(line.substr(closing + 1));
                    if (!tail.empty() && !tail.starts_with("//") && !tail.starts_with(';')) coverage->uncertainSections.insert(section);
                }
            }
            continue;
        }
        const auto uncertain = [&] {
            if (!coverage) return;
            if (section.empty()) coverage->complete = false; else coverage->uncertainSections.insert(section);
        };
        const auto equals = line.find('=');
        const auto key = War3Map::Text::TrimCWhitespace(line.substr(0, equals));
        if (equals == std::string_view::npos || key.empty()) { uncertain(); continue; }
        // 保留 CSV/路径/转义符，显示名称和图标再独立取首项。
        const auto value = War3Map::Text::TrimCWhitespace(line.substr(equals + 1));
        const auto [at, added] = rows[section].try_emplace(War3Map::Text::LowerAscii(key), value);
        if (!added && at->second.empty()) at->second = value;
        if (!added || section.empty()) uncertain();
    }
    return Result<Rows>::Success(std::move(rows));
}

// 统一字符串表优先（YDWE 覆盖层 → 游戏 → 英文原版），其次本次读取的 stringFiles。
std::string Resolve(std::string value, const Fields& strings, const Game::WorldEditStrings* table) {
    std::set<std::string> visited;
    while (value.starts_with("WESTRING_") && visited.insert(value).second) {
        if (table != nullptr) {
            if (const auto* text = table->Find(value)) {
                value = DecodeToken(*text);
                continue;
            }
        }
        const auto found = strings.find(War3Map::Text::LowerAscii(value));
        if (found == strings.end()) break;
        value = DecodeToken(found->second);
    }
    return value;
}

std::string Category(const StandardObjectEntry& entry) {
    const auto& fields = entry.fields;
    switch (entry.key.type) {
    case ObjectType::Unit:
        if (Get(fields, "isbldg") == "1" || Get(fields, "isbld") == "1") return "building";
        if (IsHeroId(entry.key.rawcode)) return "hero";
        return "unit";
    case ObjectType::Ability:
        if (Get(fields, "item") == "1") return "item";
        if (Get(fields, "hero") == "1") return "hero";
        return "unit";
    case ObjectType::Buff: return Get(fields, "iseffect") == "1" ? "effect" : "buff";
    case ObjectType::Item:
    case ObjectType::Upgrade: return Get(fields, "class");
    case ObjectType::Doodad:
    case ObjectType::Destructable: return Get(fields, "category");
    }
    return {};
}

// 一张待解析的表。读取按固定顺序在调用线程完成（读取器不要求可并发），解析再分给多核；
// 诊断随表保存，汇总时放回原来的位置，结果与逐张串行处理相同。
struct SourceTable {
    std::string path;
    bool loaded = false;
    std::vector<std::byte> bytes;
    std::vector<Diagnostic> readDiagnostics;
    Result<Rows> parsed;
    std::set<std::string> repeatedRows;
    ProfileCoverage coverage;
};

// 一类物编用到的表。profile 表由几类共用，诊断只算在第一次用到它的那一类。
struct SpecTables {
    struct Profile { SourceTable* table; bool first; };
    const CatalogSourceSpec* spec = nullptr;
    std::vector<SourceTable*> slk;
    std::vector<Profile> profiles;
    // 以下由汇总阶段填写。
    std::vector<StandardObjectEntry> entries; // 按 rawcode 升序
    std::vector<char> ambiguous;              // 与 entries 同下标；分给多核写，不用 vector<bool>
    std::set<std::string> ambiguousRows;
    std::set<std::string> uncertainSections;  // 小写节名
    bool completeSources = false;
};

const StandardObjectEntry* FindEntry(const std::vector<StandardObjectEntry>& entries, const std::string& rawcode) {
    const auto found = std::lower_bound(entries.begin(), entries.end(), rawcode,
        [](const StandardObjectEntry& entry, const std::string& id) { return entry.key.rawcode < id; });
    return found == entries.end() || found->key.rawcode != rawcode ? nullptr : &*found;
}

struct FieldRef { const std::string* value = nullptr; const std::string* sourceFile = nullptr; };

// 展示字段的一个来源：目录里的物体，或只有 profile 节的原型（先读到的文件算数）。
FieldRef EntryField(const StandardObjectEntry& entry, const std::string& key) {
    const auto found = entry.fields.find(key);
    if (found == entry.fields.end()) return {};
    const auto source = entry.fieldSourceFiles.find(key);
    return {&found->second, source == entry.fieldSourceFiles.end() ? nullptr : &source->second};
}
FieldRef DonorField(const SpecTables& tables, const std::string& rawcode, const std::string& key) {
    if (rawcode.size() != 4) return {};
    const auto section = War3Map::Text::LowerAscii(rawcode);
    for (const auto& profile : tables.profiles) {
        const auto row = profile.table->parsed.value->find(section);
        if (row == profile.table->parsed.value->end()) continue;
        const auto found = row->second.find(key);
        if (found != row->second.end()) return {&found->second, &profile.table->path};
    }
    return {};
}

struct PresentationField { std::string value, rawcode, sourceFile, field; };
PresentationField PresentationValue(const StandardObjectEntry& entry,
    const std::vector<std::string>& candidates, const std::string& parentField, const SpecTables& tables) {
    // 部分原生 code 只有 profile 原型，不在 SLK 可选择物体集合中。
    // 只借用展示字段，不能把这些原型变成额外目录成员。
    const StandardObjectEntry* current = &entry; // 空表示当前是 profile 原型
    std::string currentRawcode = entry.key.rawcode;
    const auto field = [&](const std::string& key) {
        return current ? EntryField(*current, key) : DonorField(tables, currentRawcode, key);
    };
    std::set<std::string> visited;
    while (visited.insert(currentRawcode).second) {
        bool explicitlySet = false;
        for (const auto& candidate : candidates) {
            const auto found = field(War3Map::Text::LowerAscii(candidate));
            if (!found.value) continue;
            explicitlySet = true;
            const auto value = FirstValue(*found.value);
            if (Present(value)) return {value, currentRawcode, found.sourceFile ? *found.sourceFile : std::string{},
                War3Map::Text::LowerAscii(candidate)};
        }
        // 显式清空的字段不应被基类图标/名称重新填上。
        if (explicitlySet || parentField.empty()) break;
        const auto parent = field(War3Map::Text::LowerAscii(parentField));
        currentRawcode = parent.value ? *parent.value : std::string{};
        current = FindEntry(tables.entries, currentRawcode);
    }
    return {};
}

// 把各张表里属于这个物体的行依次并入。行只属于一个物体，SLK 的值可以直接移走；profile 表由几类共用，只能复制。
// SLK 后面的表覆盖前面的；profile 覆盖 SLK，几个 profile 文件都写了的键以先读到的为准，空着的不算。
void MergeEntryFields(SpecTables& tables, std::size_t index) {
    auto& entry = tables.entries[index];
    const std::string& id = entry.key.rawcode;
    for (std::size_t table = 0; table < tables.slk.size(); ++table) {
        auto& source = *tables.slk[table];
        if (!source.loaded || !source.parsed.Succeeded()) continue;
        const auto row = source.parsed.value->find(id);
        if (row == source.parsed.value->end()) continue;
        if (table == 0) entry.definitionSourceFile = source.path;
        for (auto& [key, value] : row->second) {
            entry.fields[key] = std::move(value);
            entry.fieldSourceFiles[key] = source.path;
        }
        entry.sourceFiles.push_back(source.path);
    }
    const auto section = War3Map::Text::LowerAscii(id);
    for (const auto& profile : tables.profiles) {
        const auto row = profile.table->parsed.value->find(section);
        if (row == profile.table->parsed.value->end()) continue;
        const auto& path = profile.table->path;
        for (const auto& [key, value] : row->second) {
            const auto previous = entry.fieldSourceFiles.find(key);
            if (previous != entry.fieldSourceFiles.end()
                && std::find(entry.profileSectionFiles.begin(), entry.profileSectionFiles.end(), previous->second)
                    != entry.profileSectionFiles.end()) {
                tables.ambiguous[index] = 1;
                if (!entry.fields[key].empty()) continue;
            }
            entry.fields[key] = value;
            entry.fieldSourceFiles[key] = path;
        }
        entry.sourceFiles.push_back(path);
        entry.profileSectionFiles.push_back(path);
    }
}

// 所有物体的字段都并好之后才能调用：名称和图标可能取自同表的另一个物体。只写本物体的展示字段。
void PresentEntry(SpecTables& tables, std::size_t index, const Fields& strings, const Game::WorldEditStrings* table) {
    const auto& spec = *tables.spec;
    auto& entry = tables.entries[index];
    entry.completeProfileAndSlk = tables.completeSources && !tables.ambiguous[index]
        && !tables.ambiguousRows.contains(entry.key.rawcode) && !entry.profileSectionFiles.empty()
        && !tables.uncertainSections.contains(War3Map::Text::LowerAscii(entry.key.rawcode))
        && std::all_of(spec.slkFiles.begin(), spec.slkFiles.end(), [&](const auto& path) {
            return std::find(entry.sourceFiles.begin(), entry.sourceFiles.end(), path) != entry.sourceFiles.end();
        });
    const auto own = [&](std::string_view key) { return Resolve(FirstValue(Get(entry.fields, key)), strings, table); };
    auto name = PresentationValue(entry, spec.nameFields, spec.presentationParentField, tables);
    auto& parts = entry.nameParts;
    if (entry.key.type == ObjectType::Buff) parts.tooltip = own("bufftip");
    // 只有提示文字的魔法效果没有“名字”：地图给它起名、改提示文字时，两样要分得清。
    if (name.field != "bufftip" || parts.tooltip.empty()) parts.name = Resolve(std::move(name.value), strings, table);
    parts.suffix = own("editorsuffix");
    if (!Present(parts.suffix) || parts.suffix.starts_with("WESTRING_")) parts.suffix.clear();
    if (entry.key.type == ObjectType::Unit) {
        parts.campaign = Get(entry.fields, "campaign") == "1";
        parts.properName = own("propernames");
        if (!Present(parts.properName)) parts.properName.clear();
    }
    entry.displayName = EditorObjectName(entry.key.type, parts);
    entry.nameSourceRawcode = std::move(name.rawcode);
    entry.nameSourceFile = std::move(name.sourceFile);
    entry.nameResolved = Present(entry.displayName) && !entry.displayName.starts_with("WESTRING_");
    if (entry.displayName.empty()) entry.displayName = entry.key.rawcode;
    auto icon = PresentationValue(entry, spec.iconFields, spec.presentationParentField, tables);
    entry.iconPath = std::move(icon.value);
    entry.iconSourceRawcode = std::move(icon.rawcode);
    entry.iconSourceFile = std::move(icon.sourceFile);
    entry.race = FirstValue(Get(entry.fields, "race"));
    entry.category = Category(entry);
    entry.editorVisible = Get(entry.fields, "ineditor") != "0" &&
        Get(entry.fields, "useineditor") != "0" && Get(entry.fields, "hiddenineditor") != "1";
}

void AddProfiles(std::vector<std::string>& paths, std::initializer_list<std::string_view> prefixes, std::string_view name) {
    for (const auto prefix : prefixes) paths.push_back("Units/" + std::string(prefix) + std::string(name) + ".txt");
}

// 原版编辑器读 profile 文件的先后：不分类别，全部读进一个库。
std::vector<std::string> EditorProfileFiles() {
    std::vector<std::string> paths;
    const auto units = {"Human"sv, "Neutral"sv, "NightElf"sv, "Orc"sv, "Undead"sv, "Campaign"sv};
    const auto abilities = {"Human"sv, "Neutral"sv, "NightElf"sv, "Orc"sv, "Undead"sv, "Common"sv, "Item"sv, "Campaign"sv};
    const auto upgrades = {"Human"sv, "Orc"sv, "Undead"sv, "NightElf"sv, "Campaign"sv, "Neutral"sv};
    AddProfiles(paths, units, "UnitStrings");
    AddProfiles(paths, {""sv}, "UnitGlobalStrings");
    AddProfiles(paths, units, "UnitFunc");
    AddProfiles(paths, {""sv}, "ItemStrings");
    AddProfiles(paths, {""sv}, "ItemFunc");
    AddProfiles(paths, abilities, "AbilityFunc");
    AddProfiles(paths, abilities, "AbilityStrings");
    AddProfiles(paths, upgrades, "UpgradeFunc");
    AddProfiles(paths, upgrades, "UpgradeStrings");
    return paths;
}

// 这一类物体自己的 profile 文件。
std::vector<std::string> OwnProfileFiles(std::string_view kind) {
    auto paths = EditorProfileFiles();
    std::erase_if(paths, [&](const std::string& path) {
        return !path.ends_with(std::string(kind) + "Func.txt") && !path.ends_with(std::string(kind) + "Strings.txt");
    });
    return paths;
}

} // namespace

std::string EditorObjectName(ObjectType type, const ObjectNameParts& parts) {
    std::string name = type == ObjectType::Unit && parts.campaign && !parts.properName.empty() ? parts.properName : parts.name;
    if (name.empty() && type == ObjectType::Buff) name = parts.tooltip;
    // 原版编辑器里物品和装饰物不带后缀，资料里写了也不显示。
    if (name.empty() || parts.suffix.empty() || type == ObjectType::Item || type == ObjectType::Doodad) return name;
    if (parts.suffix.front() != ' ') name += ' ';
    return name + parts.suffix;
}

std::string_view StandardObjectEntry::Field(std::string_view name) const {
    const auto found = fields.find(War3Map::Text::LowerAscii(name));
    return found == fields.end() ? std::string_view{} : found->second;
}

std::vector<CatalogSourceSpec> StandardObjectCatalog::DefaultSources() {
    const auto profiles = EditorProfileFiles();
    std::vector<CatalogSourceSpec> sources{
        {ObjectType::Unit, {"Units/UnitData.slk", "Units/UnitUI.slk", "Units/UnitBalance.slk",
            "Units/UnitWeapons.slk", "Units/UnitAbilities.slk"}, profiles},
        {ObjectType::Ability, {"Units/AbilityData.slk"}, profiles,
            {"name", "editorname", "bufftip"}, {"art", "researchart", "icon"}, "code"},
        {ObjectType::Item, {"Units/ItemData.slk"}, profiles},
        {ObjectType::Buff, {"Units/AbilityBuffData.slk"}, profiles,
            {"editorname", "name", "bufftip"}, {"buffart", "art", "icon"}, "code"},
        {ObjectType::Upgrade, {"Units/UpgradeData.slk"}, profiles},
        {ObjectType::Doodad, {"Doodads/Doodads.slk"}, {}},
        {ObjectType::Destructable, {"Units/DestructableData.slk"}, {}},
    };
    for (auto& source : sources) switch (source.type) {
    case ObjectType::Unit: source.ownProfileFiles = OwnProfileFiles("Unit"); break;
    case ObjectType::Item: source.ownProfileFiles = OwnProfileFiles("Item"); break;
    case ObjectType::Ability:
    case ObjectType::Buff: source.ownProfileFiles = OwnProfileFiles("Ability"); break;
    case ObjectType::Upgrade: source.ownProfileFiles = OwnProfileFiles("Upgrade"); break;
    default: break;
    }
    return sources;
}

std::vector<std::string> StandardObjectCatalog::GameProfileFiles() {
    std::vector<std::string> paths;
    const auto units = {"Campaign"sv, "Human"sv, "Neutral"sv, "NightElf"sv, "Orc"sv, "Undead"sv};
    const auto abilities = {"Campaign"sv, "Common"sv, "Human"sv, "Neutral"sv, "NightElf"sv, "Orc"sv, "Undead"sv, "Item"sv};
    const auto upgrades = {"Campaign"sv, "Human"sv, "NightElf"sv, "Orc"sv, "Undead"sv, "Neutral"sv};
    AddProfiles(paths, units, "UnitStrings");
    AddProfiles(paths, {""sv}, "UnitGlobalStrings");
    AddProfiles(paths, units, "UnitFunc");
    AddProfiles(paths, abilities, "AbilityStrings");
    AddProfiles(paths, abilities, "AbilityFunc");
    AddProfiles(paths, upgrades, "UpgradeStrings");
    AddProfiles(paths, upgrades, "UpgradeFunc");
    AddProfiles(paths, {""sv}, "ItemStrings");
    AddProfiles(paths, {""sv}, "ItemFunc");
    return paths;
}

Result<StandardObjectCatalog> StandardObjectCatalog::Load(
    const Game::GameDataSource& source, const CatalogLoadOptions& options) {
    return Load([&source](const std::string& path) { return source.ReadFile(path); }, options);
}

Result<StandardObjectCatalog> StandardObjectCatalog::Load(
    const FileReader& reader, const CatalogLoadOptions& options) {
    StandardObjectCatalog catalog;
    std::vector<Diagnostic> diagnostics;
    const auto warning = [](std::string code, std::string message) {
        return Diagnostic{DiagnosticSeverity::Warning, "Object.Catalog", std::move(code), std::move(message), std::nullopt};
    };
    const auto append = [&diagnostics](const std::vector<Diagnostic>& more) {
        diagnostics.insert(diagnostics.end(), more.begin(), more.end());
    };
    std::deque<SourceTable> tables; // 地址稳定：各类按指针引用
    const auto read = [&](const std::string& path, bool required) -> SourceTable& {
        auto& table = tables.emplace_back();
        table.path = path;
        auto loaded = reader(path);
        if (!loaded.Succeeded()) {
            const bool missing = !loaded.diagnostics.empty() && std::all_of(loaded.diagnostics.begin(), loaded.diagnostics.end(),
                [](const auto& diagnostic) { return diagnostic.code == "OBJECT_CATALOG_SOURCE_MISSING"; });
            if (options.rejectInvalidPresentSources && !missing) {
                table.readDiagnostics.push_back({DiagnosticSeverity::Error, "Object.Catalog", "OBJECT_CATALOG_READ_FAILED",
                    "无法确认物编表来源：" + path, std::nullopt});
                table.readDiagnostics.insert(table.readDiagnostics.end(), loaded.diagnostics.begin(), loaded.diagnostics.end());
            }
            if (required) table.readDiagnostics.push_back(warning("source-unavailable", "无法读取物体目录表: " + path));
            return table;
        }
        if (loaded.value->size() > options.maximumFileBytes) {
            if (options.rejectInvalidPresentSources) table.readDiagnostics.push_back({DiagnosticSeverity::Error,
                "Object.Catalog", "OBJECT_CATALOG_SOURCE_BUDGET", "目录数据超过读取大小限制: " + path, std::nullopt});
            table.readDiagnostics.push_back(warning("source-too-large", "目录数据超过读取大小限制: " + path));
            return table;
        }
        if (std::find(catalog.loadedFiles_.begin(), catalog.loadedFiles_.end(), path) == catalog.loadedFiles_.end()) {
            catalog.loadedFiles_.push_back(path);
        }
        table.bytes = std::move(*loaded.value);
        table.loaded = true;
        return table;
    };

    // 一、按固定顺序读入全部表。
    struct ParseTask { SourceTable* table; bool slk; bool coverage; };
    std::vector<ParseTask> parseTasks;
    std::vector<SourceTable*> stringTables;
    for (const auto& path : options.stringFiles) {
        stringTables.push_back(&read(path, false));
        parseTasks.push_back({stringTables.back(), false, false});
    }
    const auto sources = options.sources.empty() ? DefaultSources() : options.sources;
    std::vector<SpecTables> specs;
    std::unordered_map<std::string, SourceTable*> profileTables;
    for (const auto& spec : sources) {
        if (spec.slkFiles.empty()) continue;
        auto& current = specs.emplace_back();
        current.spec = &spec;
        for (const auto& path : spec.slkFiles) {
            current.slk.push_back(&read(path, true));
            parseTasks.push_back({current.slk.back(), true, false});
        }
        for (const auto& path : spec.profileFiles) {
            const auto known = profileTables.find(path);
            if (known != profileTables.end()) { current.profiles.push_back({known->second, false}); continue; }
            auto* table = &read(path, false);
            profileTables.emplace(path, table);
            current.profiles.push_back({table, true});
            parseTasks.push_back({table, false, true});
        }
    }

    // 二、逐张解析，各张互不相关。
    ParallelForIndex(parseTasks.size(), [&](std::size_t index) {
        const auto& task = parseTasks[index];
        auto& table = *task.table;
        if (table.loaded) {
            table.parsed = task.slk ? ParseSlk(Text(table.bytes), &table.repeatedRows)
                : ParseProfile(Text(table.bytes), options.rejectInvalidPresentSources, table.path, task.coverage ? &table.coverage : nullptr);
            std::vector<std::byte>().swap(table.bytes);
        } else table.coverage.complete = false;
        if (!task.coverage) return;
        // 读不到或解析不了的 profile 表按没有任何节处理。
        if (!table.loaded) table.parsed = Result<Rows>::Success({});
        else if (!table.parsed.Succeeded()) { table.coverage.complete = false; table.parsed.value.emplace(); }
    });

    Fields strings;
    for (const auto* table : stringTables) {
        append(table->readDiagnostics);
        if (!table->loaded) continue;
        if (!table->parsed.Succeeded()) { append(table->parsed.diagnostics); continue; }
        for (const auto& [section, values] : *table->parsed.value) {
            (void)section;
            for (const auto& [key, value] : values) strings.try_emplace(key, value);
        }
    }

    // 三、第一张 SLK 定义每一类有哪些物体；字段合并和展示字段逐个物体独立，按小段分给多核。
    struct Span { SpecTables* tables; std::size_t begin, end; };
    std::vector<Span> spans;
    for (auto& current : specs) {
        current.completeSources = options.rejectInvalidPresentSources;
        for (const auto* table : current.slk) {
            if (!table->loaded || !table->parsed.Succeeded()) current.completeSources = false;
            current.ambiguousRows.insert(table->repeatedRows.begin(), table->repeatedRows.end());
        }
        const auto& own = current.spec->ownProfileFiles;
        for (const auto& profile : current.profiles) {
            const auto& table = *profile.table;
            const bool needed = table.loaded || own.empty() || std::find(own.begin(), own.end(), table.path) != own.end();
            current.completeSources = current.completeSources && (!needed || table.coverage.complete);
            current.uncertainSections.insert(table.coverage.uncertainSections.begin(), table.coverage.uncertainSections.end());
        }
        const auto& definitions = *current.slk.front();
        if (!definitions.loaded || !definitions.parsed.Succeeded()) continue;
        current.entries.reserve(definitions.parsed.value->size());
        for (const auto& [id, fields] : *definitions.parsed.value) {
            (void)fields;
            current.entries.emplace_back().key = {current.spec->type, id};
        }
        current.ambiguous.assign(current.entries.size(), 0);
        constexpr std::size_t kSpan = 32;
        for (std::size_t begin = 0; begin < current.entries.size(); begin += kSpan)
            spans.push_back({&current, begin, (std::min)(begin + kSpan, current.entries.size())});
    }
    ParallelForIndex(spans.size(), [&](std::size_t index) {
        for (auto at = spans[index].begin; at < spans[index].end; ++at) MergeEntryFields(*spans[index].tables, at);
    });
    ParallelForIndex(spans.size(), [&](std::size_t index) {
        for (auto at = spans[index].begin; at < spans[index].end; ++at) PresentEntry(*spans[index].tables, at, strings, options.strings);
    });

    // 四、按类别顺序汇总物体与诊断。一次留够位置：物体带两张字段表，标准库扩容时只会整份复制它们。
    std::size_t total = 0;
    for (const auto& current : specs) total += current.entries.size();
    catalog.entries_.reserve(total);
    catalog.index_.reserve(total);
    for (auto& current : specs) {
        const auto& spec = *current.spec;
        for (const auto* table : current.slk) {
            append(table->readDiagnostics);
            if (!table->loaded || table->parsed.Succeeded()) continue;
            if (options.rejectInvalidPresentSources) {
                diagnostics.push_back({DiagnosticSeverity::Error, "Object.Catalog", "OBJECT_CATALOG_PARSE_FAILED",
                    "已命中的物编表无法解析：" + table->path, std::nullopt});
                append(table->parsed.diagnostics);
            }
            diagnostics.push_back(warning("slk-invalid", "未接受无效 SLK: " + table->path + " — " + table->parsed.diagnostics.front().message));
        }
        for (const auto& profile : current.profiles) {
            if (!profile.first) continue;
            append(profile.table->readDiagnostics);
            append(profile.table->parsed.diagnostics);
        }
        std::size_t unresolved = 0;
        for (auto& entry : current.entries) {
            if (!entry.nameResolved) ++unresolved;
            auto key = IndexKey(entry.key.type, entry.key.rawcode);
            if (const auto existing = catalog.index_.find(key); existing != catalog.index_.end()) {
                entry.completeProfileAndSlk = false;
                catalog.entries_[existing->second] = std::move(entry);
            } else {
                catalog.index_.emplace(std::move(key), catalog.entries_.size());
                catalog.entries_.push_back(std::move(entry));
            }
        }
        if (unresolved) diagnostics.push_back({DiagnosticSeverity::Info, "Object.Catalog", "name-unresolved", std::string(ToString(spec.type)) + ": " +
            std::to_string(unresolved) + " 个物体没有可解析的显示名称，保留原字符串或 rawcode。", std::nullopt});
    }
    if (std::any_of(diagnostics.begin(), diagnostics.end(), [](const auto& diagnostic) {
            return diagnostic.severity == DiagnosticSeverity::Error;
        })) return {std::nullopt, std::move(diagnostics)};
    if (catalog.entries_.empty()) return Result<StandardObjectCatalog>::Failure(
        "Object.Catalog", "catalog-empty", "未读取到任何标准物体；请检查游戏资源与目录布局。");
    auto result = Result<StandardObjectCatalog>::Success(std::move(catalog));
    result.diagnostics = std::move(diagnostics);
    return result;
}

const StandardObjectEntry* StandardObjectCatalog::Find(ObjectType type, std::string_view rawcode) const {
    const auto found = index_.find(IndexKey(type, rawcode));
    return found == index_.end() ? nullptr : &entries_[found->second];
}

std::size_t StandardObjectCatalog::Count(ObjectType type) const noexcept {
    return static_cast<std::size_t>(std::count_if(entries_.begin(), entries_.end(),
        [type](const auto& entry) { return entry.key.type == type; }));
}

} // namespace War3Map::ObjectData
