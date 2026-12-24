#pragma once

#include "War3MapCore/Collab/MapItems.h"
#include "War3MapCore/MapData/PlacementEditing.h"
#include "War3MapCore/MapData/TerrainEditing.h"
#include "War3MapCore/Text/TextUtil.h"

#include <bit>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

// 联机测试用的一张原创小地图：设置、单位、装饰物、区域、镜头、声音和共用文字各有几条，一块地形，以及对它们的随机修改。
namespace CollabTest {
using namespace War3Map;
using namespace War3Map::MapData;

template <class T> void AddMember(std::vector<MapArchiveMember>& members, const char* name, const T& file) {
    auto bytes = file.Serialize();
    if (!bytes.Succeeded()) throw std::runtime_error(std::string("write ") + name + ": " + (bytes.diagnostics.empty() ? "?" : bytes.diagnostics.front().message));
    members.push_back({name, std::move(*bytes.value)});
}

inline MapDocument MakeMap(std::size_t units, std::size_t doodads) {
    MapSettings settings;
    settings.formatVersion = 25;
    settings.mapName = "TRIGSTR_001"; settings.author = "Sample"; settings.description = "Made for tests"; settings.recommendedPlayers = "Any";
    settings.cameraBounds = {-2000, -2000, 2000, 2000, -2000, 2000, 2000, -2000};
    settings.playableWidth = settings.playableHeight = 32;
    settings.flags = 0x80; settings.tileset = 'L';
    for (int i = 0; i < 3; ++i) {
        MapPlayerSettings player;
        player.number = i; player.controller = i == 2 ? 2 : 1; player.race = i % 4 + 1; player.name = "Player " + std::to_string(i + 1);
        player.startX = -512.0f + 512.0f * static_cast<float>(i); player.startY = 256;
        settings.players.push_back(player);
    }
    settings.forces = {{0, 0xffffffffu, "Force"}};
    settings.custom.emplace();

    UnitPlacements unitFile;
    DoodadPlacements doodadFile;
    for (std::size_t i = 0; i < units; ++i) {
        UnitPlacement unit;
        unit.rawcode = i < 3 ? "sloc" : i % 5 == 0 ? "Hpal" : "hfoo";
        unit.creationId = static_cast<std::int32_t>(i);
        unit.owner = i < 3 ? static_cast<std::int32_t>(i) : static_cast<std::int32_t>(i % 3);
        unit.position = i < 3 ? std::array{settings.players[i].startX, settings.players[i].startY, 0.0f}
            : std::array{static_cast<float>(i % 40) * 32.0f, static_cast<float>(i / 40) * 32.0f, 0.0f};
        unit.scale = {1, 1, 1}; unit.flags = 2; unit.targetAcquisition = -1; unit.heroLevel = 1; unit.gold = 12500;
        unitFile.units.push_back(std::move(unit));
    }
    for (std::size_t i = 0; i < doodads; ++i) {
        DoodadPlacement doodad;
        doodad.rawcode = i % 7 == 0 ? "ATtr" : "LTlt";
        doodad.variation = static_cast<std::int32_t>(i % 3);
        doodad.creationId = static_cast<std::int32_t>(i);
        doodad.position = {static_cast<float>(i % 60) * 32.0f - 900.0f, static_cast<float>(i / 60 % 60) * 32.0f - 900.0f, 0};
        doodad.scale = {1, 1, 1}; doodad.flags = 2;
        doodadFile.doodads.push_back(std::move(doodad));
    }
    for (int i = 0; i < 6; ++i) doodadFile.specialDoodads.push_back({i % 2 ? "ZZca" : "ZZcb", i % 3, {4 + 3 * (i / 2), 9}});
    RegionsDocument regions;
    CamerasDocument cameras;
    SoundsDocument sounds;
    for (int i = 0; i < 4; ++i) {
        RegionRecord region{};
        region.left = static_cast<float>(i) * 128.0f; region.right = region.left + 96; region.top = 96;
        region.name = "Area" + std::to_string(i); region.creationNumber = i; region.colorBgra = {255, 128, 128, 255};
        regions.entries.push_back(region);
        CameraRecord camera{};
        camera.targetX = static_cast<float>(i) * 64.0f; camera.targetDistance = 1650; camera.angleOfAttack = 304; camera.fieldOfView = 70; camera.farClippingPlane = 5000;
        camera.name = "View" + std::to_string(i);
        cameras.entries.push_back(camera);
        SoundRecord sound{};
        sound.name = "Tone" + std::to_string(i); sound.filePath = "Sound\\Sample" + std::to_string(i) + ".wav"; sound.eaxSetting = "DefaultEAXON";
        sound.volume = 127; sound.pitch = 1; sound.fadeInRate = sound.fadeOutRate = 10;
        sounds.entries.push_back(sound);
    }
    regions.entries[1].ambientSound = "gg_snd_Tone1";
    StringTableDocument strings;
    for (const auto* text : {"Sample map", "Hello there", "Second line\r\nThird line"}) (void)strings.AddString(text);

    std::vector<MapArchiveMember> members;
    AddMember(members, "war3map.w3i", settings);
    AddMember(members, "war3mapUnits.doo", unitFile);
    AddMember(members, "war3map.doo", doodadFile);
    AddMember(members, "war3map.w3r", regions);
    AddMember(members, "war3map.w3c", cameras);
    AddMember(members, "war3map.w3s", sounds);
    AddMember(members, "war3map.wts", strings);
    return MapDocument::FromMembers(members);
}
inline const MapDocument& StartMap() {
    static const auto map = MakeMap(16, 20);
    return map;
}

// 同一张图，有两个单位共用一个编号，两件装饰物也是。
inline const MapDocument& RepeatedMap() {
    static const auto map = [] {
        std::vector<MapArchiveMember> members;
        for (std::size_t kind = 0; kind < 7; ++kind) for (const auto& source : StartMap().Member(static_cast<MapDataKind>(kind)).sources) members.push_back(source);
        auto units = *StartMap().Units();
        auto doodads = *StartMap().Doodads();
        units.units[9].creationId = units.units[8].creationId;
        doodads.doodads[5].creationId = doodads.doodads[4].creationId;
        for (auto& member : members) {
            if (member.name == "war3mapUnits.doo") member.data = *units.Serialize().value;
            if (member.name == "war3map.doo") member.data = *doodads.Serialize().value;
        }
        auto made = MapDocument::FromMembers(members);
        if (!OnlyRepeatedPlacements(made.Member(MapDataKind::Units)) || !OnlyRepeatedPlacements(made.Member(MapDataKind::Doodads))) throw std::runtime_error("shared numbers");
        return made;
    }();
    return map;
}

// 一块有高台、有水、两种贴图的地；通行数据里已经有几格限制。
struct GroundFiles { std::vector<std::byte> terrain, pathing; };
inline GroundFiles MakeGround(std::uint32_t columns, std::uint32_t rows) {
    GroundFiles files;
    const auto add = [](std::vector<std::byte>& bytes, std::uint32_t value, int count) { for (int i = 0; i < count; ++i) bytes.push_back(static_cast<std::byte>(value >> (8 * i))); };
    const auto text = [](std::vector<std::byte>& bytes, std::string_view word) { for (const char c : word) bytes.push_back(static_cast<std::byte>(c)); };
    auto& ground = files.terrain;
    text(ground, "W3E!"); add(ground, 11, 4); text(ground, "L"); add(ground, 0, 4);
    add(ground, 2, 4); text(ground, "LdrtLgrs"); add(ground, 2, 4); text(ground, "CLdiCLgr"); add(ground, columns + 1, 4); add(ground, rows + 1, 4);
    for (const auto size : {columns, rows}) add(ground, std::bit_cast<std::uint32_t>(-64.0f * static_cast<float>(size)), 4);
    for (std::uint32_t y = 0; y <= rows; ++y) for (std::uint32_t x = 0; x <= columns; ++x) {
        const bool high = x * 4 > columns * 3 && y * 2 > rows, water = x * 5 < columns && y * 3 < rows;
        add(ground, 8192 + (x * 7 + y * 3) % 40, 2); add(ground, 8192, 2);
        add(ground, (x / 3 + y / 5) % 2 | (water ? 0x40 : 0), 1); add(ground, (x * y) % 16, 1); add(ground, (high ? 3 : 2) | (x % 2) << 4, 1);
    }
    auto& cells = files.pathing;
    text(cells, "MP3W"); add(cells, 0, 4); add(cells, columns * 4, 4); add(cells, rows * 4, 4);
    for (std::uint32_t i = 0; i < columns * rows * 16; ++i) add(cells, i % 97 == 5 ? 0x0a : i % 61 == 7 ? 0x42 : 0x40, 1);
    return files;
}
inline void AttachGround(MapDataEditSession& session, const GroundFiles& files) {
    if (!session.AttachTerrain(files.terrain).Succeeded() || !session.AttachPathing(files.pathing).Succeeded()) throw std::runtime_error("attach ground");
}
inline const GroundFiles& StartGround() {
    static const auto ground = MakeGround(40, 32);
    return ground;
}

// 当前内容上不违反编辑器规则的一次随机修改；做不成就跳过。返回用在触发器里的名称，没有时为空。
class MapEditing {
public:
    MapEditing(MapDataEditSession& session, std::mt19937& random) : session_(session), random_(random), map_(session.SharedSnapshot()) {}
    void Edit() {
        if (session_.Terrain() && Pick(3) == 0) return Ground();
        switch (Pick(14)) {
        case 0: case 1: case 2: Units(); break;
        case 3: case 4: Doodads(); break;
        case 5: case 6: Regions(); break;
        case 7: case 8: Cameras(); break;
        case 9: case 10: Sounds(); break;
        case 11: Strings(); break;
        default: Settings();
        }
    }
    [[nodiscard]] std::string AnyName() {
        std::vector<std::string> names;
        for (const auto& row : map_->Regions()->entries) names.push_back("gg_rct_" + War3Map::Text::ObjectScriptName(row.name));
        for (const auto& row : map_->Cameras()->entries) names.push_back("gg_cam_" + War3Map::Text::ObjectScriptName(row.name));
        for (const auto& row : map_->Sounds()->entries) names.push_back("gg_snd_" + War3Map::Text::ObjectScriptName(row.name));
        return names.empty() ? std::string{} : names[random_() % names.size()];
    }

