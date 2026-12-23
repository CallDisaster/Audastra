#include "War3MapCore/Script/MapInitializationPlan.h"
#include "War3MapCore/MapData/GeneratedObjectSymbol.h"
#include "War3MapCore/MapData/MapTerrain.h"
#include "War3MapCore/Plugins/WarVKPackageCommands.h"
#include "War3MapCore/Services/WarVKLiveLink.h"
#include "War3MapCore/Trigger/TriggerDocument.h"
#include "support/WarVKLuaSource.h"

#include <algorithm>
#include <array>
#include <bit>
#include <iostream>
#include <limits>
#include <map>
#include <stdexcept>

namespace {

using namespace War3Map;
using namespace War3Map::Script;

void Require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

// WarVK 命令文字由包里的 Lua 生成（Plugins::WarVKPackageCommandSet，存图、联动、预览同一份）；这里按它核对文字。
Result<std::vector<std::string>> InitCommands(const MapData::WarVKMapSettings& settings) {
    auto state = Plugins::WarVKPackageCommandSet(settings);
    if (!state.Succeeded() || !state.value) return {std::nullopt, state.diagnostics};
    return Result<std::vector<std::string>>::Success(std::move(state.value->settings));
}

Services::WarVKLiveLinkMapState CommandState(const MapData::WarVKMapSettings& settings) {
    auto state = Plugins::WarVKPackageCommandSet(settings);
    Require(state.Succeeded() && state.value, "command set from the package Lua");
    return std::move(*state.value);
}

Services::WarVKLiveLinkLight LightCommands(const MapData::WarVKPointLight& light) {
    MapData::WarVKMapSettings settings;
    settings.pointLights = {light};
    auto state = CommandState(settings);
    Require(state.pointLights.size() == 1, "one light, one command set");
    return std::move(state.pointLights.front());
}

// 存图初始化为点光发出的命令（设置命令之后的部分），灯的 id 从 firstId 起。
std::vector<std::string> PointLightInitCommands(const MapData::WarVKMapSettings& settings, std::uint64_t firstId) {
    const auto state = CommandState(settings);
    auto sequence = Services::WarVKInitCommandSequence(state, firstId);
    sequence.erase(sequence.begin(), sequence.begin() + static_cast<std::ptrdiff_t>(state.settings.size()));
    return sequence;
}

// map_warvk_get 结果里的云海查询串（cloudSea.query）。
std::string CloudSeaQuery(const MapData::WarVKCloudSea& sea, const MapData::TerrainGround& ground) {
    MapData::WarVKMapSettings settings;
    settings.cloudSea = sea;
    const auto json = Plugins::WarVKPackageCommandSetJson(settings, ground);
    Require(json.Succeeded() && json.value, "command set json with a cloud sea");
    const std::string key = "\"query\":\"";
    const auto start = json.value->find(key);
    Require(start != std::string::npos, "cloud sea query in the json: " + *json.value);
    const auto end = json.value->find('"', start + key.size());
    return json.value->substr(start + key.size(), end - start - key.size());
}

bool HasCode(const Result<MapInitializationPlan>& result, std::string_view code) {
    return std::any_of(result.diagnostics.begin(), result.diagnostics.end(),
        [code](const auto& diagnostic) { return diagnostic.code == code; });
}

void Rejected(const Result<MapInitializationPlan>& result, std::string_view code) {
    Require(!result.Succeeded() && !result.value && HasCode(result, code),
        "expected no partial plan and diagnostic " + std::string(code));
}

MapData::UnitPlacement Unit(std::string rawcode, std::int32_t owner, std::int32_t id) {
    MapData::UnitPlacement record;
    record.rawcode = std::move(rawcode); record.owner = owner; record.creationId = id;
    record.position = {64.0f, -128.0f, 32.0f}; record.rotation = -0.5f;
    record.scale = {1.0f, 1.0f, 1.0f}; record.targetAcquisition = -1.0f;
    record.heroLevel = 1;
    return record;
}

MapData::DoodadPlacement Doodad(std::string rawcode, std::uint8_t flags, std::int32_t id) {
    MapData::DoodadPlacement record;
    record.rawcode = std::move(rawcode); record.flags = flags; record.creationId = id;
    record.scale = {1.0f, 1.0f, 1.0f}; record.position = {32.0f, 64.0f, 5.0f};
    return record;
}

MapData::RegionRecord Region(std::string name, std::int32_t id) {
    MapData::RegionRecord record{};
    record.name = std::move(name); record.creationNumber = id;
    record.left = -128.0f; record.bottom = -256.0f; record.right = 256.0f; record.top = 128.0f;
    return record;
}

MapData::CameraRecord Camera(std::string name) {
    MapData::CameraRecord record{};
    record.name = std::move(name); record.nearClippingPlane = 16.0f;
    record.targetDistance = 1600.0f; record.farClippingPlane = 8000.0f; record.fieldOfView = 70.0f;
    return record;
}

MapData::SoundRecord Sound(std::string name, std::string path, bool music = false) {
    MapData::SoundRecord record{};
    const auto defaultReal = std::bit_cast<float>(MapData::kSoundDefaultRealBits);
    record.name = std::move(name); record.filePath = std::move(path); record.flags = music ? 8u : 3u;
    record.volume = record.priority = record.channel = record.coneOutsideVolume = MapData::kSoundDefaultInteger;
    record.pitch = record.pitchVariance = record.minDistance = record.maxDistance = record.distanceCutoff
        = record.coneAngleInside = record.coneAngleOutside = defaultReal;
    record.coneOrientation = {defaultReal, defaultReal, defaultReal};
    return record;
}

struct Fixture {
    MapData::MapSettings settings;
    MapData::UnitPlacements units;
    MapData::DoodadPlacements doodads;
    MapData::RegionsDocument regions;
    MapData::CamerasDocument cameras;
    MapData::SoundsDocument sounds;
    MapData::StringTableDocument strings;
    MapScriptInputs inputs;
    std::map<std::string, int> calls;

