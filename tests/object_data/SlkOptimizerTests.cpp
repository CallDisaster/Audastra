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
            {{"ID", "unam"}, {"field", "Name"}, {"slk", "Profile"}, {"type", "string"}, {"useUnit", "1"}, {"useHero", "1"}, {"useBuilding", "1"}, {"useItem", "0"}},
            {{"ID", "utub"}, {"field", "Ubertip"}, {"slk", "Profile"}, {"type", "string"}, {"useUnit", "1"}, {"useHero", "1"}, {"useBuilding", "1"}, {"useItem", "0"}},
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
    // 另一技能专用字段在游戏里写到同一 DataA 列，不能与进表的值重排顺序：整个物体保留。
    Check(abilityDocument.AddCustomObject("A001", "AHbz").Succeeded(), "custom ability with foreign field");
    Check(abilityDocument.AddModification({ObjectType::Ability, "A001"}, {"Adm1", 1, 1}, NativeValueType::Int32, std::int32_t{9}).Succeeded(), "field specific to another ability");
    fixture.map["war3map.w3a"] = Encode(ObjectType::Ability, abilityDocument);

    auto result = OptimizeObjectDataToSlk(fixture.Input());
    if (!result.Succeeded()) {
        for (const auto& diagnostic : result.diagnostics) std::cerr << diagnostic.code << ": " << diagnostic.message << '\n';
        Check(false, "synthetic optimization succeeds");
        return;
    }
    Check(result.value->convertedObjects == 4, "h001, h002, H003 and A000 converted");
    Check(result.value->keptCustomObjects == 3, "parent outside tables, profile collision and foreign field kept");
    Check(std::any_of(result.value->notes.begin(), result.value->notes.end(), [](const std::string& note) { return note.starts_with("A001"); }),
        "foreign-field ability reported");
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
        Check(RowOf(text, "hfoo")["hp"] == "420", "original row keeps default; author override stays in object file");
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
        Check(sections.contains("h002") && sections.at("h002").at("ubertip") == "\"Basic, sturdy unit.\"", "an emptied tooltip is not written; the game would take it for a missing one");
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
            Check(residual && !residual->parentRawcode && residual->modifications.size() == 3, "knight residual: tooltip, suffix, undefined field");
            const auto* emptied = document->FindObject(named);
            Check(emptied && !emptied->parentRawcode && emptied->modifications.size() == 1 && emptied->modifications.front().key.fieldId == "utub"
                && emptied->modifications.front().value == Value{std::string{}}, "the emptied tooltip stays empty in the object file");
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
        Check(sections.contains("a000") && sections.at("a000").at("tip") == "\"Blizzard - Level 1\",\"Storm, rank 2\"", "level 2 tip replaced in list");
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

// 清空了的文字：原版表里有空格子的列照常写进表；从来没空过的列写进去游戏会出错，留在物编文件里。
void EmptiedText() {
    Fixture fixture;
    if (!fixture.schema) return;
    auto units = NativeObjectDocument::CreateEmpty(ObjectType::Unit);
    const ObjectKey hero{ObjectType::Unit, "H001"};
    Check(units.value->AddCustomObject("H001", "Hpal").Succeeded(), "custom hero with emptied texts");
    for (const auto* field : {"udaa", "uabi", "uhab"})
        Check(units.value->AddModification(hero, {field}, NativeValueType::String, std::string{}).Succeeded(), "emptied text");
    fixture.map["war3map.w3u"] = Encode(ObjectType::Unit, *units.value);
    const auto result = OptimizeObjectDataToSlk(fixture.Input());
    Check(result.Succeeded() && result.value->convertedObjects == 1 && result.value->residualFields == 2, "two emptied texts stay in the object file");
    if (!result.Succeeded()) return;
    const auto* table = Find(*result.value, "Units\\UnitAbilities.slk");
    auto row = table ? RowOf(Text(table->bytes), "H001") : std::map<std::string, std::string>{};
    Check(row["auto"] == "_" && row["abillist"] == "_" && row["heroabillist"].empty(), "columns that are never empty in the game's table keep the parent's cell");
    const auto* objects = Find(*result.value, "war3map.w3u");
    const auto parsed = objects ? NativeObjectCodec(ObjectType::Unit).Parse(objects->bytes) : CodecParseResult{};
    const auto* document = dynamic_cast<const NativeObjectDocument*>(parsed.document.get());
    const auto* kept = document ? document->FindObject(hero) : nullptr;
    Check(kept && !kept->parentRawcode && kept->modifications.size() == 2 && std::ranges::all_of(kept->modifications, [](const auto& modification) {
        const auto* text = std::get_if<std::string>(&modification.value);
        return text && text->empty() && (modification.key.fieldId == "udaa" || modification.key.fieldId == "uabi");
    }), "both stay as empty texts");
}