    // 一笔地形。
    void Ground() {
        const auto header = session_.Terrain()->header;
        const TerrainStrokePoint at{header.offset[0] + 128.0 * Pick(static_cast<int>(header.width)), header.offset[1] + 128.0 * Pick(static_cast<int>(header.height))};
        static const char* const textures[]{"Ldrt", "Lgrs", "Lrok", "Ldrg", "Lgrd"};
        TerrainBrush brush;
        brush.radius = static_cast<std::uint32_t>(Pick(4)); brush.seed = random_(); brush.value = Pick(3) != 0; brush.strength = static_cast<float>(8 + Pick(40));
        switch (Pick(15)) {
        case 0: case 1: case 2: brush.groundTexture = textures[Pick(5)]; break;
        case 3: brush.kind = TerrainBrushKind::Blight; break;
        case 4: brush.kind = TerrainBrushKind::Raise; break;
        case 5: brush.kind = TerrainBrushKind::Lower; break;
        case 6: brush.kind = TerrainBrushKind::Smooth; brush.strength = 0.5f; break;
        case 7: brush.kind = TerrainBrushKind::Noise; break;
        case 8: brush.kind = TerrainBrushKind::CliffLevel; brush.levelDelta = Pick(3) - 1; brush.cliffTexture = static_cast<std::uint8_t>(Pick(2)); break;
        case 9: brush.kind = TerrainBrushKind::WaterHeight; brush.waterHeight = static_cast<float>(Pick(64)); break;
        case 10: brush.kind = TerrainBrushKind::RemoveWater; break;
        case 11: case 12: brush.kind = TerrainBrushKind::PathingRestriction; brush.pathingRestrictions = static_cast<std::uint8_t>(2 << Pick(3)); break;
        case 13: (void)session_.EditTerrainTextureSlot(TerrainTextureTable::Ground, static_cast<std::uint32_t>(Pick(static_cast<int>(header.groundTilesets.size()))), textures[Pick(5)]); return;
        default: {
            TerrainContentPatch patch;
            patch.specialDoodads = map_->Doodads()->specialDoodads;
            if (auto* piece = Any(*patch.specialDoodads)) patch.specialDoodads->erase(patch.specialDoodads->begin() + (piece - patch.specialDoodads->data()));
            (void)session_.ApplyTerrainContent(patch);
            return;
        }
        }
        (void)session_.EditTerrain(brush, std::span(&at, 1), Pick(2) != 0);
    }

private:
    int Pick(int count) { return static_cast<int>(random_() % static_cast<unsigned>(count)); }
    float Place() { return static_cast<float>(Pick(120) - 60) * 16.0f; }
    template <class Rows> auto* Any(Rows& rows) { return rows.empty() ? nullptr : &rows[random_() % rows.size()]; }
    template <class Rows> static std::int32_t Highest(const Rows& rows) { std::int32_t highest = -1; for (const auto& row : rows) highest = (std::max)(highest, row.creationId); return highest; }
    template <class Rows> static bool Taken(const Rows& rows, const std::string& name) { return std::ranges::any_of(rows, [&](const auto& row) { return row.name == name; }); }

