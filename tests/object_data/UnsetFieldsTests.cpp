#include "War3MapCore/ObjectData/UnsetFields.h"

#include <algorithm>
#include <array>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

// 原版没有写值的字段：和世界编辑器一样列出来。规则对照过真的世界编辑器（1.27a），这里用自己编的小表。
namespace {
using namespace War3Map;
using namespace War3Map::ObjectData;

void Require(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
std::vector<std::byte> Bytes(std::string_view text) {
    const auto* begin = reinterpret_cast<const std::byte*>(text.data());
    return {begin, begin + text.size()};
}
// 第一行是列名；写 - 的格子留空。
std::string Table(const std::vector<std::vector<std::string>>& rows) {
    std::string text = "ID;PWXL\n";
    for (std::size_t y = 0; y < rows.size(); ++y) for (std::size_t x = 0; x < rows[y].size(); ++x)
        if (rows[y][x] != "-") text += "C;X" + std::to_string(x + 1) + ";Y" + std::to_string(y + 1) + ";K\"" + rows[y][x] + "\"\n";
    return text + "E\n";
}

struct Fixture {
    ObjectFieldSchema schema;
    StandardObjectCatalog catalog;
    explicit Fixture(bool withEffects = true) {
        std::map<std::string, std::string> files{
            {"unit.meta", Table({{"ID", "field", "slk", "type", "index", "useUnit", "useHero", "useBuilding"},
                {"uhpm", "HP", "UnitBalance", "int", "-1", "1", "1", "1"},
                {"ubdg", "isbldg", "UnitBalance", "bool", "-1", "1", "1", "1"},
                {"ua1m", "Missileart", "Profile", "model", "0", "1", "1", "1"},
                {"ua1z", "Missilespeed", "Profile", "int", "0", "1", "1", "1"},
                {"ustr", "STR", "UnitBalance", "int", "-1", "0", "1", "0"},
                {"umki", "Makeitems", "Profile", "itemList", "-1", "0", "0", "1"},
                {"ucar", "cargoSize", "UnitData", "int", "-1", "1", "1", "0"},
                {"uxxx", "Payload", "UnitData", "TypeNobodyKnows", "-1", "1", "1", "1"}})},
            {"ability.meta", Table({{"ID", "field", "slk", "type", "index", "repeat", "data", "useSpecific", "useUnit", "useHero", "useItem"},
                {"alev", "levels", "AbilityData", "int", "-1", "0", "0", "-", "1", "1", "1"},
                {"aher", "hero", "AbilityData", "bool", "-1", "0", "0", "-", "1", "1", "1"},
                {"aite", "item", "AbilityData", "bool", "-1", "0", "0", "-", "1", "1", "1"},
                {"amcs", "Cost", "AbilityData", "int", "-1", "4", "0", "-", "1", "1", "1"},
                {"acdn", "Cool", "AbilityData", "unreal", "-1", "4", "0", "-", "1", "1", "1"},
                {"Hbz1", "Data", "AbilityData", "int", "-1", "4", "1", "AHbz", "1", "1", "1"},
                {"Ocl1", "Data", "AbilityData", "int", "-1", "4", "1", "AOcl", "1", "1", "1"},
                {"atp1", "Tip", "Profile", "string", "0", "3", "0", "-", "1", "1", "0"},
                {"aret", "Researchtip", "Profile", "string", "0", "0", "0", "-", "0", "1", "0"},
                {"abpx", "Buttonpos", "Profile", "int", "0", "0", "0", "-", "1", "1", "1"},
                {"abpy", "Buttonpos", "Profile", "int", "1", "0", "0", "-", "1", "1", "1"}})},
            {"upgrade.meta", Table({{"ID", "field", "slk", "type", "index", "repeat", "appendIndex", "effectType", "effectIndex"},
                {"glvl", "maxlevel", "UpgradeData", "int", "-1", "0", "0", "-", "0"},
                {"gef1", "effect1", "UpgradeData", "upgradeEffect", "-1", "0", "0", "EffectID", "1"},
                {"gba1", "base1", "UpgradeData", "unreal", "-1", "0", "0", "Base", "1"},
                {"gmo1", "mod1", "UpgradeData", "unreal", "-1", "0", "0", "Mod", "1"},
                {"gco1", "code1", "UpgradeData", "string", "-1", "0", "0", "Code", "1"},
                {"gnam", "Name", "Profile", "string", "0", "1", "0", "-", "0"},
                {"greq", "Requires", "Profile", "techList", "-1", "1", "1", "-", "0"}})},
            {"doodad.meta", Table({{"ID", "field", "slk", "type", "index", "repeat"},
                {"dvar", "numVar", "DoodadData", "int", "0", "0"},
                {"dvr1", "vertR", "DoodadData", "int", "0", "10"},
                {"dsel", "selSize", "DoodadData", "unreal", "0", "0"}})},
            {"effects.slk", Table({{"ID", "effectID", "dataType"},
                {"atdb", "ratd", "Base"}, {"atdm", "ratd", "Mod"}, {"levb", "rlev", "Base"}, {"levm", "rlev", "Mod"}, {"levc", "rlev", "Code"},
                {"enwb", "renw", "Base"}})},
            {"unit.slk", Table({{"ID", "HP", "isbldg"}, {"hfoo", "420", "0"}, {"hbar", "1500", "1"}, {"Hpal", "100", "0"}})},
            {"unit.txt", "[hfoo]\nMakeitems=x001\n"},
            {"ability.slk", Table({{"ID", "code", "levels", "hero", "item", "Cost1", "Cost2", "Cost3", "Cost4", "DataA1", "DataA2", "DataA3", "DataA4"},
                {"AHbz", "AHbz", "3", "1", "0", "75", "76", "77", "78", "6", "8", "10", "12"},
                {"AIsx", "AIas", "1", "0", "1", "0", "0", "0", "0", "-", "-", "-", "-"}})},
            {"ability.txt", "[AHbz]\nTip=\"一\",\"二\",\"三\"\nButtonpos=0,2\nResearchtip=\"学习\"\n"},
            {"upgrade.slk", Table({{"ID", "maxlevel", "effect1", "base1"}, {"Rhme", "3", "ratd", "1"}, {"Rhde", "1", "_", "-"}})},
            {"upgrade.txt", "[Rhme]\nName=铁,钢,秘银\nRequires1=hkee\n"},
            {"doodad.slk", Table({{"ID", "selSize"}, {"DObk", "-"}, {"DObx", "5"}})}};
        if (!withEffects) files.erase("effects.slk");
        const auto reader = [&files](const std::string& name) {
            const auto found = files.find(name);
            return found == files.end() ? Result<std::vector<std::byte>>::Failure("Test", "missing", name)
                : Result<std::vector<std::byte>>::Success(Bytes(found->second));
        };
        ObjectFieldSchemaOptions fields;
        fields.sources = {{ObjectType::Unit, "unit.meta"}, {ObjectType::Ability, "ability.meta"}, {ObjectType::Upgrade, "upgrade.meta"}, {ObjectType::Doodad, "doodad.meta"}};
        fields.stringFiles.clear(); fields.worldEditDataFile.clear(); fields.unitEditorDataFile.clear(); fields.upgradeEffectFile = "effects.slk";
        CatalogLoadOptions objects;
        objects.sources = {{ObjectType::Unit, {"unit.slk"}, {"unit.txt"}}, {ObjectType::Ability, {"ability.slk"}, {"ability.txt"}},
            {ObjectType::Upgrade, {"upgrade.slk"}, {"upgrade.txt"}}, {ObjectType::Doodad, {"doodad.slk"}, {}}};
        objects.stringFiles.clear();
        auto loadedSchema = ObjectFieldSchema::Load(reader, fields);
        auto loadedCatalog = StandardObjectCatalog::Load(reader, objects);
        Require(loadedSchema.Succeeded() && loadedCatalog.Succeeded(), "fixture");
        schema = std::move(*loadedSchema.value);
        catalog = std::move(*loadedCatalog.value);
    }
    const StandardObjectEntry& Base(ObjectType type, std::string_view id) const {
        const auto* found = catalog.Find(type, id);
        Require(found != nullptr, "fixture object");
        return *found;
    }
    LevelFieldValue Known(ObjectType type, std::string_view id, Value value, std::uint32_t level = 0) const {
        const auto* definition = schema.FindNative(type, id);
        Require(definition != nullptr, "fixture field");
        ModificationKey key{std::string(id), {}, {}, {}};
        if (type != ObjectType::Unit) { (type == ObjectType::Doodad ? key.variation : key.level) = level; key.dataIndex = static_cast<std::uint32_t>(definition->data); }
        return {key, definition, std::move(value)};
    }
};
// 编号，按等级重复的带等级：Cost 第 5 级是 amcs5；装饰物带第几种变化。
std::set<std::string> Names(const std::vector<LevelFieldValue>& fields) {
    std::set<std::string> names;
    for (const auto& field : fields) names.insert(field.key.fieldId + (field.definition->repeat > 0 ? std::to_string(RepeatIndex(field.key)) : ""));
    Require(names.size() == fields.size(), "every field is listed once");
    return names;
}
const Value& At(const std::vector<LevelFieldValue>& fields, std::string_view id, std::uint32_t level = 0) {
    for (const auto& field : fields) if (field.key.fieldId == id && field.key.level.value_or(0) == level) return field.value;
    throw std::runtime_error("field not listed: " + std::string(id));
}
using Set = std::set<std::string>;

void UnitsBuildingsAndHeroes() {
    const Fixture data;
    const auto unit = [&](std::string_view base, bool building, std::string_view id = {}) {
        const std::vector known{data.Known(ObjectType::Unit, "uhpm", std::int32_t{1}), data.Known(ObjectType::Unit, "ucar", std::int32_t{1}),
            data.Known(ObjectType::Unit, "ubdg", std::int32_t{building})};
        return FindUnsetFields(data.schema, id.empty() ? base : id, data.Base(ObjectType::Unit, base), known);
    };
    const auto footman = unit("hfoo", false);
    Require(Names(footman) == Set{"ua1m", "ua1z"}, "a unit lists what the game never wrote, not the types nobody can store");
    Require(At(footman, "ua1m") == Value{std::string{}} && At(footman, "ua1z") == Value{std::int32_t{0}}, "text is empty, numbers are zero");
    Require(Names(unit("hbar", true)) == Set{"ua1m", "ua1z", "umki"}, "buildings make items");
    Require(Names(unit("Hpal", false)) == Set{"ua1m", "ua1z", "ustr"}, "heroes have attributes");
    // 照谁做的不要紧，看它自己：编号大写开头就是英雄，“是一个建筑”填了就是建筑，两样都是时两样都要用得上。
    Require(Names(unit("hfoo", true)) == Set{"ua1m", "ua1z", "umki"}, "a unit the map turned into a building");
    Require(Names(unit("hfoo", false, "H001")) == Set{"ua1m", "ua1z", "ustr"}, "a hero made from a footman");
    Require(Names(unit("Hpal", false, "h001")) == Set{"ua1m", "ua1z"}, "a paladin with a small letter is no hero");
    Require(Names(unit("hbar", true, "H002")) == Set{"ua1m", "ua1z"}, "a building with a hero's id");
}

// 改过种类的对象，写好的字段照样认得、改得了；没改过的按种类筛。
void ChangedKindsKeepTheirFields() {
    const Fixture data;
    const auto matches = [&](std::string_view base, std::string_view id, std::string_view field, std::optional<std::int32_t> building = {}) {
        ObjectRecord own; own.key = {ObjectType::Unit, std::string(id)};
        if (building) own.modifications.push_back({{"ubdg"}, *building});
        const std::array<const ObjectRecord*, 1> records{&own};
        const auto context = FieldContextOf(own.key, data.Base(ObjectType::Unit, base), records);
        return data.schema.MatchNativeField(ObjectType::Unit, {std::string(field)}, context).safeToEdit;
    };
    Require(!matches("hbar", "h001", "ucar") && matches("hbar", "h001", "umki"), "a building has no cargo size");
    Require(matches("hbar", "h001", "ucar", 0) && matches("hbar", "h001", "umki", 0), "a building made a unit keeps both");
    Require(!matches("Hpal", "H001", "umki") && matches("Hpal", "h001", "umki"), "a paladin with a small letter");
    Require(matches("hbar", "H002", "umki") && matches("hfoo", "h003", "umki", 1), "hero buildings, units turned into buildings");
}

void AbilityKindsAndLevels() {
    const Fixture data;
    const auto ability = [&](std::string_view id, std::int32_t levels, bool hero, bool item, std::vector<LevelFieldValue> more = {}) {
        more.push_back(data.Known(ObjectType::Ability, "alev", levels));
        more.push_back(data.Known(ObjectType::Ability, "aher", std::int32_t{hero}));
        more.push_back(data.Known(ObjectType::Ability, "aite", std::int32_t{item}));
        return FindUnsetFields(data.schema, id, data.Base(ObjectType::Ability, id), more);
    };
    // 说明文字只有普通技能和英雄技能有，学习说明只有英雄技能有；既是英雄技能又是物品技能时算物品技能。
    Require(Names(ability("AIsx", 1, false, true)) == Set{"amcs1", "acdn1", "abpx", "abpy"}, "an item ability");
    Require(Names(ability("AIsx", 1, false, false)) == Set{"amcs1", "acdn1", "atp11", "abpx", "abpy"}, "a unit ability");
    Require(Names(ability("AIsx", 1, true, false)) == Set{"amcs1", "acdn1", "atp11", "aret", "abpx", "abpy"}, "a hero ability");
    Require(Names(ability("AIsx", 1, true, true)) == Names(ability("AIsx", 1, false, true)), "item comes before hero");

    // 暴风雪改成六级，前三级的消耗有值：其余各级列出来。第 5 级起是原版第 4 级的，和地图里把第 4 级改成了多少无关。
    const auto blizzard = ability("AHbz", 6, true, false, {data.Known(ObjectType::Ability, "amcs", std::int32_t{75}, 1),
        data.Known(ObjectType::Ability, "amcs", std::int32_t{76}, 2), data.Known(ObjectType::Ability, "amcs", std::int32_t{999}, 4)});
    const auto names = Names(blizzard);
    Require(!names.contains("amcs1") && !names.contains("amcs2") && names.contains("amcs3") && !names.contains("amcs4"), "known levels are not repeated");
    Require(At(blizzard, "amcs", 5) == Value{std::int32_t{78}} && At(blizzard, "amcs", 6) == Value{std::int32_t{78}}, "the game only sees level four");
    Require(At(blizzard, "Hbz1", 6) == Value{std::int32_t{12}} && At(blizzard, "acdn", 6) == Value{0.0F}, "data columns too, zero where there is none");
    Require(At(blizzard, "atp1", 5) == Value{std::string{}}, "a text the game does not have stays empty");
    Require(names.contains("Hbz16") && !names.contains("Ocl11") && !names.contains("Hbz17"), "only its own data, up to the last level");
    const auto& base = data.Base(ObjectType::Ability, "AHbz");
    Require(UnsetValue(base, *data.schema.FindNative(ObjectType::Ability, "amcs"), 3) == Value{std::int32_t{0}}, "levels up to four are their own");
}

void UpgradeEffects() {
    const Fixture data;
    const auto upgrade = [&](const Fixture& from, std::string_view id, std::int32_t levels, std::string effect) {
        const std::vector known{from.Known(ObjectType::Upgrade, "glvl", levels), from.Known(ObjectType::Upgrade, "gef1", std::move(effect)),
            from.Known(ObjectType::Upgrade, "gnam", std::string("铁"), 1)};
        return Names(FindUnsetFields(from.schema, id, from.Base(ObjectType::Upgrade, id), known));
    };
    Require(upgrade(data, "Rhme", 1, "ratd") == Set{"gba1", "gmo1", "greq1"}, "attack dice take a base and a step");
    Require(upgrade(data, "Rhme", 1, "rlev") == Set{"gba1", "gmo1", "gco1", "greq1"}, "ability levels also name the ability");
    Require(upgrade(data, "Rhme", 1, "renw") == Set{"gba1", "greq1"}, "enabling weapons has no step");
    Require(upgrade(data, "Rhde", 2, "_") == Set{"gnam2", "greq1", "greq2"}, "no effect, no numbers; every level has a name");
    Require(upgrade(Fixture(false), "Rhme", 1, "ratd") == Set{"greq1"}, "without the effect table nothing is guessed");
    Require(data.schema.UpgradeEffectUses("rlev", "Code") && !data.schema.UpgradeEffectUses("ratd", "code"), "effect table");
}

void DoodadsAndSources() {
    const Fixture data;
    const auto doodad = [&](std::vector<LevelFieldValue> known) {
        return Names(FindUnsetFields(data.schema, "DObk", data.Base(ObjectType::Doodad, "DObk"), known));
    };
    const auto variations = [&](std::int32_t count) { return data.Known(ObjectType::Doodad, "dvar", count); };
    Require(doodad({variations(1)}) == Set{"dsel", "dvr11"}, "one variation, one tint");
    Require(doodad({variations(3), data.Known(ObjectType::Doodad, "dvr1", std::int32_t{255}, 2)}) == Set{"dsel", "dvr11", "dvr13"}, "a tint for every variation");
    Require(doodad({variations(40)}).size() == 11 && doodad({}) == Set{"dsel", "dvar", "dvr11"}, "never more than ten");
    const auto& cost = *data.schema.FindNative(ObjectType::Ability, "amcs");
    Require(SourceKeyOf(cost, 4) == "cost4" && SourceKeyOf(*data.schema.FindNative(ObjectType::Ability, "Hbz1"), 2) == "dataa2"
        && SourceKeyOf(*data.schema.FindNative(ObjectType::Upgrade, "greq"), 2) == "requires1", "original keys");
    Require(ParseSourceValue(cost, "75") == Value{std::int32_t{75}} && !ParseSourceValue(cost, "7.5") && !ParseSourceValue(cost, "-") && !ParseSourceValue(cost, ""),
        "only whole numbers for a whole number");
    const auto files = ObjectFieldSchema::InputFiles();
    for (const auto* name : {"Units/UnitMetaData.slk", "Units/UpgradeEffectMetaData.slk", "UI/UnitEditorData.txt", "UI/WorldEditStrings.txt"})
        Require(std::find(files.begin(), files.end(), name) != files.end(), "input files");
}
} // namespace

int main() {
    try {
        UnitsBuildingsAndHeroes();
        ChangedKindsKeepTheirFields();
        AbilityKindsAndLevels();
        UpgradeEffects();
        DoodadsAndSources();
        std::cout << "UnsetFields: fields the original data leaves out are listed the way World Editor does\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
