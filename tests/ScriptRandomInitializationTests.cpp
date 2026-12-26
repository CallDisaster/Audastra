#include "War3MapCore/Script/ScriptQueries.h"
#include "War3MapCore/Script/MapInitializationPlan.h"
#include "../src/ScriptBuild/MapRandomInitialization.h"
#include "../src/ScriptBuild/MapSections.h"
#include "War3MapCore/Trigger/TriggerCodec.h"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>

namespace {
using namespace War3Map;
using namespace War3Map::Script;
using namespace War3Map::ObjectData;
void Require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
std::vector<std::byte> Slk(const std::vector<std::vector<std::string>>& rows) {
    std::string text = "ID;PWXL\n";
    for (std::size_t y = 0; y < rows.size(); ++y) for (std::size_t x = 0; x < rows[y].size(); ++x)
        text += "C;X" + std::to_string(x + 1) + ";Y" + std::to_string(y + 1) + ";K\"" + rows[y][x] + "\"\n";
    text += "E\n"; return {reinterpret_cast<const std::byte*>(text.data()), reinterpret_cast<const std::byte*>(text.data() + text.size())};
}
StandardObjectCatalog Catalog() {
    const std::map<std::string, std::vector<std::byte>> files{
        {"units.slk", Slk({{"ID", "isbldg", "teamcolor"}, {"u001", "0", "5"}, {"b001", "1", "-1"}})},
        {"items.slk", Slk({{"ID", "Name"}, {"i001", "Original item"}})},
        {"abilities.slk", Slk({{"ID", "hero", "orderon", "orderoff"}, {"a001", "0", "heal", "unheal"}})},
        {"destructables.slk", Slk({{"ID", "Name"}, {"d001", "Original destructable"}})}};
    CatalogLoadOptions options; options.sources = {{ObjectType::Unit, {"units.slk"}, {}}, {ObjectType::Item, {"items.slk"}, {}},
        {ObjectType::Ability, {"abilities.slk"}, {}}, {ObjectType::Destructable, {"destructables.slk"}, {}}}; options.stringFiles.clear();
    const auto loaded = StandardObjectCatalog::Load([&](const std::string& name) {
        const auto found = files.find(name); return found == files.end() ? Result<std::vector<std::byte>>::Failure("Fixture", "MISSING", "missing") : Result<std::vector<std::byte>>::Success(found->second);
    }, options);
    Require(loaded.Succeeded(), "owned catalog parse"); return *loaded.value;
}
ObjectRecord Child(std::string id, std::string parent, ObjectType type = ObjectType::Unit) {
    ObjectRecord result; result.key = {type, std::move(id)}; result.parentRawcode = std::move(parent); return result;
}
void Override(ObjectRecord& record, std::string field, ObjectData::Value value) {
    ObjectModification modification; modification.key.fieldId = std::move(field); modification.value = std::move(value); record.modifications.push_back(std::move(modification));
}
void FactsArePositiveAndOwnTheirRecords() {
    const auto catalog = Catalog();
    auto parent = Child("U100", "u001"); Override(parent, "ubdg", std::int32_t{1});
    auto child = Child("U101", "U100"); Override(child, "utco", std::int32_t{12});
    ObjectQuerySources source; source.standard = &catalog; source.units = {parent, child};
    const auto queries = BuildObjectQueries(source);
    Require(static_cast<bool>(queries.placement), "positive facts callback installed");
    const auto unit = queries.placement("u001"), building = queries.placement("b001"), item = queries.placement("i001");
    Require(unit && unit->kind == 0 && unit->teamColor == 5, "standard unit facts");
    Require(building && building->kind == 1 && item && item->kind == 2, "known building and item classes");
    const auto inherited = queries.placement("U101"); Require(inherited && inherited->kind == 1 && inherited->teamColor == 12, "full owned parent chain and nearest overrides");
    Require(!queries.placement("Miss"), "missing ID is unknown, not a non-building unit");
    const auto ability = queries.abilityInitialization("a001");
    Require(ability && ability->known && !ability->hero && ability->autocast && ability->orderOn == "heal", "ability initialization has positive source and real order");
    Require(queries.knownDestructable("d001") && !queries.knownDestructable("u001"), "ordinary unit cannot masquerade as destructable");
    source.units = {Child("C100", "C101"), Child("C101", "C100")};
    Require(!BuildObjectQueries(source).placement("C100"), "cycle does not grant classification");
    source.units = {child, child, parent};
    Require(!BuildObjectQueries(source).placement("U101"), "duplicate source identity stays ambiguous");
    source.units = {Child("X100", "Miss")}; source.items = {Child("X100", "i001", ObjectType::Item)};
    Require(!BuildObjectQueries(source).placement("X100"), "invalid unit parent cannot hide a cross-class collision");
    source.items.clear(); source.units = {Child("U102", "u001")}; Override(source.units.front(), "utco", std::string("unknown"));
    Require(!BuildObjectQueries(source).placement("U102"), "unknown color does not silently become zero");
    source.standard = nullptr; Require(!BuildObjectQueries(source).placement("U102"), "no standard source is not positive evidence");
}
// Lua 保存目标：正式用的那套查询就够摆了单位的地图生成初始化。
void PlacedUnitsPlanWithTheRealQueries() {
    const auto catalog = Catalog(); ObjectQuerySources source; source.standard = &catalog;
    source.units = {Child("H100", "u001"), Child("u100", "u001")};
    MapData::MapSettings settings; settings.formatVersion = 25; settings.tileset = 'L'; settings.custom.emplace();
    MapData::UnitPlacements units;
    for (const auto* id : {"H100", "u100", "b001", "i001"}) {
        MapData::UnitPlacement unit; unit.rawcode = id; unit.creationId = static_cast<std::int32_t>(units.units.size());
        unit.scale = {1, 1, 1};
        units.units.push_back(std::move(unit));
    }
    MapScriptInputs inputs; inputs.settings = &settings; inputs.units = &units; inputs.queries = BuildObjectQueries(source);
    const auto plan = BuildMapInitializationPlan(inputs);
    Require(plan.Succeeded() && plan.value->units.size() == 4, plan.diagnostics.empty() ? "plan" : plan.diagnostics.front().message.c_str());
    Require(plan.value->units[0].hero && !plan.value->units[1].hero, "the first letter makes the hero");
    Require(plan.value->units[2].building && plan.value->units[3].item, "building and item");
}
MapData::SettingsRawcode Raw(std::string_view value) {
    MapData::SettingsRawcode result{}; Require(value.size() == 4, "raw fixture size");
    for (std::size_t i = 0; i < 4; ++i) result[i] = std::byte(static_cast<unsigned char>(value[i])); return result;
}
struct TriggerFixture {
    std::filesystem::path parent = std::filesystem::absolute(std::filesystem::temp_directory_path()).lexically_normal();
    std::filesystem::path root = parent / ("audastra-script-random-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Trigger::UiCatalog catalog;
    Trigger::TriggerDocument document;
    TriggerFixture() {
        Require(std::filesystem::create_directory(root), "exclusive owned trigger fixture");
        const auto ui = root / "ui"; std::filesystem::create_directories(ui / "base");
        std::ofstream(ui / "config") << "base\n";
        std::ofstream(ui / "base/define.txt") << "[TriggerTypes]\ninteger=0,1,1,Integer,integer\n[TriggerParams]\n";
        for (const auto* name : {"action.txt", "call.txt", "condition.txt", "event.txt"}) std::ofstream(ui / "base" / name).close();
        auto loaded = Trigger::UiCatalog::Load(ui); Require(loaded.Succeeded(), "owned trigger catalog"); catalog = std::move(*loaded.value);
        auto created = Trigger::WtgWctCodec{}.CreateEmpty(catalog); Require(created.Succeeded(), "original empty editable T"); document = std::move(*created.value);
    }
    ~TriggerFixture() { std::error_code error; if (root.parent_path() == parent && root.filename().string().starts_with("audastra-script-random-")) std::filesystem::remove_all(root, error); }
};
template<class T> bool HasCode(const Result<T>& result, std::string_view code) {
    return std::any_of(result.diagnostics.begin(), result.diagnostics.end(), [&](const auto& d) { return d.code == code; });
}
void RandomPlanKeepsCorrelatedColumnsAndReferences() {
    using namespace War3Map::Script::detail;
    const auto catalog = Catalog(); ObjectQuerySources source; source.standard = &catalog;
    MapData::MapSettings settings; settings.formatVersion = 25; settings.custom.emplace();
    settings.custom->randomUnits.push_back({7, "Original correlated group", {0, 1, 2}, {{30, {Raw("u001"), Raw("b001"), Raw("i001")}}, {0, {{}, {}, {}}}}});
    settings.custom->randomItems.push_back({11, "Original drop", {{{40, Raw("i001")}}}});
    MapData::UnitPlacements units;
    for (std::int32_t column = 0; column < 3; ++column) {
        MapData::UnitPlacement unit; unit.rawcode = column == 2 ? "iDNR" : column == 1 ? "bDNR" : "uDNR"; unit.creationId = column;
        unit.random = MapData::RandomGlobalTable{7, column}; units.units.push_back(std::move(unit));
    }
    units.units.front().droppedItemTable = 11;
    units.units.front().heroLevel = 5; units.units.front().heroStrength = 10;
    MapScriptInputs inputs; inputs.settings = &settings; inputs.units = &units; inputs.queries = BuildObjectQueries(source);
    auto captured = CaptureMapRandomInitialization(inputs); Require(captured.Succeeded(), "well sourced random plan captured");
    Require(captured.value->hasRandomInitialization && captured.value->placements.size() == 3, "random initialization is explicitly captured");
    Require(captured.value->placements.at(0).typeExpression == "gg_rg_007[0]" && captured.value->placements.at(0).typeColors.at("u001") == 5, "native group name and sourced type color retained");
    ScriptText out; std::vector<Diagnostic> diagnostics; MapContext context{inputs, out, diagnostics, {}, {}, *captured.value};
    WriteRandomGroupGlobals(context); WriteRandomGroups(context); WriteItemTables(context); WriteItems(context); WriteUnits(context); const auto text = out.Text();
    Require(text.find("integer array gg_rg_007") != text.npos && text.find("RandomDistAddItem( 0, 30 )") != text.npos, "group declaration and literal proportional weight emitted");
    Require(text.find("set gg_rg_007[0] = 'u001'") != text.npos && text.find("set gg_rg_007[1] = 'b001'") != text.npos
        && text.find("set gg_rg_007[2] = 'i001'") != text.npos, "all correlated positions come from the chosen row");
    Require(text.find("RandomDistAddItem( -1, 70 )") == text.npos && text.find("set gg_rg_007[0] = -1") != text.npos, "unit weights not normalized to100 and empty slots initialized");
    Require(text.find("CreateUnit( p, unitID,") != text.npos && text.find("CreateUnit( p, 'uDNR'") == text.npos && text.find("CreateItem( itemID,") != text.npos, "placeholders create selected concrete IDs");
    Require(text.find("if (unitID != -1 and unitID != 0) then") != text.npos && text.find("IsUnitType( u, UNIT_TYPE_HERO )") != text.npos, "none creates no object and hero attributes are runtime guarded");
    Require(text.find("RandomDistAddItem( -1, 60 )") != text.npos && text.find("function ItemTable000011_DropItems") != text.npos, "global item group retains no-drop remainder");
    auto manyZeroSettings = settings;
    auto& zeroChoices = manyZeroSettings.custom->randomItems.front().sets.front();
    zeroChoices.assign(12000, MapData::MapRandomItem{0, Raw("i001")}); zeroChoices.front().chance = 40;
    auto manyZeroInputs = inputs; manyZeroInputs.settings = &manyZeroSettings;
    auto zeroPlan = CaptureMapRandomInitialization(manyZeroInputs); Require(zeroPlan.Succeeded(), "zero-weight entries remain valid native data within total budget");
    ScriptText zeroOutput; std::vector<Diagnostic> zeroDiagnostics; MapContext zeroContext{manyZeroInputs, zeroOutput, zeroDiagnostics, {}, {}, *zeroPlan.value};
    WriteItemTables(zeroContext);
    Require(zeroOutput.Text().find("'i001', 0") == zeroOutput.Text().npos && zeroOutput.Text().find("'i001', 40") != zeroOutput.Text().npos,
        "zero choices do not overflow classic BJ distribution array and positive weights remain literal");
    // 原版编辑器在固定记录上也写mode0 level=0/class=0：不是随机放置，照常按固定类型创建；随机占位带它仍不支持。
    auto fixedZero = units; MapData::UnitPlacement plain; plain.rawcode = "u001"; plain.creationId = 9; plain.random = MapData::RandomAnyUnit{};
    fixedZero.units.push_back(plain); auto fixedInputs = inputs; fixedInputs.units = &fixedZero;
    auto fixedPlan = CaptureMapRandomInitialization(fixedInputs);
    Require(fixedPlan.Succeeded() && fixedPlan.value->placements.size() == 3 && !fixedPlan.value->placements.contains(3),
        "level-0 mode0 on a real object stays a fixed record");
    fixedZero.units.back().random = MapData::RandomAnyUnit{7, 3};
    Require(CaptureMapRandomInitialization(fixedInputs).Succeeded(), "leftover level and class on a real object are ignored like the original editor");
    fixedZero.units.back().rawcode = "uDNR"; fixedZero.units.back().random = MapData::RandomAnyUnit{};
    auto levelZero = CaptureMapRandomInitialization(fixedInputs);
    Require(levelZero.Succeeded() && levelZero.value->placements.at(3).typeExpression == "ChooseRandomCreep( 0 )", "random marker with mode0 draws by level");
    fixedZero.units.back().random = MapData::RandomUnset{};
    Require(HasCode(CaptureMapRandomInitialization(fixedInputs), "MAP_RANDOM_PLACEMENT_UNSUPPORTED"), "random marker without any configuration is refused");
    auto badUnits = units; std::get<MapData::RandomGlobalTable>(badUnits.units.front().random).column = 3; inputs.units = &badUnits;
    Require(HasCode(CaptureMapRandomInitialization(inputs), "MAP_RANDOM_PLACEMENT_REFERENCE_INVALID"), "dangling column refused");
    badUnits = units; badUnits.units.front().rawcode = "bDNR";
    Require(HasCode(CaptureMapRandomInitialization(inputs), "MAP_RANDOM_PLACEMENT_CLASS_MISMATCH"), "marker and column classes must agree");
    // 指定的物品表不存在：原版不写掉落，这里也不写，并提醒一次。
    badUnits = units; badUnits.units.front().droppedItemTable = 12;
    const auto unknownTable = CaptureMapRandomInitialization(inputs);
    Require(unknownTable.Succeeded() && unknownTable.diagnostics.size() == 1 && unknownTable.diagnostics.front().code == "MAP_RANDOM_DROP_TABLE_MISSING"
        && unknownTable.diagnostics.front().severity == DiagnosticSeverity::Warning && !unknownTable.value->itemTables.contains(12), "an unknown item table drops nothing");
    badUnits = units; badUnits.units[2].itemSets.emplace_back();
    Require(HasCode(CaptureMapRandomInitialization(inputs), "MAP_RANDOM_ITEM_UNIT_FIELDS"), "random item cannot silently discard inline unit drop fields");
    inputs.units = &units; settings.custom->randomUnits.front().rows.front().chance = 0;
    Require(HasCode(CaptureMapRandomInitialization(inputs), "MAP_RANDOM_WEIGHT_EMPTY"), "zero random weight refused");
    settings.custom->randomUnits.front().rows.front().chance = 30;
    settings.custom->randomItems.front().sets.front().push_back({70, Raw("i001")});
    Require(HasCode(CaptureMapRandomInitialization(inputs), "MAP_RANDOM_ITEM_CHANCE_SUM"), "item probability over100 refused");
    settings.custom->randomItems.front().sets.front().pop_back(); inputs.queries.placement = {};
    Require(HasCode(CaptureMapRandomInitialization(inputs), "MAP_RANDOM_OBJECT_SOURCE_REQUIRED"), "default false class callbacks never substitute source proof");
    Require(RandomChoiceExpression(std::string(4, '\0'), 0) == "-1", "none is typed no-create sentinel");
    Require(RandomChoiceExpression("YYU3", 0) == "ChooseRandomCreep( 3 )" && RandomChoiceExpression("YiI/", 2) == "ChooseRandomItemEx( ITEM_TYPE_PERMANENT, -1 )", "known legacy pseudo choices preserve engine semantics");
    Require(RandomChoiceExpression("YYB3", 1) == "ChooseRandomNPBuilding(  )" && !RandomChoiceExpression("YYB3", 0) && !RandomChoiceExpression("YiB3", 1),
        "random building choice has no level and must sit in a building column");
    Require(Rawcode("a'b!") == "1629970977" && LegacyItemChoiceExpression("a'b!") == "1629970977", "nonliteral raw4 has one numeric encoding for choices and drops");
    inputs.queries = BuildObjectQueries(source);
    settings.tileset = 'L'; TriggerFixture triggers; inputs.catalog = &triggers.catalog; inputs.triggers = &triggers.document;
    const auto generated = GenerateMapScript(inputs);
    Require(generated.Succeeded(), "actual JASS random path generates after source checks");
    Require(generated.text.find("call InitRandomGroups(") < generated.text.find("call CreateAllUnits("), "actual main initializes group before creating placements");
    Require(generated.text.find("CreateUnit( p, 'uDNR'") == generated.text.npos, "actual generator never creates placeholder rawcode");
    MapData::DoodadPlacements destructables; MapData::DoodadPlacement tree;
    tree.rawcode = "d001"; tree.scale = {1, 1, 1}; tree.droppedItemTable = 11; destructables.doodads.push_back(tree);
    inputs.doodads = &destructables;
    auto withTree = GenerateMapScript(inputs);
    Require(withTree.Succeeded() && withTree.text.find("TriggerAddAction( t, function ItemTable000011_DropItems )") != withTree.text.npos,
        "script-created destructable uses the actual global drop callback");
    destructables.doodads.front().flags = 2;
    const auto autoLoaded = GenerateMapScript(inputs);
    Require(!autoLoaded.Succeeded() && std::any_of(autoLoaded.diagnostics.begin(), autoLoaded.diagnostics.end(), [](const auto& d) { return d.code == "DOODAD_DROP_UNSUPPORTED"; }),
        "archive-auto-loaded doodad does not silently gain a scripted drop hook");
    destructables.doodads.front().flags = 0; destructables.doodads.front().rawcode = "u001";
    Require(HasCode(CaptureMapRandomInitialization(inputs), "MAP_RANDOM_DESTRUCTABLE_SOURCE_REQUIRED"), "global drop cannot classify ordinary units as destructables");
}
// 放置记录自带候选列表（原版自带地图的中立泉水即此模式），地图没有任何全局随机表。
void CustomListPlacementMatchesOriginalEditor() {
    using namespace War3Map::Script::detail;
    const auto catalog = Catalog(); ObjectQuerySources source; source.standard = &catalog;
    MapData::MapSettings settings; settings.formatVersion = 25; settings.tileset = 'L';
    MapData::UnitPlacements units;
    MapData::UnitPlacement fountain; fountain.rawcode = "bDNR"; fountain.creationId = 22; fountain.owner = 15;
    fountain.position = {256, -192, 0}; fountain.rotation = 4.712389f; fountain.scale = {1, 1, 1};
    fountain.random = MapData::RandomCustomTable{{{"b001", 50}, {std::string(4, '\0'), 50}}};
    units.units.push_back(fountain);
    MapData::UnitPlacement creep = fountain; creep.rawcode = "uDNR"; creep.creationId = 23; creep.position = {512, 64, 0};
    creep.random = MapData::RandomCustomTable{{{"u001", 30}}}; units.units.push_back(creep);
    MapScriptInputs inputs; inputs.settings = &settings; inputs.units = &units; inputs.queries = BuildObjectQueries(source);
    auto captured = CaptureMapRandomInitialization(inputs);
    Require(captured.Succeeded() && captured.value->placements.size() == 2 && captured.value->unitTables.empty(), "custom list needs no global random table");
    Require(captured.value->placements.at(0).typeExpression == "RandomDistChoose(  )" && captured.value->placements.at(1).typeColors.at("u001") == 5,
        "custom list chooses at creation time and keeps sourced type colors");
    ScriptText out; std::vector<Diagnostic> diagnostics; MapContext context{inputs, out, diagnostics, {}, {}, *captured.value};
    WriteUnits(context); const auto text = out.Text();
    const auto reset = text.find("call RandomDistReset(  )"), first = text.find("call RandomDistAddItem( 'b001', 50 )"),
        none = text.find("call RandomDistAddItem( -1, 50 )"), choose = text.find("set unitID = RandomDistChoose(  )"),
        create = text.find("CreateUnit( p, unitID, 256.0, -192.0, 270.000 )");
    Require(reset < first && first < none && none < choose && choose < create && create != text.npos, "original editor order: reset, weighted choices, choose, create");
    Require(text.find("call RandomDistAddItem( 'u001', 30 )") != text.npos && text.find("if (unitID == 'u001') then") != text.npos, "unit list keeps its own choices and type color");
    Require(text.find("'bDNR'") == text.npos && text.find("'uDNR'") == text.npos, "placeholder rawcode never created");
    auto bad = units; std::get<MapData::RandomCustomTable>(bad.units[0].random).choices.front().rawcode = "u001"; inputs.units = &bad;
    Require(HasCode(CaptureMapRandomInitialization(inputs), "MAP_RANDOM_OBJECT_CLASS_UNVERIFIED"), "building list cannot hold a plain unit");
    bad = units; std::get<MapData::RandomCustomTable>(bad.units[0].random).choices.front().chance = 101;
    Require(HasCode(CaptureMapRandomInitialization(inputs), "MAP_RANDOM_ROW_INVALID"), "chance above 100 refused");
    bad = units; for (auto& choice : std::get<MapData::RandomCustomTable>(bad.units[0].random).choices) choice.chance = 0;
    Require(HasCode(CaptureMapRandomInitialization(inputs), "MAP_RANDOM_WEIGHT_EMPTY"), "all-zero weights refused");
    bad = units; bad.units[0].rawcode = "b001";
    auto concrete = CaptureMapRandomInitialization(inputs);
    Require(concrete.Succeeded() && !concrete.value->placements.contains(0), "leftover list on a concrete type is a fixed record like the original editor");
    bad = units; std::get<MapData::RandomCustomTable>(bad.units[0].random).choices.clear();
    auto empty = CaptureMapRandomInitialization(inputs);
    Require(empty.Succeeded() && empty.value->placements.at(0).setup.size() == 1, "empty list is valid and creates nothing at run time");
    inputs.units = &units; TriggerFixture triggers; inputs.catalog = &triggers.catalog; inputs.triggers = &triggers.document;
    const auto generated = GenerateMapScript(inputs);
    Require(generated.Succeeded() && generated.text.find("set unitID = RandomDistChoose(  )") != generated.text.npos
        && generated.text.find("function InitRandomGroups") == generated.text.npos, "actual JASS path generates custom lists without random groups");
}
// 按等级随机放置：地图没有任何全局随机表，脚本里直接写抽取函数。
void AnyLevelPlacementMatchesOriginalEditor() {
    using namespace War3Map::Script::detail;
    const auto catalog = Catalog(); ObjectQuerySources source; source.standard = &catalog;
    MapData::MapSettings settings; settings.formatVersion = 25; settings.tileset = 'L'; settings.flags = 0x8000;
    MapData::UnitPlacements units;
    const auto add = [&](const char* marker, std::int32_t level, std::uint8_t itemClass, float x) {
        MapData::UnitPlacement unit; unit.rawcode = marker; unit.creationId = static_cast<std::int32_t>(units.units.size()); unit.owner = 12;
        unit.position = {x, 64, 0}; unit.rotation = 4.712389f; unit.scale = {1, 1, 1}; unit.random = MapData::RandomAnyUnit{level, itemClass};
        units.units.push_back(std::move(unit));
    };
    add("uDNR", 5, 0, 0); add("uDNR", -1, 0, 128); add("bDNR", 3, 0, 256); add("iDNR", 2, 0, 384);
    add("iDNR", -1, 1, 512); add("iDNR", 4, 7, 640); add("iDNR", 4, 8, 768); add("iDNR", 4, 9, 896); add("iDNR", 4, 200, 1024);
    MapScriptInputs inputs; inputs.settings = &settings; inputs.units = &units; inputs.queries = BuildObjectQueries(source);
    auto captured = CaptureMapRandomInitialization(inputs);
    Require(captured.Succeeded() && captured.value->hasRandomInitialization, "placements by level need no table");
    const char* expected[] = {"ChooseRandomCreep( 5 )", "ChooseRandomCreep( -1 )", "ChooseRandomNPBuilding(  )", "ChooseRandomItemEx( ITEM_TYPE_ANY, 2 )",
        "ChooseRandomItemEx( ITEM_TYPE_PERMANENT, -1 )", "ChooseRandomItemEx( ITEM_TYPE_MISCELLANEOUS, 4 )", "ChooseRandomItemEx( ITEM_TYPE_UNKNOWN, 4 )",
        "ChooseRandomItemEx( ITEM_TYPE_ANY, 4 )", "ChooseRandomItemEx( ITEM_TYPE_ANY, 4 )"};
    for (std::size_t i = 0; i < std::size(expected); ++i) Require(captured.value->placements.at(i).typeExpression == expected[i], expected[i]);
    TriggerFixture triggers; inputs.catalog = &triggers.catalog; inputs.triggers = &triggers.document;
    const auto generated = GenerateMapScript(inputs);
    Require(generated.Succeeded() && generated.text.find("set unitID = ChooseRandomCreep( 5 )") != generated.text.npos
        && generated.text.find("set unitID = ChooseRandomNPBuilding(  )") != generated.text.npos
        && generated.text.find("set itemID = ChooseRandomItemEx( ITEM_TYPE_PERMANENT, -1 )") != generated.text.npos
        && generated.text.find("DNR'") == generated.text.npos, "actual JASS path draws the type first and never creates a placeholder");
    settings.flags = 0;
    captured = CaptureMapRandomInitialization(inputs);
    Require(captured.Succeeded() && captured.value->placements.at(4).typeExpression == "ChooseRandomItem( -1 )", "maps without item classes draw items by level only");
    std::get<MapData::RandomAnyUnit>(units.units.front().random).level = -2;
    Require(HasCode(CaptureMapRandomInitialization(inputs), "MAP_RANDOM_PLACEMENT_LEVEL_INVALID"), "level below -1 is refused");
}
}
int main() {
    try { FactsArePositiveAndOwnTheirRecords(); PlacedUnitsPlanWithTheRealQueries(); RandomPlanKeepsCorrelatedColumnsAndReferences(); CustomListPlacementMatchesOriginalEditor(); AnyLevelPlacementMatchesOriginalEditor(); std::cout << "Random initialization source facts passed\n"; return 0; }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
