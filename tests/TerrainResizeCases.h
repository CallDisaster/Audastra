#pragma once

#include "support/TerrainResizeFixture.h"
#include "War3MapCore/MapData/TerrainResizeEditing.h"
#include "War3MapCore/Services/TerrainResizeEditService.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace AudastraTest::TerrainResizeCases {
using namespace TerrainResize;
using War3Map::Services::TerrainResizeEditService;

inline TerrainResizeDimensionRules Rules() { return {32, 480, 32, 256u * 256u}; }
inline constexpr std::array<float, 4> Margins{1, 2, 1, 2};
inline TerrainResizeIntent Intent(int west, int south, int east, int north) {
    return {1, {west, south, east, north}};
}
inline MapSettings Settings(const Fixture& fixture) { return Take(MapSettings::Parse(fixture.members[2].data)); }
inline Bytes Wpm(const MapDataEditSession& edits, const Bytes& original) {
    for (const auto& item : edits.Replacements()) if (item.name == "war3map.wpm") return item.data;
    return original;
}
inline Bytes Grid(const MapDataEditSession& edits) { return Take(SerializeMapTerrain(*edits.Terrain())); }
inline Bytes ExpandedThenCroppedTerrainLiteral(const TerrainCanvasRectangle& expansion) {
    auto bytes = TerrainLiteral();
    // 扩后再裁是新的编辑，不是Undo：原末行/末列成为地格时会写MapEdge，
    // 再回到terminal顶点时保留该raw位。独立预期仍逐字比较完整经典W3E。
    constexpr std::size_t headerBytes = 45, vertexBytes = 7, width = 33;
    for (unsigned y = 0; y < width; ++y) for (unsigned x = 0; x < width; ++x) {
        if ((x == 32 || y == 32) && int(x) < expansion.east && int(y) < expansion.north)
            bytes[headerBytes + (y * width + x) * vertexBytes + 3] |= std::byte{0x40};
    }
    return bytes;
}
inline void Resize(Fixture& fixture, const TerrainResizeIntent& intent) {
    const auto owner = Take(TerrainResizeEditService::Capture(*fixture.archive, *fixture.edits, fixture.gameRoot));
    const auto prepared = Take(fixture.edits->PrepareTerrainResizeEdit(owner, intent));
    Check(fixture.edits->ApplyPreparedTerrainResizeEdit(prepared));
}

inline void GeometryDirectionsAndLiteralBytes() {
    Fixture fixture;
    const auto settings = Settings(fixture);
    const std::array<TerrainCanvasRectangle, 4> directions{{{-32, 0, 32, 32}, {0, -32, 32, 32},
        {0, 0, 64, 32}, {0, 0, 32, 64}}};
    for (const auto& rectangle : directions) {
        const auto projected = Take(ProjectTerrainResizeGeometry(fixture.grid, settings, Margins, Rules(), {1, rectangle}));
        Require(Take(SerializeMapTerrain(projected.terrain)) == TerrainLiteral(rectangle.west, rectangle.south, rectangle.east, rectangle.north),
            "four independent expansions match complete independent W3E literal including edge variation");
        Require(std::bit_cast<std::array<std::uint32_t, 8>>(projected.settings.cameraBounds)
            == std::bit_cast<std::array<std::uint32_t, 8>>(settings.cameraBounds), "camera F32 bits remain exact");
        const auto& h = projected.terrain.header;
        const auto playable = Take(ComputeTerrainNativePlayableBounds(h, projected.settings, Margins));
        Require(playable.left == -1920 && playable.bottom == -1920 && playable.right == 1792 && playable.top == 1792,
            "playable world extent is invariant across four directions");
        Require(projected.settings.playableWidth == 29 && projected.settings.playableHeight == 29,
            "playable dimensions do not grow with canvas");
        const auto crop = Intent(-rectangle.west, -rectangle.south, 32 - rectangle.west, 32 - rectangle.south);
        const auto restored = Take(ProjectTerrainResizeGeometry(projected.terrain, projected.settings, Margins, Rules(), crop));
        Require(Take(SerializeMapTerrain(restored.terrain)) == ExpandedThenCroppedTerrainLiteral(rectangle),
            "new reverse crop matches full independent W3E including retained terminal MapEdge bits");
        Require(restored.settings.cameraMargins == settings.cameraMargins, "crop restores original relative margins");
        Require(projected.preparationBytes > fixture.grid.vertices.size() * sizeof(TerrainVertex)
            && projected.preparationWork > projected.terrain.vertices.size(), "complete preparation cost includes retained input and work");
    }
    auto unknown = fixture.grid;
    unknown.vertices[0].groundHeightRaw |= 0xc000u;
    unknown.vertices[0].waterHeightAndFlagsRaw |= 0x8000u;
    const auto projected = Take(ProjectTerrainResizeGeometry(unknown, settings, Margins, Rules(), Intent(-32, -32, 32, 32)));
    const auto& copy = projected.terrain.vertices[0];
    Require(copy.groundHeightRaw == unknown.vertices[0].groundHeightRaw
        && (copy.waterHeightAndFlagsRaw & 0x8000u) == 0x8000u && copy.variationRaw == unknown.vertices[0].variationRaw,
        "nearest edge copies unknown raw bits and deterministic variation");
    Require(Take(SerializeMapTerrain(fixture.grid)) == TerrainLiteral(), "pure projector never mutates source");
}

