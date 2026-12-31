// 原创小样本：游戏表、元数据和地图物编全部在测试内构造，不读取游戏或 YDWE 文件。
#include "War3MapCore/ObjectData/NativeObjectCodec.h"
#include "War3MapCore/ObjectData/ObjectFieldSchema.h"
#include "War3MapCore/ObjectData/SlkOptimizer.h"
#include "War3MapCore/Text/SlkCells.h"
#include "War3MapCore/Text/TextUtil.h"

#include <algorithm>
#include <iostream>
#include <map>

namespace {
using namespace War3Map;
using namespace War3Map::ObjectData;
using Row = std::vector<std::pair<std::string, std::string>>;

int failures = 0;
void Check(bool condition, std::string_view label) {
    if (!condition) { ++failures; std::cerr << "FAIL: " << label << '\n'; }
}
// 不一样时把两边都写出来，换行写成 \n。
void Same(std::string_view actual, std::string_view expected, std::string_view label) {
    if (actual == expected) return;
    const auto shown = [](std::string_view text) {
        std::string line;
        for (const char c : text) if (c == '\n') line += "\\n"; else if (c != '\r') line += c;
        return line.size() > 600 ? line.substr(0, 600) + "…" : line;
    };
    Check(false, label);
    std::cerr << "  is:     " << shown(actual) << "\n  should: " << shown(expected) << '\n';
}
std::vector<std::byte> Bytes(std::string_view text) {
    return {reinterpret_cast<const std::byte*>(text.data()), reinterpret_cast<const std::byte*>(text.data() + text.size())};
}
std::string Text(const std::vector<std::byte>& bytes) { return {reinterpret_cast<const char*>(bytes.data()), bytes.size()}; }

// 首行为列名；数值单元格写成数字，其余加引号，和游戏表一样混用两种记号。
std::string Table(const std::vector<std::string>& columns, const std::vector<Row>& rows) {
    std::string table = "ID;PWXL;N;E\r\nB;X" + std::to_string(columns.size()) + ";Y" + std::to_string(rows.size() + 1) + ";D0\r\n";
    for (std::size_t x = 0; x < columns.size(); ++x) table += "C;X" + std::to_string(x + 1) + ";Y1;K\"" + columns[x] + "\"\r\n";
    for (std::size_t y = 0; y < rows.size(); ++y) {
        bool first = true;
        for (std::size_t x = 0; x < columns.size(); ++x) {
            const auto found = std::find_if(rows[y].begin(), rows[y].end(), [&](const auto& cell) { return cell.first == columns[x]; });
            if (found == rows[y].end()) continue;
            const bool number = !found->second.empty() && found->second.find_first_not_of("-0123456789.") == std::string::npos;
            table += "C;X" + std::to_string(x + 1) + (first ? ";Y" + std::to_string(y + 2) : std::string{}) + ";K"
                + (number ? found->second : "\"" + found->second + "\"") + "\r\n";
            first = false;
        }
    }
    return table + "E\r\n";
}

std::string Metadata(const std::vector<Row>& rows) {
    return Table({"ID", "field", "slk", "index", "repeat", "data", "appendIndex", "type", "useUnit", "useHero", "useBuilding", "useItem", "useSpecific"}, rows);
}

struct Fixture {
    std::map<std::string, std::string> game;
    std::map<std::string, std::vector<std::byte>> map;
    std::optional<ObjectFieldSchema> schema;

    Fixture() {
        game["Units/UnitMetaData.slk"] = Metadata({
            {{"ID", "uhpm"}, {"field", "HP"}, {"slk", "UnitBalance"}, {"type", "int"}, {"useUnit", "1"}, {"useHero", "1"}, {"useBuilding", "1"}, {"useItem", "0"}},
            {{"ID", "ussc"}, {"field", "scale"}, {"slk", "UnitUI"}, {"type", "real"}, {"useUnit", "1"}, {"useHero", "1"}, {"useBuilding", "1"}, {"useItem", "0"}},
            {{"ID", "uabi"}, {"field", "abilList"}, {"slk", "UnitAbilities"}, {"type", "abilityList"}, {"useUnit", "1"}, {"useHero", "1"}, {"useBuilding", "1"}, {"useItem", "0"}},
            {{"ID", "udaa"}, {"field", "auto"}, {"slk", "UnitAbilities"}, {"type", "abilCode"}, {"useUnit", "1"}, {"useHero", "1"}, {"useBuilding", "1"}, {"useItem", "0"}},
            {{"ID", "uhab"}, {"field", "heroAbilList"}, {"slk", "UnitAbilities"}, {"type", "abilityList"}, {"useUnit", "1"}, {"useHero", "1"}, {"useBuilding", "1"}, {"useItem", "0"}},
            {{"ID", "urac"}, {"field", "race"}, {"slk", "UnitData"}, {"type", "unitRace"}, {"useUnit", "1"}, {"useHero", "1"}, {"useBuilding", "1"}, {"useItem", "0"}},
            {{"ID", "unam"}, {"field", "Name"}, {"slk", "Profile"}, {"index", "0"}, {"type", "string"}, {"useUnit", "1"}, {"useHero", "1"}, {"useBuilding", "1"}, {"useItem", "0"}},
            {{"ID", "utub"}, {"field", "Ubertip"}, {"slk", "Profile"}, {"index", "0"}, {"type", "string"}, {"useUnit", "1"}, {"useHero", "1"}, {"useBuilding", "1"}, {"useItem", "0"}},
            {{"ID", "ubpx"}, {"field", "Buttonpos"}, {"slk", "Profile"}, {"index", "0"}, {"type", "int"}, {"useUnit", "1"}, {"useHero", "1"}, {"useBuilding", "1"}, {"useItem", "0"}},
            {{"ID", "ubpy"}, {"field", "Buttonpos"}, {"slk", "Profile"}, {"index", "1"}, {"type", "int"}, {"useUnit", "1"}, {"useHero", "1"}, {"useBuilding", "1"}, {"useItem", "0"}},
            {{"ID", "usuf"}, {"field", "EditorSuffix"}, {"slk", "UnitUI"}, {"type", "string"}, {"useUnit", "1"}, {"useHero", "1"}, {"useBuilding", "1"}, {"useItem", "0"}},
        });
        game["Units/AbilityMetaData.slk"] = Metadata({
            {{"ID", "alev"}, {"field", "levels"}, {"slk", "AbilityData"}, {"type", "int"}},
            {{"ID", "Hbz1"}, {"field", "Data"}, {"slk", "AbilityData"}, {"repeat", "1"}, {"data", "1"}, {"type", "int"}, {"useSpecific", "AHbz"}},
            {{"ID", "Adm1"}, {"field", "Data"}, {"slk", "AbilityData"}, {"repeat", "1"}, {"data", "1"}, {"type", "int"}, {"useSpecific", "Adef"}},
            {{"ID", "atp1"}, {"field", "Tip"}, {"slk", "Profile"}, {"repeat", "1"}, {"index", "0"}, {"type", "string"}},
        });
        for (const auto* name : {"Units/AbilityBuffMetaData.slk", "Units/UpgradeMetaData.slk", "Doodads/DoodadMetaData.slk", "Units/DestructableMetaData.slk"})
            game[name] = Metadata({});
        game["Units/UnitData.slk"] = Table({"unitID", "race", "isbldg"}, {
            {{"unitID", "hfoo"}, {"race", "human"}, {"isbldg", "0"}}, {{"unitID", "Hpal"}, {"race", "human"}, {"isbldg", "0"}}});
        game["Units/UnitUI.slk"] = Table({"unitUIID", "file", "scale"}, {
            {{"unitUIID", "hfoo"}, {"file", "units\\human\\Footman\\Footman"}, {"scale", "1"}}, {{"unitUIID", "Hpal"}, {"file", "units\\human\\Paladin"}, {"scale", "1.1"}}});
        game["Units/UnitBalance.slk"] = Table({"unitBalanceID", "HP"}, {{{"unitBalanceID", "hfoo"}, {"HP", "420"}}, {{"unitBalanceID", "Hpal"}, {"HP", "650"}}});
        game["Units/UnitWeapons.slk"] = Table({"unitWeapID", "dmgplus1"}, {{{"unitWeapID", "hfoo"}, {"dmgplus1", "11"}}});
        game["Units/UnitAbilities.slk"] = Table({"unitAbilID", "auto", "abilList", "heroAbilList"}, {
            {{"unitAbilID", "hfoo"}, {"auto", "_"}, {"abilList", "Adef"}}, {{"unitAbilID", "Hpal"}, {"auto", "_"}, {"abilList", "_"}, {"heroAbilList", "AHhb"}}});
        game["Units/HumanUnitFunc.txt"] = "[hfoo]\r\nButtonpos=0,0\r\nArt=ReplaceableTextures\\CommandButtons\\BTNFootman.blp\r\n";
        game["Units/HumanUnitStrings.txt"] = "[hfoo]\r\nName=Footman\r\nUbertip=\"Basic, sturdy unit.\"\r\n";
        game["Units/CampaignUnitStrings.txt"] = "// campaign\r\n[ncmp]\r\nName=Campaign Unit\r\n";
        game["Units/AbilityData.slk"] = Table({"alias", "code", "levels", "DataA1", "DataA2"}, {
            {{"alias", "AHbz"}, {"code", "AHbz"}, {"levels", "2"}, {"DataA1", "6"}, {"DataA2", "8"}}});
        game["Units/HumanAbilityStrings.txt"] = "[AHbz]\r\nTip=\"Blizzard - Level 1\",\"Blizzard - Level 2\"\r\n";
        game["Units/CampaignAbilityStrings.txt"] = "[ACmp]\r\nTip=Campaign\r\n";
        for (const auto* name : {"Units/ItemData.slk"}) game[name] = Table({"itemID"}, {});
        game["Units/AbilityBuffData.slk"] = Table({"alias"}, {});
        game["Units/UpgradeData.slk"] = Table({"upgradeid"}, {});
        game["Doodads/Doodads.slk"] = Table({"doodID"}, {});
        game["Units/DestructableData.slk"] = Table({"DestructableID"}, {});

        LoadSchema();
    }

