#include "../TerrainCornerRampFixtures.h"

#include <fstream>
#include <functional>
#include <iostream>

namespace {
using namespace War3Map;
using namespace War3Map::TerrainCornerRampFixtures;

void EqualPathing(const Bytes& actual, const Bytes& expected, const char* message) {
    if (actual == expected) return;
    std::string details = message;
    details += ": actual=" + std::to_string(actual.size()) + ", expected=" + std::to_string(expected.size());
    for (std::size_t index = 0; index < std::min(actual.size(), expected.size()); ++index) {
        if (actual[index] == expected[index]) continue;
        details += ", first_byte=" + std::to_string(index) + ", actual="
            + std::to_string(std::to_integer<unsigned>(actual[index])) + ", expected="
            + std::to_string(std::to_integer<unsigned>(expected[index]));
        break;
    }
    throw std::runtime_error(details);
}

Bytes SavedPathing(const Fixture& fixture, const MapDataEditSession& session) {
    auto plan = Take(TerrainPathingSave::PrepareForSave(*fixture.source, session, fixture.game));
    Require(plan.SaveGate().Succeeded(), "真实保存门通过");
    for (const auto& member : plan.Replacements())
        if (member.name == "war3map.wpm") return member.data;
    return fixture.members[1].data;
}

Bytes QueriedPathing(const Fixture& fixture) {
    auto result = fixture.members[1].data;
    const auto& header = fixture.edits->Terrain()->header;
    const auto width = (header.width - 1) * 4;
    for (std::uint32_t y = 0; y < (header.height - 1) * 4; ++y) {
        for (std::uint32_t x = 0; x < width; ++x) {
            const auto sampled = Take(fixture.edits->InspectTerrainPoint(
                {header.offset[0] + x * 32 + 16, header.offset[1] + y * 32 + 16}));
            Require(sampled.pathingState == TerrainPathingState::Available && sampled.pathingFlags, "实时逐格查询可用");
            result[16 + y * width + x] = std::byte(*sampled.pathingFlags);
        }
    }
    return result;
}

Bytes FullNativeReference(const Fixture& fixture) {
    // 故意直接走完整生成器，独立于保存计划的脏区裁片路径。
    auto resources = Take(TerrainPathingSave::CaptureNative(*fixture.source, fixture.grid,
        *fixture.edits->Terrain(), fixture.game, 64u * 1024u * 1024u));
    const auto generated = Take(resources.GenerateNative(*fixture.edits->Terrain(), TerrainNativeStage::After, 64u * 1024u * 1024u));
    auto expected = fixture.members[1].data;
    Require(expected.size() == generated.size() + 16, "完整原生参考形状");
    for (std::size_t i = 0; i < generated.size(); ++i)
        expected[i + 16] = (expected[i + 16] & std::byte{0x11}) | generated[i];
    return expected;
}

void WaterBlightCliffAndHistoryKeepSaveBytes() {
    Fixture fixture;
    auto reference = fixture.FreshSession();
    const auto source = std::shared_ptr<const MapArchiveSession>(fixture.source.get(), [](const auto*) {});
    TerrainPathingSave::BindRealtimePathing(*fixture.edits, source, fixture.game);
    std::vector<Bytes> history{fixture.members[1].data};
    const std::array points{TerrainStrokePoint{3072, 3072}};
    const auto check = [&] {
        std::cout << "Checking stroke " << history.size() << '\n';
        const auto actual = SavedPathing(fixture, *fixture.edits);
        EqualPathing(actual, FullNativeReference(fixture), "脏区保存WPM与完整原生生成器逐字节相同");
        EqualPathing(actual, SavedPathing(fixture, *reference), "有实时层与旧保存时重建WPM逐字节相同");
        EqualPathing(QueriedPathing(fixture), actual, "实时逐格查询等于最终保存WPM");
        history.push_back(actual);
    };
    const auto rules = fixture.Rules();
    TerrainWaterBrush water{TerrainWaterBrushKind::Shallow, TerrainBrushShape::Square, 2, 0, 7,
        Take(CaptureTerrainWaterStrokeAnchor(*fixture.edits->Terrain(), points.front()))};
    Take(fixture.edits->ApplyPreparedTerrainEdit(Take(fixture.edits->PrepareTerrainWaterEdit(rules, water, points, false))));
    Take(reference->ApplyPreparedTerrainEdit(Take(reference->PrepareTerrainWaterEdit(rules, water, points, false))));
    check();
    TerrainBrush blight;
    blight.kind = TerrainBrushKind::Blight;
    blight.shape = TerrainBrushShape::Square;
    blight.radius = 2;
    blight.value = true;
    Take(fixture.edits->EditTerrain(blight, points));
    Take(reference->EditTerrain(blight, points));
    check();
    TerrainBrush cliff;
    cliff.kind = TerrainBrushKind::CliffLevel;
    cliff.shape = TerrainBrushShape::Square;
    cliff.size = 3;
    cliff.levelDelta = 1;
    const auto cliffRules = fixture.Rules();
    Take(fixture.edits->ApplyPreparedTerrainEdit(Take(fixture.edits->PrepareTerrainCliffEdit(cliffRules, cliff, points, false))));
    Take(reference->ApplyPreparedTerrainEdit(Take(reference->PrepareTerrainCliffEdit(cliffRules, cliff, points, false))));
    check();
    for (std::size_t index = history.size() - 1; index; --index) {
        Require(fixture.edits->Undo() && reference->Undo(), "地形和通行一起撤销");
        Require(QueriedPathing(fixture) == history[index - 1], "撤销恢复完整实时WPM");
        Require(SavedPathing(fixture, *fixture.edits) == SavedPathing(fixture, *reference), "撤销不改变保存结果");
    }
    for (std::size_t index = 1; index < history.size(); ++index) {
        Require(fixture.edits->Redo() && reference->Redo(), "地形和通行一起重做");
        Require(QueriedPathing(fixture) == history[index], "重做恢复完整实时WPM");
    }
}

// 换掉来源里的地形；通行按完整生成器重算，让来源自己前后一致。
void UseTerrain(Fixture& fixture) {
    RefreshTerrainDerived(fixture.grid, 0, 0, 33, 33);
    fixture.members[0].data = Take(SerializeMapTerrain(fixture.grid));
    const auto write = [&](const char* name) {
        fixture.source = std::make_unique<MapArchiveSession>(Take(MapArchiveSession::Open(
            Take(WriteVerifiedArchive(fixture.root / name, fixture.members)).path)));
    };
    write("terrain.w3x");
    const auto rules = Take(TerrainPathingSave::CaptureNative(*fixture.source, fixture.grid, fixture.grid, fixture.game, kBudget));
    const auto generated = Take(rules.GenerateNative(fixture.grid, TerrainNativeStage::Before, kBudget));
    auto& pathing = fixture.members[1].data;
    for (std::size_t i = 0; i < generated.size(); ++i) pathing[i + 16] = (pathing[i + 16] & std::byte{0x11}) | generated[i];
    write("ready.w3x");
    fixture.edits = fixture.FreshSession();
}

struct Stroke {
    std::uint32_t x, y;  // 落笔的顶点
    int level = 0;       // 悬崖：抬一层、降一层，或跟落笔处同一层
    std::optional<TerrainWaterBrushKind> water; // 有值就是水
    std::uint32_t size = 2;
};

// 跟界面一样：冻结会话，在副本上准备好地形和通行，再一起提交。
Result<TerrainStrokeResult> Draw(Fixture& fixture, const Stroke& stroke, bool followDoodads = false) {
    const std::array points{TerrainStrokePoint{stroke.x * 128.0, stroke.y * 128.0}};
    const auto rules = fixture.Rules();
    std::size_t copied = 0;
    const auto frozen = Take(fixture.edits->FreezeForSave(kBudget, &copied));
    TerrainBrush cliff;
    cliff.kind = TerrainBrushKind::CliffLevel;
    cliff.shape = TerrainBrushShape::Square;
    cliff.size = stroke.size;
    cliff.levelDelta = stroke.level;
    const auto prepared = stroke.water
        ? frozen->PrepareTerrainWaterEdit(rules, {*stroke.water, TerrainBrushShape::Square, stroke.size, 0, 7,
            Take(CaptureTerrainWaterStrokeAnchor(*frozen->Terrain(), points[0], rules.WaterBrushRules()->maximumCliffLevel))}, points, followDoodads)
        : frozen->PrepareTerrainCliffEdit(rules, cliff, points, followDoodads);
    if (!prepared.Succeeded()) return {{}, prepared.diagnostics};
    const auto complete = TerrainPathingSave::CompleteRealtimeTerrainEdit(*frozen, *prepared.value, {}, copied);
    if (!complete.Succeeded()) return {{}, complete.diagnostics};
    return fixture.edits->ApplyPreparedTerrainEdit(*complete.value);
}

void BindRealtime(Fixture& fixture) {
    TerrainPathingSave::BindRealtimePathing(*fixture.edits,
        std::shared_ptr<const MapArchiveSession>(fixture.source.get(), [](const auto*) {}), fixture.game);
}

// 真写一份文件并以它为新来源继续编辑，撤销记录留着。
void SaveAs(Fixture& fixture, const char* name) {
    const auto plan = Take(TerrainPathingSave::PrepareForSave(*fixture.source, *fixture.edits, fixture.game));
    Require(plan.SaveGate().Succeeded(), "真实保存门通过");
    auto output = fixture.edits->Replacements();
    Require(plan.InstallPathingOutput(*fixture.edits, output).Succeeded()
        && plan.VerifyForSave(*fixture.edits, fixture.source->SourceSha256(), output).Succeeded(), "输出与会话一致");
    auto saved = Take(MapArchiveSession::Open(Take(fixture.source->SaveCandidate(fixture.root / name, output)).path));
    Require(plan.VerifyReadback(saved).Succeeded()
        && plan.CommitSaved(*fixture.edits, MapDocument::FromArchive(saved)).Succeeded(), "写出后回读一致");
    fixture.source = std::make_unique<MapArchiveSession>(std::move(saved));
    BindRealtime(fixture);
}

// 悬崖没选类型、样式大于2、落在地图最边上或不可玩区里、挨着边界和坡道：原版的地图里都有，
// 界面上也都画得出来。每一笔都要存得了，通行等于完整生成器重算的；存盘以后撤销、重做也一样。
void WhateverIsDrawnCanBeSaved() {
    using Vertex = TerrainVertex;
    struct Case {
        const char* name;
        std::function<void(Vertex&, unsigned, unsigned)> prepare;
        std::vector<Stroke> strokes;
    };
    constexpr auto shallow = TerrainWaterBrushKind::Shallow, deep = TerrainWaterBrushKind::Deep;
    const auto ramp = [](Vertex& vertex, unsigned x, unsigned y) {
        vertex.cliffAndLayerRaw = y < 16 ? 0xf2 : y == 16 ? 2 : 3;
        if (x == 16 && y >= 15 && y <= 17) vertex.textureAndFlagsRaw |= 0x10;
    };
    const std::vector<Case> cases{
        {"cliffs without a chosen type", [](Vertex& vertex, unsigned, unsigned) { vertex.cliffAndLayerRaw |= 0xf0; },
            {{16, 12, 1}, {16, 16, -1}, {17, 17, 0, shallow}, {8, 16, 0, deep}}},
        {"cliff variations above two", [](Vertex& vertex, unsigned, unsigned) { vertex.variationRaw = 0xa3; },
            {{15, 15, 1}, {17, 17, -1}, {16, 4, 0, shallow}}},
        {"the very edge of the map", [](Vertex& vertex, unsigned, unsigned) { vertex.cliffAndLayerRaw |= 0xf0; },
            {{0, 0, 1}, {32, 32, 1}, {32, 0, 0, deep}, {0, 32, 0, shallow}}},
        {"outside the playable area", [](Vertex& vertex, unsigned x, unsigned y) {
            vertex.cliffAndLayerRaw |= 0xf0;
            if (x < 6 || y < 6 || x > 26 || y > 26) vertex.waterHeightAndFlagsRaw |= 0x4000;
        }, {{4, 10, 1}, {27, 20, 1}, {20, 5, 0, shallow}}},
        {"beside a boundary", [](Vertex& vertex, unsigned x, unsigned) {
            vertex.cliffAndLayerRaw |= 0xf0;
            if (x == 20) vertex.textureAndFlagsRaw |= 0x80;
        }, {{21, 10, 1}, {18, 20, 1}, {22, 22, 0, shallow}}},
        {"beside a ramp", ramp, {{19, 13, 1, {}, 1}, {13, 13, 0, shallow, 1}}},
        {"over a ramp", ramp, {{16, 15, 0, shallow}, {16, 17, 1}}}};
    for (const auto& item : cases) {
        Fixture fixture;
        for (unsigned y = 0; y < 33; ++y) for (unsigned x = 0; x < 33; ++x) item.prepare(fixture.grid.vertices[y * 33 + x], x, y);
        UseTerrain(fixture);
        BindRealtime(fixture);
        std::vector<Bytes> terrain{fixture.members[0].data}, pathing{fixture.members[1].data};
        for (const auto& stroke : item.strokes) {
            const auto drawn = Draw(fixture, stroke);
            if (!drawn.Succeeded()) throw std::runtime_error(std::string(item.name) + ", stroke " + std::to_string(terrain.size())
                + ": " + drawn.diagnostics.front().code + " " + drawn.diagnostics.front().message);
            terrain.push_back(Take(SerializeMapTerrain(*fixture.edits->Terrain())));
            pathing.push_back(SavedPathing(fixture, *fixture.edits));
            Require(terrain.back() != terrain[terrain.size() - 2], "每一笔都真的改了地形");
            EqualPathing(pathing.back(), FullNativeReference(fixture), item.name);
            EqualPathing(QueriedPathing(fixture), pathing.back(), item.name);
        }
        const auto written = [&](std::size_t index) {
            EqualPathing(Take(fixture.source->ReadMember("war3map.wpm")), pathing[index], item.name);
            Require(Take(fixture.source->ReadMember("war3map.w3e")) == terrain[index], "文件里就是这一步的地形");
        };
        SaveAs(fixture, "drawn.w3x"); written(item.strokes.size());
        while (fixture.edits->Undo()) {}
        SaveAs(fixture, "undone.w3x"); written(0);
        while (fixture.edits->Redo()) {}
        SaveAs(fixture, "redone.w3x"); written(item.strokes.size());
        std::cout << "drawn and saved: " << item.name << '\n';
    }
}

// 只有一种不能存：用到了地图悬崖类型表里没有的类型。要说清楚是哪个点。
void AnUnknownCliffTypeNamesItsPlace() {
    Fixture fixture;
    auto terrain = *fixture.edits->Terrain();
    terrain.vertices[7 * 33 + 5].cliffAndLayerRaw = 0x33;
    Require(fixture.edits->SetTerrain(Take(SerializeMapTerrain(terrain))).Succeeded(), "草稿可以带进来");
    const auto plan = Take(TerrainPathingSave::PrepareForSave(*fixture.source, *fixture.edits, fixture.game));
    const auto gate = plan.SaveGate();
    Require(!gate.Succeeded() && std::any_of(gate.diagnostics.begin(), gate.diagnostics.end(),
        [](const auto& item) { return item.message.find("顶点(5,7)") != std::string::npos; }), "说明是哪个顶点");
}

// 一笔里跟着升降的地物很多也照样画得下：工作量预算是防失控的，不是拿来挡正常地图的。
void ManyPlacedObjectsFollowOneStroke() {
    Fixture fixture;
    constexpr int count = 4200;
    const auto kept = fixture.doodads.doodads.size();
    for (int i = 0; i < count; ++i) {
        auto doodad = fixture.doodads.doodads.front();
        doodad.creationId = 1000 + i;
        doodad.position = {1930.0f + static_cast<float>(i % 64) * 3.75f, 1930.0f + static_cast<float>(i / 64) * 3.5f, 0.0f};
        fixture.doodads.doodads.push_back(doodad);
    }
    for (auto& member : fixture.members) if (member.name == "war3map.doo") member.data = Take(fixture.doodads.Serialize());
    UseTerrain(fixture);
    BindRealtime(fixture);
    Take(Draw(fixture, {16, 16, 1}, true));
    const auto after = Take(fixture.edits->Snapshot(MapDataKind::Doodads, kBudget));
    std::size_t moved = 0;
    for (std::size_t i = kept; i < after.Doodads()->doodads.size(); ++i) moved += after.Doodads()->doodads[i].position[2] != 0.0f;
    Require(moved > count / 2, "站在这一笔上的地物都跟着抬高");
    EqualPathing(SavedPathing(fixture, *fixture.edits), FullNativeReference(fixture), "带很多地物的一笔照样存得了");
}

void WorkerPreparationKeepsRealCommandIdentityAndRejectsStale() {
    Fixture fixture;
    const auto source = std::shared_ptr<const MapArchiveSession>(fixture.source.get(), [](const auto*) {});
    TerrainPathingSave::BindRealtimePathing(*fixture.edits, source, fixture.game);
    const std::array points{TerrainStrokePoint{3072, 3072}};
    const auto rules = fixture.Rules();
    const TerrainWaterBrush water{TerrainWaterBrushKind::Shallow, TerrainBrushShape::Square, 2, 0, 7,
        Take(CaptureTerrainWaterStrokeAnchor(*fixture.edits->Terrain(), points.front()))};
    const auto geometry = Take(fixture.edits->PrepareTerrainWaterEdit(rules, water, points, false));
    std::size_t copied = 0;
    auto frozen = Take(fixture.edits->FreezeForSave(kBudget, &copied));
    auto readSource = Take(TerrainPathingSave::CaptureRealtimeReadSource(*frozen));
    Require(readSource && readSource->HasSourceCaptureLease() && readSource->HasSameSourceIdentity(*source)
        && !source->HasSourceCaptureLease(), "worker独占来源租约，活动基线不被固定");
    auto prepared = Take(TerrainPathingSave::CompleteRealtimeTerrainEdit(*frozen, geometry, readSource, copied));
    Require(fixture.edits->Revision() == 0 && !fixture.edits->CanUndo(), "后台准备不消费修订或撤销身份");
    Take(fixture.edits->ApplyPreparedTerrainEdit(prepared));
    const auto first = fixture.edits->LastAppliedEdit().CommandIdentity();
    EqualPathing(QueriedPathing(fixture), SavedPathing(fixture, *fixture.edits), "worker浅水查询等于保存WPM");
    TerrainBrush brush;
    brush.kind = TerrainBrushKind::Blight;
    brush.radius = 2;
    brush.value = true;
    const auto blight = Take(fixture.edits->PrepareTerrainEdit(brush, points));
    frozen = Take(fixture.edits->FreezeForSave(kBudget, &copied));
    prepared = Take(TerrainPathingSave::CompleteRealtimeTerrainEdit(*frozen, blight, readSource, copied));
    Take(fixture.edits->ApplyPreparedTerrainEdit(prepared));
    Require(fixture.edits->LastAppliedEdit().CommandIdentity() == first + 1,
        "私有重放没有占用或重复使用真实命令身份");
    EqualPathing(QueriedPathing(fixture), SavedPathing(fixture, *fixture.edits), "worker荒芜查询等于保存WPM");
    brush.value = false;
    const auto next = Take(fixture.edits->PrepareTerrainEdit(brush, points));
    frozen = Take(fixture.edits->FreezeForSave(kBudget, &copied));
    Fixture other;
    const auto otherSource = std::shared_ptr<const MapArchiveSession>(other.source.get(), [](const auto*) {});
    TerrainPathingSave::BindRealtimePathing(*other.edits, otherSource, other.game);
    const auto wrongSource = Take(TerrainPathingSave::CaptureRealtimeReadSource(*other.edits));
    Require(!TerrainPathingSave::CompleteRealtimeTerrainEdit(*frozen, next, wrongSource, copied).Succeeded(),
        "另一个文件即使内容相同也不能借租约替代原来源");
    const auto pending = Take(TerrainPathingSave::CompleteRealtimeTerrainEdit(*frozen, next, readSource, copied));
    Require(fixture.edits->Undo(), "制造实际修订漂移");
    const auto before = QueriedPathing(fixture);
    Require(!fixture.edits->ApplyPreparedTerrainEdit(pending).Succeeded() && QueriedPathing(fixture) == before,
        "过期worker结果不提交派生层或地形");
}

void PureBlightAndRejectedBudgetAreAtomic() {
    Fixture fixture;
    const auto source = std::shared_ptr<const MapArchiveSession>(fixture.source.get(), [](const auto*) {});
    TerrainPathingSave::BindRealtimePathing(*fixture.edits, source, fixture.game);
    TerrainBrush brush;
    brush.kind = TerrainBrushKind::Blight;
    brush.radius = 2;
    brush.value = true;
    const std::array points{TerrainStrokePoint{3072, 3072}};
    Take(fixture.edits->EditTerrain(brush, points));
    Require(QueriedPathing(fixture) == SavedPathing(fixture, *fixture.edits), "纯荒芜沿用原保存分支");
    Require(fixture.edits->Undo(), "预算负例从原基线开始");
    TerrainPathingSave::BindRealtimePathing(*fixture.edits, source, fixture.game, 1024);
    const auto before = Take(SerializeMapTerrain(*fixture.edits->Terrain()));
    const auto revision = fixture.edits->Revision();
    Require(!fixture.edits->EditTerrain(brush, points).Succeeded(), "预算不足拒绝整笔");
    Require(fixture.edits->Revision() == revision && !fixture.edits->CanUndo() && fixture.edits->CanRedo()
        && Take(SerializeMapTerrain(*fixture.edits->Terrain())) == before
        && QueriedPathing(fixture) == fixture.members[1].data, "失败不发布地形、通行或历史前缀");
}

void DirectoryCandidateUsesSameLayerAndRejectsDrift() {
    Fixture fixture;
    const auto directory = fixture.root / "workspace";
    for (const auto& member : fixture.members) {
        const auto path = directory / std::filesystem::path(member.name);
        std::filesystem::create_directories(path.parent_path());
        std::ofstream output(path, std::ios::binary);
        output.write(reinterpret_cast<const char*>(member.data.data()), static_cast<std::streamsize>(member.data.size()));
        Require(output.good(), "写入原创目录夹具");
    }
    const auto workspace = Take(DirectoryWorkspace::Open(directory));
    TerrainBrush brush;
    brush.kind = TerrainBrushKind::Blight;
    brush.radius = 2;
    brush.value = true;
    const std::array points{TerrainStrokePoint{3072, 3072}};
    const auto prepared = Take(PrepareTerrainEdit(*fixture.edits, fixture.Document(), fixture.Binding(), brush, points));
    auto candidate = fixture.FreshSession();
    Take(candidate->EditTerrain(brush, points));
    Require(TerrainPathingSave::RefreshRealtimePathing(*candidate, workspace.Snapshot(), fixture.game).Succeeded(),
        "目录重放的未发布候选更新派生层");
    const auto qualified = Take(TerrainPathingSave::WithRealtimeCandidate(prepared, *fixture.edits, *candidate));
    Take(ApplyTerrainEdit(*fixture.edits, fixture.Document(), qualified));
    const auto revision = fixture.edits->Revision();
    EqualPathing(QueriedPathing(fixture), SavedPathing(fixture, *fixture.edits), "目录与归档共用保存WPM");
    Require(fixture.edits->Undo(), "密封目录候选撤销");
    EqualPathing(QueriedPathing(fixture), fixture.members[1].data, "目录候选通行与地形一起撤销");
    Require(fixture.edits->Redo(), "密封目录候选重做");
    EqualPathing(QueriedPathing(fixture), SavedPathing(fixture, *fixture.edits), "目录候选通行与地形一起重做");
    const auto afterHistory = fixture.edits->Revision();
    Require(afterHistory == revision + 2, "仅撤销和重做推进编辑修订");
    Require(TerrainPathingSave::RefreshRealtimePathing(*fixture.edits, workspace.Snapshot(), fixture.game).Succeeded(),
        "目录只读刷新可重复");
    Require(fixture.edits->Revision() == afterHistory, "只读派生刷新不消费编辑修订");
    const auto before = QueriedPathing(fixture);
    {
        std::ofstream output(directory / "TerrainArt/Terrain.slk", std::ios::binary | std::ios::app);
        output << "\n// changed fixture source\n";
        Require(output.good(), "制造真实来源漂移");
    }
    Require(!TerrainPathingSave::RefreshRealtimePathing(*fixture.edits, workspace.Snapshot(), fixture.game).Succeeded()
        && fixture.edits->Revision() == afterHistory && QueriedPathing(fixture) == before,
        "目录来源漂移不能发布派生层或消费修订");
}
} // namespace

int main() {
    try {
        WaterBlightCliffAndHistoryKeepSaveBytes();
        WhateverIsDrawnCanBeSaved();
        AnUnknownCliffTypeNamesItsPlace();
        ManyPlacedObjectsFollowOneStroke();
        WorkerPreparationKeepsRealCommandIdentityAndRejectsStale();
        PureBlightAndRejectedBudgetAreAtomic();
        DirectoryCandidateUsesSameLayerAndRejectsDrift();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