// 可玩范围跟着外边走：四边边距不变，镜头范围和它那一边移动同样多。
inline void PlayableAreaFollowsTheEdges() {
    Fixture fixture;
    const auto settings = Settings(fixture);
    struct Case { TerrainCanvasRectangle canvas; float left, bottom, right, top; int width, height; };
    // 原来的镜头范围是[-1792,1536)²，可玩29×29；每扩32格就是4096。
    for (const auto& c : {Case{{-32, 0, 32, 32}, -5888, -1792, 1536, 1536, 61, 29}, Case{{0, -32, 32, 32}, -1792, -5888, 1536, 1536, 29, 61},
            Case{{0, 0, 64, 32}, -1792, -1792, 5632, 1536, 61, 29}, Case{{0, 0, 32, 64}, -1792, -1792, 1536, 5632, 29, 61},
            Case{{-32, -64, 64, 32}, -5888, -9984, 5632, 1536, 93, 93}}) {
        const TerrainResizeIntent intent{kTerrainResizeMovesPlayable, c.canvas};
        const auto projected = Take(ProjectTerrainResizeGeometry(fixture.grid, settings, Margins, Rules(), intent));
        Require(projected.settings.cameraMargins == settings.cameraMargins, "margins stay when the playable area follows");
        Require(projected.settings.playableWidth == c.width && projected.settings.playableHeight == c.height, "playable size grows with the canvas");
        Require(projected.settings.cameraBounds == std::array<float, 8>{c.left, c.bottom, c.right, c.top, c.left, c.top, c.right, c.bottom},
            "every camera side moves with its own edge");
        const auto& h = projected.terrain.header;
        const auto width = h.width - 1, height = h.height - 1;
        Require(projected.playable == TerrainPlayableRectangle{1, 1, width - 2, height - 2}, "playable rectangle keeps the four margins");
        for (std::uint32_t y = 0; y < height; ++y) for (std::uint32_t x = 0; x < width; ++x)
            Require(projected.terrain.vertices[std::size_t(y) * h.width + x].IsMapEdge()
                == (x < 1 || x >= width - 2 || y < 1 || y >= height - 2), "edge marks follow the new playable rectangle");
        // 只有外缘标记和留在原处时不同，地形本身一样。
        auto kept = Take(ProjectTerrainResizeGeometry(fixture.grid, settings, Margins, Rules(), {kTerrainResizeKeepsPlayable, c.canvas}));
        Take(ApplyTerrainPlayableEdges(kept.terrain, projected.playable));
        Require(Take(SerializeMapTerrain(kept.terrain)) == Take(SerializeMapTerrain(projected.terrain)), "terrain itself does not depend on the playable area");
    }
    // 作者另外调过的镜头范围，差距照样保留。
    auto shifted = settings; shifted.cameraBounds[0] += 128; shifted.cameraBounds[4] += 128;
    const auto moved = Take(ProjectTerrainResizeGeometry(fixture.grid, shifted, Margins, Rules(), {kTerrainResizeMovesPlayable, {-32, 0, 32, 32}}));
    Require(moved.settings.cameraBounds[0] == -5760 && moved.settings.cameraBounds[4] == -5760 && moved.settings.cameraBounds[2] == 1536,
        "an authored camera offset survives");
    // 缩小：留在原处时会裁到可玩范围，跟着走就可以；边距太大时说明放不下。
    const auto large = Take(ProjectTerrainResizeGeometry(fixture.grid, settings, Margins, Rules(), {kTerrainResizeMovesPlayable, {0, 0, 64, 64}}));
    const TerrainCanvasRectangle smaller{0, 0, 32, 32};
    const auto clipped = ProjectTerrainResizeGeometry(large.terrain, large.settings, Margins, Rules(), {kTerrainResizeKeepsPlayable, smaller});
    Require(!clipped.Succeeded() && HasCode({clipped.diagnostics}, "TERRAIN_RESIZE_PLAYABLE_CLIPPED"), "a fixed playable area cannot be cut");
    const auto back = Take(ProjectTerrainResizeGeometry(large.terrain, large.settings, Margins, Rules(), {kTerrainResizeMovesPlayable, smaller}));
    Require(Take(back.settings.Serialize()) == Take(settings.Serialize()), "growing and shrinking again returns the original settings");
    auto wide = large.settings; wide.cameraMargins = {20, 20, 1, 2}; wide.playableWidth = 24;
    const auto empty = ProjectTerrainResizeGeometry(large.terrain, wide, Margins, Rules(), {kTerrainResizeMovesPlayable, smaller});
    Require(!empty.Succeeded() && HasCode({empty.diagnostics}, "TERRAIN_RESIZE_PLAYABLE_EMPTY"), "margins that no longer fit are refused");
    Require(DefaultPlayableRectangle(64, 96) == TerrainPlayableRectangle{6, 4, 58, 88}, "World Editor's default margins");
}

