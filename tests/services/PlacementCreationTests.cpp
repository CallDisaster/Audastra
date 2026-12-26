#include "../MapDataFixtures.h"
#include "ObjectCommandsFixture.h"
#include "War3MapCore/Services/PlacementCreation.h"
#include "War3MapCore/Trigger/TriggerDocument.h"
#include <cmath>
#include <iostream>
#include <limits>
#include <set>

namespace {
using namespace War3Map;
using namespace Services;
using ObjectData::ObjectType;
void Require(bool condition, const char* text) { if (!condition) throw std::runtime_error(text); }
MapData::TerrainPointSample Sample() {
    MapData::TerrainPointSample sample; sample.point = {64, -128}; sample.groundHeight = 30; return sample;
}
void FourKindsAndNativeFields() {
    Tests::ObjectCommandsFixture fixture;
    for (const auto& kind : Tests::ObjectCommandsFixture::kinds) {
        if (kind.type != ObjectType::Unit && kind.type != ObjectType::Item
            && kind.type != ObjectType::Doodad && kind.type != ObjectType::Destructable) continue;
        auto context = fixture.Context(kind.type);
        const auto custom = PlanObjectCreation(context, kind.base, std::string(kind.custom), {});
        Require(custom.Succeeded(), "real custom parent fixture");
        *fixture.documents[static_cast<std::size_t>(kind.type)] = custom.value->after;
        for (const auto* id : {kind.base, kind.custom}) {
            PlacementCreateRequest request; request.type = kind.type; request.rawcode = id;
            request.point = Sample().point; request.heightOffset = 12; request.facingRadians = 1.25f;
            request.variation = 3; request.scale = {1, 2, 0.5f};
            const auto result = PreparePlacementCreation(request, context, Sample());
            Require(result.Succeeded(), "four standard/custom kinds accepted");
            std::visit([&](const auto& row) {
                Require(row.rawcode == id && row.position == std::array<float, 3>{64, -128, 42}
                    && row.rotation == 1.25f && row.variation == 3 && row.scale == *request.scale,
                    "native position, rotation and variation preserved");
            }, *result.value);
            if (kind.type == ObjectType::Item) Require(std::get<MapData::UnitPlacement>(*result.value).owner == 15, "items neutral owner");
        }
    }
    PlacementCreateRequest request; request.rawcode = "u001"; request.point = Sample().point;
    request.owner = 15; request.heroLevel = 25; request.hitPointsPercent = 75; request.mana = 240;
    auto context = fixture.Context(ObjectType::Unit), items = fixture.Context(ObjectType::Item);
    request.itemSets = {{{{"i001", 40}, {"i001", 60}}}};
    const auto record = PreparePlacementCreation(request, context, Sample(), &items);
    Require(record.Succeeded(), "actual item directory validates inline drop groups");
    const auto& unit = std::get<MapData::UnitPlacement>(*record.value);
    Require(unit.owner == 15 && unit.heroLevel == 25 && unit.hitPoints == 75 && unit.mana == 240
        && unit.itemSets.size() == 1 && unit.itemSets[0].items.size() == 2 && unit.droppedItemTable == -1,
        "mana remains absolute; native inline drops unchanged");
    Require(context.document->Objects().size() == 1, "preparing placements preserves the existing custom object");
}
void PosesFollowTheObjectData() {
    const auto near = [](float value, double expected) { return std::abs(value - expected) < 1e-5; };
    PlacementCreateRequest request; request.type = ObjectType::Destructable; request.rawcode = "b001"; request.point = Sample().point;
    // 物编没写时：朝向 270°、缩放 1。
    Tests::ObjectCommandsFixture plain;
    auto record = PreparePlacementCreation(request, plain.Context(ObjectType::Destructable), Sample());
    Require(record.Succeeded(), "plain destructable");
    auto placed = std::get<MapData::DoodadPlacement>(*record.value);
    Require(near(placed.rotation, 4.71238898) && placed.scale == std::array<float, 3>{1, 1, 1}, "default pose without object data");
    // 固定朝向的类型：给不给朝向都用物编的；缩放没给时取允许范围里离 1 最近的，给了就用给的。
    Tests::ObjectCommandsFixture gate(false, true);
    const auto context = gate.Context(ObjectType::Destructable);
    record = PreparePlacementCreation(request, context, Sample());
    Require(record.Succeeded(), "gate-like destructable");
    placed = std::get<MapData::DoodadPlacement>(*record.value);
    Require(near(placed.rotation, 1.57079633) && near(placed.scale[0], 0.9) && placed.scale[1] == placed.scale[0] && placed.scale[2] == placed.scale[0],
        "fixed facing and allowed scale come from the object data");
    request.facingRadians = 3; request.scale = {2, 2, 2};
    record = PreparePlacementCreation(request, context, Sample());
    placed = std::get<MapData::DoodadPlacement>(*record.value);
    Require(near(placed.rotation, 1.57079633) && placed.scale == std::array<float, 3>{2, 2, 2}, "a fixed facing wins over the request, a given scale is kept");
    // 单独的字段行：-1 表示不固定；类型不是数字或范围写反时按默认。
    const auto pose = [](std::initializer_list<std::pair<const char*, ObjectData::Value>> fields) {
        std::vector<ObjectFieldRow> rows;
        for (const auto& [id, value] : fields) { ObjectFieldRow row; row.key.fieldId = id; row.value = value; rows.push_back(std::move(row)); }
        return ReadPlacementTypePose(rows);
    };
    auto read = pose({{"dfxr", -1.0f}, {"dmis", 0.8f}, {"dmas", 1.2f}});
    Require(!read.fixedFacing && near(read.facingRadians, 4.71238898) && read.scale == 1, "minus one leaves the facing free, 1 stays when allowed");
    read = pose({{"dfxr", 0.0f}, {"dmis", 1.5f}, {"dmas", 2.0f}});
    Require(read.fixedFacing && read.facingRadians == 0 && read.scale == 1.5f, "zero degrees is a fixed facing");
    read = pose({{"bfxr", std::string("x")}, {"bmis", 2.0f}, {"bmas", 1.0f}});
    Require(!read.fixedFacing && read.scale == 1, "unusable values fall back to the default pose");
}
// 随机的样子照原版编辑器来：第几种变化、整度数的朝向、物编范围里的大小，三项各有开关。
void LooksAreDrawnLikeTheWorldEditorDoes() {
    Tests::ObjectCommandsFixture fixture(false, true);
    const auto rock = ReadPlacementTypePose(fixture.Context(ObjectType::Doodad), "D001");
    Require(rock.variations == 2 && !rock.fixedFacing && rock.randomScale && rock.scale == 1
        && rock.scaleMinimum == 0.8f && rock.scaleMaximum == 1.2f, "what may vary comes from the object data");
    std::set<std::uint32_t> variations; std::set<float> facings, scales;
    for (std::uint64_t seed = 0; seed < 200; ++seed) {
        const auto look = ChoosePlacementLook(rock, {true, true, true}, 0, seed);
        const double degrees = look.facingRadians * 180 / 3.14159265358979;
        Require(look.variation < 2 && look.facingRadians >= 0 && look.facingRadians < 6.28318530718f && std::abs(degrees - std::round(degrees)) < 1e-3
            && look.scale >= 0.8f && look.scale <= 1.2f, "whole degrees, a size inside the allowed range");
        // 关掉其中一项不影响另外两项，同一个种子总是同一个样子
        const auto kept = ChoosePlacementLook(rock, {false, true, true}, 1, seed);
        Require(kept.variation == 1 && kept.facingRadians == look.facingRadians && kept.scale == look.scale, "a chosen variation leaves the rest alone");
        const auto still = ChoosePlacementLook(rock, {true, false, false}, 0, seed);
        Require(still.variation == look.variation && still.facingRadians == rock.facingRadians && still.scale == 1, "facing and size switched off");
        variations.insert(look.variation); facings.insert(look.facingRadians); scales.insert(look.scale);
    }
    Require(variations.size() == 2 && facings.size() > 100 && scales.size() > 100, "all of them really vary");
    Require(ChoosePlacementLook(rock, {false, false, false}, 9, 1).variation == 1, "a variation the type does not have becomes its last one");
    // 大门：朝向和大小都定死，开着随机也不变
    const auto gate = ReadPlacementTypePose(fixture.Context(ObjectType::Destructable), "b001");
    const auto look = ChoosePlacementLook(gate, {true, true, true}, 0, 7);
    Require(gate.variations == 1 && look.variation == 0 && look.facingRadians == gate.facingRadians && look.scale == 0.9f, "fixed poses stay fixed");
    // 不允许随机比例的类型：范围再大也按默认的大小
    auto pinned = rock; pinned.randomScale = false;
    Require(ChoosePlacementLook(pinned, {true, true, true}, 0, 3).scale == 1, "the size varies only where the object data allows it");
}
void RejectUnknownAndInvalidInputs() {
    Tests::ObjectCommandsFixture fixture; auto context = fixture.Context(ObjectType::Unit);
    auto items = fixture.Context(ObjectType::Item);
    PlacementCreateRequest valid; valid.rawcode = "u001"; valid.point = Sample().point;
    auto approximate = Sample(); approximate.groundHeightApproximate = true;
    const auto imprecise = PreparePlacementCreation(valid, context, approximate);
    Require(!imprecise.Succeeded() && !imprecise.value && imprecise.diagnostics.size() == 1
        && imprecise.diagnostics.front().code == "PLACEMENT_TERRAIN_APPROXIMATE",
        "precise creation cannot consume an unbound approximate ramp height");
    auto reject = [&](PlacementCreateRequest request) {
        Require(!PreparePlacementCreation(request, context, Sample(), &items).Succeeded(), "bad request must fail");
    };
    auto bad = valid; bad.rawcode = "xxxx"; reject(bad);
    bad = valid; bad.rawcode = "u00"; reject(bad);
    bad = valid; bad.type = ObjectType::Ability; reject(bad);
    bad = valid; bad.type = ObjectType::Item; reject(bad);
    bad = valid; bad.point.x += 1; reject(bad);
    bad = valid; bad.heightOffset = std::numeric_limits<float>::infinity(); reject(bad);
    bad = valid; bad.scale = {1, 0, 1}; reject(bad);
    bad = valid; bad.scale = {1, 1001, 1}; reject(bad);
    bad = valid; bad.facingRadians = -0.01f; reject(bad);
    bad = valid; bad.facingRadians = 6.28318530718f; reject(bad);
    bad = valid; bad.owner = 16; reject(bad);
    bad = valid; bad.heroLevel = 0; reject(bad);
    bad = valid; bad.hitPointsPercent = 101; reject(bad);
    bad = valid; bad.mana = -2; reject(bad);
    bad = valid; bad.itemSets = {{{{"i001", 101}}}}; reject(bad);
    bad = valid; bad.itemSets = {{{{"i001", 60}, {"i001", 50}}}}; reject(bad);
    bad = valid; bad.itemSets = {{{{"xxxx", 50}}}}; reject(bad);
    bad = valid; bad.itemSets.resize(33); reject(bad);
    bad = valid; bad.itemSets = {{{{"i001", 100}}}};
    Require(!PreparePlacementCreation(bad, context, Sample()).Succeeded(), "missing real drops source rejected");
    context.standard = nullptr;
    Require(!PreparePlacementCreation(valid, context, Sample()).Succeeded(), "missing standard source rejected");
    auto item = fixture.Context(ObjectType::Item); bad = valid; bad.type = ObjectType::Item; bad.rawcode = "i001"; bad.owner = 0;
    Require(!PreparePlacementCreation(bad, item, Sample()).Succeeded(), "item owner is not silently discarded");
    bad.owner.reset(); bad.mana = 1;
    Require(!PreparePlacementCreation(bad, item, Sample()).Succeeded(), "item mana not silently discarded");
    auto doodad = fixture.Context(ObjectType::Doodad); bad = valid; bad.type = ObjectType::Doodad; bad.rawcode = "D001"; bad.owner = 0;
    Require(!PreparePlacementCreation(bad, doodad, Sample()).Succeeded(), "doodad owner rejected");
    // 循环/断裂父链由同一物编命令服务拒绝，不能只看到自定义 rawcode 就放行。
    auto parsed = ObjectData::LniObjectCodec(ObjectType::Unit).Parse(Tests::ObjectBytes("[U001]\n_parent=\"U002\"\n[U002]\n_parent=\"U001\"\n"));
    auto* cyclic = parsed.Succeeded() ? dynamic_cast<ObjectData::LniObjectDocument*>(parsed.document.get()) : nullptr;
    Require(cyclic != nullptr, "cycle fixture parses");
    context = fixture.Context(ObjectType::Unit); context.document = cyclic; valid.rawcode = "U001";
    Require(!PreparePlacementCreation(valid, context, Sample()).Succeeded(), "cyclic inheritance rejected");
}
// 两个步兵和一个农民共用编号 20，两棵树共用编号 5。触发器用到的那个留着编号，别的换新的。
void TriggersKeepTheNumberTheyUse() {
    auto units = MapData::ParseUnitPlacements(MapDataFixtures::EmptyUnitsV8Sub11());
    auto trees = MapData::ParseDoodadPlacements(MapDataFixtures::EmptyDoodadsV8Sub11());
    Require(units.Succeeded() && trees.Succeeded(), "empty fixtures parse");
    MapData::UnitPlacement unit; unit.creationId = 20; unit.owner = 1; unit.scale = {1, 1, 1};
    for (const auto* rawcode : {"hfoo", "hfoo", "hpea"}) { unit.rawcode = rawcode; units.value->units.push_back(unit); }
    MapData::DoodadPlacement tree; tree.rawcode = "LTlt"; tree.creationId = 5; tree.flags = 2; tree.scale = {1, 1, 1};
    trees.value->doodads = {tree, tree};
    const auto unitBytes = units.value->Serialize(), treeBytes = trees.value->Serialize();
    Require(unitBytes.Succeeded() && treeBytes.Succeeded(), "fixtures serialize");
    const std::vector<MapArchiveMember> members{{"war3map.w3i", MapDataFixtures::FullMapSettingsV25().bytes},
        {"war3mapUnits.doo", *unitBytes.value}, {"war3map.doo", *treeBytes.value}};
    const auto source = MapDocument::FromMembers(members);
    const auto numbers = [&](const Trigger::TriggerDocument* triggers) {
        MapData::MapDataEditSession edits(source);
        const auto changed = RenumberRepeatedPlacements(edits, triggers);
        Require(changed.Succeeded() && *changed.value == 3, "three placements get a new number");
        const auto after = edits.Snapshot();
        std::vector<std::int32_t> result;
        for (const auto& row : after.Units()->units) result.push_back(row.creationId);
        for (const auto& row : after.Doodads()->doodads) result.push_back(row.creationId);
        return result;
    };
    Require(numbers(nullptr) == std::vector<std::int32_t>{20, 21, 22, 5, 6}, "without triggers the first one keeps its number");
    Trigger::TriggerDocument triggers;
    Require(numbers(&triggers) == std::vector<std::int32_t>{20, 21, 22, 5, 6}, "triggers which use none of them change nothing");
    Trigger::ArgumentNode argument; argument.type = 1; argument.value.text = "gg_unit_hpea_0020";
    triggers.argumentNodes.push_back(argument);
    Trigger::TriggerRecord code; code.customText.text = "    call KillDestructable(gg_dest_LTlt_0005)\n";
    triggers.triggers.push_back(code);
    Require(numbers(&triggers) == std::vector<std::int32_t>{21, 22, 20, 6, 5}, "statements and hand-written code are both respected");
    triggers.wct.customCode.text = "// gg_unit_hfoo_0020";
    MapData::MapDataEditSession edits(source);
    const auto refused = RenumberRepeatedPlacements(edits, &triggers);
    Require(!refused.Succeeded() && refused.diagnostics.front().code == "MAP_PLACEMENT_NUMBERS_IN_USE" && edits.Revision() == 0,
        "two used types cannot both keep the number");
}
}
int main() {
    try { FourKindsAndNativeFields(); PosesFollowTheObjectData(); LooksAreDrawnLikeTheWorldEditorDoes();
        RejectUnknownAndInvalidInputs(); TriggersKeepTheNumberTheyUse();
        std::cout << "PlacementCreation tests passed\n"; return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
