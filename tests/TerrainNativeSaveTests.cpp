#include "War3MapCore/Hash.h"
#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/MapData/MapDataEditSession.h"
#include "War3MapCore/MapData/TerrainEditInspection.h"
#include "War3MapCore/MapData/TerrainPatchCodec.h"
#include "War3MapCore/MapData/TerrainPathingResources.h"
#include "War3MapCore/MapData/TerrainSavePlan.h"

#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <iostream>
#include <stdexcept>

namespace {
using namespace War3Map;
using namespace War3Map::MapData;
using Bytes = std::vector<std::byte>;
void Require(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
void Check(Status status) {
    if (status.Succeeded()) return;
    std::string message;
    for (const auto& diagnostic : status.diagnostics) message += diagnostic.code + ": " + diagnostic.message + "\n";
    throw std::runtime_error(message);
}
template<class T> T Take(Result<T> result) {
    if (!result.Succeeded() || !result.value) { Check({result.diagnostics}); throw std::runtime_error("missing result"); }
    return std::move(*result.value);
}
Bytes Text(std::string_view text) {
    return {reinterpret_cast<const std::byte*>(text.data()), reinterpret_cast<const std::byte*>(text.data() + text.size())};
}

struct Fixture {
    std::filesystem::path directory;
    std::filesystem::path gameRoot;
    std::vector<MapArchiveMember> members;
    std::unique_ptr<MapArchiveSession> archive;
    std::unique_ptr<MapDataEditSession> edits;
    const TerrainStrokePoint point{512, 512};
    explicit Fixture(bool wet = true) {
        static std::atomic<unsigned> sequence{0};
        directory = std::filesystem::temp_directory_path() / ("Audastra-native-terrain-save-"
            + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64()) + "-" + std::to_string(sequence++));
        Require(std::filesystem::create_directory(directory), "create private native save fixture");
        TerrainGridSnapshot terrain;
        terrain.header.width = terrain.header.height = 9; terrain.header.mainTileset = 'L';
        terrain.header.groundTilesets = {"Tg01", "Tg02"}; terrain.header.cliffTilesets = {"Cl01"};
        terrain.vertices.resize(81);
        for (auto& vertex : terrain.vertices) {
            vertex.groundHeightRaw = 8192; vertex.waterHeightAndFlagsRaw = 8192 + 48 * 4;
            vertex.textureAndFlagsRaw = wet ? 0x40 : 0; vertex.cliffAndLayerRaw = 2;
        }
        RefreshTerrainDerived(terrain, 0, 0, 9, 9);
        Bytes pathing = Text("MP3W");
        for (auto value : {0u, 32u, 32u}) for (unsigned shift = 0; shift < 32; shift += 8)
            pathing.push_back(static_cast<std::byte>((value >> shift) & 255));
        // 独立的平地/浅水六mode预期，不调用待测生成器制造原始WPM。
        pathing.resize(16 + 32 * 32, wet ? std::byte{0x19} : std::byte{0x51});
        MapSettings settings;
        settings.formatVersion = 25; settings.custom.emplace();
        settings.tileset = 'L'; settings.playableWidth = settings.playableHeight = 8;
        settings.flags |= 0x400; // 由地图边距和实际CameraMargins生成范围。
        DoodadPlacements doodads;
        UnitPlacements units;
        UnitPlacement unit; unit.rawcode = "u001"; unit.creationId = 1;
        unit.position = {512, 512, 0}; unit.scale = {1, 1, 1}; unit.flags = 2; units.units.push_back(unit);
        members = {{"war3map.w3e", Take(SerializeMapTerrain(terrain))}, {"war3map.wpm", std::move(pathing)},
            {"war3map.w3i", Take(settings.Serialize())}, {"war3map.doo", Take(doodads.Serialize())},
            {"war3mapUnits.doo", Take(units.Serialize())}, {"war3mapMap.tga", Text("preserved author image")},
            {"TerrainArt/Terrain.slk", Text("ID;PWXL;N;E\nB;X4;Y3;D0\n"
                "C;X1;Y1;K\"tileID\"\nC;X2;K\"walkable\"\nC;X3;K\"flyable\"\nC;X4;K\"buildable\"\n"
                "C;X1;Y2;K\"Tg01\"\nC;X2;K1\nC;X3;K1\nC;X4;K1\n"
                "C;X1;Y3;K\"Tg02\"\nC;X2;K0\nC;X3;K1\nC;X4;K1\nE\n")},
            {"TerrainArt/Water.slk", Text("ID;PWXL;N;E\nB;X3;Y2;D0\nC;X1;Y1;K\"waterID\"\n"
                "C;X2;K\"height\"\nC;X3;K\"impassable\"\nC;X1;Y2;K\"LSha\"\nC;X2;K0\nC;X3;K0\nE\n")},
            {"UI/MiscData.txt", Text("[Water]\nDeepLevelPathing=64\n[CameraMargins]\nLeft=0\nRight=0\nBottom=0\nTop=0\n")},
            {"UI/WorldEditData.txt", Text("[Other]\nValue=1\n")}};
        Open();
    }
    ~Fixture() { std::error_code error; std::filesystem::remove_all(directory, error); }
    void Open(std::string name = "source.w3x") {
        archive = std::make_unique<MapArchiveSession>(Take(MapArchiveSession::Open(
            Take(WriteVerifiedArchive(directory / name, members)).path)));
        edits = std::make_unique<MapDataEditSession>(MapDocument::FromMembers(members));
        Check(edits->AttachTerrain(members[0].data)); Check(edits->AttachPathing(members[1].data));
    }
    TerrainBrush Water() const {
        TerrainBrush brush; brush.kind = TerrainBrushKind::WaterHeight; brush.radius = 0; brush.waterHeight = 80;
        return brush;
    }
    void Paint(const TerrainBrush& brush) { Take(edits->EditTerrain(brush, std::span(&point, 1), false)); }
    TerrainSavePlan Plan() const { return Take(TerrainSavePlan::PrepareForSave(*archive, *edits, gameRoot)); }
    void Save(const char* name, bool expectRebuild = true) {
        const auto plan = Plan(); Check(plan.SaveGate());
        Require(plan.RebuiltPathing() == expectRebuild, "correct native rebuild path");
        auto output = edits->Replacements(); Check(plan.InstallPathingOutput(*edits, output));
        Check(plan.VerifyForSave(*edits, archive->SourceSha256(), output));
        auto saved = Take(MapArchiveSession::Open(Take(archive->SaveCandidate(directory / name, output)).path));
        Check(plan.VerifyReadback(saved)); Check(plan.CommitSaved(*edits, MapDocument::FromArchive(saved)));
        Require(!edits->IsDirty(), "actual output becomes the new clean session baseline");
        Require(Take(saved.ReadMember("war3mapMap.tga")) == members[5].data, "custom minimap is preserved");
        archive = std::make_unique<MapArchiveSession>(std::move(saved));
    }
};

// 来源通行的第一格多出一位：照样能存，那一位留着，其余和来源干净时写出来的一样；日志写明有几格、第一格在哪。
void ForeignBitIsKept(const TerrainSavePlan& plan, const MapDataEditSession& edits, Bytes expected) {
    Check(plan.SaveGate());
    Require(plan.RebuiltPathing() && std::any_of(plan.Diagnostics().begin(), plan.Diagnostics().end(), [](const auto& diagnostic) {
        const auto says = [&](const char* text) { return diagnostic.message.find(text) != std::string::npos; };
        return diagnostic.code == "TERRAIN_PATHING_SOURCE_KEPT" && says("有 1 格") && says("第一格(0,0)")
            && says("世界中心=(16.000000,16.000000)") && says("来源=") && says("重建=") && says("已保存的限制=");
    }), "one source bit that no rule explains is kept and reported with its exact cell");
    auto output = edits.Replacements(); Check(plan.InstallPathingOutput(edits, output));
    const auto pathing = std::find_if(output.begin(), output.end(), [](const auto& member) { return member.name == "war3map.wpm"; });
    expected[16] ^= std::byte{0x04};
    Require(pathing != output.end() && pathing->data == expected, "everything around the kept bit is written as from a clean source");
}

void ExistingDryRampRemovalSavesAndRebasesUndoRedo() {
    Fixture f(false);
    auto terrain = *Take(ParseMapTerrain(f.members[0].data)).Snapshot();
    for (std::size_t y = 0; y < 9; ++y) for (std::size_t x = 0; x < 9; ++x)
        terrain.vertices[y * 9 + x].cliffAndLayerRaw = x <= 3 ? 3 : 2;
    for (const auto x : {3u, 4u, 5u}) terrain.vertices[4 * 9 + x].textureAndFlagsRaw = 0x10;
    RefreshTerrainDerived(terrain, 0, 0, 9, 9);
    f.members[0].data = Take(SerializeMapTerrain(terrain));
    // 原始单排三点坡道只有一个R角；x=4地格在y=3/4因此额外阻断。
    // x=3是贯穿全图的原悬崖。完整WPM字面预期不调用分类器或生成器。
    for (std::size_t y = 0; y < 32; ++y) for (std::size_t x = 0; x < 32; ++x) {
        const bool blocked = x / 4 == 3 || (x / 4 == 4 && (y / 4 == 3 || y / 4 == 4));
        f.members[1].data[16 + y * 32 + x] = blocked ? std::byte{0xdb} : std::byte{0x51};
    }
    for (auto& member : f.members) if (member.name == "UI/MiscData.txt") {
        const auto max = Text("[Terrain]\nMaxHeight=1408\n"); // 实际M=13，不能默认14。
        member.data.insert(member.data.end(), max.begin(), max.end());
    }
    f.gameRoot = f.directory / "game";
    Require(std::filesystem::create_directory(f.gameRoot), "private dry ramp optional-profile source");
    Take(WriteVerifiedArchive(f.gameRoot / "war3.mpq", std::vector<MapArchiveMember>{{"fixture.txt", Text("original dry ramp fixture")}}));
    f.Open("dry-ramp-source.w3x");
    const auto originalTerrain = f.members[0].data, originalWpm = f.members[1].data;
    auto removedTerrain = terrain;
    for (const auto x : {3u, 4u, 5u}) removedTerrain.vertices[4 * 9 + x].textureAndFlagsRaw = 0;
    const auto expectedTerrain = Take(SerializeMapTerrain(removedTerrain));
    auto expectedWpm = originalWpm;
    for (std::size_t y = 12; y < 20; ++y) for (std::size_t x = 16; x < 20; ++x)
        expectedWpm[16 + y * 32 + x] = std::byte{0x51};
    TerrainBrush brush; brush.kind = TerrainBrushKind::Ramp; brush.value = false;
    const TerrainStrokePoint point{3.5 * 128, 4 * 128};
    Take(f.edits->EditTerrain(brush, std::span(&point, 1), false));
    Require(!f.edits->VerifyTerrainPathingForSave().Succeeded(), "ramp-bit change cannot pass the old preservation-only gate");
    f.Save("dry-ramp-removed.w3x");
    Require(Take(f.archive->ReadMember("war3map.w3e")) == expectedTerrain
        && Take(f.archive->ReadMember("war3map.wpm")) == expectedWpm,
        "normal native save writes complete independent W3E and WPM after ramp removal");
    Require(f.edits->Undo(), "undo saved dry ramp removal"); f.Save("dry-ramp-restored.w3x");
    Require(Take(f.archive->ReadMember("war3map.w3e")) == originalTerrain
        && Take(f.archive->ReadMember("war3map.wpm")) == originalWpm,
        "save after undo restores every old ramp and WPM byte from the rebased source");
    Require(f.edits->Redo(), "redo saved dry ramp removal"); f.Save("dry-ramp-redone.w3x");
    Require(Take(f.archive->ReadMember("war3map.w3e")) == expectedTerrain
        && Take(f.archive->ReadMember("war3map.wpm")) == expectedWpm,
        "save after redo regenerates the same complete bytes against the second saved baseline");
    auto foreignMembers = f.members; foreignMembers[1].data[16] ^= std::byte{0x04};
    const auto foreignArchive = Take(MapArchiveSession::Open(Take(WriteVerifiedArchive(f.directory / "dry-ramp-foreign.w3x", foreignMembers)).path));
    MapDataEditSession foreignEdits(MapDocument::FromMembers(foreignMembers));
    Check(foreignEdits.AttachTerrain(foreignMembers[0].data)); Check(foreignEdits.AttachPathing(foreignMembers[1].data));
    Take(foreignEdits.EditTerrain(brush, std::span(&point, 1), false));
    ForeignBitIsKept(Take(TerrainSavePlan::PrepareForSave(foreignArchive, foreignEdits, f.gameRoot)), foreignEdits, expectedWpm);
}

void ExistingWetRampSavesAndRebasesExactUndoRedo() {
    Fixture f(false);
    auto terrain = *Take(ParseMapTerrain(f.members[0].data)).Snapshot();
    for (std::size_t y = 0; y < 9; ++y) for (std::size_t x = 0; x < 9; ++x)
        terrain.vertices[y * 9 + x].cliffAndLayerRaw = x <= 3 ? 3 : 2;
    for (const auto x : {3u, 4u, 5u}) terrain.vertices[4 * 9 + x].textureAndFlagsRaw = 0x10;
    for (const auto at : {40u, 80u}) {
        terrain.vertices[at].textureAndFlagsRaw |= 0x40;
        terrain.vertices[at].waterHeightAndFlagsRaw = 8192 + 80 * 4;
    }
    RefreshTerrainDerived(terrain, 0, 0, 9, 9);
    f.members[0].data = Take(SerializeMapTerrain(terrain));
    // 中心R的G=64，W=80只浅水；远角非坡道G=0，W=80是深水。
    // 三点单排坡道有一个R角，Qx=4且Qy=3/4仍阻断，Qx=3原悬崖贯穿全图。
    for (std::size_t y = 0; y < 32; ++y) for (std::size_t x = 0; x < 32; ++x) {
        const bool blocked = x / 4 == 3 || (x / 4 == 4 && (y / 4 == 3 || y / 4 == 4));
        f.members[1].data[16 + y * 32 + x] = x >= 30 && y >= 30 ? std::byte{0x1b}
            : blocked ? std::byte{0xdb} : std::byte{0x51};
    }
    for (auto& member : f.members) if (member.name == "UI/MiscData.txt") {
        const auto maximum = Text("[Terrain]\nMaxHeight=1408\n");
        member.data.insert(member.data.end(), maximum.begin(), maximum.end());
    }
    f.gameRoot = f.directory / "game";
    Require(std::filesystem::create_directory(f.gameRoot), "private wet ramp optional-profile source");
    Take(WriteVerifiedArchive(f.gameRoot / "war3.mpq", std::vector<MapArchiveMember>{{"fixture.txt", Text("original wet ramp fixture")}}));
    f.Open("wet-ramp-source.w3x");
    const auto sourcePath = f.archive->SourcePath();
    const auto sourceSha = Take(Sha256File(sourcePath));
    const auto originalTerrain = f.members[0].data, originalWpm = f.members[1].data;
    auto expectedTerrain = terrain; expectedTerrain.vertices[40].waterHeightAndFlagsRaw = 8192 + 128 * 4;
    const auto expectedWire = Take(SerializeMapTerrain(expectedTerrain));
    auto expectedWpm = originalWpm;
    // 最近顶点N=(4,4)覆盖4×4通行格，跨越四个Q；128==G64+Deep64，因此全部变深水。
    for (std::size_t y = 14; y < 18; ++y) for (std::size_t x = 14; x < 18; ++x)
        expectedWpm[16 + y * 32 + x] = std::byte{0x1b};
    auto brush = f.Water(); brush.waterHeight = 128; f.Paint(brush);
    f.Save("wet-ramp-deep.w3x");
    Require(Take(f.archive->ReadMember("war3map.w3e")) == expectedWire
        && Take(f.archive->ReadMember("war3map.wpm")) == expectedWpm,
        "normal save writes independent complete wet-ramp W3E and nearest-vertex WPM threshold output");
    Require(f.edits->Undo(), "undo saved wet-ramp water height"); f.Save("wet-ramp-restored.w3x");
    Require(Take(f.archive->ReadMember("war3map.w3e")) == originalTerrain
        && Take(f.archive->ReadMember("war3map.wpm")) == originalWpm,
        "saved undo uses the restored complete ramp snapshot and recovers every source W3E/WPM byte");
    Require(f.edits->Redo(), "redo saved wet-ramp water height"); f.Save("wet-ramp-redone.w3x");
    Require(Take(f.archive->ReadMember("war3map.w3e")) == expectedWire
        && Take(f.archive->ReadMember("war3map.wpm")) == expectedWpm,
        "saved redo regenerates every prior wet-ramp output byte from its rebased source");
    Require(Take(Sha256File(sourcePath)) == sourceSha, "wet-ramp save cycle preserves the original archive");
    auto foreignMembers = f.members; foreignMembers[1].data[16] ^= std::byte{0x04};
    const auto foreignArchive = Take(MapArchiveSession::Open(Take(WriteVerifiedArchive(f.directory / "wet-ramp-foreign.w3x", foreignMembers)).path));
    MapDataEditSession foreignEdits(MapDocument::FromMembers(foreignMembers));
    Check(foreignEdits.AttachTerrain(foreignMembers[0].data)); Check(foreignEdits.AttachPathing(foreignMembers[1].data));
    Take(foreignEdits.EditTerrain(brush, std::span(&f.point, 1), false));
    ForeignBitIsKept(Take(TerrainSavePlan::PrepareForSave(foreignArchive, foreignEdits, f.gameRoot)), foreignEdits, expectedWpm);
}

void SeedUnselectedCliffTerrain(Fixture& fixture) {
    const auto parsed = Take(ParseMapTerrain(fixture.members[0].data));
    auto terrain = *parsed.Snapshot();
    for (auto& vertex : terrain.vertices) {
        vertex.cliffAndLayerRaw = 0xf2;
        vertex.waterHeightAndFlagsRaw = 7936;
    }
    RefreshTerrainDerived(terrain, 0, 0, 9, 9);
    fixture.members[0].data = Take(SerializeMapTerrain(terrain));
    fixture.members.push_back({"TerrainArt/CliffTypes.slk", Text("ID;PWXL;N;E\nB;X1;Y2;D0\n"
        "C;X1;Y1;K\"cliffID\"\nC;X1;Y2;K\"Cl01\"\nE\n")});
    for (auto& member : fixture.members) if (member.name == "UI/MiscData.txt")
        member.data = Text("[Terrain]\nMaxSlope=90\nMinHeight=-256\nMaxHeight=1536\n"
            "[Water]\nDeepLevelPathing=64\n[CameraMargins]\nLeft=0\nRight=0\nBottom=0\nTop=0\n");
    const auto game = fixture.directory / "game";
    Require(std::filesystem::create_directory(game), "create original fallback source for optional profiles");
    const std::vector<MapArchiveMember> gameMembers{{"fixture.txt", Text("original water save fixture")}};
    Take(WriteVerifiedArchive(game / "war3.mpq", gameMembers));
    fixture.Open("unselected-source.w3x");
}

void PaintWaterOnUnselectedCliffTerrain(Fixture& fixture, bool deep) {
    const auto& terrain = *fixture.edits->Terrain();
    const auto rules = Take(TerrainPathingResources::CaptureWaterBrushRules(*fixture.archive,
        terrain, terrain, fixture.directory / "game", true, 8u * 1024u * 1024u));
    const TerrainWaterBrush brush{deep ? TerrainWaterBrushKind::Deep : TerrainWaterBrushKind::Shallow,
        TerrainBrushShape::Square, 1, 0, 17, Take(CaptureTerrainWaterStrokeAnchor(terrain, fixture.point))};
    const auto prepared = Take(fixture.edits->PrepareTerrainWaterEdit(rules, brush, std::span(&fixture.point, 1), false));
    Require(prepared.HasChanges() && prepared.WaterResult() && prepared.WaterResult()->requiresPathingRebuild,
        "actual water brush materializes the flat unselected cliff source");
    Take(fixture.edits->ApplyPreparedTerrainEdit(prepared));
    const auto& center = fixture.edits->Terrain()->vertices[4 * 9 + 4];
    Require(center.HasWater() && center.CliffTextureIndex() == 0 && center.CliffLevel() == (deep ? 0 : 1),
        "new water changes the real sentinel to an existing cliff slot and lowers the center level");
}

void UnselectedCliffWaterSavesAndRestoresExactSource() {
    for (const bool deep : {false, true}) {
        Fixture fixture(false); SeedUnselectedCliffTerrain(fixture);
        const auto originalArchive = fixture.archive->SourcePath();
        const auto originalSha = Take(Sha256File(originalArchive));
        PaintWaterOnUnselectedCliffTerrain(fixture, deep);
        const auto finalTerrain = Take(SerializeMapTerrain(*fixture.edits->Terrain()));
        Require(finalTerrain != fixture.members[0].data, "real brush changes the complete W3E payload");
        Require(!fixture.edits->VerifyTerrainPathingForSave().Succeeded(),
            "materialized water never gains permission to preserve the dry draft WPM");
        fixture.Save(deep ? "sentinel-deep.w3x" : "sentinel-shallow.w3x");
        const auto finalWpm = Take(fixture.archive->ReadMember("war3map.wpm"));
        Require(finalWpm != fixture.members[1].data && Take(fixture.archive->ReadMember("war3map.w3e")) == finalTerrain,
            "normal save publishes actual materialized W3E and regenerated WPM together");
        for (std::size_t i = 16; i < finalWpm.size(); ++i)
            Require((finalWpm[i] & std::byte{0x11}) == (fixture.members[1].data[i] & std::byte{0x11}),
                "sentinel conversion preserves all author-owned pathing bits");
        Require(fixture.edits->Undo(), "saved water remains one undoable command");
        fixture.Save("sentinel-restored.w3x");
        Require(Take(fixture.archive->ReadMember("war3map.w3e")) == fixture.members[0].data
            && Take(fixture.archive->ReadMember("war3map.wpm")) == fixture.members[1].data,
            "undo and normal save restore every original W3E byte including slot15 and every original WPM byte");
        Require(fixture.edits->Redo(), "saved sentinel restoration retains redo");
        fixture.Save("sentinel-water-again.w3x");
        Require(Take(fixture.archive->ReadMember("war3map.w3e")) == finalTerrain
            && Take(fixture.archive->ReadMember("war3map.wpm")) == finalWpm,
            "redo and save reproduce the exact prior water result without another random stroke");
        Require(Take(Sha256File(originalArchive)) == originalSha, "water save cycle does not modify the source archive");
    }
    Fixture clean(false); SeedUnselectedCliffTerrain(clean); PaintWaterOnUnselectedCliffTerrain(clean, false);
    clean.Save("clean-sentinel.w3x");
    Fixture foreign(false); SeedUnselectedCliffTerrain(foreign);
    foreign.members[1].data[16] ^= std::byte{0x04}; foreign.Open("foreign-sentinel.w3x");
    PaintWaterOnUnselectedCliffTerrain(foreign, false);
    ForeignBitIsKept(foreign.Plan(), *foreign.edits, Take(clean.archive->ReadMember("war3map.wpm")));
}

// 没选过悬崖材质（15号）的顶点改高低、换成实际材质、撤回到没选过，都照常重算通行并保存；
// 旁边高低不平、挨着地图边界也一样。来源用着材质表里没有的槽（mode 1），换成表里的也能存；
// 再撤销回去就不存，说明是哪个顶点并留作草稿。
void CliffSentinelChangesSaveWithRebuiltPathing() {
    for (unsigned mode = 0; mode < 5; ++mode) {
        Fixture fixture(false); SeedUnselectedCliffTerrain(fixture);
        const auto parsed = Take(ParseMapTerrain(fixture.members[0].data));
        auto before = *parsed.Snapshot();
        constexpr std::size_t center = 4 * 9 + 4, diagonal = 3 * 9 + 3;
        if (mode == 0) before.vertices[diagonal].cliffAndLayerRaw = 0xf3;
        if (mode == 1) before.vertices[center].cliffAndLayerRaw = 0xe2;
        if (mode == 2) {
            for (auto& vertex : before.vertices) vertex.cliffAndLayerRaw = 2;
            before.vertices[center].cliffAndLayerRaw = 1;
        }
        if (mode == 4) before.vertices[diagonal].waterHeightAndFlagsRaw |= 0x4000;
        auto after = before;
        after.vertices[center].cliffAndLayerRaw = mode == 2 || mode == 3 ? 0xf1 : 2;
        RefreshTerrainDerived(before, 0, 0, 9, 9); RefreshTerrainDerived(after, 0, 0, 9, 9);
        const auto finalTerrain = Take(SerializeMapTerrain(after));
        fixture.members[0].data = Take(SerializeMapTerrain(before)); fixture.Open("sentinel-source.w3x");
        Check(fixture.edits->SetTerrainAndPathing(finalTerrain, fixture.members[1].data));
        const auto saved = [&](const Bytes& terrain, const Bytes& pathing) {
            return Take(fixture.archive->ReadMember("war3map.w3e")) == terrain
                && Take(fixture.archive->ReadMember("war3map.wpm")) == pathing;
        };
        fixture.Save("sentinel-changed.w3x");
        const auto finalPathing = Take(fixture.archive->ReadMember("war3map.wpm"));
        Require(saved(finalTerrain, finalPathing) && (finalPathing != fixture.members[1].data) == (mode == 3),
            "the drawn terrain is written as it is and only a changed level changes the pathing");
        for (std::size_t i = 16; i < finalPathing.size(); ++i)
            Require((finalPathing[i] & std::byte{0x11}) == (fixture.members[1].data[i] & std::byte{0x11}),
                "author-owned pathing bits survive beside unselected cliffs");
        Require(fixture.edits->Undo(), "the saved change remains one undoable command");
        if (mode == 1) {
            const auto revision = fixture.edits->Revision();
            const auto plan = fixture.Plan();
            Require(!plan.SaveGate().Succeeded() && !plan.RebuiltPathing()
                && std::any_of(plan.SaveGate().diagnostics.begin(), plan.SaveGate().diagnostics.end(), [](const auto& diagnostic) {
                    return diagnostic.message.find("顶点(4,4)") != std::string::npos;
                }), "going back to a slot outside the material table is refused by naming its vertex");
            Require(fixture.edits->Revision() == revision && fixture.edits->IsDirty(),
                "the refused change remains an intact editable draft");
            Require(fixture.edits->Redo() && !fixture.edits->IsDirty(), "repeating the repair is the saved map again");
            continue;
        }
        fixture.Save("sentinel-undone.w3x");
        Require(saved(fixture.members[0].data, fixture.members[1].data), "undo and save restore every original byte");
        Require(fixture.edits->Redo(), "the undone change can be repeated"); fixture.Save("sentinel-again.w3x");
        Require(saved(finalTerrain, finalPathing), "redo and save reproduce the same map");
    }
}

void WaterCrossingAndUndoUseActualSavedPathing() {
    Fixture f;
    f.Paint(f.Water());
    const auto plan = f.Plan(); Check(plan.SaveGate());
    Require(plan.RebuiltPathing(), "crossing deep water needs native generation");
    Require(!plan.VerifyForSave(*f.edits, f.archive->SourceSha256(), f.edits->Replacements()).Succeeded(),
        "draft WPM cannot substitute for generated output");
    f.Save("deep.w3x");
    Require(Take(f.edits->InspectTerrainPoint(f.point)).pathingFlags == 0x1b, "deep water gains walk restriction and preserves 0x11");
    Require(f.edits->Undo(), "undo saved water edit");
    f.Save("shallow-again.w3x");
    Require(Take(f.edits->InspectTerrainPoint(f.point)).pathingFlags == 0x19, "native walk restriction is removed after returning to shallow");
    Require(Take(f.archive->ReadMember("war3map.wpm")) == f.members[1].data, "undo and resave restore full original WPM");
    Require(f.edits->Redo(), "redo saved water edit"); f.Save("deep-again.w3x");
    Require(Take(f.edits->InspectTerrainPoint(f.point)).pathingFlags == 0x1b, "redo resaves the native output");
}

void NewHasWaterUsesIndependentG0G1AndPreservesSourceProtection() {
    for (const bool deep : {false, true}) {
        Fixture f(false);
        const auto original = Take(ParseMapTerrain(f.members[0].data));
        auto current = *original.Snapshot();
        for (auto& vertex : current.vertices) {
            vertex.textureAndFlagsRaw |= 0x40;
            vertex.waterHeightAndFlagsRaw = static_cast<std::uint16_t>(8192 + (deep ? 80 : 48) * 4);
        }
        RefreshTerrainDerived(current, 0, 0, 9, 9);
        Check(f.edits->SetTerrainAndPathing(Take(SerializeMapTerrain(current)), f.members[1].data));
        const auto owner = Take(TerrainPathingResources::CaptureNative(*f.archive, *original.Snapshot(), current, {}, 1024 * 1024));
        const auto g0 = Take(owner.GenerateNative(*original.Snapshot(), 1024 * 1024));
        const auto g1 = Take(owner.GenerateNative(current, 1024 * 1024));
        const auto expected = deep ? std::byte{0x0a} : std::byte{0x08};
        Require(std::all_of(g0.begin(), g0.end(), [](auto value) { return value == std::byte{0x40}; })
            && std::all_of(g1.begin(), g1.end(), [&](auto value) { return value == expected; }),
            "new HasWater changes independent dry G0=40 to shallow G1=08 or deep G1=0a");
        TerrainBrush restriction; restriction.kind = TerrainBrushKind::PathingRestriction;
        restriction.size = 1; restriction.pathingRestrictions = 0x04; f.Paint(restriction);
        const auto plan = f.Plan(); Check(plan.SaveGate());
        auto output = f.edits->Replacements(); Check(plan.InstallPathingOutput(*f.edits, output));
        const auto wpm = std::find_if(output.begin(), output.end(), [](const auto& member) { return member.name == "war3map.wpm"; });
        Require(wpm != output.end() && wpm->data[16] == (std::byte{0x11} | expected)
            && wpm->data[16 + 16 * 32 + 16] == (std::byte{0x15} | expected),
            "new HasWater output replaces native six bits and preserves source 11 plus explicit intent 04");
        f.Save(deep ? "new-deep.w3x" : "new-shallow.w3x");
        Require(f.edits->Undo() && f.edits->Undo(), "undo saved intent and new HasWater raw delta");
        f.Save("dry-restored.w3x");
        Require(Take(f.archive->ReadMember("war3map.wpm")) == f.members[1].data,
            "undoing HasWater regenerates dry G1 without retaining former water restrictions");
    }

    Fixture foreign(false);
    auto shallowEverywhere = foreign.members[1].data;
    std::fill(shallowEverywhere.begin() + 16, shallowEverywhere.end(), std::byte{0x19});
    foreign.members[1].data[16] ^= std::byte{0x04}; foreign.Open("foreign-dry.w3x");
    const auto parsed = Take(ParseMapTerrain(foreign.members[0].data));
    auto wet = *parsed.Snapshot();
    for (auto& vertex : wet.vertices) vertex.textureAndFlagsRaw |= 0x40;
    RefreshTerrainDerived(wet, 0, 0, 9, 9);
    Check(foreign.edits->SetTerrainAndPathing(Take(SerializeMapTerrain(wet)), foreign.members[1].data));
    ForeignBitIsKept(foreign.Plan(), *foreign.edits, shallowEverywhere);
}

void OverlappingSavedIntentIsNotRecoveredBySubtractingBits() {
    // 行走限制与深水贡献重叠；飞行限制不重叠，撤销后会留下真实WPM净差。
    for (const auto bits : {0x02u, 0x04u}) {
        Fixture f;
        TerrainBrush restriction; restriction.kind = TerrainBrushKind::PathingRestriction;
        restriction.size = 1; restriction.pathingRestrictions = static_cast<std::uint8_t>(bits);
        f.Paint(restriction); f.Paint(f.Water()); f.Save("restricted-deep.w3x");
        const auto draft = Take(f.edits->SerializePathingRestrictionDraft());
        Require(draft.size() > 4 && draft[3] == std::byte{3}, "saved intent retains APR3 layers");
        const auto terrain = Take(f.archive->ReadMember("war3map.w3e"));
        const auto pathing = Take(f.archive->ReadMember("war3map.wpm"));
        MapDataEditSession restored(MapDocument::FromArchive(*f.archive));
        Check(restored.AttachTerrain(terrain)); Check(restored.AttachPathing(pathing));
        Check(restored.SetTerrainAndPathingDraft(terrain, pathing, draft));
        Require(Take(restored.SerializePathingRestrictionDraft()) == draft, "APR3 recovers the exact saved P/S/A layers");
        Require(f.edits->Undo() && f.edits->Undo(), "undo water and saved explicit intent");
        f.Save("restriction-undone.w3x");
        Require(Take(f.archive->ReadMember("war3map.wpm")) == f.members[1].data,
            "withdrawing S does not preserve it as guessed native provenance");
        Require(f.edits->Redo() && f.edits->Redo(), "redo saved intent and water against the latest saved source");
        f.Save("restriction-redone.w3x");
        Require(Take(f.archive->ReadMember("war3map.w3e")) == terrain
            && Take(f.archive->ReadMember("war3map.wpm")) == pathing,
            "redo and resave restore the full saved terrain and pathing, including explicit restrictions");
    }
}

void PathingOutputRecognizesNamesAndPreservesConflictChecks() {
    for (const bool changedDraft : {false, true}) {
        Fixture f;
        if (changedDraft) {
            TerrainBrush restriction; restriction.kind = TerrainBrushKind::PathingRestriction;
            restriction.size = 1; restriction.pathingRestrictions = 0x04;
            f.Paint(restriction);
        }
        f.Paint(f.Water());
        const auto plan = f.Plan(); Check(plan.SaveGate());
        Require(plan.RebuiltPathing(), "combined save uses the native pathing output");
        const auto current = f.edits->Replacements();
        const auto wpm = std::find_if(current.begin(), current.end(), [](const auto& member) {
            return member.name == "war3map.wpm";
        });
        Require((wpm != current.end()) == changedDraft, "session includes WPM exactly when its bytes changed");
        const auto draftBytes = changedDraft ? wpm->data : f.members[1].data;
        auto explicitWpm = current;
        if (!changedDraft) explicitWpm.push_back({"war3map.wpm", draftBytes});
        for (const auto name : {"war3map.wpm", "WAR3MAP.WPM", "War3Map.WpM"}) {
            auto output = explicitWpm;
            const auto member = std::find_if(output.begin(), output.end(), [](const auto& value) {
                return value.name == "war3map.wpm";
            });
            Require(member != output.end(), "explicit draft WPM is present");
            member->name = name;
            Check(plan.InstallPathingOutput(*f.edits, output));
            Require(output.size() == explicitWpm.size(), "native output replaces the existing WPM without appending a duplicate");
            Check(plan.VerifyForSave(*f.edits, f.archive->SourceSha256(), output));
        }
        const auto rejectUnchanged = [&](std::vector<MemberReplacement> output, const char* message) {
            const auto before = output;
            const auto status = plan.InstallPathingOutput(*f.edits, output);
            Require(!status.Succeeded() && std::any_of(status.diagnostics.begin(), status.diagnostics.end(), [](const auto& d) {
                return d.code == "TERRAIN_PATHING_REBUILD_CONFLICT";
            }), message);
            Require(std::equal(output.begin(), output.end(), before.begin(), before.end(), [](const auto& a, const auto& b) {
                return a.name == b.name && a.data == b.data;
            }), "rejected native installation preserves the entire caller replacement list");
        };
        auto missing = current;
        std::erase_if(missing, [](const auto& member) { return member.name == "war3map.wpm"; });
        if (changedDraft) rejectUnchanged(std::move(missing), "omitting a real WPM edit is still rejected");
        else {
            Check(plan.InstallPathingOutput(*f.edits, missing));
            Check(plan.VerifyForSave(*f.edits, f.archive->SourceSha256(), missing));
        }
        auto tampered = explicitWpm;
        const auto altered = std::find_if(tampered.begin(), tampered.end(), [](const auto& member) {
            return member.name == "war3map.wpm";
        });
        altered->name = "WAR3MAP.WPM"; altered->data[16] ^= std::byte{0x04};
        rejectUnchanged(std::move(tampered), "non-current WPM cannot be hidden by a rebuilt output");
        auto duplicate = explicitWpm;
        duplicate.push_back({"War3Map.WpM", draftBytes});
        rejectUnchanged(std::move(duplicate), "case aliases of WPM are still duplicate outputs");
    }
}

void MaterialsAndCliffsRebuildThePathing() {
    for (const bool cliff : {false, true}) {
        Fixture f(false);
        TerrainBrush brush; brush.radius = 0;
        if (cliff) { brush.kind = TerrainBrushKind::CliffLevel; brush.levelDelta = 1; }
        else { brush.kind = TerrainBrushKind::Texture; brush.groundTexture = "Tg02"; }
        f.Paint(brush); f.Save(cliff ? "cliff.w3x" : "texture.w3x");
        Require(Take(f.edits->InspectTerrainPoint(f.point)).pathingFlags == (cliff ? 0xdb : 0x53),
            "changed cliffs/material properties write their native restrictions");
        Require(f.edits->Undo(), "undo saved native terrain change"); f.Save("restored.w3x");
        Require(Take(f.archive->ReadMember("war3map.wpm")) == f.members[1].data, "derived source bits are not retained after undo");
    }
}

void ForeignSourceIsKeptAndOutputTamperingRefuses() {
    Fixture f;
    auto deepened = f.members[1].data;
    for (std::size_t y = 14; y < 18; ++y) for (std::size_t x = 14; x < 18; ++x) deepened[16 + y * 32 + x] = std::byte{0x1b};
    f.members[1].data[16] ^= std::byte{0x04}; f.Open("external.w3x"); f.Paint(f.Water());
    ForeignBitIsKept(f.Plan(), *f.edits, deepened);
    Fixture good; good.Paint(good.Water()); const auto plan = good.Plan(); Check(plan.SaveGate());
    auto output = good.edits->Replacements(); output.push_back({"war3map.wpm", good.members[1].data});
    output.back().data[16] ^= std::byte{0x04};
    const auto unchanged = output.back().data;
    Require(!plan.InstallPathingOutput(*good.edits, output).Succeeded() && output.back().data == unchanged,
        "tampered explicit WPM is not silently replaced by native generation");
    output = good.edits->Replacements(); Check(plan.InstallPathingOutput(*good.edits, output));
    output.push_back({"TerrainArt/Terrain.slk", Text("changed rules")});
    Require(!plan.VerifyFrozenOutput(good.archive->SourceSha256(), output).Succeeded(), "resource changes cannot be smuggled into generated output");
    Require(good.edits->Undo(), "change the active revision");
    const auto beforeRevision = good.edits->TerrainSourceRevision();
    const auto beforePathing = Take(good.edits->SerializePathingRestrictionDraft());
    Require(!plan.CommitSaved(*good.edits, MapDocument::FromArchive(*good.archive)).Succeeded(),
        "old result cannot rebind changed front-end content");
    Require(good.edits->TerrainSourceRevision() == beforeRevision
        && Take(good.edits->SerializePathingRestrictionDraft()) == beforePathing,
        "failed baseline commit leaves current pathing and source generation unchanged");
}

void DirectoryRecipeUsesGeneratedWpm() {
    Fixture f;
    const auto directory = f.directory / "directory"; std::filesystem::create_directory(directory);
    for (const auto& member : f.members) {
        const auto path = directory / member.name; std::filesystem::create_directories(path.parent_path());
        Check(IO::WriteFileBytes(path, member.data));
    }
    const auto source = Take(DirectoryWorkspace::Open(directory));
    f.Paint(f.Water());
    const TerrainStrokeIntent intent{f.Water(), {f.point}, false};
    const auto patch = Take(TerrainPatchCodec::Seal(MapDocument::FromMembers(f.members), f.members[0].data,
        f.members[1].data, source.Snapshot(), *f.edits, std::span(&intent, 1)));
    const auto wpm = std::find_if(patch.Files().begin(), patch.Files().end(), [](const auto& file) {
        return file.relativePath.filename() == "war3map.wpm";
    });
    Require(wpm != patch.Files().end() && wpm->replacement[16 + 16 * 32 + 16] == std::byte{0x1b},
        "directory save seals actual generated WPM, not the editor draft");
    Require(Take(IO::ReadFileBytes(directory / "war3map.wpm")) == f.members[1].data, "sealing leaves the source untouched");
}

void DescriptiveSettingsSaveAlongsideTerrainWithoutChangingThePlayableArea() {
    for (const bool rebuild : {false, true}) {
        Fixture f(false);
        auto settings = Take(MapSettings::Parse(f.members[2].data));
        settings.mapName = "Renamed terrain fixture";
        settings.author = "Fixture author";
        settings.description = "A longer description accompanying the same terrain save";
        settings.recommendedPlayers = "2-4";
        settings.environment.waterColor.red = 40;
        Check(f.edits->EditSettings(settings));
        if (rebuild) {
            TerrainBrush brush; brush.kind = TerrainBrushKind::Texture; brush.radius = 0; brush.groundTexture = "Tg02";
            f.Paint(brush);
        } else {
            TerrainBrush brush; brush.kind = TerrainBrushKind::Raise; brush.radius = 0; brush.strength = 4;
            f.Paint(brush);
        }
        const auto expectedSettings = Take(settings.Serialize());
        if (rebuild) {
            const auto plan = f.Plan(); Check(plan.SaveGate());
            Require(plan.RebuiltPathing(), "description plus material edit freezes a complete native rebuild");
            auto output = f.edits->Replacements(); Check(plan.InstallPathingOutput(*f.edits, output));
            Check(plan.VerifyFrozenOutput(f.archive->SourceSha256(), output));
            const auto settingsOutput = [](auto& replacements) -> auto& {
                const auto found = std::find_if(replacements.begin(), replacements.end(),
                    [](const auto& member) { return member.name == "war3map.w3i"; });
                Require(found != replacements.end(), "mixed native save includes the complete final W3I");
                return found->data;
            };
            Require(settingsOutput(output) == expectedSettings, "frozen description output is the exact session W3I");
            auto omitted = output;
            std::erase_if(omitted, [](const auto& member) { return member.name == "war3map.w3i"; });
            Require(!plan.VerifyFrozenOutput(f.archive->SourceSha256(), omitted).Succeeded(),
                "native output cannot omit the frozen description W3I");
            auto stale = output; settingsOutput(stale) = f.members[2].data;
            Require(!plan.VerifyFrozenOutput(f.archive->SourceSha256(), stale).Succeeded(),
                "old source W3I cannot replace the frozen final descriptions");
            auto second = settings; second.author += " second edit";
            auto rewritten = output; settingsOutput(rewritten) = Take(second.Serialize());
            Require(!plan.VerifyFrozenOutput(f.archive->SourceSha256(), rewritten).Succeeded(),
                "a second otherwise allowed description edit is not the frozen W3I output");
            const auto staleArchive = Take(MapArchiveSession::Open(Take(f.archive->SaveCandidate(
                f.directory / "descriptions-stale-readback.w3x", stale)).path));
            Require(!plan.VerifyReadback(staleArchive).Succeeded(),
                "native readback rejects old W3I even when final W3E and rebuilt WPM match");
            const auto rewrittenArchive = Take(MapArchiveSession::Open(Take(f.archive->SaveCandidate(
                f.directory / "descriptions-rewritten-readback.w3x", rewritten)).path));
            Require(!plan.VerifyReadback(rewrittenArchive).Succeeded(),
                "native readback rejects a second full description W3I");
            const auto finalArchive = Take(MapArchiveSession::Open(Take(f.archive->SaveCandidate(
                f.directory / "descriptions-exact-readback.w3x", output)).path));
            Check(plan.VerifyReadback(finalArchive));
            Require(Take(finalArchive.ReadMember("war3map.w3i")) == expectedSettings,
                "native resource identity accepts only the exact frozen final W3I");
        }
        f.Save(rebuild ? "descriptions-material.w3x" : "descriptions-height.w3x", rebuild);
        Require(Take(f.archive->ReadMember("war3map.w3i")) == expectedSettings,
            "normal terrain save publishes every descriptive setting as the exact final W3I");
        Require(f.edits->Undo(), "undo terrain after a committed descriptive-settings save");
        f.Save("descriptions-undo.w3x", rebuild);
        Require(Take(f.archive->ReadMember("war3map.w3i")) == expectedSettings,
            "undoing terrain preserves the independently edited and saved descriptions");
        Require(f.edits->Undo(), "undo descriptions across their saved baseline");
        f.Save("descriptions-original.w3x", false);
        Require(Take(f.archive->ReadMember("war3map.w3i")) == f.members[2].data,
            "description-only undo still saves and roundtrips the original W3I exactly");
    }

    Fixture baseline(false);
    const std::optional<Bytes> before{baseline.members[2].data};
    const auto sourceSettings = Take(MapSettings::Parse(*before));
    const auto refused = [&](auto change) {
        auto altered = sourceSettings;
        change(altered);
        const std::optional<Bytes> after{Take(altered.Serialize())};
        Require(!ValidateTerrainSettingsPathingChange(before, after).Succeeded(),
            "mixed terrain rejects settings outside the explicitly supported independent fields");
    };
    refused([](auto& value) { ++value.saves; });
    refused([](auto& value) { ++value.editorVersion; });
    refused([](auto& value) { value.cameraBounds[0] = 32; });
    refused([](auto& value) { ++value.cameraMargins[0]; });
    refused([](auto& value) { ++value.playableWidth; });
    refused([](auto& value) { value.flags ^= 0x400; });
    refused([](auto& value) { value.tileset = 'A'; });
    auto waterColor = sourceSettings; waterColor.environment.waterColor.red = 40;
    Require(ValidateTerrainSettingsPathingChange(before, Take(waterColor.Serialize())).Succeeded(),
        "known water color composes with terrain without changing native pathing");
    refused([](auto& value) { value.loadingScreen.path = "unrecorded.mdx"; });
    refused([](auto& value) { value.players.emplace_back(); });
    refused([](auto& value) { value.custom->randomUnits.emplace_back(); });
    auto malformed = *before; malformed.push_back(std::byte{0x7f});
    Require(!ValidateTerrainSettingsPathingChange(before, malformed).Succeeded(), "unknown W3I tails cannot gain mixed save permission");
    Require(!ValidateTerrainSettingsPathingChange(before, std::nullopt).Succeeded(), "mixed settings deletion remains rejected");
    auto empty = std::optional<Bytes>{Bytes{}};
    Require(!ValidateTerrainSettingsPathingChange(before, empty).Succeeded(), "present empty W3I is distinct from missing and valid settings");

    Fixture bad(false);
    auto changed = sourceSettings; ++changed.cameraMargins[0];
    Check(bad.edits->EditSettings(changed));
    TerrainBrush brush; brush.kind = TerrainBrushKind::Raise; brush.radius = 0; brush.strength = 4;
    bad.Paint(brush);
    Require(!bad.Plan().SaveGate().Succeeded(), "real terrain plan cannot bypass the unchanged playable-area requirement");

    Fixture drift(false);
    TerrainBrush material; material.kind = TerrainBrushKind::Texture; material.radius = 0; material.groundTexture = "Tg02";
    drift.Paint(material);
    auto changedSource = drift.members;
    auto sourceDescriptions = Take(MapSettings::Parse(changedSource[2].data));
    sourceDescriptions.author = "Different actual source";
    changedSource[2].data = Take(sourceDescriptions.Serialize());
    const auto changedArchive = Take(MapArchiveSession::Open(Take(WriteVerifiedArchive(
        drift.directory / "changed-source-descriptions.w3x", changedSource)).path));
    const auto refusedSource = TerrainSavePlan::PrepareForSave(changedArchive, *drift.edits, drift.gameRoot);
    Require(!refusedSource.Succeeded() || !refusedSource.value || !refusedSource.value->SaveGate().Succeeded(),
        "allowed final descriptions never authorize a session whose original W3I differs from the actual source");
}
}

int main() {
    try {
        ExistingDryRampRemovalSavesAndRebasesUndoRedo();
        ExistingWetRampSavesAndRebasesExactUndoRedo();
        UnselectedCliffWaterSavesAndRestoresExactSource();
        CliffSentinelChangesSaveWithRebuiltPathing();
        WaterCrossingAndUndoUseActualSavedPathing();
        NewHasWaterUsesIndependentG0G1AndPreservesSourceProtection();
        OverlappingSavedIntentIsNotRecoveredBySubtractingBits();
        PathingOutputRecognizesNamesAndPreservesConflictChecks();
        MaterialsAndCliffsRebuildThePathing();
        ForeignSourceIsKeptAndOutputTamperingRefuses();
        DirectoryRecipeUsesGeneratedWpm();
        DescriptiveSettingsSaveAlongsideTerrainWithoutChangingThePlayableArea();
        std::cout << "Native terrain save tests passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