// 新地面接着最近的边延伸，纹理花样按位置重新挑；原来的地面一格不动。旧版本写下的步骤照旧整格照抄。
inline void NewGroundPicksItsOwnVariations() {
    Fixture fixture;
    const auto settings = Settings(fixture);
    const auto& before = fixture.grid;
    const TerrainCanvasRectangle canvas{-32, -32, 64, 32};
    for (const auto algorithm : {kTerrainResizeCopiesEdge, kTerrainResizeMovesPlayable, kTerrainResizeKeepsPlayable}) {
        const auto projected = Take(ProjectTerrainResizeGeometry(before, settings, Margins, Rules(), {algorithm, canvas}));
        const auto& h = projected.terrain.header;
        for (std::uint32_t y = 0; y < h.height; ++y) for (std::uint32_t x = 0; x < h.width; ++x) {
            const int oldX = static_cast<int>(x) + canvas.west, oldY = static_cast<int>(y) + canvas.south;
            const int fromX = std::clamp(oldX, 0, static_cast<int>(before.header.width) - 1);
            const int fromY = std::clamp(oldY, 0, static_cast<int>(before.header.height) - 1);
            const auto& from = before.vertices[static_cast<std::size_t>(fromY) * before.header.width + static_cast<std::size_t>(fromX)];
            const auto& now = projected.terrain.vertices[std::size_t(y) * h.width + x];
            Require(now.groundHeightRaw == from.groundHeightRaw && now.textureAndFlagsRaw == from.textureAndFlagsRaw
                && now.cliffAndLayerRaw == from.cliffAndLayerRaw, "new ground continues the nearest edge");
            const bool picked = algorithm != kTerrainResizeCopiesEdge && (fromX != oldX || fromY != oldY);
            Require(now.variationRaw == (picked ? NewGroundVariation(x, y) : from.variationRaw), "only new ground picks a variation");
        }
    }
    std::array<int, 18> ground{}; std::array<int, 3> cliff{};
    for (std::uint32_t y = 0; y < 256; ++y) for (std::uint32_t x = 0; x < 256; ++x) {
        const auto raw = NewGroundVariation(x, y);
        ++ground.at(raw & 31u); ++cliff.at(raw >> 5);
    }
    const auto about = [](int count, double share) { return std::abs(count / 65536.0 - share) < 0.01; };
    for (std::size_t i = 0; i < ground.size(); ++i)
        Require(about(ground[i], i % 4 == 0 || i > 15 ? 0.149 : i % 4 == 1 ? 0.017 : 0.004) && ground[i] > 0, "World Editor's share of every variation");
    for (const auto count : cliff) Require(about(count, 1.0 / 3), "cliff variations are equally common");
}