// 引用字符串表的文字：写进表的、留在物编文件里的都换成原文，不再引用的编号交给调用方从字符串表里去掉。
// 太长的、编号没有或重复的照旧引用；同一个字段写了两遍的也不动。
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
    Check(result.value->writtenStrings == std::set<std::uint32_t>{1, 2, 3, 4, 7}, "the numbers the object files do not use any more");
    const auto parsed = NativeObjectCodec(ObjectType::Unit).Parse(Find(*result.value, "war3map.w3u")->bytes);
    const auto* document = dynamic_cast<const NativeObjectDocument*>(parsed.document.get());
    Check(document != nullptr, "the object file is read back");
    const auto value = [&](const char* id, std::string_view field) -> std::string {
        const auto* record = document ? document->FindObject({ObjectType::Unit, id}) : nullptr;
        if (record) for (const auto& modification : record->modifications)
            if (const auto* found = modification.key.fieldId == field ? std::get_if<std::string>(&modification.value) : nullptr) return *found;
        return "?";
    };
    Check(value("hfoo", "unam") == "Changed footman" && value("hfoo", "utub") == std::string(1023, 'a') && value("h001", "utub") == "Two\r\nlines"
        && value("h004", "unam") == "Kept unit", "texts written out in the object file");
    Check(value("Hpal", "unam") == "TRIGSTR_006" && value("Hpal", "utub") == "TRIGSTR_005" && value("Hpal", "usuf") == "TRIGSTR_099",
        "too long, defined twice or missing: still a reference");
    const auto* profile = Find(*result.value, "Units\\CampaignUnitStrings.txt");
    Check(profile && War3Map::Text::ParseProfile(Text(profile->bytes)).at("h001").at("name") == "Swordsman", "the name is in the profile");

    // 一个自定义物体都没有时，也把改过的原版物体的文字写出来。
    Fixture stock;
    stock.map["war3map.wts"] = fixture.map["war3map.wts"];
    auto changed = NativeObjectDocument::CreateEmpty(ObjectType::Unit);
    Check(changed.value->AddOriginalObject("hfoo").Succeeded()
        && changed.value->AddModification({ObjectType::Unit, "hfoo"}, {"unam"}, NativeValueType::String, std::string("TRIGSTR_003")).Succeeded(), "only a stock unit");
    stock.map["war3map.w3u"] = Encode(ObjectType::Unit, *changed.value);
    const auto only = OptimizeObjectDataToSlk(stock.Input());
    Check(only.Succeeded() && only.value->convertedObjects == 0 && only.value->replacements.size() == 1
        && only.value->writtenStrings == std::set<std::uint32_t>{3}, "the text of a stock unit is written out without any custom object");
}

// 几个文件都写了同一个键：抄给自定义物体的必须是游戏先读到的那一份，节写在哪一类的文件里、大小写如何都一样。
void FirstDefinitionIsInherited() {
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
    Check(section != sections.end() && section->second.at("name") == "Campaign Footman" && section->second.at("hotkey") == "F"
        && section->second.at("ubertip") == "\"Basic, sturdy unit.\"", "the first definition with a value is inherited, whichever file holds it");
}

} // namespace

int main() {
    UnitsAndAbilities();
    EmptiedText();
    ReferencedText();
    FirstDefinitionIsInherited();
    LniRejected();
    NothingToConvert();
    if (failures) { std::cerr << failures << " failure(s)\n"; return 1; }
    std::cout << "slk_optimizer_synthetic=1\n";
    return 0;
}