    // 换过字段表的，换完再读一遍。
    void LoadSchema() {
        ObjectFieldSchemaOptions options;
        options.stringFiles = {}; options.worldEditDataFile = {}; options.unitEditorDataFile = {};
        auto loaded = ObjectFieldSchema::Load(Reader(), options);
        Check(loaded.Succeeded(), "synthetic schema");
        if (loaded.Succeeded()) schema = std::move(*loaded.value);
    }

    ObjectFieldSchema::FileReader Reader() const {
        return [this](const std::string& path) {
            const auto found = game.find(path);
            return found == game.end() ? Result<std::vector<std::byte>>::Failure("Test", "missing", path)
                : Result<std::vector<std::byte>>::Success(Bytes(found->second));
        };
    }
    SlkOptimizerInput Input() const {
        SlkOptimizerInput input;
        input.mapMember = [this](const std::string& name) -> std::optional<std::vector<std::byte>> {
            const auto found = map.find(War3Map::Text::LowerAscii(name));
            if (found == map.end()) return std::nullopt;
            return found->second;
        };
        input.gameFile = Reader();
        input.schema = &*schema;
        return input;
    }
};

std::vector<std::byte> Encode(ObjectType type, NativeObjectDocument& document) {
    auto bytes = NativeObjectCodec(type).Serialize(document);
    Check(bytes.Succeeded(), "encode native fixture");
    return bytes.Succeeded() ? *bytes.value : std::vector<std::byte>{};
}

const SlkOptimizerReplacement* Find(const SlkOptimizerResult& result, std::string_view name) {
    const auto found = std::find_if(result.replacements.begin(), result.replacements.end(),
        [&](const auto& item) { return War3Map::Text::LowerAscii(item.name) == War3Map::Text::LowerAscii(name); });
    return found == result.replacements.end() ? nullptr : &*found;
}

std::map<std::string, std::string> RowOf(std::string_view text, std::string_view id) {
    auto cells = War3Map::Text::ParseSlkCells(text, War3Map::Text::SlkCellMode::CatalogStrict);
    std::map<std::string, std::string> row;
    if (!cells.Succeeded()) return row;
    for (const auto& [y, values] : *cells.value) {
        if (y == 1 || !values.contains(1) || values.at(1) != id) continue;
        for (const auto& [x, value] : values) row[War3Map::Text::LowerAscii(cells.value->at(1).at(x))] = value;
    }
    return row;
}

void UnitsAndAbilities() {
    Fixture fixture;
    if (!fixture.schema) return;
    auto units = NativeObjectDocument::CreateEmpty(ObjectType::Unit);
    Check(units.Succeeded(), "empty unit document");
    auto& unitDocument = *units.value;
    const ObjectKey footman{ObjectType::Unit, "hfoo"};
    Check(unitDocument.AddOriginalObject("hfoo").Succeeded(), "original override");
    Check(unitDocument.AddModification(footman, {"uhpm"}, NativeValueType::Int32, std::int32_t{999}).Succeeded(), "original HP override");
    const ObjectKey knight{ObjectType::Unit, "h001"};
    Check(unitDocument.AddCustomObject("h001", "hfoo").Succeeded(), "custom knight");
    Check(unitDocument.AddModification(knight, {"uhpm"}, NativeValueType::Int32, std::int32_t{1234}).Succeeded(), "knight HP");
    Check(unitDocument.AddModification(knight, {"unam"}, NativeValueType::String, std::string("Knight, Sir")).Succeeded(), "knight name with comma");
    Check(unitDocument.AddModification(knight, {"ubpx"}, NativeValueType::Int32, std::int32_t{2}).Succeeded(), "knight button x");
    Check(unitDocument.AddModification(knight, {"ussc"}, NativeValueType::Real, 1.23456789f).Succeeded(), "knight precise scale");
    Check(unitDocument.AddModification(knight, {"uabi"}, NativeValueType::String, std::string("AHbz,Adef")).Succeeded(), "knight ability list");
    Check(unitDocument.AddModification(knight, {"utub"}, NativeValueType::String, std::string("line one\r\nline two")).Succeeded(), "multi-line tooltip");
    Check(unitDocument.AddModification(knight, {"usuf"}, NativeValueType::String, std::string("(editor)")).Succeeded(), "editor suffix without table column");
    Check(unitDocument.AddModification(knight, {"zzzz"}, NativeValueType::Int32, std::int32_t{7}).Succeeded(), "undefined field");
    const ObjectKey named{ObjectType::Unit, "h002"};
    Check(unitDocument.AddCustomObject("h002", "hfoo").Succeeded(), "custom named by string table");
    Check(unitDocument.AddModification(named, {"unam"}, NativeValueType::String, std::string("TRIGSTR_007")).Succeeded(), "trigger string name");
    Check(unitDocument.AddModification(named, {"utub"}, NativeValueType::String, std::string{}).Succeeded(), "explicit empty tooltip");
    Check(unitDocument.AddCustomObject("H003", "Hpal").Succeeded(), "custom hero without profile");
    Check(unitDocument.AddCustomObject("h004", "zzzz").Succeeded(), "parent outside tables");
    Check(unitDocument.AddCustomObject("ncmp", "hfoo").Succeeded(), "id taken by profile section");
    fixture.map["war3map.w3u"] = Encode(ObjectType::Unit, unitDocument);
    fixture.map["war3map.wts"] = Bytes("STRING 7\r\n{\r\nSwordsman\r\n}\r\n");

    auto abilities = NativeObjectDocument::CreateEmpty(ObjectType::Ability);
    auto& abilityDocument = *abilities.value;
    const ObjectKey storm{ObjectType::Ability, "A000"};
    Check(abilityDocument.AddCustomObject("A000", "AHbz").Succeeded(), "custom ability");
    Check(abilityDocument.AddModification(storm, {"alev", 0, 0}, NativeValueType::Int32, std::int32_t{3}).Succeeded(), "ability levels");
    Check(abilityDocument.AddModification(storm, {"Hbz1", 2, 1}, NativeValueType::Int32, std::int32_t{12}).Succeeded(), "level 2 data");
    Check(abilityDocument.AddModification(storm, {"Hbz1", 3, 1}, NativeValueType::Int32, std::int32_t{15}).Succeeded(), "level 3 data beyond table");
    Check(abilityDocument.AddModification(storm, {"atp1", 2, 0}, NativeValueType::String, std::string("Storm, rank 2")).Succeeded(), "level 2 tip");
    // 别的技能专用的字段，游戏在这个技能上不读，不带过去。
    Check(abilityDocument.AddCustomObject("A001", "AHbz").Succeeded(), "custom ability with foreign field");
    Check(abilityDocument.AddModification({ObjectType::Ability, "A001"}, {"Adm1", 1, 1}, NativeValueType::Int32, std::int32_t{9}).Succeeded(), "field specific to another ability");
    fixture.map["war3map.w3a"] = Encode(ObjectType::Ability, abilityDocument);

    auto result = OptimizeObjectDataToSlk(fixture.Input());
    if (!result.Succeeded()) {
        for (const auto& diagnostic : result.diagnostics) std::cerr << diagnostic.code << ": " << diagnostic.message << '\n';
        Check(false, "synthetic optimization succeeds");
        return;
    }
    Check(result.value->convertedObjects == 5 && result.value->convertedOriginals == 0, "h001, h002, H003, A000 and A001 converted");
    Check(result.value->keptCustomObjects == 2, "parent outside tables and profile collision kept");
    Check(std::any_of(result.value->notes.begin(), result.value->notes.end(), [](const std::string& note) { return note.find("游戏不读") != std::string::npos && note.find("2 项") != std::string::npos; }),
        "the undefined field and the one of another ability are reported");
    Check(result.value->verifiedValues > 0, "effective values compared");

    const auto* balance = Find(*result.value, "Units\\UnitBalance.slk");
    Check(balance != nullptr, "unit balance written");
    if (balance) {
        const auto text = Text(balance->bytes);
        // 原有记录逐字节保留，只有 B 记录的行数随三行新单位更新（3 → 6）。
        auto original = fixture.game["Units/UnitBalance.slk"];
        original = original.substr(0, original.size() - 3).replace(original.find(";Y3;D0"), 6, ";Y6;D0");
        Check(text.starts_with(original) && text.ends_with("E\r\n"), "original records kept and row count updated");
        Check(RowOf(text, "h001")["hp"] == "1234", "custom HP in table");
        // ncmp 留在物编文件里，照着步兵做的，步兵那一行就不能动。
        Check(RowOf(text, "hfoo")["hp"] == "420", "the original of a custom unit that stays is not touched");
        Check(RowOf(text, "H003")["hp"] == "650", "hero row copied from parent");
        Check(text.find("B;X2;Y6;") != std::string::npos, "bounds row count updated");
    }
    if (const auto* ui = Find(*result.value, "Units\\UnitUI.slk")) {
        const auto scale = RowOf(Text(ui->bytes), "h001")["scale"];
        Check(static_cast<float>(std::stod(scale)) == 1.23456789f, "real written with exact float round trip");
    } else Check(false, "unit UI written");
    if (const auto* abilitiesTable = Find(*result.value, "Units\\UnitAbilities.slk"))
        Check(RowOf(Text(abilitiesTable->bytes), "h001")["abillist"] == "AHbz,Adef", "ability list string cell");
    if (const auto* profile = Find(*result.value, "Units\\CampaignUnitStrings.txt")) {
        const auto sections = War3Map::Text::ParseProfile(Text(profile->bytes));
        Check(sections.contains("ncmp") && sections.at("ncmp").at("name") == "Campaign Unit", "existing campaign section kept");
        Check(sections.contains("h001") && sections.at("h001").at("name") == "\"Knight, Sir\"", "comma name quoted");
        Check(sections.contains("h001") && sections.at("h001").at("buttonpos") == "2,0", "button x replaced, y inherited");
        Check(sections.contains("h001") && sections.at("h001").at("ubertip") == "\"Basic, sturdy unit.\"", "multi-line tooltip not written; parent value inherited");
        Check(sections.contains("h002") && sections.at("h002").at("name") == "Swordsman", "trigger string expanded");
        Check(sections.contains("h002") && sections.at("h002").at("ubertip") == "\"\"", "an emptied tooltip is written as one empty text, not as a missing one");
        Check(Text(profile->bytes).find("[H003]") != std::string::npos, "hero section written even without profile source");
    } else Check(false, "campaign unit strings written");
    if (const auto* objects = Find(*result.value, "war3map.w3u")) {
        auto parsed = NativeObjectCodec(ObjectType::Unit).Parse(objects->bytes);
        const auto* document = dynamic_cast<const NativeObjectDocument*>(parsed.document.get());
        Check(document != nullptr, "residual unit file parses");
        if (document) {
            const auto* override = document->FindObject(footman);
            Check(override && !override->parentRawcode && override->modifications.size() == 1, "original override kept");
            const auto* residual = document->FindObject(knight);
            Check(residual && !residual->parentRawcode && residual->modifications.size() == 2, "knight residual: tooltip and suffix");
            Check(document->FindObject(named) == nullptr, "an emptied tooltip needs no entry");
            Check(document->FindObject({ObjectType::Unit, "H003"}) == nullptr, "fully converted object leaves no entry");
            const auto* kept = document->FindObject({ObjectType::Unit, "h004"});
            Check(kept && kept->parentRawcode == "zzzz", "unconvertible custom object kept");
        }
    } else Check(false, "residual unit file written");
    if (const auto* data = Find(*result.value, "Units\\AbilityData.slk")) {
        auto row = RowOf(Text(data->bytes), "A000");
        Check(row["code"] == "AHbz" && row["levels"] == "3" && row["dataa1"] == "6" && row["dataa2"] == "12", "ability row keeps code, sets levels and level 2 data");
    } else Check(false, "ability data written");
    if (const auto* profile = Find(*result.value, "Units\\CampaignAbilityStrings.txt")) {
        const auto sections = War3Map::Text::ParseProfile(Text(profile->bytes));
        Check(sections.contains("a000") && sections.at("a000").at("tip") == "Blizzard - Level 1,\"Storm, rank 2\"", "level 2 tip replaced in list");
        Check(sections.contains("a001") && sections.at("a001").at("tip") == "Blizzard - Level 1,Blizzard - Level 2", "tips of the stock ability copied");
    } else Check(false, "campaign ability strings written");
    if (const auto* objects = Find(*result.value, "war3map.w3a")) {
        auto parsed = NativeObjectCodec(ObjectType::Ability).Parse(objects->bytes);
        const auto* document = dynamic_cast<const NativeObjectDocument*>(parsed.document.get());
        const auto* residual = document ? document->FindObject(storm) : nullptr;
        Check(residual && !residual->parentRawcode && residual->modifications.size() == 1
            && residual->modifications.front().key.level == 3u, "level beyond table columns stays in object file");
    } else Check(false, "residual ability file written");
}

void LniRejected() {
    Fixture fixture;
    if (!fixture.schema) return;
    fixture.map["table\\unit.ini"] = Bytes("[h001]\n");
    const auto result = OptimizeObjectDataToSlk(fixture.Input());
    Check(!result.Succeeded() && result.diagnostics.front().code == "SLK_LNI_UNSUPPORTED", "LNI object data refused");
}

void NothingToConvert() {
    Fixture fixture;
    if (!fixture.schema) return;
    auto units = NativeObjectDocument::CreateEmpty(ObjectType::Unit);
    Check(units.value->AddOriginalObject("hfoo").Succeeded(), "original only");
    fixture.map["war3map.w3u"] = Encode(ObjectType::Unit, *units.value);
    const auto result = OptimizeObjectDataToSlk(fixture.Input());
    Check(result.Succeeded() && result.value->replacements.empty() && result.value->convertedObjects == 0, "no custom objects means no changes");
}

// 清空了的文字：原版写下划线的列写下划线，原版有空格子的列空着；从来没空过的列写进去游戏会出错，留在物编文件里。
void EmptiedText() {
    Fixture fixture;
    if (!fixture.schema) return;
    auto units = NativeObjectDocument::CreateEmpty(ObjectType::Unit);
    const ObjectKey hero{ObjectType::Unit, "H001"};
    Check(units.value->AddCustomObject("H001", "Hpal").Succeeded(), "custom hero with emptied texts");
    for (const auto* field : {"udaa", "uabi", "uhab", "urac"})
        Check(units.value->AddModification(hero, {field}, NativeValueType::String, std::string{}).Succeeded(), "emptied text");
    fixture.map["war3map.w3u"] = Encode(ObjectType::Unit, *units.value);
    const auto result = OptimizeObjectDataToSlk(fixture.Input());
    Check(result.Succeeded() && result.value->convertedObjects == 1 && result.value->residualFields == 1, "one emptied text stays in the object file");
    if (!result.Succeeded()) return;
    const auto* table = Find(*result.value, "Units\\UnitAbilities.slk");
    auto row = table ? RowOf(Text(table->bytes), "H001") : std::map<std::string, std::string>{};
    Check(row["auto"] == "_" && row["abillist"] == "_" && !row.contains("heroabillist"), "emptied like the game's own rows");
    Check(RowOf(Text(Find(*result.value, "Units\\UnitData.slk")->bytes), "H001")["race"] == "human", "a column that is never empty keeps the parent's cell");
    const auto* objects = Find(*result.value, "war3map.w3u");
    const auto parsed = objects ? NativeObjectCodec(ObjectType::Unit).Parse(objects->bytes) : CodecParseResult{};
    const auto* document = dynamic_cast<const NativeObjectDocument*>(parsed.document.get());
    const auto* kept = document ? document->FindObject(hero) : nullptr;
    Check(kept && !kept->parentRawcode && kept->modifications.size() == 1 && kept->modifications.front().key.fieldId == "urac"
        && kept->modifications.front().value == Value{std::string{}}, "it stays as an empty text");
}

// 一个文件里一节的原文。
std::string SectionText(const SlkOptimizerResult& result, std::string_view file, const std::string& id) {
    const auto* profile = Find(result, file);
    const auto text = profile ? Text(profile->bytes) : std::string{};
    const auto at = text.find("[" + id + "]\r\n");
    if (at == std::string::npos) return "no section";
    const auto begin = at + id.size() + 4, end = std::min(text.find("\r\n[", begin), text.size());
    auto section = text.substr(begin, end - begin);
    while (section.ends_with("\r\n\r\n") || section == "\r\n") section.resize(section.size() - 2);
    if (end < text.size() && !section.empty() && !section.ends_with("\r\n")) section += "\r\n";
    return section;
}

// 引用字符串表的文字：写进表的、留在物编文件里的都换成原文，不再引用的编号交给调用方从字符串表里去掉。
// 太长的写进说明文件时和游戏一样截到 1023 个字节；编号没有或重复的照旧引用。
void ReferencedText() {
    Fixture fixture;
    if (!fixture.schema) return;
    fixture.map["war3map.wts"] = Bytes("STRING 1\r\n{\r\nSwordsman\r\n}\r\nSTRING 2\r\n{\r\nTwo\r\nlines\r\n}\r\nSTRING 3\r\n{\r\nChanged footman\r\n}\r\n"
        "STRING 4\r\n{\r\n" + std::string(1023, 'a') + "\r\n}\r\nSTRING 5\r\n{\r\n" + std::string(1024, 'b') + "\r\n}\r\n"
        "STRING 6\r\n{\r\nx\r\n}\r\nSTRING 6\r\n{\r\ny\r\n}\r\nSTRING 7\r\n{\r\nKept unit\r\n}\r\nSTRING 8\r\n{\r\nNobody\r\n}\r\n");
    auto units = NativeObjectDocument::CreateEmpty(ObjectType::Unit);
    const auto text = [&](const char* id, const char* field, std::string value) {
        Check(units.value->AddModification({ObjectType::Unit, id}, {field}, NativeValueType::String, std::move(value)).Succeeded(), "a text of the map");
    };
    Check(units.value->AddOriginalObject("hfoo").Succeeded() && units.value->AddOriginalObject("Hpal").Succeeded(), "changed stock units");
    text("hfoo", "unam", "TRIGSTR_003"); text("hfoo", "utub", "TRIGSTR_004");
    text("Hpal", "unam", "TRIGSTR_006"); text("Hpal", "utub", "TRIGSTR_005"); text("Hpal", "usuf", "TRIGSTR_099");
    Check(units.value->AddCustomObject("h001", "hfoo").Succeeded(), "custom unit");
    text("h001", "unam", "TRIGSTR_001"); text("h001", "utub", "TRIGSTR_002");
    Check(units.value->AddCustomObject("h004", "zzzz").Succeeded(), "a custom unit that stays in the object file");
    text("h004", "unam", "TRIGSTR_007");
    fixture.map["war3map.w3u"] = Encode(ObjectType::Unit, *units.value);
    const auto result = OptimizeObjectDataToSlk(fixture.Input());
    if (!result.Succeeded()) for (const auto& diagnostic : result.diagnostics) std::cerr << diagnostic.code << ": " << diagnostic.message << '\n';
    Check(result.Succeeded() && result.value->convertedObjects == 1, "one unit converted");
    if (!result.Succeeded()) return;
    Check(result.value->writtenStrings == std::set<std::uint32_t>{1, 2, 3, 4, 5, 7}, "the numbers the object files do not use any more");
    Check(result.value->convertedOriginals == 2, "both changed stock units are changed in the tables");
    const auto parsed = NativeObjectCodec(ObjectType::Unit).Parse(Find(*result.value, "war3map.w3u")->bytes);
    const auto* document = dynamic_cast<const NativeObjectDocument*>(parsed.document.get());
    Check(document != nullptr, "the object file is read back");
    const auto value = [&](const char* id, std::string_view field) -> std::string {
        const auto* record = document ? document->FindObject({ObjectType::Unit, id}) : nullptr;
        if (record) for (const auto& modification : record->modifications)
            if (const auto* found = modification.key.fieldId == field ? std::get_if<std::string>(&modification.value) : nullptr) return *found;
        return "?";
    };
    Check(value("hfoo", "unam") == "?" && value("h001", "utub") == "Two\r\nlines" && value("h004", "unam") == "Kept unit", "texts written out in the object file");
    Check(value("Hpal", "unam") == "TRIGSTR_006" && value("Hpal", "utub") == "?" && value("Hpal", "usuf") == "TRIGSTR_099", "defined twice or missing: still a reference");
    const auto* profile = Find(*result.value, "Units\\CampaignUnitStrings.txt");
    const auto campaign = profile ? War3Map::Text::ParseProfile(Text(profile->bytes)) : decltype(War3Map::Text::ParseProfile({})){};
    Check(campaign.contains("h001") && campaign.at("h001").at("name") == "Swordsman", "the name is in the profile");
    Same(SectionText(*result.value, "Units\\CampaignUnitStrings.txt", "Hpal"), "Ubertip=" + std::string(1023, 'b') + "\r\n", "a text that is too long is cut like in the game");
    const auto* human = Find(*result.value, "Units\\HumanUnitStrings.txt");
    Same(human ? Text(human->bytes) : std::string{}, "[hfoo]\r\nName=Changed footman\r\nUbertip=" + std::string(1023, 'a') + "\r\n", "the stock unit's own lines are changed where they are");

    // 一个自定义物体都没有时，也把改过的原版物体的文字写出来。
    Fixture stock;
    stock.map["war3map.wts"] = fixture.map["war3map.wts"];
    auto changed = NativeObjectDocument::CreateEmpty(ObjectType::Unit);
    Check(changed.value->AddOriginalObject("hfoo").Succeeded()
        && changed.value->AddModification({ObjectType::Unit, "hfoo"}, {"unam"}, NativeValueType::String, std::string("TRIGSTR_003")).Succeeded(), "only a stock unit");
    stock.map["war3map.w3u"] = Encode(ObjectType::Unit, *changed.value);
    const auto only = OptimizeObjectDataToSlk(stock.Input());
    Check(only.Succeeded() && only.value->convertedObjects == 0 && only.value->convertedOriginals == 1 && only.value->replacements.size() == 2
        && only.value->writtenStrings == std::set<std::uint32_t>{3}, "the text of a stock unit is written out without any custom object");
}

// 几个文件都写了同一个键：游戏把各处的几项接在一起，抄给自定义物体的也得是整串；节写在哪一类的文件里、大小写如何都一样。
void RepeatedKeysAreOneList() {
    Fixture fixture;
    if (!fixture.schema) return;
    fixture.game["Units/CampaignUnitStrings.txt"] += "[HFOO]\r\nName=\r\nName=Campaign Footman\r\nName=Repeated\r\n";
    fixture.game["Units/ItemStrings.txt"] = "[hfoo]\r\nName=Too late\r\nHotkey=F\r\n";
    auto units = NativeObjectDocument::CreateEmpty(ObjectType::Unit);
    Check(units.value->AddCustomObject("h001", "hfoo").Succeeded(), "custom unit with an inherited name");
    fixture.map["war3map.w3u"] = Encode(ObjectType::Unit, *units.value);
    const auto result = OptimizeObjectDataToSlk(fixture.Input());
    Check(result.Succeeded() && result.value->convertedObjects == 1, "unit with repeated profile keys converted");
    const auto* profile = result.Succeeded() ? Find(*result.value, "Units\\CampaignUnitStrings.txt") : nullptr;
    const auto sections = profile ? War3Map::Text::ParseProfile(Text(profile->bytes)) : decltype(War3Map::Text::ParseProfile({})){};
    const auto section = sections.find("h001");
    Check(section != sections.end() && section->second.at("name") == "Campaign Footman,Repeated,Footman,Too late" && section->second.at("hotkey") == "F"
        && section->second.at("ubertip") == "\"Basic, sturdy unit.\"", "all items of the key, in the order the game reads the files");
}

std::string ObjectsLeft(const SlkOptimizerResult& result, ObjectType type, std::string_view file) {
    const auto* objects = Find(result, file);
    const auto parsed = objects ? NativeObjectCodec(type).Parse(objects->bytes) : CodecParseResult{};
    const auto* document = dynamic_cast<const NativeObjectDocument*>(parsed.document.get());
    std::string left;
    if (document) for (const auto& record : document->Objects()) {
        left += record.key.rawcode + (record.parentRawcode ? "<" + *record.parentRawcode : "") + ":";
        for (const auto& modification : record.modifications) left += modification.key.fieldId + std::to_string(modification.key.level.value_or(0)) + ",";
        left += " ";
    }
    return document ? left : "no file";
}
std::map<std::string, std::string> SectionOf(const SlkOptimizerResult& result, std::string_view file, const std::string& id) {
    const auto* profile = Find(result, file);
    if (!profile) return {};
    const auto sections = War3Map::Text::ParseProfile(Text(profile->bytes));
    const auto found = sections.find(id);
    return found == sections.end() ? std::map<std::string, std::string>{} : std::map<std::string, std::string>(found->second.begin(), found->second.end());
}

// 改过的原版物体直接改它自己的那一行；一个键写在几处的，合到第一处，不然游戏会接着往后加。
void StockObjectsChangeInPlace() {
    Fixture fixture;
    if (!fixture.schema) return;
    fixture.game["Units/CampaignUnitStrings.txt"] += "[hfoo]\r\nName=Second name\r\n";
    auto units = NativeObjectDocument::CreateEmpty(ObjectType::Unit);
    const ObjectKey footman{ObjectType::Unit, "hfoo"};
    Check(units.value->AddOriginalObject("hfoo").Succeeded(), "changed footman");
    Check(units.value->AddModification(footman, {"uhpm"}, NativeValueType::Int32, std::int32_t{999}).Succeeded()
        && units.value->AddModification(footman, {"ussc"}, NativeValueType::Real, 1.35f).Succeeded()
        && units.value->AddModification(footman, {"uabi"}, NativeValueType::String, std::string{}).Succeeded()
        && units.value->AddModification(footman, {"uhab"}, NativeValueType::String, std::string("AHbz")).Succeeded()
        && units.value->AddModification(footman, {"unam"}, NativeValueType::String, std::string("Guard")).Succeeded()
        && units.value->AddModification(footman, {"ubpy"}, NativeValueType::Int32, std::int32_t{2}).Succeeded(), "his values");
    fixture.map["war3map.w3u"] = Encode(ObjectType::Unit, *units.value);
    const auto result = OptimizeObjectDataToSlk(fixture.Input());
    if (!result.Succeeded()) for (const auto& diagnostic : result.diagnostics) std::cerr << diagnostic.code << ": " << diagnostic.message << '\n';
    Check(result.Succeeded() && result.value->convertedOriginals == 1 && result.value->residualFields == 0, "the footman is changed in the tables");
    if (!result.Succeeded()) return;
    Check(ObjectsLeft(*result.value, ObjectType::Unit, "war3map.w3u").empty(), "nothing left in the object file");
    auto expected = fixture.game["Units/UnitBalance.slk"];
    expected.replace(expected.find("K420"), 4, "K999");
    Check(Text(Find(*result.value, "Units\\UnitBalance.slk")->bytes) == expected, "one cell of the table is another");
    auto row = RowOf(Text(Find(*result.value, "Units\\UnitAbilities.slk")->bytes), "hfoo");
    Check(row["abillist"] == "_" && row["heroabillist"] == "AHbz" && RowOf(Text(Find(*result.value, "Units\\UnitAbilities.slk")->bytes), "Hpal")["heroabillist"] == "AHhb",
        "a cell the row did not have is added, the other rows stay");
    Check(Find(*result.value, "Units\\UnitWeapons.slk") == nullptr, "a table without a change is not written");
    Check(Text(Find(*result.value, "Units\\CampaignUnitStrings.txt")->bytes) == "// campaign\r\n[ncmp]\r\nName=Campaign Unit\r\n[hfoo]\r\nName=Guard\r\n"
        && Text(Find(*result.value, "Units\\HumanUnitStrings.txt")->bytes) == "[hfoo]\r\nUbertip=\"Basic, sturdy unit.\"\r\n", "the name stands in one place only");
    Check(SectionOf(*result.value, "Units\\HumanUnitFunc.txt", "hfoo")["buttonpos"] == "0,2", "one of two numbers changed");
}

// 说明文件不分大小写也不分类别；表格里开头像数字的编号认不出来。这几种都留在物编文件里。
void IdsThatCannotMove() {
    Fixture fixture;
    if (!fixture.schema) return;
    auto units = NativeObjectDocument::CreateEmpty(ObjectType::Unit);
    for (const auto* id : {"h00a", "h00A", "1abc", "A005", "h001"}) Check(units.value->AddCustomObject(id, "hfoo").Succeeded(), "custom unit");
    auto abilities = NativeObjectDocument::CreateEmpty(ObjectType::Ability);
    Check(abilities.value->AddCustomObject("A005", "AHbz").Succeeded(), "an ability with the id of a unit");
    fixture.map["war3map.w3u"] = Encode(ObjectType::Unit, *units.value);
    fixture.map["war3map.w3a"] = Encode(ObjectType::Ability, *abilities.value);
    const auto result = OptimizeObjectDataToSlk(fixture.Input());
    Check(result.Succeeded() && result.value->convertedObjects == 1 && result.value->keptCustomObjects == 5, "only one unit can move");
    if (result.Succeeded()) Check(ObjectsLeft(*result.value, ObjectType::Unit, "war3map.w3u") == "h00a<hfoo: h00A<hfoo: 1abc<hfoo: A005<hfoo: ", "the others stay custom units");
}

void AbilityTables(Fixture& fixture) {
    fixture.game["Units/AbilityMetaData.slk"] = Metadata({
        {{"ID", "alev"}, {"field", "levels"}, {"slk", "AbilityData"}, {"type", "int"}},
        {{"ID", "aare"}, {"field", "Area"}, {"slk", "AbilityData"}, {"repeat", "4"}, {"type", "unreal"}},
        {{"ID", "abuf"}, {"field", "BuffID"}, {"slk", "AbilityData"}, {"repeat", "4"}, {"type", "buffList"}},
        {{"ID", "amcs"}, {"field", "Cost"}, {"slk", "AbilityData"}, {"repeat", "4"}, {"type", "int"}},
        {{"ID", "Xyz1"}, {"field", "Data"}, {"slk", "AbilityData"}, {"repeat", "4"}, {"data", "1"}, {"type", "unreal"}, {"useSpecific", "AXyz"}},
        {{"ID", "Crs"}, {"field", "Data"}, {"slk", "AbilityData"}, {"repeat", "4"}, {"data", "1"}, {"type", "unreal"}, {"useSpecific", "AHbz"}},
        {{"ID", "Blo2"}, {"field", "Data"}, {"slk", "AbilityData"}, {"repeat", "4"}, {"data", "2"}, {"type", "unreal"}, {"useSpecific", "Ablo,ACbl.AHbz"}},
        {{"ID", "atar"}, {"field", "targs"}, {"slk", "AbilityData"}, {"repeat", "4"}, {"type", "targetList"}},
        {{"ID", "atp1"}, {"field", "Tip"}, {"slk", "Profile"}, {"repeat", "4"}, {"index", "0"}, {"type", "string"}},
        {{"ID", "aub1"}, {"field", "Ubertip"}, {"slk", "Profile"}, {"repeat", "4"}, {"index", "0"}, {"type", "string"}},
        {{"ID", "auar"}, {"field", "Unart"}, {"slk", "Profile"}, {"index", "0"}, {"type", "icon"}},
        {{"ID", "areq"}, {"field", "Requires"}, {"slk", "Profile"}, {"index", "-1"}, {"type", "techList"}},
    });
    fixture.game["Units/AbilityData.slk"] = Table({"alias", "code", "levels", "Area1", "Area2", "Area3", "Area4", "BuffID1", "BuffID2", "BuffID3", "BuffID4", "Cost1", "DataA1", "DataA2", "DataA3", "DataA4", "DataB1", "targs1", "targs2", "targs3", "targs4"}, {
        {{"alias", "AHbz"}, {"code", "AHbz"}, {"levels", "3"}, {"Area1", "200"}, {"Area2", "300"}, {"Area3", "400"}, {"Area4", "500"}, {"BuffID1", "BHbz"}, {"BuffID2", "_"}, {"Cost1", "75"},
            {"DataA1", "0.33"}, {"DataA2", "0.33"}, {"DataA3", "0.33"}, {"DataA4", "0.33"}, {"DataB1", "0.25"}, {"targs1", "ground"}, {"targs2", "ground"}, {"targs3", "ground"}, {"targs4", "ground"}},
        {{"alias", "AXyz"}, {"code", "AHbz"}, {"levels", "1"}, {"Area1", "100"}, {"DataA1", "5"}, {"DataA2", "6"}, {"DataA3", "7"}, {"DataA4", "8"}}});
    fixture.LoadSchema();
}

// 第五级往上没有自己的列，游戏都拿第四级那一格：一样的不用留，不一样的留在物编文件里；没改过的几级不能跟着变。
void LevelsAboveFour() {
    Fixture fixture;
    AbilityTables(fixture);
    if (!fixture.schema) return;
    auto abilities = NativeObjectDocument::CreateEmpty(ObjectType::Ability);
    const auto add = [&](const char* id, std::uint32_t levels, const std::map<std::uint32_t, float>& areas) {
        Check(abilities.value->AddCustomObject(id, "AHbz").Succeeded()
            && abilities.value->AddModification({ObjectType::Ability, id}, {"alev", 0, 0}, NativeValueType::Int32, static_cast<std::int32_t>(levels)).Succeeded(), "ability");
        for (const auto& [level, area] : areas)
            Check(abilities.value->AddModification({ObjectType::Ability, id}, {"aare", level, 0}, NativeValueType::Unreal, area).Succeeded(), "area of a level");
    };
    add("A001", 6, {{1, 1e9f}, {4, 750.5f}, {5, 750.5f}, {6, 900.0f}, {7, 1.0f}});
    add("A002", 6, {{4, 750.5f}, {5, 800.0f}});
    add("A003", 6, {{5, 500.0f}});
    fixture.map["war3map.w3a"] = Encode(ObjectType::Ability, *abilities.value);
    const auto result = OptimizeObjectDataToSlk(fixture.Input());
    if (!result.Succeeded()) for (const auto& diagnostic : result.diagnostics) std::cerr << diagnostic.code << ": " << diagnostic.message << '\n';
    Check(result.Succeeded() && result.value->convertedObjects == 3, "three abilities converted");
    if (!result.Succeeded()) return;
    Check(ObjectsLeft(*result.value, ObjectType::Ability, "war3map.w3a") == "A001:aare6, A002:aare4,aare5, ", "only what the table cannot say");
    const auto table = Text(Find(*result.value, "Units\\AbilityData.slk")->bytes);
    Same(RowOf(table, "A001")["area1"] + " " + RowOf(table, "A001")["area4"] + " " + RowOf(table, "A002")["area4"], "1000000000 750.50 500", "the cells of level one and four");
    // 收起时的图标没有写：游戏在物编文件里读到空的，在说明文件里读不到就换成绿色的默认图标。
    Check(SectionOf(*result.value, "Units\\CampaignAbilityStrings.txt", "a003")["unart"] == "\"\"", "an icon that is not there stays an empty text");
}

// 有的字段只认一个技能的编号：照着它做的技能搬进表格以后，字段对不上了，那一格照样读得到。
// 等级对不上字段定义的旧修改，游戏从来不读，不带过去也不影响别的。
void FieldsTheGameFindsNoMore() {
    Fixture fixture;
    AbilityTables(fixture);
    if (!fixture.schema) return;
    auto abilities = NativeObjectDocument::CreateEmpty(ObjectType::Ability);
    const ObjectKey id{ObjectType::Ability, "A001"};
    Check(abilities.value->AddCustomObject("A001", "AXyz").Succeeded()
        && abilities.value->AddModification(id, {"Xyz1", 1, 1}, NativeValueType::Unreal, 0.25f).Succeeded()
        && abilities.value->AddModification(id, {"aare", 0, 0}, NativeValueType::Unreal, 999.0f).Succeeded()
        && abilities.value->AddModification(id, {"Xyz1", 1, 2}, NativeValueType::Unreal, 7.0f).Succeeded(), "an ability with a field of its parent");
    fixture.map["war3map.w3a"] = Encode(ObjectType::Ability, *abilities.value);
    const auto result = OptimizeObjectDataToSlk(fixture.Input());
    Check(result.Succeeded() && result.value->convertedObjects == 1 && ObjectsLeft(*result.value, ObjectType::Ability, "war3map.w3a").empty(), "nothing is left in the object file");
    if (!result.Succeeded()) return;
    auto row = RowOf(Text(Find(*result.value, "Units\\AbilityData.slk")->bytes), "A001");
    Same(row["dataa1"] + " " + row["area1"], "0.25 100", "its cells");
    Check(std::ranges::any_of(result.value->notes, [](const auto& note) { return note.find("游戏不读的修改没有带上：2 项") != std::string::npos; }), "the two changes the game never finds are named");
}

// 这种字段的第五级往上，搬走以后留在物编文件里也读不到：和第四级不一样的，整个技能留在物编文件里。
void HighLevelsTheGameFindsNoMore() {
    Fixture fixture;
    AbilityTables(fixture);
    if (!fixture.schema) return;
    auto abilities = NativeObjectDocument::CreateEmpty(ObjectType::Ability);
    const auto add = [&](const char* id, std::int32_t levels, const std::map<std::uint32_t, float>& values) {
        Check(abilities.value->AddCustomObject(id, "AXyz").Succeeded()
            && abilities.value->AddModification({ObjectType::Ability, id}, {"alev", 0, 0}, NativeValueType::Int32, levels).Succeeded(), "ability");
        for (const auto& [level, value] : values)
            Check(abilities.value->AddModification({ObjectType::Ability, id}, {"Xyz1", level, 1}, NativeValueType::Unreal, value).Succeeded(), "value of a level");
    };
    add("A001", 6, {{4, 1.0f}, {5, 1.25f}, {6, 1.5f}});
    add("A002", 6, {{4, 1.5f}});
    add("A003", 6, {{4, 1.5f}, {5, 1.5f}, {6, 1.5f}});
    add("A004", 4, {{1, 0.5f}, {4, 1.5f}});
    fixture.map["war3map.w3a"] = Encode(ObjectType::Ability, *abilities.value);
    const auto result = OptimizeObjectDataToSlk(fixture.Input());
    Check(result.Succeeded() && result.value->convertedObjects == 2 && result.value->keptCustomObjects == 2, "two of them move");
    if (!result.Succeeded()) return;
    Same(ObjectsLeft(*result.value, ObjectType::Ability, "war3map.w3a"), "A001<AXyz:alev0,Xyz14,Xyz15,Xyz16, A002<AXyz:alev0,Xyz14, ", "the others stay as they are");
    const auto table = Text(Find(*result.value, "Units\\AbilityData.slk")->bytes);
    Same(RowOf(table, "A003")["dataa4"] + " " + RowOf(table, "A004")["dataa1"] + " " + RowOf(table, "A004")["dataa3"], "1.50 0.5 7", "their cells");
}

// 编号只有三个字母的字段，和适用技能写错了标点的字段，游戏照样读得到，搬过去的值要一样。
void FieldsWithOddNames() {
    Fixture fixture;
    AbilityTables(fixture);
    if (!fixture.schema) return;
    auto abilities = NativeObjectDocument::CreateEmpty(ObjectType::Ability);
    const ObjectKey id{ObjectType::Ability, "A001"};
    Check(abilities.value->AddCustomObject("A001", "AHbz").Succeeded()
        && abilities.value->AddModification(id, {"Crs", 1, 1}, NativeValueType::Unreal, 0.02f).Succeeded()
        && abilities.value->AddModification(id, {"Blo2", 1, 2}, NativeValueType::Unreal, 0.0f).Succeeded(), "a curse and a frenzy");
    fixture.map["war3map.w3a"] = Encode(ObjectType::Ability, *abilities.value);
    const auto result = OptimizeObjectDataToSlk(fixture.Input());
    Check(result.Succeeded() && result.value->convertedObjects == 1 && ObjectsLeft(*result.value, ObjectType::Ability, "war3map.w3a").empty(), "nothing is left in the object file");
    if (!result.Succeeded()) return;
    auto row = RowOf(Text(Find(*result.value, "Units\\AbilityData.slk")->bytes), "A001");
    Same(row["dataa1"] + " " + row["datab1"], "0.020 0", "its cells, spelled the way the game reads them exactly");
    Check(std::ranges::none_of(result.value->notes, [](const auto& note) { return note.find("游戏不读") != std::string::npos; }), "nothing was taken for something the game never reads");
}

// 很老的地图里“目标允许”不带等级，游戏载入时补到每一级；后面写明了等级的那一级听前面的。
void OldTargetsCoverEveryLevel() {
    Fixture fixture;
    AbilityTables(fixture);
    if (!fixture.schema) return;
    auto abilities = NativeObjectDocument::CreateEmpty(ObjectType::Ability);
    const auto add = [&](const char* id, std::uint32_t level, const char* targets) {
        return abilities.value->AddModification({ObjectType::Ability, id}, {"atar", level, 0}, NativeValueType::String, std::string(targets)).Succeeded();
    };
    Check(abilities.value->AddCustomObject("A001", "AHbz").Succeeded() && add("A001", 0, "alive,dead"), "an old ability");
    Check(abilities.value->AddCustomObject("A002", "AHbz").Succeeded() && add("A002", 2, "air") && add("A002", 0, "alive,dead"), "one level is written before it");
    Check(abilities.value->AddCustomObject("A003", "AHbz").Succeeded() && add("A003", 0, "alive,dead")
        && abilities.value->AddModification({ObjectType::Ability, "A003"}, {"alev", 0, 0}, NativeValueType::Int32, std::int32_t{6}).Succeeded(), "more levels than columns");
    fixture.map["war3map.w3a"] = Encode(ObjectType::Ability, *abilities.value);
    const auto result = OptimizeObjectDataToSlk(fixture.Input());
    if (!result.Succeeded()) for (const auto& diagnostic : result.diagnostics) std::cerr << diagnostic.code << ": " << diagnostic.message << '\n';
    Check(result.Succeeded() && result.value->convertedObjects == 2 && result.value->keptCustomObjects == 1, "two of them move");
    if (!result.Succeeded()) return;
    const auto table = Text(Find(*result.value, "Units\\AbilityData.slk")->bytes);
    const auto targets = [&](const char* id) { auto row = RowOf(table, id); return row["targs1"] + "|" + row["targs2"] + "|" + row["targs3"] + "|" + row["targs4"]; };
    Same(targets("A001"), "alive,dead|alive,dead|alive,dead|ground", "every level the ability has");
    Same(targets("A003"), "alive,dead|alive,dead|alive,dead|alive,dead", "all four columns");
    Same(ObjectsLeft(*result.value, ObjectType::Ability, "war3map.w3a"), "A002<AHbz:atar2,atar0, ", "the same level twice stays where it is");
}

// 整行归一个字段的键，游戏不管引号，见到逗号就分开。改过的科技，需求有几级按科技有几级算。
void WholeLinesAndUpgrades() {
    Fixture fixture;
    fixture.game["Units/AbilityBuffMetaData.slk"] = Metadata({
        {{"ID", "ftip"}, {"field", "Bufftip"}, {"slk", "Profile"}, {"index", "-1"}, {"type", "string"}},
        {{"ID", "fube"}, {"field", "Buffubertip"}, {"slk", "Profile"}, {"index", "-1"}, {"type", "string"}},
    });
    fixture.game["Units/AbilityBuffData.slk"] = Table({"alias", "code"}, {{{"alias", "BHbz"}, {"code", "BHbz"}}});
    fixture.game["Units/HumanAbilityStrings.txt"] += "[BHbz]\r\nBufftip=\"Cold, very cold\"\r\nBuffubertip=Slow\r\n";
    fixture.game["Units/UpgradeMetaData.slk"] = Metadata({
        {{"ID", "glvl"}, {"field", "maxlevel"}, {"slk", "UpgradeData"}, {"type", "int"}},
        {{"ID", "gnam"}, {"field", "Name"}, {"slk", "Profile"}, {"repeat", "1"}, {"index", "0"}, {"type", "string"}},
        {{"ID", "greq"}, {"field", "Requires"}, {"slk", "Profile"}, {"repeat", "1"}, {"index", "-1"}, {"appendIndex", "1"}, {"type", "techList"}},
    });
    fixture.game["Units/UpgradeData.slk"] = Table({"upgradeid", "maxlevel"}, {{{"upgradeid", "Rhme"}, {"maxlevel", "3"}}});
    fixture.game["Units/HumanUpgradeStrings.txt"] = "[Rhme]\r\nName=Iron,Steel,Mithril\r\n";
    fixture.game["Units/HumanUpgradeFunc.txt"] = "[Rhme]\r\nRequires1=hkee\r\nRequires2=hcas\r\nRequirescount=3\r\n";
    fixture.LoadSchema();
    if (!fixture.schema) return;
    auto buffs = NativeObjectDocument::CreateEmpty(ObjectType::Buff);
    Check(buffs.value->AddCustomObject("B001", "BHbz").Succeeded()
        && buffs.value->AddModification({ObjectType::Buff, "B001"}, {"fube"}, NativeValueType::String, std::string("one, two")).Succeeded(), "a buff");
    auto upgrades = NativeObjectDocument::CreateEmpty(ObjectType::Upgrade);
    const ObjectKey upgrade{ObjectType::Upgrade, "R001"};
    Check(upgrades.value->AddCustomObject("R001", "Rhme").Succeeded()
        && upgrades.value->AddModification(upgrade, {"glvl", 0, 0}, NativeValueType::Int32, std::int32_t{2}).Succeeded()
        && upgrades.value->AddModification(upgrade, {"greq", 1, 0}, NativeValueType::String, std::string("halt,hbla")).Succeeded()
        && upgrades.value->AddModification(upgrade, {"gnam", 2, 0}, NativeValueType::String, std::string("Better, much better")).Succeeded(), "an upgrade");
    // 只剩一级的科技，名字写不进说明文件；第二级和第三级的名字游戏读不到，不用管。没写等级的名字也读不到。
    const ObjectKey single{ObjectType::Upgrade, "R002"};
    Check(upgrades.value->AddCustomObject("R002", "Rhme").Succeeded()
        && upgrades.value->AddModification(single, {"glvl", 0, 0}, NativeValueType::Int32, std::int32_t{1}).Succeeded()
        && upgrades.value->AddModification(single, {"gnam", 0, 0}, NativeValueType::String, std::string("Nobody reads it")).Succeeded()
        && upgrades.value->AddModification(single, {"gnam", 1, 0}, NativeValueType::String, std::string("Two\nlines")).Succeeded()
        && upgrades.value->AddModification(single, {"gnam", 3, 0}, NativeValueType::String, std::string("Three\nlines")).Succeeded(), "an upgrade with one level");
    fixture.map["war3map.w3h"] = Encode(ObjectType::Buff, *buffs.value);
    fixture.map["war3map.w3q"] = Encode(ObjectType::Upgrade, *upgrades.value);
    const auto result = OptimizeObjectDataToSlk(fixture.Input());
    if (!result.Succeeded()) for (const auto& diagnostic : result.diagnostics) std::cerr << diagnostic.code << ": " << diagnostic.message << '\n';
    Check(result.Succeeded() && result.value->convertedObjects == 3 && result.value->residualFields == 1, "buff and upgrades converted");
    if (!result.Succeeded()) return;
    Same(ObjectsLeft(*result.value, ObjectType::Upgrade, "war3map.w3q"), "R002:gnam1, ", "only the name that cannot be written stays");
    Same(SectionText(*result.value, "Units\\CampaignUnitStrings.txt", "R002"), "Name=Iron\r\nRequires1=hkee\r\nRequires2=hcas\r\nRequirescount=1\r\n", "lines of the upgrade with one level");
    const auto* common = Find(*result.value, "Units\\HumanAbilityStrings.txt");
    Check(common == nullptr, "the file with the stock buff is not touched");
    Same(SectionText(*result.value, "Units\\CampaignUnitStrings.txt", "B001"), "Bufftip=Cold\r\nBuffubertip=one, two\r\n", "lines of the buff the game reads the same way");
    // 只有两级：物编里写着的科技，第三个名字游戏本来就读不到。
    Same(SectionText(*result.value, "Units\\CampaignUnitStrings.txt", "R001"), "Name=Iron,\"Better, much better\"\r\nRequires=halt,hbla\r\n"
        "Requires1=hkee\r\nRequires2=hcas\r\nRequirescount=2\r\n", "lines of the upgrade");
}

// 提示文字用 <编号,列名> 引用技能的数：表格里的列名要一字不差，改过的值不分大小写都认。搬过去会让提示变成 0 的，整个技能留着。
void QuotedNumbersKeepTheirAbility() {
    Fixture fixture;
    AbilityTables(fixture);
    if (!fixture.schema) return;
    auto abilities = NativeObjectDocument::CreateEmpty(ObjectType::Ability);
    for (const auto* id : {"A001", "A002"})
        Check(abilities.value->AddCustomObject(id, "AHbz").Succeeded()
            && abilities.value->AddModification({ObjectType::Ability, id}, {"aare", 1, 0}, NativeValueType::Unreal, 250.0f).Succeeded()
            && abilities.value->AddModification({ObjectType::Ability, id}, {"amcs", 1, 0}, NativeValueType::Int32, std::int32_t{25}).Succeeded(), "ability");
    Check(abilities.value->AddModification({ObjectType::Ability, "A002"}, {"aub1", 1, 0}, NativeValueType::String,
        std::string("Hits <A001,AreA1> and <A002,Area1> around for <A002,Cost1>.")).Succeeded(), "a text with three numbers");
    fixture.map["war3map.w3a"] = Encode(ObjectType::Ability, *abilities.value);
    const auto result = OptimizeObjectDataToSlk(fixture.Input());
    Check(result.Succeeded() && result.value->convertedObjects == 1 && ObjectsLeft(*result.value, ObjectType::Ability, "war3map.w3a") == "A001<AHbz:aare1,amcs1, ",
        "the ability whose column is spelled in another way stays");
}

// 只有编号、什么都没改过的自定义技能，游戏当它不存在，写进表格反而会有；单位不是这样。
void AnAbilityWithoutChangesStays() {
    Fixture fixture;
    AbilityTables(fixture);
    if (!fixture.schema) return;
    auto abilities = NativeObjectDocument::CreateEmpty(ObjectType::Ability);
    Check(abilities.value->AddCustomObject("A001", "AHbz").Succeeded() && abilities.value->AddCustomObject("A002", "AHbz").Succeeded()
        && abilities.value->AddModification({ObjectType::Ability, "A002"}, {"amcs", 1, 0}, NativeValueType::Int32, std::int32_t{25}).Succeeded(), "two abilities");
    fixture.map["war3map.w3a"] = Encode(ObjectType::Ability, *abilities.value);
    auto units = NativeObjectDocument::CreateEmpty(ObjectType::Unit);
    Check(units.value->AddCustomObject("h001", "hfoo").Succeeded(), "a unit");
    fixture.map["war3map.w3u"] = Encode(ObjectType::Unit, *units.value);
    const auto result = OptimizeObjectDataToSlk(fixture.Input());
    Check(result.Succeeded() && result.value->convertedObjects == 2 && result.value->keptCustomObjects == 1
        && ObjectsLeft(*result.value, ObjectType::Ability, "war3map.w3a") == "A001<AHbz: ", "the ability nobody changed stays where it is");
}

// 级数多的技能还留在物编文件里：说明文字里引用它的数，先写成游戏显示的样子；读得快的、游戏不展开的照旧。
void NumbersOfSlowAbilitiesAreWrittenOut() {
    Fixture fixture;
    AbilityTables(fixture);
    if (!fixture.schema) return;
    auto abilities = NativeObjectDocument::CreateEmpty(ObjectType::Ability);
    const auto set = [&](const char* id, const char* field, std::uint32_t level, NativeValueType type, Value value) {
        Check(abilities.value->AddModification({ObjectType::Ability, id}, {field, level, 0}, type, std::move(value)).Succeeded(), "change of an ability");
    };
    for (const auto* id : {"A001", "A002"}) Check(abilities.value->AddCustomObject(id, "AHbz").Succeeded(), "ability");
    set("A001", "alev", 0, NativeValueType::Int32, std::int32_t{6});
    for (const std::uint32_t level : {1u, 6u}) set("A001", "aare", level, NativeValueType::Unreal, level == 1 ? 250.0f : 900.25f);
    set("A001", "aub1", 6, NativeValueType::String, std::string("Hits all around for <A001,area6,.>."));
    set("A002", "amcs", 1, NativeValueType::Int32, std::int32_t{25});
    set("A002", "aub1", 1, NativeValueType::String, std::string("<A001,Area1> at first, <A001,Area5> later, for <A002,Cost1>."));
    set("A002", "atp1", 1, NativeValueType::String, std::string("Up to <A001,Area6>"));
    fixture.map["war3map.w3a"] = Encode(ObjectType::Ability, *abilities.value);
    auto units = NativeObjectDocument::CreateEmpty(ObjectType::Unit);
    Check(units.value->AddCustomObject("h001", "hfoo").Succeeded()
        && units.value->AddModification({ObjectType::Unit, "h001"}, {"utub"}, NativeValueType::String, std::string("Hits <A001,Area6>.")).Succeeded(), "a unit");
    fixture.map["war3map.w3u"] = Encode(ObjectType::Unit, *units.value);
    const auto result = OptimizeObjectDataToSlk(fixture.Input());
    if (!result.Succeeded()) for (const auto& diagnostic : result.diagnostics) std::cerr << diagnostic.code << ": " << diagnostic.message << '\n';
    Check(result.Succeeded() && result.value->convertedObjects == 3 && ObjectsLeft(*result.value, ObjectType::Ability, "war3map.w3a") == "A001:aare6, ", "one level stays in the object file");
    if (!result.Succeeded()) return;
    const auto* file = "Units\\CampaignAbilityStrings.txt";
    Same(SectionOf(*result.value, file, "a002")["ubertip"], "\"250 at first, 500 later, for <A002,Cost1>.\"", "the numbers of the slow ability are written out");
    Check(SectionOf(*result.value, file, "a002")["tip"].starts_with("\"Up to <A001,Area6>\""), "a text the game shows as it is");
    Check(SectionOf(*result.value, file, "a001")["ubertip"].ends_with("Hits all around for 900.3."), "its own text");
    Same(SectionOf(*result.value, "Units\\CampaignUnitStrings.txt", "h001")["ubertip"], "Hits 900.", "a text of a unit");
    Check(std::ranges::any_of(result.value->notes, [](const auto& note) { return note.find("先写成了数字：3 个物体") != std::string::npos; }), "a note says how many");
}

// 图里带着自己的字段定义表：只把引用的文字换成原文，物体都不搬。
void OwnFieldTableIsRespected() {
    Fixture fixture;
    if (!fixture.schema) return;
    auto units = NativeObjectDocument::CreateEmpty(ObjectType::Unit);
    Check(units.value->AddCustomObject("h001", "hfoo").Succeeded(), "a custom unit");
    fixture.map["war3map.w3u"] = Encode(ObjectType::Unit, *units.value);
    fixture.map["units\\unitmetadata.slk"] = Bytes(fixture.game["Units/UnitMetaData.slk"]);
    const auto result = OptimizeObjectDataToSlk(fixture.Input());
    Check(result.Succeeded() && result.value->replacements.empty() && result.value->keptCustomObjects == 1 && result.value->notes.size() == 1, "nothing is moved");
}

} // namespace

int main() {
    UnitsAndAbilities();
    EmptiedText();
    ReferencedText();
    RepeatedKeysAreOneList();
    StockObjectsChangeInPlace();
    IdsThatCannotMove();
    LevelsAboveFour();
    FieldsTheGameFindsNoMore();
    HighLevelsTheGameFindsNoMore();
    FieldsWithOddNames();
    OldTargetsCoverEveryLevel();
    WholeLinesAndUpgrades();
    QuotedNumbersKeepTheirAbility();
    AnAbilityWithoutChangesStays();
    NumbersOfSlowAbilitiesAreWrittenOut();
    OwnFieldTableIsRespected();
    LniRejected();
    NothingToConvert();
    if (failures) { std::cerr << failures << " failure(s)\n"; return 1; }
    std::cout << "slk_optimizer_synthetic=1\n";
    return 0;
}