inline void GeometryRejectsInvalidDomainsAndBudgets() {
    Fixture fixture;
    const auto settings = Settings(fixture);
    const auto rejected = [&](const TerrainResizeIntent& intent, std::string_view code, const TerrainResizeLimits& limits = {}) {
        const auto result = ProjectTerrainResizeGeometry(fixture.grid, settings, Margins, Rules(), intent, limits);
        Require(!result.Succeeded() && HasCode({result.diagnostics}, code), "invalid resize is rejected by its exact gate");
    };
    rejected(Intent(0, 0, 31, 32), "TERRAIN_RESIZE_RULES");
    rejected(Intent(0, 0, 512, 32), "TERRAIN_RESIZE_RULES");
    rejected(Intent(0, 0, 288, 256), "TERRAIN_RESIZE_RULES");
    rejected(Intent(64, 0, 96, 32), "TERRAIN_RESIZE_OVERLAP");
    rejected(Intent(2, 0, 34, 32), "TERRAIN_RESIZE_PLAYABLE_CLIPPED");
    rejected(Intent(std::numeric_limits<int>::min(), 0, std::numeric_limits<int>::max(), 32), "TERRAIN_RESIZE_DIMENSION");
    rejected(Intent(0, 0, 0, 32), "TERRAIN_RESIZE_INTENT");
    rejected(Intent(-32, 0, 32, 32), "TERRAIN_RESIZE_BUDGET", {1, 16u * 1024u * 1024u});
    rejected(Intent(-32, 0, 32, 32), "TERRAIN_RESIZE_BUDGET", {256u * 1024u * 1024u, 1});
    auto bad = fixture.grid; bad.header.offset[0] += 1;
    Require(!ProjectTerrainResizeGeometry(bad, settings, Margins, Rules(), Intent(-32, 0, 32, 32)).Succeeded(),
        "unaligned origin cannot be silently rounded");
    bad = fixture.grid; bad.vertices[0].extendedTextureLayout = true;
    Require(!ProjectTerrainResizeGeometry(bad, settings, Margins, Rules(), Intent(-32, 0, 32, 32)).Succeeded(),
        "extended vertex layout cannot enter classic resize");
    bad = fixture.grid; bad.tiles.pop_back();
    Require(!ProjectTerrainResizeGeometry(bad, settings, Margins, Rules(), Intent(-32, 0, 32, 32)).Succeeded(),
        "partial tile topology cannot be resized");
    auto noRules = Rules(); noRules.minimumSide = 0;
    Require(!ProjectTerrainResizeGeometry(fixture.grid, settings, Margins, noRules, Intent(-32, 0, 32, 32)).Succeeded(),
        "missing actual dimension values have no fallback");
    auto settingsWithPayload = settings; settingsWithPayload.description.assign(50000, 'x');
    Require(!ProjectTerrainResizeGeometry(fixture.grid, settingsWithPayload, Margins, Rules(), Intent(-32, 0, 32, 32),
        {100000, 16u * 1024u * 1024u}).Succeeded(), "actual variable settings payload participates in memory budget");
}