    void Units() {
        auto file = *map_->Units();
        auto* unit = Any(file.units);
        if (!unit) return;
        const bool start = unit->rawcode == "sloc";
        switch (Pick(9)) {
        case 0: case 1: {
            if (start) break;
            auto copy = *unit;
            copy.creationId = *map_->Numbers().After(Highest(file.units));
            copy.position[0] += 64;
            file.units.push_back(std::move(copy));
            break;
        }
        case 2: if (!start) file.units.erase(file.units.begin() + (unit - file.units.data())); break;
        case 3: if (!start) unit->owner = Pick(3); break;
        case 4: if (!start) { unit->hitPoints = Pick(3) ? Pick(100) : -1; unit->mana = Pick(100); } break;
        case 5: if (!start) { if (unit->inventory.empty()) unit->inventory.push_back({Pick(6), "ratf"}); else unit->inventory.clear(); } break;
        case 6: if (!start) { unit->itemSets.clear(); unit->itemSets.push_back({{{"ratf", 50}, {"rde1", 50}}}); } break;
        default: unit->position = {Place(), Place(), 0};
        }
        (void)session_.EditUnits(file);
    }
    void Doodads() {
        auto file = *map_->Doodads();
        auto* doodad = Any(file.doodads);
        if (!doodad) return;
        switch (Pick(5)) {
        case 0: {
            auto copy = *doodad;
            copy.creationId = *map_->Numbers().After(Highest(file.doodads));
            file.doodads.push_back(std::move(copy));
            break;
        }
        case 1: file.doodads.erase(file.doodads.begin() + (doodad - file.doodads.data())); break;
        case 2: doodad->rotation = static_cast<float>(Pick(60)) / 10.0f; break;
        case 3: doodad->rawcode = Pick(2) ? "ATtr" : "LTlt"; break;
        default: doodad->position = {Place(), Place(), 0};
        }
        (void)session_.EditPlacements(nullptr, &file);
    }
    void Regions() {
        auto file = *map_->Regions();
        auto* region = Any(file.entries);
        const auto name = "Area" + std::to_string(Pick(9));
        switch (Pick(6)) {
        case 0: case 1: {
            if (Taken(file.entries, name)) return;
            RegionRecord added{};
            added.right = added.top = 64; added.name = name; added.creationNumber = *NextRegionNumber(*map_);
            file.entries.push_back(added);
            break;
        }
        case 2: if (region) file.entries.erase(file.entries.begin() + (region - file.entries.data())); break;
        case 3: if (region && !Taken(file.entries, name)) region->name = name; break;
        case 4: if (region) region->ambientSound = Pick(2) ? "" : "gg_snd_Tone" + std::to_string(Pick(6)); break;
        default: if (region) { region->left = Place(); region->right = region->left + 128; }
        }
        (void)session_.EditRegions(file);
    }
    template <class File, class Change> bool Table(File& file, const char* prefix, Change change) {
        auto* row = Any(file.entries);
        const auto name = prefix + std::to_string(Pick(9));
        switch (Pick(6)) {
        case 0: case 1: {
            if (!row || Taken(file.entries, name)) return false;
            auto added = *row;
            added.name = name;
            file.entries.push_back(added);
            return true;
        }
        case 2: if (row && file.entries.size() > 1) file.entries.erase(file.entries.begin() + (row - file.entries.data())); return true;
        case 3: if (row && !Taken(file.entries, name)) row->name = name; return true;
        default: if (row) change(*row); return true;
        }
    }
    void Cameras() {
        auto file = *map_->Cameras();
        if (Table(file, "View", [&](CameraRecord& row) { if (Pick(2)) row.targetX = Place(); else row.rotation = static_cast<float>(Pick(360)); })) (void)session_.EditCameras(file);
    }
    void Sounds() {
        auto file = *map_->Sounds();
        if (Table(file, "Tone", [&](SoundRecord& row) { if (Pick(2)) row.volume = Pick(128); else row.pitch = 1.0f + static_cast<float>(Pick(8)) / 8.0f; })) (void)session_.EditSounds(file);
    }
    void Strings() {
        auto file = *map_->Strings();
        if (auto* row = Any(file.entries); row && Pick(3)) row->value = "Text " + std::to_string(Pick(90));
        else (void)file.AddString("Added " + std::to_string(Pick(90)));
        (void)session_.EditStrings(file);
    }
    void Settings() {
        auto settings = *map_->Settings();
        auto* player = Any(settings.players);
        switch (Pick(9)) {
        case 0: settings.author = "Author " + std::to_string(Pick(9)); break;
        case 1: settings.description = "About " + std::to_string(Pick(9)); break;
        case 2: case 3: settings.flags ^= 1u << Pick(16); break;
        case 4: if (player) player->name = "Name " + std::to_string(Pick(9)); break;
        case 5: if (player) { player->startX = Place(); player->startY = Place(); } break;
        case 6: settings.environment.fogStart = Place(); settings.environment.fogEnd = settings.environment.fogStart + 500; break;
        case 7: if (settings.custom) settings.custom->techRestrictions.push_back({1u << Pick(3), {std::byte{'h'}, std::byte{'f'}, std::byte{'o'}, std::byte{'o'}}}); break;
        default: settings.loadingScreen.title = "Title " + std::to_string(Pick(9));
        }
        (void)session_.EditSettings(settings);
    }
    MapDataEditSession& session_;
    std::mt19937& random_;
    std::shared_ptr<const MapDocument> map_;
};

} // namespace CollabTest