    Fixture() {
        settings.formatVersion = 25; settings.tileset = 'L'; settings.custom.emplace();
        settings.mapName = "Owned map"; settings.description = "Original description";
        settings.cameraBounds = {-1000.0f, -500.0f, 1000.0f, 500.0f, -1000.0f, 500.0f, 1000.0f, -500.0f};
        inputs.settings = &settings; inputs.units = &units; inputs.doodads = &doodads;
        inputs.regions = &regions; inputs.cameras = &cameras; inputs.sounds = &sounds;
        inputs.queries.isItem = [this](std::string_view id) {
            ++calls["item:" + std::string(id)]; return id == "ratf" || id == "amdt";
        };
        inputs.queries.isBuilding = [this](std::string_view id) {
            ++calls["building:" + std::string(id)]; return id == "hbar" || id == "hbld" || id == "nbld";
        };
        inputs.queries.isHero = [this](std::string_view id) {
            ++calls["hero:" + std::string(id)]; return id == "Hpal";
        };
        inputs.queries.unitTeamColor = [this](std::string_view id) {
            ++calls["color:" + std::string(id)]; return id == "hbar" ? 3 : -1;
        };
        inputs.queries.ability = [this](std::string_view id) {
            ++calls["ability:" + std::string(id)];
            ObjectQueries::AbilityInfo fact;
            fact.hero = false; fact.autocast = true; fact.orderOn = "innerfire"; fact.orderOff = "innerfireoff";
            return fact;
        };
        inputs.queries.soundLabel = [this](std::string_view path) -> std::optional<std::string> {
            ++calls["label:" + std::string(path)]; return "FrozenLabel";
        };
        inputs.queries.soundDuration = [this](std::string_view path) -> std::optional<int> {
            ++calls["duration:" + std::string(path)]; return 1234;
        };
    }
};

void OwnedFactsAndDeterministicOrder() {
    Fixture fixture;
    fixture.units.units = {Unit("hfoo", 1, 30), Unit("hbar", 1, 12), Unit("nbld", 12, 9),
        Unit("nbld", 15, 10), Unit("hbld", 0, 99), Unit("nfoo", 12, 44), Unit("nfoo", 15, 2),
        Unit("hfoo", 1, 4), Unit("hfoo", 0, 3), Unit("ratf", 15, 3), Unit("amdt", 15, 17),
        Unit("ratf", 15, 28), Unit("sloc", 0, 1)};
    fixture.units.units[0].abilities.push_back({"A001", true, 2});
    fixture.units.units[7].abilities.push_back({"A001", false, 0});
    fixture.units.units[0].flags = 2;
    fixture.units.units[0].unknownOwnerBytes = {0x12, 0x34};
    fixture.units.units[0].waygateRegionId = 91;
    fixture.regions.entries.push_back(Region("Destination", 91));
    fixture.cameras.entries.push_back(Camera("Overview"));
    fixture.sounds.entries = {Sound("Bell", "Sound\\Bell.wav"), Sound("Bell2", "Sound\\Bell.wav"),
        Sound("gg_snd_Theme", "Music\\Theme.mp3", true)};
    fixture.doodads.doodads = {Doodad("LTlt", 0, 70), Doodad("B00A", 2, 81), Doodad("DTsh", 4, 80)};
    fixture.doodads.specialDoodads.push_back({"ZPsh", 1, {4, 8}});
    fixture.settings.custom->upgrades.push_back({1, {std::byte{'R'}, std::byte{'h'}, std::byte{'m'}, std::byte{'e'}}, 1, 2});
    fixture.settings.custom->techRestrictions.push_back({1, {std::byte{'h'}, std::byte{'f'}, std::byte{'o'}, std::byte{'o'}}});
    fixture.settings.mapName = "TRIGSTR_7";
    fixture.strings.entries.push_back({7, "Captured title", 0});
    fixture.inputs.strings = &fixture.strings;

    auto built = BuildMapInitializationPlan(fixture.inputs);
    Require(built.Succeeded() && built.value.has_value(), "capture actual records without trigger/catalog dependencies");
    auto& plan = *built.value;
    Require(plan.unitCreationOrder == std::vector<std::size_t>({2, 3, 4, 1, 5, 6, 8, 7, 0}),
        "neutral buildings, player buildings, neutral units and player units preserve owner/creation ordering");
    Require(plan.itemCreationOrder == std::vector<std::size_t>({10, 11, 9}), "items retain reverse source order within rawcode");
    Require(plan.doodadCreationOrder == std::vector<std::size_t>({2, 0}), "scripted doodads have stable rawcode ordering");
    Require(plan.units.size() == 13 && plan.units[12].startLocation && plan.units[12].symbol.empty(), "start location retained as archive fact");
    Require(plan.doodads.size() == 3 && !plan.doodads[1].scripted && plan.doodads[1].symbol.empty()
        && plan.specialDoodads.size() == 1 && plan.specialDoodads[0].position[1] == 8, "archive driven doodads are not lost or emitted twice");
    Require(plan.units[0].symbol == "gg_unit_hfoo_0030" && plan.units[9].symbol == "gg_item_ratf_0003"
        && plan.doodads[0].symbol == "gg_dest_LTlt_0070", "source generated symbol naming");
    Require(plan.symbols.size() == 19, "complete source bound inventory, including music string but excluding archive only objects");
    const auto music = std::find_if(plan.symbols.begin(), plan.symbols.end(), [](const auto& symbol) { return symbol.name == "gg_snd_Theme"; });
    Require(music != plan.symbols.end() && music->type == "string" && music->member == "war3map.w3s"
        && music->sourceIndex == 2, "music is an owned string, not a sound handle");
    Require(plan.units[0].waygateRegionSymbol == plan.regions[0].symbol && plan.units[1].typeTeamColor == 3,
        "waygate and effective type color bind to captured facts");
    Require(plan.units[0].abilities[0].effective.orderOn == "innerfire"
        && plan.units[7].abilities[0].effective.orderOff == "innerfireoff", "abilities freeze resolved metadata");
    Require(plan.mainOrder == std::vector<MapInitStage>({MapInitStage::Sounds, MapInitStage::Regions, MapInitStage::Cameras,
        MapInitStage::Upgrades, MapInitStage::TechTree, MapInitStage::Destructables, MapInitStage::Items, MapInitStage::Units,
        MapInitStage::Blizzard, MapInitStage::Globals, MapInitStage::CustomTriggers, MapInitStage::InitializationTriggers}),
        "main honors actual initialization stage order");
    Require(fixture.calls["item:hfoo"] == 1 && fixture.calls["building:hfoo"] == 1 && fixture.calls["hero:hfoo"] == 1
        && fixture.calls["color:hfoo"] == 1 && fixture.calls["ability:A001"] == 1, "query each effective key once");
    Require(fixture.calls["label:Sound\\Bell.wav"] == 1 && fixture.calls["duration:Sound\\Bell.wav"] == 1,
        "same path sound facts captured once");
    Require(!fixture.calls.contains("item:sloc") && !fixture.calls.contains("building:ratf")
        && !fixture.calls.contains("duration:Music\\Theme.mp3"), "no fabricated unit facts for start markers/items/music");
    fixture.units.units[0].rawcode = "xxxx"; fixture.units.units[0].abilities.clear();
    fixture.settings.mapName = "Changed"; fixture.regions.entries[0].name = "Changed";
    fixture.strings.entries[0].value = "Changed title"; fixture.sounds.entries[0].filePath = "Changed.wav";
    fixture.inputs.queries = {};
    Require(plan.units[0].placement.rawcode == "hfoo" && plan.units[0].placement.flags == 2
        && plan.units[0].placement.unknownOwnerBytes == std::array<std::uint8_t, 2>{0x12, 0x34}, "owned placement retains archive fields");
    Require(plan.units[0].abilities.size() == 1 && plan.settings.mapName == "TRIGSTR_7"
        && plan.strings->entries[0].value == "Captured title" && plan.regions[0].region.name == "Destination"
        && plan.sounds[0].sound.filePath == "Sound\\Bell.wav" && plan.sounds[0].label == "FrozenLabel"
        && plan.sounds[0].duration == 1234, "input mutation and callback lifetime cannot alter a captured plan");
}

void EmptyAndPlayerProfiles() {
    Fixture fixture;
    fixture.inputs.queries = {};
    auto empty = BuildMapInitializationPlan(fixture.inputs);
    Require(empty.Succeeded() && empty.value->symbols.empty(), "empty map needs no object query");
    Require(empty.value->mainOrder == std::vector<MapInitStage>({MapInitStage::Sounds, MapInitStage::Regions,
        MapInitStage::Units, MapInitStage::Blizzard, MapInitStage::Globals, MapInitStage::CustomTriggers,
        MapInitStage::InitializationTriggers}), "only unused optional stages are absent");
    fixture.settings.formatVersion = 31; fixture.settings.scriptLanguage = 1;
    fixture.settings.graphicsModes = 3; fixture.settings.gameDataVersion = 1; fixture.settings.gameVersion = {1, 32, 0, 0};
    Require(BuildMapInitializationPlan(fixture.inputs).Succeeded(), "legal empty v31 metadata must not be blanket rejected");
    fixture.units.units.push_back(Unit("sloc", 0, 1));
    Rejected(BuildMapInitializationPlan(fixture.inputs), "MAP_INIT_PLAYER_LAYOUT_REQUIRED");
    MapInitializationOptions extended{MapInitializationPlayerLayout::Extended24};
    auto chosen = BuildMapInitializationPlan(fixture.inputs, extended);
    Require(chosen.Succeeded() && chosen.value->playerSlotCount == 24 && chosen.value->neutralAggressive == 24
        && chosen.value->neutralPassive == 27 && chosen.value->settings.graphicsModes == 3,
        "explicit source profile owns neutral numbering and preserves modern metadata");
    MapData::MapPlayerSettings player;
    player.number = 23; player.controller = 1; player.race = 0;
    fixture.settings.players.push_back(player);
    Require(BuildMapInitializationPlan(fixture.inputs, extended).Succeeded(), "explicit 24 player profile accepts slot 23");
    Rejected(BuildMapInitializationPlan(fixture.inputs, {MapInitializationPlayerLayout::Classic12}), "MAP_INIT_PLAYER_ID_INVALID");
    fixture.settings.players[0].enemyHighPriorityMask = 1;
    Rejected(BuildMapInitializationPlan(fixture.inputs, extended), "MAP_INIT_ENEMY_PRIORITY_UNSUPPORTED");
    fixture.settings.players[0].enemyHighPriorityMask = 0;
    fixture.settings.forceMaxCameraZoom = 0;
    Rejected(BuildMapInitializationPlan(fixture.inputs, extended), "MAP_INIT_SETTINGS_EXTENSION_UNSUPPORTED");
}

void FixedModeZeroPreservesOwnedPlacementsAndSymbols() {
    Fixture fixture;
    fixture.units.units = {Unit("I_u_", 0, 10000), Unit("h_i_", 15, std::numeric_limits<std::int32_t>::max()),
        Unit("sloc", 0, 5), Unit("hfoo", 0, 8)};
    for (auto& value : fixture.units.units) value.random = MapData::RandomAnyUnit{1, 0};
    fixture.units.units.back().random = MapData::RandomUnset{};
    // 原版编辑器在固定记录上也写level=0/class=0（自带地图里物品、单位和起始位置都有）。
    fixture.units.units[1].random = MapData::RandomAnyUnit{};
    fixture.units.units[2].random = MapData::RandomAnyUnit{};
    fixture.inputs.queries.isItem = [](std::string_view id) { return id == "h_i_"; };
    fixture.doodads.doodads.push_back(Doodad("B_d_", 0, 123456));
    const auto source = fixture.units.Serialize();
    Require(source.Succeeded(), "fixed mode0 records serialize without a normalization shim");
    auto read = MapData::ParseUnitPlacements(*source.value);
    Require(read.Succeeded(), "fixed mode0 records read through the real placement codec");
    fixture.units = std::move(*read.value);
    const auto built = BuildMapInitializationPlan(fixture.inputs);
    Require(built.Succeeded(), "known fixed mode0 unit/item/start-location records enter the owned plan");
    const auto& plan = *built.value;
    Require(plan.units.size() == 4 && plan.unitCreationOrder == std::vector<std::size_t>({3, 0})
        && plan.itemCreationOrder == std::vector<std::size_t>({1}) && plan.units[2].startLocation
        && plan.units[2].symbol.empty(), "sloc stays an archive start marker instead of becoming a created unit");
    Require(!plan.units[0].item && plan.units[1].item, "unit/item facts do not follow rawcode capitalization");
    const auto unit = MapData::GeneratedObjectSymbol("unit", "I_u_", 10000);
    const auto item = MapData::GeneratedObjectSymbol("item", "h_i_", std::numeric_limits<std::int32_t>::max());
    const auto dest = MapData::GeneratedObjectSymbol("dest", "B_d_", 123456);
    Require(unit.Succeeded() && item.Succeeded() && dest.Succeeded()
        && plan.units[0].symbol == *unit.value && plan.units[0].symbol == "gg_unit_I_u__10000"
        && plan.units[1].symbol == *item.value && plan.units[1].symbol == "gg_item_h_i__2147483647"
        && plan.doodads[0].symbol == *dest.value && plan.doodads[0].symbol == "gg_dest_B_d__123456",
        "shared generated symbol contract keeps safe underscores and full creation numbers for every kind");
    auto owned = fixture.units;
    owned.units.clear();
    for (const auto& record : plan.units) owned.units.push_back(record.placement);
    const auto captured = owned.Serialize();
    const auto unchanged = fixture.units.Serialize();
    Require(captured.Succeeded() && unchanged.Succeeded() && *captured.value == *source.value
        && *unchanged.value == *source.value, "neither capture nor owned records rewrite mode0 or any placement byte");
    fixture.units.units[0].random = MapData::RandomGlobalTable{9, 2};
    const auto* frozen = std::get_if<MapData::RandomAnyUnit>(&plan.units[0].placement.random);
    Require(frozen && frozen->level == 1 && frozen->itemClass == 0,
        "later provider mutation cannot turn the captured fixed record into a random table");

    for (const auto marker : {"uDNR", "bDNR", "iDNR"}) {
        for (const auto& mode : std::array<MapData::RandomUnitConfig, 3>{
                 MapData::RandomUnset{}, MapData::RandomAnyUnit{1, 0}, MapData::RandomAnyUnit{}}) {
            fixture.units.units = {Unit(marker, 0, 1)};
            fixture.units.units.front().random = mode;
            Rejected(BuildMapInitializationPlan(fixture.inputs), "MAP_INIT_RANDOM_PLACEMENT_UNSUPPORTED");
        }
    }
    for (const auto ordinary : {"I_u_", "h_i_", "sloc"}) {
        for (const auto& mode : std::array<MapData::RandomUnitConfig, 6>{
                 MapData::RandomAnyUnit{-1, 0}, MapData::RandomAnyUnit{2, 0}, MapData::RandomAnyUnit{0, 1},
                 MapData::RandomAnyUnit{1, 1}, MapData::RandomGlobalTable{9, 2}, MapData::RandomCustomTable{}}) {
            // 真实类型上残留的随机配置：原版编辑器只看编号，照常按固定类型创建。
            fixture.units.units = {Unit(ordinary, 0, 1)};
            fixture.units.units.front().random = mode;
            const auto fixed = BuildMapInitializationPlan(fixture.inputs);
            Require(fixed.Succeeded() && fixed.value->units.size() == 1 && fixed.value->units[0].placement.rawcode == ordinary,
                "leftover random configuration on a real type stays a fixed record");
        }
    }
    fixture.units.units = {Unit("I!u_", 0, 7)};
    Rejected(BuildMapInitializationPlan(fixture.inputs), "MAP_INIT_RAWCODE_INVALID");
    fixture.units.units = {Unit("I_u_", 0, -1)};
    Rejected(BuildMapInitializationPlan(fixture.inputs), "MAP_INIT_UNIT_LAYOUT_INVALID");
}

void BoundsAndStrings() {
    Fixture fixture;
    fixture.inputs.terrain = TerrainExtent{65, 33, -4096.0f, -2048.0f};
    fixture.settings.cameraMargins = {1, 2, 3, 4};
    fixture.settings.environment.weather = {std::byte{'R'}, std::byte{'A'}, std::byte{'h'}, std::byte{'r'}};
    const auto built = BuildMapInitializationPlan(fixture.inputs);
    Require(built.Succeeded() && built.value->weatherBounds == std::array<double, 4>{-4096, -2048, 4096, 2048},
        "global weather spans full terrain, not cropped camera bounds");
    Require(built.value->cameraBounds == std::array<float, 8>{-3968, -1664, 3840, 1536, -3968, 1536, 3840, -1664},
        "camera uses terrain plus left/right/bottom/top margins");
    fixture.inputs.terrain.reset();
    Rejected(BuildMapInitializationPlan(fixture.inputs), "MAP_INIT_WEATHER_TERRAIN_MISSING");
    fixture.settings.environment.weather = {};
    fixture.inputs.terrain = TerrainExtent{1, 33, 0, 0};
    Rejected(BuildMapInitializationPlan(fixture.inputs), "MAP_INIT_TERRAIN_INVALID");
    fixture.inputs.terrain = TerrainExtent{5, 5, 0, 0};
    Rejected(BuildMapInitializationPlan(fixture.inputs), "MAP_INIT_CAMERA_BOUNDS_INVALID");
    fixture.inputs.terrain.reset();
    fixture.settings.mapName = "TRIGSTR_7";
    Rejected(BuildMapInitializationPlan(fixture.inputs), "MAP_INIT_STRING_TABLE_MISSING");
    fixture.inputs.strings = &fixture.strings;
    Rejected(BuildMapInitializationPlan(fixture.inputs), "MAP_INIT_STRING_REFERENCE_INVALID");
    fixture.strings.entries = {{7, "Map title", 0}, {7, "Duplicate", 0}};
    Rejected(BuildMapInitializationPlan(fixture.inputs), "MAP_INIT_STRING_REFERENCE_INVALID");
    fixture.strings.entries.pop_back();
    Require(BuildMapInitializationPlan(fixture.inputs).Succeeded(), "unique WTS reference accepted without mutating source name");
    fixture.settings.tileset = '?';
    Rejected(BuildMapInitializationPlan(fixture.inputs), "MAP_INIT_ENVIRONMENT_UNKNOWN");
}

void SourceBindingAndQueryFailures() {
    Fixture fixture;
    fixture.units.units = {Unit("hfoo", 0, 8), Unit("hfoo", 1, 8)};
    Rejected(BuildMapInitializationPlan(fixture.inputs), "MAP_INIT_SYMBOL_COLLISION");
    fixture.units.units.pop_back();
    fixture.inputs.queries.isItem = {};
    auto missing = BuildMapInitializationPlan(fixture.inputs);
    Rejected(missing, "MAP_INIT_OBJECT_QUERY_MISSING");
    Require(missing.diagnostics.front().message.find("war3mapUnits.doo 记录[0]") != std::string::npos,
        "diagnostic names real member and record index without claiming a byte offset");
    fixture.inputs.queries.isItem = [](std::string_view) -> bool { throw std::runtime_error("query failed"); };
    Rejected(BuildMapInitializationPlan(fixture.inputs), "MAP_INIT_QUERY_FAILED");
    fixture.inputs.queries.isItem = [](std::string_view) { return false; };
    fixture.units.units[0].waygateRegionId = 92;
    Rejected(BuildMapInitializationPlan(fixture.inputs), "MAP_INIT_WAYGATE_UNBOUND");
    fixture.regions.entries = {Region("One", 92), Region("Two", 92)};
    Rejected(BuildMapInitializationPlan(fixture.inputs), "MAP_INIT_REGION_ID_INVALID");
    fixture.regions.entries = {Region("A-B", 92), Region("A B", 93)};
    Rejected(BuildMapInitializationPlan(fixture.inputs), "MAP_INIT_SYMBOL_COLLISION");
    fixture.regions.entries = {Region("One", 92)};
    fixture.units.units[0].abilities = {{"A001", false, 0}};
    fixture.inputs.queries.ability = {};
    Rejected(BuildMapInitializationPlan(fixture.inputs), "MAP_INIT_ABILITY_QUERY_MISSING");
    fixture.inputs.queries.ability = [](std::string_view) {
        ObjectQueries::AbilityInfo info; info.known = false; return info;
    };
    Rejected(BuildMapInitializationPlan(fixture.inputs), "MAP_INIT_ABILITY_UNKNOWN");
    fixture.units.units[0].abilities.clear();
    fixture.units.units[0].inventory = {{0, "ratf"}, {0, "amdt"}};
    Rejected(BuildMapInitializationPlan(fixture.inputs), "MAP_INIT_INVENTORY_SLOT_INVALID");
}

void RefusesUnimplementedDataWithoutLosingRecords() {
    Fixture fixture;
    fixture.settings.custom.reset();
    Rejected(BuildMapInitializationPlan(fixture.inputs), "MAP_INIT_SETTINGS_INCOMPLETE");
    fixture.settings.custom.emplace();
    fixture.settings.custom->randomItems.emplace_back();
    Rejected(BuildMapInitializationPlan(fixture.inputs), "MAP_INIT_RANDOM_TABLE_UNSUPPORTED");
    fixture.settings.custom->randomItems.clear();
    fixture.units.units = {Unit("uDNR", 0, 3)};
    fixture.units.units[0].random = MapData::RandomAnyUnit{2, 0};
    Rejected(BuildMapInitializationPlan(fixture.inputs), "MAP_INIT_RANDOM_PLACEMENT_UNSUPPORTED");
    fixture.units.units = {Unit("hfoo", 0, 3)};
    fixture.units.units[0].itemSets.push_back({{{"ratf", 100}}});
    Rejected(BuildMapInitializationPlan(fixture.inputs), "MAP_INIT_DROP_TABLE_UNSUPPORTED");
    fixture.units.units[0].itemSets = {{}};
    Require(BuildMapInitializationPlan(fixture.inputs).Succeeded(), "empty drop choices remain owned without fabricating a drop callback");
    fixture.units.units[0].skinId = "hfoo";
    Rejected(BuildMapInitializationPlan(fixture.inputs), "CLASSIC_UNITS_LAYOUT_UNSUPPORTED");
    fixture.units.units.clear();
    fixture.doodads.doodads.push_back(Doodad("LTlt", 1, 9));
    Rejected(BuildMapInitializationPlan(fixture.inputs), "MAP_INIT_DOODAD_FLAGS_UNSUPPORTED");
    fixture.doodads.doodads[0].flags = 0; fixture.doodads.doodads[0].lifePercent = 40;
    const auto damaged = BuildMapInitializationPlan(fixture.inputs);
    Require(damaged.Succeeded() && damaged.value->doodads.front().placement.lifePercent == 40, "a reduced life is part of the plan");
    fixture.doodads.doodads[0].creationId = -1;
    Rejected(BuildMapInitializationPlan(fixture.inputs), "MAP_INIT_DESTRUCTABLE_INIT_UNSUPPORTED");
    fixture.doodads.doodads.clear();
    fixture.cameras.entries.push_back(Camera("Extended"));
    fixture.cameras.entries[0].localRotation = std::array<float, 3>{};
    Rejected(BuildMapInitializationPlan(fixture.inputs), "CLASSIC_CAMERAS_LAYOUT_UNSUPPORTED");
    fixture.cameras.entries.clear();
    fixture.sounds.version = 2;
    Rejected(BuildMapInitializationPlan(fixture.inputs), "CLASSIC_SOUNDS_LAYOUT_UNSUPPORTED");
    fixture.sounds.version = 1;
    fixture.regions.entries.push_back(Region("Ambient", 1));
    fixture.regions.entries[0].ambientSound = "gg_snd_Ambient";
    Rejected(BuildMapInitializationPlan(fixture.inputs), "MAP_INIT_REGION_SOUND_UNRESOLVED");
}

void RegionAmbientSoundInitialization() {
    Fixture fixture;
    fixture.regions.entries.push_back(Region("SoundArea", 1));
    fixture.regions.entries[0].ambientSound = "gg_snd_Ambient";
    fixture.sounds.entries.push_back(Sound("Ambient", "Sound.wav"));
    const auto plan = BuildMapInitializationPlan(fixture.inputs);
    Require(plan.Succeeded() && plan.value->regions[0].region.ambientSound == "gg_snd_Ambient",
        "existing sound symbol belongs to the region initialization plan");
    Trigger::TriggerDocument triggers; Trigger::UiCatalog catalog;
    fixture.inputs.triggers = &triggers; fixture.inputs.catalog = &catalog;
    const auto script = GenerateMapScript(fixture.inputs);
    Require(script.Succeeded() && script.text.find("call SetSoundPosition( gg_snd_Ambient, 64.0, -64.0, 0.0 )") != std::string::npos
        && script.text.find("call RegisterStackedSound( gg_snd_Ambient, true, 384.0, 384.0 )") != std::string::npos,
        "JASS emits the actual region center and dimensions for the sound");
    fixture.sounds.entries[0].flags = 8;
    Rejected(BuildMapInitializationPlan(fixture.inputs), "MAP_INIT_REGION_SOUND_UNRESOLVED");
    fixture.sounds.entries[0].flags = 3;
    fixture.sounds.entries.push_back(Sound("gg_snd_Ambient", "Other.wav"));
    Rejected(BuildMapInitializationPlan(fixture.inputs), "MAP_INIT_REGION_SOUND_UNRESOLVED");
    fixture.sounds.entries.resize(1); fixture.regions.entries[0].ambientSound = "gg_snd_Ambient)";
    Require(!GenerateMapScript(fixture.inputs).Succeeded(), "sound strings cannot inject script tokens");
}

void SoundSentinelsAndNonFiniteValues() {
    Fixture fixture;
    fixture.sounds.entries = {Sound("Spatial", "Test.wav")};
    Require(BuildMapInitializationPlan(fixture.inputs).Succeeded(), "exact sound default sentinels are valid finite data");
    fixture.sounds.entries[0].minDistance = 400.0f;
    Rejected(BuildMapInitializationPlan(fixture.inputs), "MAP_INIT_SOUND_DEFAULT_GROUP_MIXED");
    fixture.inputs.queries.soundDefaults = [](std::string_view) { return std::optional<SoundDefaults>{SoundDefaults{}}; };
    const auto resolved = BuildMapInitializationPlan(fixture.inputs);
    Require(resolved.Succeeded() && resolved.value->sounds[0].defaults && resolved.value->sounds[0].defaults->maxDistance == 10000.0f,
        "the sound table settles a half default distance group");
    fixture.inputs.queries.soundDefaults = {};
    fixture.sounds.entries[0].maxDistance = 4000.0f;
    Require(BuildMapInitializationPlan(fixture.inputs).Succeeded(), "uniform explicit sound distance group accepted");
    fixture.sounds.entries[0].coneOrientation[1] = 0;
    Rejected(BuildMapInitializationPlan(fixture.inputs), "MAP_INIT_SOUND_DEFAULT_GROUP_MIXED");
    fixture.sounds.entries[0].coneOrientation = {0.0f, 0.0f, 1.0f};
    fixture.sounds.entries[0].pitch = std::numeric_limits<float>::infinity();
    Rejected(BuildMapInitializationPlan(fixture.inputs), "MAP_INIT_VALUE_NONFINITE");
    fixture.sounds.entries.clear();
    fixture.units.units.push_back(Unit("hfoo", 0, 1));
    fixture.units.units[0].position[2] = std::numeric_limits<float>::quiet_NaN();
    Rejected(BuildMapInitializationPlan(fixture.inputs), "MAP_INIT_VALUE_NONFINITE");
}

void WarVKManagedInitialization() {
    using MapData::WarVKMapSettings;
    // 设置：严格往返、数值写成定点十进制、远景类型排序去重且至多 16 个、未知键和越界拒绝。
    WarVKMapSettings settings;
    settings.cameraLimits = MapData::WarVKCameraLimits{300000, 4};
    auto far = MapData::SetWarVKFarDoodadType({}, "L050", true);
    for (const auto* code : {"L04Y", "L04V", "L04W", "L04V"}) far = MapData::SetWarVKFarDoodadType(*far.value, code, true);
    Require(far.Succeeded() && far.value->size() == 4 && far.value->front() == "L04V", "far types are sorted and unique");
    settings.farDoodadTypes = *far.value;
    const auto bytes = MapData::SerializeWarVKMapSettings(settings);
    Require(bytes.Succeeded(), "valid WarVK settings serialize");
    const std::string text(reinterpret_cast<const char*>(bytes.value->data()), bytes.value->size());
    Require(text == "schema=1\ntiming=timer\ncamera.limits=300000,4\ndoodad.far=L04V,L04W,L04Y,L050\n", "canonical settings text");
    const auto parsed = MapData::ParseWarVKMapSettings(*bytes.value);
    Require(parsed.Succeeded() && *parsed.value == settings, "settings round-trip exactly");
    const auto commands = InitCommands(settings);
    Require(commands.Succeeded() && commands.value->size() == 2
        && (*commands.value)[0] == "warvk:v1;camera.setLimits;r:300000;r:4"
        && (*commands.value)[1] == "warvk:v1;doodad.setFarTypes;s:L04V,L04W,L04Y,L050", "commands keep the agreed order and text");
    const auto parse = [](std::string_view value) {
        return MapData::ParseWarVKMapSettings(std::span(reinterpret_cast<const std::byte*>(value.data()), value.size()));
    };
    Require(!parse("schema=1\nlighting=1\n").Succeeded(), "unknown keys are refused, not ignored");
    Require(!parse("schema=1\ncamera.limits=9999,4\n").Succeeded(), "camera distance below 10000 refused");
    Require(!parse("schema=1\ncamera.limits=300000,0.5\n").Succeeded(), "near clip below 1 refused");
    Require(!parse("schema=1\nschema=1\n").Succeeded() && !parse("timing=timer\n").Succeeded(), "duplicate or missing schema refused");
    Require(!parse("schema=1\ndoodad.far=L04V,L04V\n").Succeeded() && !parse("schema=1\ndoodad.far=L0;V\n").Succeeded(),
        "duplicate or unsafe rawcodes refused");
    std::vector<std::string> sixteen;
    for (int i = 0; i < 16; ++i) sixteen.push_back(std::string("Y00") + static_cast<char>('A' + i));
    Require(MapData::SetWarVKFarDoodadType(sixteen, "Y00A", true).Succeeded(), "re-marking a marked type is not a 17th type");
    const auto seventeenth = MapData::SetWarVKFarDoodadType(sixteen, "Z000", true);
    Require(!seventeenth.Succeeded() && seventeenth.diagnostics.front().code == "WARVK_FAR_TYPES_LIMIT", "17th far type refused, not truncated");
    WarVKMapSettings tooMany; tooMany.farDoodadTypes = sixteen; tooMany.farDoodadTypes.push_back("Z000");
    Require(!InitCommands(tooMany).Succeeded() && !MapData::SerializeWarVKMapSettings(tooMany).Succeeded(),
        "more than 16 far types never produce partial commands");
    // 天空模型：一行 sky.model，往返不变；259 字节可用，260 字节拒绝（不截断）；非相对 .mdx/.mdl 路径拒绝。
    WarVKMapSettings skyOnly; skyOnly.skyModel = "Sonne\\Sky\\SonneDawnM11.mdx";
    const auto skyBytes = MapData::SerializeWarVKMapSettings(skyOnly);
    Require(skyBytes.Succeeded() && std::string(reinterpret_cast<const char*>(skyBytes.value->data()), skyBytes.value->size())
        == "schema=1\ntiming=timer\nsky.model=Sonne\\Sky\\SonneDawnM11.mdx\n", "sky model is one settings line");
    const auto skyParsed = MapData::ParseWarVKMapSettings(*skyBytes.value);
    Require(skyParsed.Succeeded() && *skyParsed.value == skyOnly && skyOnly.HasCommands()
        && InitCommands(skyOnly).value->empty(), "sky model round-trips and alone still writes the managed function");
    WarVKMapSettings skyLimit; skyLimit.skyModel = std::string(255, 'a') + ".mdx";
    Require(MapData::ValidateWarVKMapSettings(skyLimit).Succeeded(), "259-byte sky model path accepted");
    skyLimit.skyModel = std::string(256, 'a') + ".mdx";
    const auto skyOver = MapData::ValidateWarVKMapSettings(skyLimit);
    Require(!skyOver.Succeeded() && skyOver.diagnostics.front().code == "WARVK_SKY_MODEL_LENGTH", "260-byte sky model path refused");
    for (const auto* bad : {"C:\\Sky.mdx", "Sky\\\"x.mdx", "Sky\\Sky.blp", "Sky/Sky.mdx", "\\Sky.mdx"}) {
        WarVKMapSettings badSky; badSky.skyModel = bad;
        Require(!MapData::ValidateWarVKMapSettings(badSky).Succeeded(), "invalid sky model path accepted");
    }
    Require(!parse("schema=1\nsky.model=\n").Succeeded(), "empty sky.model refused");
    settings.skyModel = "Sonne\\Sky\\SonneDawnM11.mdx";
    // 太阳与昼夜光照开关：各一行、往返不变；指令先关循环再设方向和颜色；方向写光线向量（东为 +X，6 位小数，负零写 0）。
    WarVKMapSettings sun;
    sun.sunDirection = MapData::WarVKSunDirection{0, 6};
    sun.sunColor = MapData::WarVKSunColor{1, 0.8, 0.6, 2};
    sun.celestialMotion = false;
    sun.timeColorGrading = false;
    const auto sunBytes = MapData::SerializeWarVKMapSettings(sun);
    Require(sunBytes.Succeeded() && std::string(reinterpret_cast<const char*>(sunBytes.value->data()), sunBytes.value->size())
        == "schema=1\ntiming=timer\nsun.direction=0,6\nsun.color=1,0.8,0.6,2\nlighting.celestialMotion=0\nlighting.timeColorGrading=0\n",
        "sun and lighting switches are one line each");
    const auto sunParsed = MapData::ParseWarVKMapSettings(*sunBytes.value);
    Require(sunParsed.Succeeded() && *sunParsed.value == sun && sun.HasCommands(), "sun settings round-trip exactly");
    const auto sunCommands = InitCommands(sun);
    Require(sunCommands.Succeeded() && sunCommands.value->size() == 4
        && (*sunCommands.value)[0] == "warvk:v1;lightingCycle.setCelestialMotionEnabled;b:0"
        && (*sunCommands.value)[1] == "warvk:v1;lightingCycle.setTimeColorGradingEnabled;b:0"
        && (*sunCommands.value)[2] == "warvk:v1;sun.setDirection;r:-0.994522;r:0;r:-0.104528"
        && (*sunCommands.value)[3] == "warvk:v1;sun.setColorIntensity;r:1;r:0.8;r:0.6;r:2", "sun commands keep order and text");
    WarVKMapSettings north; north.sunDirection = MapData::WarVKSunDirection{90, 30}; north.celestialMotion = true;
    const auto northCommands = InitCommands(north);
    Require(northCommands.Succeeded() && northCommands.value->size() == 2
        && (*northCommands.value)[0] == "warvk:v1;lightingCycle.setCelestialMotionEnabled;b:1"
        && (*northCommands.value)[1] == "warvk:v1;sun.setDirection;r:0;r:-0.866025;r:-0.5", "north sun points south and down");
    for (const auto* bad : {"schema=1\nsun.direction=360,10\n", "schema=1\nsun.direction=-1,10\n", "schema=1\nsun.direction=0,91\n",
             "schema=1\nsun.direction=0\n", "schema=1\nsun.color=1.5,1,1,1\n", "schema=1\nsun.color=1,1,1,11\n",
             "schema=1\nsun.color=1,1,1\n", "schema=1\nlighting.celestialMotion=2\n", "schema=1\nlighting.timeColorGrading=\n"})
        Require(!parse(bad).Succeeded(), "out-of-range or malformed sun settings refused");
    settings.celestialMotion = false;
    settings.sunDirection = MapData::WarVKSunDirection{90, 30};

    // JASS：默认在 RunInitializationTriggers 之后起 0 秒计时器；受管函数先读协议版本，再逐条记录结果。
    Fixture fixture;
    Trigger::TriggerDocument triggers; Trigger::UiCatalog catalog;
    fixture.inputs.triggers = &triggers; fixture.inputs.catalog = &catalog;
    const auto none = GenerateMapScript(fixture.inputs);
    Require(none.Succeeded() && none.text.find("AudastraWarVK") == std::string::npos, "no WarVK settings, no managed lines");
    fixture.inputs.sections = {Script::WarVKScriptSectionFor(settings)};
    const auto timer = GenerateMapScript(fixture.inputs);
    Require(timer.Succeeded(), "managed WarVK script generates");
    const auto& script = timer.text;
    const auto at = [&](std::string_view needle) { return script.find(needle); };
    const auto globals = at("integer array           AudastraWarVKErrors"), function = at("function AudastraWarVKInit takes nothing returns nothing");
    const auto protocol = at("set AudastraWarVKProtocol = GetLocalizedHotkey( \"warvk:v1;system.protocolVersion\" )");
    const auto camera = at("call Preloader( \"warvk:v1;camera.setLimits;r:300000;r:4\" )");
    const auto cameraError = at("set AudastraWarVKErrors[0] = GetLocalizedHotkey( \"warvk:v1;system.lastErrorCode\" )");
    const auto farTypes = at("call Preloader( \"warvk:v1;doodad.setFarTypes;s:L04V,L04W,L04Y,L050\" )");
    const auto farError = at("set AudastraWarVKErrors[1] = GetLocalizedHotkey( \"warvk:v1;system.lastErrorCode\" )");
    const auto mainAt = at("function main takes nothing returns nothing"), initialization = at("call RunInitializationTriggers(  )");
    const auto start = at("call TimerStart( CreateTimer(), 0.0, false, function AudastraWarVKInit )");
    const auto npos = std::string::npos;
    Require(globals != npos && globals < at("endglobals") && function != npos && function < mainAt, "globals and function precede main");
    Require(protocol != npos && protocol < camera && camera < cameraError && cameraError < farTypes && farTypes < farError,
        "protocol first, then each command with its own result");
    const auto sky = at("call SetSkyModel( \"Sonne\\\\Sky\\\\SonneDawnM11.mdx\" )");
    const auto motion = at("call Preloader( \"warvk:v1;lightingCycle.setCelestialMotionEnabled;b:0\" )");
    const auto sunDirection = at("call Preloader( \"warvk:v1;sun.setDirection;r:0;r:-0.866025;r:-0.5\" )");
    const auto sunError = at("set AudastraWarVKErrors[3] = GetLocalizedHotkey( \"warvk:v1;system.lastErrorCode\" )");
    Require(motion != npos && farError < motion && motion < sunDirection && sunDirection < sunError && sunError < sky,
        "lighting switch and sun follow the far types, each with its result, before the sky model");
    Require(sky != npos && farError < sky && sky < at("call DestroyTimer( GetExpiredTimer() )"), "sky model set after the commands");
    Require(at("call DestroyTimer( GetExpiredTimer() )") != npos && start != npos && initialization < start
        && start < script.find("endfunction", mainAt), "timer starts after map initialization inside main");
    Require(at("call AudastraWarVKInit(  )") == npos, "timer timing does not also call at main start");
    settings.timing = MapData::WarVKInitTiming::MainStart;
    fixture.inputs.sections = {Script::WarVKScriptSectionFor(settings)};
    const auto direct = GenerateMapScript(fixture.inputs);
    const auto call = direct.text.find("call AudastraWarVKInit(  )");
    Require(direct.Succeeded() && call != npos && call > direct.text.find("function main takes nothing returns nothing")
        && call < direct.text.find("call SetCameraBounds(") && direct.text.find("TimerStart( CreateTimer(), 0.0") == npos
        && direct.text.find("DestroyTimer( GetExpiredTimer() )") == npos, "main-start timing calls first and has no timer");
    settings.farDoodadTypes = tooMany.farDoodadTypes;
    fixture.inputs.sections = {Script::WarVKScriptSectionFor(settings)};
    const auto invalid = GenerateMapScript(fixture.inputs);
    Require(!invalid.Succeeded() && std::any_of(invalid.diagnostics.begin(), invalid.diagnostics.end(),
        [](const auto& diagnostic) { return diagnostic.code == "MAP_WARVK_SETTINGS_INVALID"; }), "invalid WarVK settings block generation");
}

// 太阳方向/颜色与昼夜开关的实际写出值、覆盖提醒，以及云海的设置、盒子计算和受管脚本。
void WarVKSunHoldAndCloudSea() {
    using MapData::WarVKMapSettings;
    const auto parse = [](std::string_view text) {
        return MapData::ParseWarVKMapSettings(std::span(reinterpret_cast<const std::byte*>(text.data()), text.size()));
    };
    const auto hasCode = [](const std::vector<Diagnostic>& diagnostics, std::string_view code) {
        return std::any_of(diagnostics.begin(), diagnostics.end(), [&](const auto& diagnostic) { return diagnostic.code == code; });
    };
    // 设了方向/颜色而开关不设置：按关写出，不提醒。
    WarVKMapSettings held;
    held.sunDirection = MapData::WarVKSunDirection{0, 6};
    held.sunColor = MapData::WarVKSunColor{1, 0.8, 0.6, 2};
    const auto heldCommands = InitCommands(held);
    Require(heldCommands.Succeeded() && heldCommands.value->size() == 4
        && (*heldCommands.value)[0] == "warvk:v1;lightingCycle.setCelestialMotionEnabled;b:0"
        && (*heldCommands.value)[1] == "warvk:v1;lightingCycle.setTimeColorGradingEnabled;b:0"
        && (*heldCommands.value)[2] == "warvk:v1;sun.setDirection;r:-0.994522;r:0;r:-0.104528",
        "unset lighting switches are written off when the sun is set");
    Require(MapData::WarVKEffectiveCelestialMotion(held) == false && MapData::WarVKEffectiveTimeColorGrading(held) == false
        && !held.celestialMotion && !held.timeColorGrading && MapData::WarVKSettingsWarnings(held).empty(),
        "implied switches stay unset in the settings and raise no warning");
    // 只设方向：只关天体运行，不动按时间调色（它会关掉整个昼夜系统）。
    WarVKMapSettings directionOnly; directionOnly.sunDirection = MapData::WarVKSunDirection{90, 30};
    const auto directionCommands = InitCommands(directionOnly);
    Require(directionCommands.Succeeded() && directionCommands.value->size() == 2
        && (*directionCommands.value)[0] == "warvk:v1;lightingCycle.setCelestialMotionEnabled;b:0"
        && !MapData::WarVKEffectiveTimeColorGrading(directionOnly), "a sun direction alone turns off only celestial motion");
    // 明确开着：照写开，给出覆盖提醒。
    WarVKMapSettings overridden = held;
    overridden.celestialMotion = true;
    overridden.timeColorGrading = true;
    const auto overriddenCommands = InitCommands(overridden);
    const auto warnings = MapData::WarVKSettingsWarnings(overridden);
    Require(overriddenCommands.Succeeded() && (*overriddenCommands.value)[0] == "warvk:v1;lightingCycle.setCelestialMotionEnabled;b:1"
        && (*overriddenCommands.value)[1] == "warvk:v1;lightingCycle.setTimeColorGradingEnabled;b:1" && warnings.size() == 2
        && hasCode(warnings, "WARVK_SUN_DIRECTION_OVERRIDDEN") && hasCode(warnings, "WARVK_SUN_COLOR_OVERRIDDEN")
        && warnings.front().severity == DiagnosticSeverity::Warning, "explicit on is written and warned about");
    WarVKMapSettings cycleOnly; cycleOnly.timeColorGrading = true;
    Require(MapData::WarVKEffectiveTimeColorGrading(cycleOnly) == true && !MapData::WarVKEffectiveCelestialMotion(cycleOnly)
        && MapData::WarVKSettingsWarnings(cycleOnly).empty(), "switches without a sun keep their own value");

    // 云海：一行 cloud.sea，往返不变，不进 Preloader 指令；越界、缺项拒绝。
    WarVKMapSettings cloud; cloud.cloudSea = MapData::WarVKCloudSea{1400, 0.93};
    const auto cloudBytes = MapData::SerializeWarVKMapSettings(cloud);
    Require(cloudBytes.Succeeded() && std::string(reinterpret_cast<const char*>(cloudBytes.value->data()), cloudBytes.value->size())
        == "schema=1\ntiming=timer\ncloud.sea=1400,0.93\n", "cloud sea is one settings line");
    const auto cloudParsed = MapData::ParseWarVKMapSettings(*cloudBytes.value);
    Require(cloudParsed.Succeeded() && *cloudParsed.value == cloud && cloud.HasCommands()
        && InitCommands(cloud).value->empty(), "cloud sea round-trips and is not a Preloader command");
    for (const auto* bad : {"schema=1\ncloud.sea=1400\n", "schema=1\ncloud.sea=1400,1.5\n", "schema=1\ncloud.sea=1400,-0.1\n",
             "schema=1\ncloud.sea=2000000,0.5\n", "schema=1\ncloud.sea=,0.5\n"})
        Require(!parse(bad).Succeeded(), "out-of-range or malformed cloud sea refused");

    // 地面范围取自地形网格：西南角 + (顶点数-1)×128，最低地面为网格最低 z。
    MapData::TerrainGridSnapshot grid;
    grid.header.width = 33;
    grid.header.height = 17;
    grid.header.offset = {-2048.0f, -1024.0f};
    grid.vertices.resize(1);
    grid.minimum = {-2048.0f, -1024.0f, -200.0f};
    const auto ground = MapData::WarVKMapGroundOf(grid);
    Require(ground.Succeeded() && ground.value->west == -2048 && ground.value->south == -1024 && ground.value->east == 2048
        && ground.value->north == 1024 && ground.value->lowest == -200, "map ground comes from the terrain grid");
    grid.header.width = 1;
    Require(!MapData::WarVKMapGroundOf(grid).Succeeded(), "a grid narrower than two vertices has no ground");

    // 盒子：中心在地图中心；全尺寸为 1.5 倍地图宽高、至少 4096；盒底为最低地面以下 100。
    const auto box = MapData::WarVKCloudSeaBoxFor(*cloud.cloudSea, *ground.value);
    Require(box.Succeeded() && box.value->sizeX == 6144 && box.value->sizeY == 4096 && box.value->bottom == -300
        && box.value->sizeZ == 1700 && box.value->centerZ == 550, "cloud sea box follows the map");
    Require(CloudSeaQuery(*cloud.cloudSea, *ground.value)
        == "warvk:v1;localFog.createBox;r:0;r:0;r:550;r:6144;r:4096;r:1700;r:0.93;r:0.15", "cloud sea query text");
    const auto below = MapData::WarVKCloudSeaBoxFor(MapData::WarVKCloudSea{-300, 0.5}, *ground.value);
    Require(!below.Succeeded() && below.diagnostics.front().code == "WARVK_CLOUD_SEA_BELOW_GROUND", "top at the box bottom refused");
    Require(MapData::WarVKCloudSeaBoxFor(MapData::WarVKCloudSea{3796, 0.5}, *ground.value).Succeeded(),
        "box as tall as its smaller horizontal size accepted");
    const auto tall = MapData::WarVKCloudSeaBoxFor(MapData::WarVKCloudSea{3797, 0.5}, *ground.value);
    Require(!tall.Succeeded() && tall.diagnostics.front().code == "WARVK_CLOUD_SEA_TOO_TALL", "taller box refused, not clamped");
    const auto huge = MapData::WarVKCloudSeaBoxFor(MapData::WarVKCloudSea{500, 1},
        MapData::TerrainGround{1000, 2000, 1000 + 300000, 2000 + 300000, 37.5});
    Require(huge.Succeeded() && huge.value->sizeX == 200000 && huge.value->centerX == 151000 && huge.value->centerY == 152000
        && CloudSeaQuery(MapData::WarVKCloudSea{500, 1}, MapData::TerrainGround{1000, 2000, 1000 + 300000, 2000 + 300000, 37.5})
            == "warvk:v1;localFog.createBox;r:151000;r:152000;r:218.75;r:200000;r:200000;r:562.5;r:1;r:0.15",
        "large map box capped at 200000 and off-centre maps keep their centre");

    // JASS：云海在太阳颜色之后、天空模型之前，返回值存全局，照常记录结果码；不打开体积光。
    WarVKMapSettings scripted;
    scripted.sunDirection = MapData::WarVKSunDirection{0, 6};
    scripted.cloudSea = cloud.cloudSea;
    scripted.skyModel = "Sky\\Sea.mdx";
    Fixture fixture;
    Trigger::TriggerDocument triggers; Trigger::UiCatalog catalog;
    fixture.inputs.triggers = &triggers; fixture.inputs.catalog = &catalog;
    fixture.inputs.sections = {Script::WarVKScriptSectionFor(scripted)};
    const auto noGround = GenerateMapScript(fixture.inputs);
    Require(!noGround.Succeeded() && hasCode(noGround.diagnostics, "WARVK_CLOUD_SEA_TERRAIN"), "cloud sea without terrain refused");
    fixture.inputs.terrainGround = *ground.value;
    const auto generated = GenerateMapScript(fixture.inputs);
    Require(generated.Succeeded(), "cloud sea script generates");
    const auto& script = generated.text;
    const auto at = [&](std::string_view needle) { return script.find(needle); };
    const auto npos = std::string::npos;
    const auto global = at("integer                 AudastraWarVKCloudSea      = 0");
    const auto motion = at("call Preloader( \"warvk:v1;lightingCycle.setCelestialMotionEnabled;b:0\" )");
    const auto direction = at("set AudastraWarVKErrors[1] = GetLocalizedHotkey( \"warvk:v1;system.lastErrorCode\" )");
    const auto sea = at("set AudastraWarVKCloudSea = GetLocalizedHotkey( "
        "\"warvk:v1;localFog.createBox;r:0;r:0;r:550;r:6144;r:4096;r:1700;r:0.93;r:0.15\" )");
    const auto seaError = at("set AudastraWarVKErrors[2] = GetLocalizedHotkey( \"warvk:v1;system.lastErrorCode\" )");
    const auto sky = at("call SetSkyModel( \"Sky\\\\Sea.mdx\" )");
    Require(global != npos && global < at("endglobals") && motion != npos && motion < direction && direction < sea && sea < seaError
        && seaError < sky && at("volumetric") == npos, "cloud sea follows the sun and precedes the sky model");
    Require(!hasCode(generated.diagnostics, "WARVK_CLOUD_SEA_VOLUMETRIC"), "no volumetric warning without volumetric text");
    // 地图自己的脚本打开体积光：照常生成，提醒云海会变成体积雾。
    triggers.wct.customCode.text = "function MapVolumetric takes nothing returns nothing\n"
        "    call Preloader( \"warvk:v1;volumetric.setEnabled;b:1\" )\nendfunction\n";
    const auto volumetric = GenerateMapScript(fixture.inputs);
    Require(volumetric.Succeeded() && hasCode(volumetric.diagnostics, "WARVK_CLOUD_SEA_VOLUMETRIC"),
        "map script enabling volumetric light warns about the cloud sea");
    // 段写出时报的提醒归到 WarVK 插件名下。
    Require(std::any_of(volumetric.diagnostics.begin(), volumetric.diagnostics.end(), [](const auto& diagnostic) {
        return diagnostic.code == "WARVK_CLOUD_SEA_VOLUMETRIC" && diagnostic.subsystem == "plugin:warvk/MapData.WarVK";
    }), "the volumetric warning carries the WarVK plugin");
    triggers.wct.customCode.text.clear();
    scripted.celestialMotion = true;
    fixture.inputs.sections = {Script::WarVKScriptSectionFor(scripted)};
    const auto warned = GenerateMapScript(fixture.inputs);
    Require(warned.Succeeded() && hasCode(warned.diagnostics, "WARVK_SUN_DIRECTION_OVERRIDDEN"),
        "an overridden sun direction warns without blocking the script");
    scripted.cloudSea = MapData::WarVKCloudSea{5000, 0.5};
    fixture.inputs.sections = {Script::WarVKScriptSectionFor(scripted)};
    const auto tooTall = GenerateMapScript(fixture.inputs);
    Require(!tooTall.Succeeded() && hasCode(tooTall.diagnostics, "WARVK_CLOUD_SEA_TOO_TALL"), "too tall cloud sea blocks generation");
}

void WarVKPointLights() {
    using MapData::WarVKMapSettings;
    using MapData::WarVKPointLight;
    const auto parse = [](std::string_view text) {
        return MapData::ParseWarVKMapSettings(std::span(reinterpret_cast<const std::byte*>(text.data()), text.size()));
    };
    // 设置：每盏一行 light.point.<id>，按 id 升序写出，往返不变；不进 Preloader 设置指令。
    WarVKMapSettings settings;
    settings.pointLights = {WarVKPointLight{3, 128, -64.5, 200, 700, 1, 0.2, 0.1, 2}, WarVKPointLight{12, 0, 0, 50, 300, 0.5, 0.5, 1, 0}};
    const auto bytes = MapData::SerializeWarVKMapSettings(settings);
    Require(bytes.Succeeded() && std::string(reinterpret_cast<const char*>(bytes.value->data()), bytes.value->size())
        == "schema=1\ntiming=timer\nlight.point.3=128,-64.5,200,700,1,0.2,0.1,2\nlight.point.12=0,0,50,300,0.5,0.5,1,0\n",
        "point lights are one settings line each");
    const auto parsed = MapData::ParseWarVKMapSettings(*bytes.value);
    Require(parsed.Succeeded() && *parsed.value == settings && settings.HasCommands()
        && InitCommands(settings).value->empty(), "point lights round-trip and are not Preloader settings");
    const auto reordered = parse("schema=1\nlight.point.12=0,0,50,300,0.5,0.5,1,0\nlight.point.3=128,-64.5,200,700,1,0.2,0.1,2\n");
    Require(reordered.Succeeded() && *reordered.value == settings, "lines in any order read back sorted by id");
    Require(MapData::NextWarVKPointLightId(settings) == 13 && MapData::NextWarVKPointLightId({}) == 1, "next id follows the largest");
    // 命令文本：3 位小数；修改与删除用 d:<编辑器 id>。
    const auto light = LightCommands(settings.pointLights.front());
    Require(light.id == "3" && light.create == "warvk:v1;pointLight.create;r:128;r:-64.5;r:200;r:700;r:1;r:0.2;r:0.1;r:2"
        && light.position == "warvk:v1;pointLight.setPosition;d:3;r:128;r:-64.5;r:200"
        && light.color == "warvk:v1;pointLight.setColorIntensity;d:3;r:1;r:0.2;r:0.1;r:2"
        && light.radius == "warvk:v1;pointLight.setRadius;d:3;r:700"
        && light.destroy == "warvk:v1;pointLight.destroy;d:3", "point light command text");
    WarVKPointLight fine{1, 0.12345, 0, 0, 600.0004, 0.33333, 0, 0, 1};
    Require(LightCommands(fine).create == "warvk:v1;pointLight.create;r:0.123;r:0;r:0;r:600;r:0.333;r:0;r:0;r:1",
        "command numbers use three decimals");
    // 越界、缺项、id 不合规拒绝；第 17 盏拒绝，不截断。
    for (const auto* bad : {"schema=1\nlight.point.0=0,0,0,600,1,1,1,1\n", "schema=1\nlight.point.01=0,0,0,600,1,1,1,1\n",
             "schema=1\nlight.point.x=0,0,0,600,1,1,1,1\n", "schema=1\nlight.point.=0,0,0,600,1,1,1,1\n",
             "schema=1\nlight.point.1=0,0,0,600,1,1,1\n", "schema=1\nlight.point.1=0,0,0,0,1,1,1,1\n",
             "schema=1\nlight.point.1=0,0,0,600,1.5,1,1,1\n", "schema=1\nlight.point.1=0,0,0,600,1,1,1,-1\n",
             "schema=1\nlight.point.1=2000000,0,0,600,1,1,1,1\n", "schema=1\nlight.point.1=0,0,0,600,1,1,1,101\n"})
        Require(!parse(bad).Succeeded(), "malformed or out-of-range point light refused");
    WarVKMapSettings many;
    for (std::uint64_t id = 1; id <= 17; ++id) many.pointLights.push_back(WarVKPointLight{id});
    Require(!MapData::ValidateWarVKMapSettings(many).Succeeded(), "a 17th point light is refused");
    many.pointLights.pop_back();
    Require(MapData::ValidateWarVKMapSettings(many).Succeeded(), "16 point lights are accepted");
    std::swap(many.pointLights[0], many.pointLights[1]);
    Require(!MapData::ValidateWarVKMapSettings(many).Succeeded(), "point lights must be ordered by id");

    // JASS：点光在设置指令之后、天空模型之前，用 GetLocalizedHotkey 建，返回值只进局部变量、不存全局，照常记录结果码；
    // 没写点光阴影设置、也没有灯投影时不发引用它的命令。
    // 两条路径的新建文本逐字相同：联动整份发送时的新建条目，就是脚本里 GetLocalizedHotkey 的参数。
    WarVKMapSettings scripted = settings;
    scripted.sunDirection = MapData::WarVKSunDirection{0, 6};
    scripted.skyModel = "Sky\\Sea.mdx";
    Fixture fixture;
    Trigger::TriggerDocument triggers; Trigger::UiCatalog catalog;
    fixture.inputs.triggers = &triggers; fixture.inputs.catalog = &catalog;
    fixture.inputs.sections = {Script::WarVKScriptSectionFor(scripted)};
    const auto generated = GenerateMapScript(fixture.inputs);
    Require(generated.Succeeded(), "point light script generates");
    const auto& script = generated.text;
    // 联动的命令和脚本段出自同一份包里的 Lua（commandSet / scriptSection）。
    const auto commandSet = Plugins::WarVKPackageCommandSet(scripted);
    Require(commandSet.Succeeded() && commandSet.value, "package command set builds");
    const auto entries = Services::PlanWarVKLiveLinkPointLights({}, commandSet.value->pointLights, true);
    Require(entries.size() == 2 && entries[0].id == "3" && entries[1].id == "12", "live link creates each light under its editor id");
    const auto first = script.find("set audastraLight = GetLocalizedHotkey( \"" + entries[0].command + "\" )");
    const auto second = script.find("set audastraLight = GetLocalizedHotkey( \"" + entries[1].command + "\" )");
    const auto direction = script.find("call Preloader( \"warvk:v1;sun.setDirection;");
    const auto firstError = script.find("set AudastraWarVKErrors[2] = GetLocalizedHotkey( \"warvk:v1;system.lastErrorCode\" )");
    const auto secondError = script.find("set AudastraWarVKErrors[3] = GetLocalizedHotkey( \"warvk:v1;system.lastErrorCode\" )");
    const auto sky = script.find("call SetSkyModel( \"Sky\\\\Sea.mdx\" )");
    Require(direction != std::string::npos && first != std::string::npos && second != std::string::npos
        && direction < first && first < firstError && firstError < second && second < secondError && secondError < sky,
        "point lights follow the settings, record results and precede the sky model; text equals the live link create");
    Require(script.find("pointLight.create") != std::string::npos && script.find("AudastraWarVKPointLight") == std::string::npos,
        "created point light ids are not kept in globals");
    Require(script.find("local integer audastraLight = 0") != std::string::npos && script.find("audastraLightConfig") == std::string::npos
        && script.find("if audastraLight > 0 then") == std::string::npos && script.find("setShadow") == std::string::npos,
        "without point light config or shadows only the creates are written");
    // 只有点光时也写受管段（联动测试的副本由 MapScriptBuildRequest::omitWarVKObjects 去掉点光）。
    WarVKMapSettings lightsOnly; lightsOnly.pointLights = settings.pointLights;
    fixture.inputs.sections = {Script::WarVKScriptSectionFor(lightsOnly)};
    const auto onlyLights = GenerateMapScript(fixture.inputs);
    Require(onlyLights.Succeeded() && onlyLights.text.find("function AudastraWarVKInit") != std::string::npos,
        "point lights alone still write the managed function");
}

// 点光阴影设置（light.pointShadow）与投影（light.point 第 9 项）：设置往返；存图时第一盏建成的灯之后发一次
// setShadowConfig，勾了投影的灯发 setShadowEnabled，都引用 create 的返回值、大于 0 才发，结果码照记。
void WarVKPointLightShadows() {
    using MapData::WarVKMapSettings;
    using MapData::WarVKPointLight;
    const auto parse = [](std::string_view text) {
        return MapData::ParseWarVKMapSettings(std::span(reinterpret_cast<const std::byte*>(text.data()), text.size()));
    };
    WarVKMapSettings settings;
    settings.pointShadow = MapData::WarVKPointShadowConfig{512, 0.1};
    settings.pointLights = {WarVKPointLight{3, 128, -64.5, 200, 700, 1, 0.2, 0.1, 2},
        WarVKPointLight{5, 10, 20, 30, 400, 1, 1, 1, 1, true}, WarVKPointLight{12, 0, 0, 50, 300, 0.5, 0.5, 1, 0, true}};
    const auto bytes = MapData::SerializeWarVKMapSettings(settings);
    Require(bytes.Succeeded() && std::string(reinterpret_cast<const char*>(bytes.value->data()), bytes.value->size())
        == "schema=1\ntiming=timer\nlight.pointShadow=512,0.1\nlight.point.3=128,-64.5,200,700,1,0.2,0.1,2\n"
           "light.point.5=10,20,30,400,1,1,1,1,1\nlight.point.12=0,0,50,300,0.5,0.5,1,0,1\n",
        "point light config and shadow flags are written");
    const auto parsed = MapData::ParseWarVKMapSettings(*bytes.value);
    Require(parsed.Succeeded() && *parsed.value == settings, "point light config and shadow flags round-trip");
    const auto defaults = parse("schema=1\nlight.point.1=0,0,0,600,1,1,1,1\n");
    Require(defaults.Succeeded() && !defaults.value->pointShadow && !defaults.value->pointLights[0].castsShadow,
        "existing maps keep point lights disabled and not casting");
    for (const auto* bad : {"schema=1\nlight.pointShadow=100,0.05\n", "schema=1\nlight.pointShadow=4096,0.05\n",
             "schema=1\nlight.pointShadow=64,0.05\n", "schema=1\nlight.pointShadow=1024,11\n", "schema=1\nlight.pointShadow=1024,-1\n",
             "schema=1\nlight.pointShadow=1024\n", "schema=1\nlight.pointShadow=1024,0.05,1\n", "schema=1\nlight.pointShadow=1024.5,0.05\n",
             "schema=1\nlight.point.1=0,0,0,600,1,1,1,1,0\n", "schema=1\nlight.point.1=0,0,0,600,1,1,1,1,2\n",
             "schema=1\nlight.point.1=0,0,0,600,1,1,1,1,1,1\n"})
        Require(!parse(bad).Succeeded(), "malformed point light config or shadow flag refused");
    for (const std::uint32_t resolution : {128u, 256u, 512u, 1024u, 2048u}) {
        WarVKMapSettings sized; sized.pointShadow = MapData::WarVKPointShadowConfig{resolution, 10};
        Require(MapData::ValidateWarVKMapSettings(sized).Succeeded(), "powers of two 128..2048 and bias 10 accepted");
    }

    // 命令文本：引用部分 = head + id + tail；预览用的命令序列按存图顺序取 firstId 起的 id。
    {
        const auto state = CommandState(settings);
        auto casting = settings.pointLights.front(); casting.castsShadow = true;
        auto plain = casting; plain.castsShadow = false;
        Require(state.pointShadow && state.pointShadow->With("7") == "warvk:v1;pointLight.setShadowConfig;d:7;i:512;r:0.1"
            && LightCommands(casting).shadow.With("9") == "warvk:v1;pointLight.setShadowEnabled;d:9;b:1"
            && LightCommands(plain).shadow.With("9") == "warvk:v1;pointLight.setShadowEnabled;d:9;b:0",
            "object command text");
    }
    const auto sequence = PointLightInitCommands(settings, 1);
    Require(sequence == std::vector<std::string>{LightCommands(settings.pointLights[0]).create,
                "warvk:v1;pointLight.setShadowConfig;d:1;i:512;r:0.1", LightCommands(settings.pointLights[1]).create,
                "warvk:v1;pointLight.setShadowEnabled;d:2;b:1", LightCommands(settings.pointLights[2]).create,
                "warvk:v1;pointLight.setShadowEnabled;d:3;b:1"},
        "managed point light sequence: config after the first light, shadow after each casting light");

    Fixture fixture;
    Trigger::TriggerDocument triggers; Trigger::UiCatalog catalog;
    fixture.inputs.triggers = &triggers; fixture.inputs.catalog = &catalog;
    fixture.inputs.sections = {Script::WarVKScriptSectionFor(settings)};
    const auto generated = GenerateMapScript(fixture.inputs);
    Require(generated.Succeeded(), "point light shadow script generates");
    const auto& script = generated.text;
    const auto at = [&](std::string_view text, std::size_t from = 0) { return script.find(text, from); };
    const auto function = at("function AudastraWarVKInit takes nothing returns nothing");
    const auto lightLocal = at("local integer audastraLight = 0");
    const auto configLocal = at("local boolean audastraLightConfig = false");
    const auto protocol = at("set AudastraWarVKProtocol = ");
    Require(function < lightLocal && lightLocal < configLocal && configLocal < protocol && protocol != std::string::npos,
        "locals open the managed function");
    const std::string error = " = GetLocalizedHotkey( \"warvk:v1;system.lastErrorCode\" )";
    const std::string positive = "if audastraLight > 0 then";
    const std::string config = "call Preloader( \"warvk:v1;pointLight.setShadowConfig;d:\" + I2S(audastraLight) + \";i:512;r:0.1\" )";
    const std::string shadow = "call Preloader( \"warvk:v1;pointLight.setShadowEnabled;d:\" + I2S(audastraLight) + \";b:1\" )";
    std::vector<std::string> order;
    for (std::size_t i = 0; i < 3; ++i)
        order.push_back("set audastraLight = GetLocalizedHotkey( \"" + LightCommands(settings.pointLights[i]).create + "\" )");
    const std::vector<std::string> expected{order[0], "set AudastraWarVKErrors[0]" + error, positive, "if not audastraLightConfig then",
        config, "set AudastraWarVKErrors[1]" + error, "set audastraLightConfig = true", "endif", "endif",
        order[1], "set AudastraWarVKErrors[2]" + error, positive, "if not audastraLightConfig then", config,
        "set AudastraWarVKErrors[3]" + error, "set audastraLightConfig = true", "endif", shadow, "set AudastraWarVKErrors[4]" + error, "endif",
        order[2], "set AudastraWarVKErrors[5]" + error, positive, "if not audastraLightConfig then", config,
        "set AudastraWarVKErrors[6]" + error, "set audastraLightConfig = true", "endif", shadow, "set AudastraWarVKErrors[7]" + error, "endif",
        "endfunction"};
    std::size_t cursor = protocol;
    for (const auto& line : expected) {
        const auto found = at(line, cursor);
        Require(found != std::string::npos, "managed point light line in order: " + line);
        cursor = found + line.size();
    }
    Require(script.find("audastraLight", at("endfunction", protocol)) == std::string::npos, "the id stays local to the function");
}

} // namespace

int main() {
    try {
        War3Map::Testing::UseWarVKLuaFromSource();
        OwnedFactsAndDeterministicOrder();
        EmptyAndPlayerProfiles();
        FixedModeZeroPreservesOwnedPlacementsAndSymbols();
        BoundsAndStrings();
        SourceBindingAndQueryFailures();
        RefusesUnimplementedDataWithoutLosingRecords();
        SoundSentinelsAndNonFiniteValues();
        RegionAmbientSoundInitialization();
        WarVKManagedInitialization();
        WarVKSunHoldAndCloudSea();
        WarVKPointLights();
        WarVKPointLightShadows();
        std::cout << "Map initialization plan: owned facts, ordering, identity and refusal tests passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Map initialization plan test failure: " << error.what() << '\n';
        return 1;
    }
}