inline void AtomicResizeAndHistory() {
    Fixture fixture(true);
    const auto originalWpm = fixture.Member("war3map.wpm");
    const auto originalSettings = fixture.Member("war3map.w3i");
    const auto originalUnits = fixture.Member("war3mapUnits.doo"), originalDoodads = fixture.Member("war3map.doo");
    const auto sourceTerrain = fixture.edits->Terrain();
    const auto owner = Take(TerrainResizeEditService::Capture(*fixture.archive, *fixture.edits, fixture.gameRoot));
    TerrainResizeLimits sourceOnly;
    sourceOnly.maximumWork = owner.CaptureWork() * 2 + sourceTerrain->vertices.size();
    const auto tooLittleWork = fixture.edits->PrepareTerrainResizeEdit(owner, Intent(-32, 0, 32, 32), sourceOnly);
    Require(!tooLittleWork.Succeeded() && HasCode({tooLittleWork.diagnostics}, "TERRAIN_RESIZE_BUDGET"),
        "owner and geometry consume one aggregate work budget before candidate allocation");
    sourceOnly = {}; sourceOnly.maximumCandidateBytes = owner.CaptureBudgetBytes();
    Require(!fixture.edits->PrepareTerrainResizeEdit(owner, Intent(-32, 0, 32, 32), sourceOnly).Succeeded(),
        "owner cannot leave zero candidate memory and still allocate geometry");
    const auto prepared = Take(fixture.edits->PrepareTerrainResizeEdit(owner, Intent(-32, 0, 32, 32)));
    Require(prepared.RetainedCommandBytes() > 0, "resize retains full reversible material");
    const auto revision = fixture.edits->Revision();
    const auto refused = fixture.edits->ApplyPreparedTerrainResizeEdit(prepared, [](const auto&) {
        return Status::Failure("Test", "TEST_DECLINED", "synthetic prepublish refusal");
    });
    Require(!refused.Succeeded() && fixture.edits->Revision() == revision && fixture.edits->Terrain() == sourceTerrain
        && !fixture.edits->CanUndo() && fixture.edits->Replacements().empty(), "rejected callback publishes no partial member or history");
    Check(fixture.edits->ApplyPreparedTerrainResizeEdit(prepared));
    Require(Grid(*fixture.edits) == TerrainLiteral(-32, 0, 32, 32), "atomic resize publishes full independent geometry");
    Check(fixture.edits->VerifyTerrainCurrentStructureInput());
    Require(!fixture.edits->VerifyTerrainPathingForSave().Succeeded(),
        "current structure capture is distinct from a native-save authorization");
    const auto shadow = Take(fixture.edits->TerrainResizeShadowDraft());
    Require(shadow.present && shadow.bytes == ShadowLiteral(-32, 0, 32, 32, true),
        "SHD nonzero disk bytes become FF, new outside cells are zero");
    const auto document = fixture.edits->Snapshot();
    Require(document.Member(MapDataKind::Units).sources.front().data == originalUnits
        && document.Member(MapDataKind::Doodads).sources.front().data == originalDoodads,
        "ordinary objects retain all original fields and world positions");
    Require(!fixture.edits->ApplyPreparedTerrainResizeEdit(prepared).Succeeded(), "old revision cannot reapply prepared resize");
    Require(fixture.edits->Undo(), "resize can undo");
    Require(Grid(*fixture.edits) == TerrainLiteral() && Wpm(*fixture.edits, originalWpm) == originalWpm,
        "undo restores complete original W3E and all WPM bits");
    Require(Take(fixture.edits->TerrainResizeShadowDraft()).bytes == ShadowLiteral(), "undo restores exact disk SHD including 02/80");
    Require(fixture.edits->Snapshot().Member(MapDataKind::Settings).sources.front().data == originalSettings,
        "undo restores complete original W3I");
    Require(!fixture.edits->IsDirty() && !fixture.edits->HasTerrainResizeChanges(), "undo returns to genuine original resize identity");
    Require(fixture.edits->Redo() && Grid(*fixture.edits) == TerrainLiteral(-32, 0, 32, 32), "redo restores full resized geometry");
    const auto after = fixture.edits->Terrain();
    const auto owner2 = Take(TerrainResizeEditService::Capture(*fixture.archive, *fixture.edits, fixture.gameRoot));
    const auto prepared2 = Take(fixture.edits->PrepareTerrainResizeEdit(owner2, Intent(32, 0, 64, 32)));
    const auto innerName = std::string("inner successful edit");
    const auto reentered = fixture.edits->ApplyPreparedTerrainResizeEdit(prepared2, [&](const auto&) {
        auto changed = *fixture.edits->Snapshot().Settings(); changed.mapName = innerName;
        return fixture.edits->EditSettings(changed);
    });
    Require(!reentered.Succeeded() && HasCode(reentered, "MAP_EDIT_PREPUBLISH_STALE") && fixture.edits->Terrain() == after
        && fixture.edits->Snapshot().Settings()->mapName == innerName, "reentrant callback keeps inner edit and rejects stale outer resize");
    auto other = fixture.FreshSession();
    Require(!other->PrepareTerrainResizeEdit(owner, Intent(-32, 0, 32, 32)).Succeeded(), "actual owner cannot authorize another session");
    Check(IO::WriteFileBytes(fixture.gameRoot / "WorldEditData.txt", Text(
        "[WorldEditMisc]\nMinimumMapSize=32\nMaximumMapSize=448\n[CameraMargins]\nLeft=1\nRight=2\nBottom=1\nTop=2\n")));
    Require(!owner2.VerifySources(*fixture.archive, *fixture.edits).Succeeded(), "startup source change invalidates owned resize provenance");
}

inline void AbsentShadowAndBudgetCancellation() {
    Fixture fixture(false, false);
    Resize(fixture, Intent(0, -32, 32, 32));
    const auto shadow = Take(fixture.edits->TerrainResizeShadowDraft());
    Require(!shadow.present && shadow.bytes.empty(), "missing SHD stays explicitly missing");
    const auto replacements = fixture.edits->Replacements();
    Require(std::none_of(replacements.begin(), replacements.end(), [](const auto& item) { return item.name == "war3map.shd"; }),
        "resize never invents a missing SHD member");
    const auto measured = Take(fixture.edits->MeasureTerrainJournalDraft(64u * 1024u * 1024u, 64u * 1024u * 1024u));
    Require(measured.retainedBytes > Grid(*fixture.edits).size() && measured.comparisonWork > 1000,
        "full grids and resize layers are counted before raw comparison");
    Require(!fixture.edits->MeasureTerrainJournalDraft(measured.retainedBytes - 1, 64u * 1024u * 1024u).Succeeded(),
        "retained resize budget can be tightened by caller");
    Require(!fixture.edits->FreezeForSave(1024).Succeeded(), "freeze cannot evade retained resize material budget");
    std::size_t copiedBytes = 0;
    const auto frozen = Take(fixture.edits->FreezeForSave(64u * 1024u * 1024u, &copiedBytes));
    Require(copiedBytes > 0 && copiedBytes < measured.retainedBytes && frozen->MatchesTerrainJournalDraft(*fixture.edits),
        "bounded freeze returns actual copied charge without charging shared resize grids as copies");
    const auto copied = copiedBytes;
    Require(!fixture.edits->FreezeForSave(1024, &copiedBytes).Succeeded() && copiedBytes == copied,
        "failed freeze never publishes a copied-byte receipt");
    Check(frozen->VerifyTerrainCurrentStructureInput(64u * 1024u * 1024u));
    const auto tinyBytes = frozen->VerifyTerrainCurrentStructureInput(1);
    const auto tinyWork = frozen->VerifyTerrainCurrentStructureInput(64u * 1024u * 1024u, 1);
    Require(!tinyBytes.Succeeded() && HasCode(tinyBytes, "TERRAIN_RESIZE_BUDGET")
        && !tinyWork.Succeeded() && HasCode(tinyWork, "TERRAIN_RESIZE_BUDGET"),
        "shared frozen current structure checks its own validation budget before scanning typed state");
    Require(!frozen->VerifyTerrainCurrentStructureInput(0).Succeeded()
        && !frozen->VerifyTerrainCurrentStructureInput(64u * 1024u * 1024u, TerrainLevelPropagationMaximumWork + 1).Succeeded(),
        "bounded current structure verification cannot disable or enlarge hard limits");
}

inline void ResizeCannotLaunderRawUnknownFields() {
    const auto rejected = [](unsigned mutation, bool afterResize) {
        Fixture fixture;
        if (afterResize) Resize(fixture, Intent(-32, 0, 32, 32));
        auto changed = *fixture.edits->Terrain();
        if (mutation == 0) changed.header.mainTileset = 'A';
        else if (mutation == 1) changed.vertices[changed.header.width + 1].waterHeightAndFlagsRaw ^= 0x8000u;
        else changed.vertices[changed.header.width + 1].groundHeightRaw ^= 0x4000u;
        Check(fixture.edits->SetTerrain(Take(SerializeMapTerrain(changed))));
        const auto revision = fixture.edits->Revision(); const auto before = fixture.edits->Terrain();
        if (afterResize) {
            const auto budgetFirst = fixture.edits->VerifyTerrainCurrentStructureInput(1);
            Require(!budgetFirst.Succeeded() && HasCode(budgetFirst, "TERRAIN_RESIZE_BUDGET"),
                "insufficient budget wins before a full invalid typed/raw verification");
        }
        const auto owner = TerrainResizeEditService::Capture(*fixture.archive, *fixture.edits, fixture.gameRoot);
        // 主地形改变可能已在实际资源读取时拒绝；能捕获的未知raw位必须在Core准备门拒绝。
        if (owner.Succeeded() && owner.value) {
            const auto prepared = fixture.edits->PrepareTerrainResizeEdit(*owner.value, Intent(0, -32,
                int(changed.header.width - 1), int(changed.header.height - 1)));
            Require(!prepared.Succeeded() && HasCode({prepared.diagnostics}, "TERRAIN_RESIZE_RAW_INPUT"),
                "raw unknown fields never become trusted through a later resize");
        } else Require(!owner.Succeeded(), "unavailable actual source must not create a resize owner");
        Require(fixture.edits->Revision() == revision && fixture.edits->Terrain() == before,
            "failed raw resize leaves current draft and history revision unchanged");
    };
    for (unsigned mutation = 0; mutation < 3; ++mutation) {
        rejected(mutation, false); rejected(mutation, true);
    }
    Fixture legitimate;
    TerrainBrush height; height.kind = TerrainBrushKind::Raise; height.radius = 0; height.strength = 16;
    const TerrainStrokePoint center{0, 0};
    Take(legitimate.edits->EditTerrain(height, std::span(&center, 1), false));
    Resize(legitimate, Intent(-32, 0, 32, 32));
    const auto& moved = legitimate.edits->Terrain()->vertices[16 * 65 + 48];
    Require(moved.groundHeightRaw == 8256, "legitimate known-bit height edit survives exact nearest-edge resize");
}

inline void ShadowOnlyResizeRemainsDirty() {
    Fixture fixture;
    const auto originalGrid = Grid(*fixture.edits), originalWpm = fixture.Member("war3map.wpm");
    Resize(fixture, Intent(-32, 0, 32, 32)); Resize(fixture, Intent(32, 0, 64, 32));
    Require(Grid(*fixture.edits) == originalGrid && Wpm(*fixture.edits, originalWpm) == originalWpm,
        "expand then crop can restore all W3E and WPM bytes");
    Require(fixture.edits->IsDirty() && fixture.edits->HasTerrainResizeChanges(),
        "normalized shadow remains an unsaved edit even when W3E and WPM match source");
    const auto replacements = fixture.edits->Replacements();
    const auto shadow = std::find_if(replacements.begin(), replacements.end(), [](const auto& item) { return item.name == "war3map.shd"; });
    Require(shadow != replacements.end() && shadow->data == ShadowLiteral(0, 0, 32, 32, true),
        "SHD-only net change is included in ordinary replacements");
    Require(fixture.edits->Undo() && fixture.edits->Undo() && !fixture.edits->IsDirty(),
        "undo to genuine physical identity restores raw shadow and clean state");
}

inline void TestTerrainResizeGeometryCases() {
    GeometryDirectionsAndLiteralBytes();
    PlayableAreaFollowsTheEdges();
    NewGroundPicksItsOwnVariations();
    GeometryRejectsInvalidDomainsAndBudgets();
    AtomicResizeAndHistory();
    AbsentShadowAndBudgetCancellation();
    ResizeCannotLaunderRawUnknownFields();
    ShadowOnlyResizeRemainsDirty();
}
} // namespace AudastraTest::TerrainResizeCases
