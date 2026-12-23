#pragma once

// 在 TerrainOrdinaryDoodadSaveCases.h / TerrainOrdinarySpecialSaveCases.h 后包含；
// 复用同一正式保存、完整归档读回及 CommitSaved/Undo/Redo 夹具。
void BridgeOrdinaryFixture(Fixture& f) {
    WalkableBridge(f, false, true);
    f.Member("Doodads/Doodads.slk") = Slk({"doodID", "code", "pathTex", "category", "fixedRot"},
        {{"Bl01", "Bl01", std::string(kBridgeBlockerTexture), "E", "-1"},
         {"NewD", "NewD", std::string(kBridgeBlockerTexture), "E", "-1"}});
    auto placements = Take(ParseDoodadPlacements(f.Member("war3map.doo")));
    for (auto& row : placements.doodads) if (row.rawcode == "Br01") {
        row.droppedItemTable = 17;
        PlacementItemSet drops; drops.items = {{"gold", 70}, {"lmbr", 30}};
        row.itemSets.push_back(std::move(drops));
    }
    f.Member("war3map.doo") = Take(placements.Serialize()); f.Open();
}

Bytes BridgeOrdinaryExpectedPathing(Fixture& f, bool deep, unsigned operation = 8) {
    auto expected = f.ExpectedPathing(deep);
    // 两桥原字固定：覆盖x16..19/y14..17，抑制terrain但不输出普通RGB位。
    for (unsigned y = 14; y < 18; ++y) for (unsigned x = 16; x < 20; ++x)
        expected[16 + y * 32 + x] = std::byte{0x11};
    const auto green = [&](unsigned start) {
        for (unsigned y = 14; y < 18; ++y) for (unsigned x = start; x < start + 4; ++x)
            expected[16 + y * 32 + x] |= std::byte{4};
    };
    if (operation != 4) green(operation == 0 ? 18 : 14);
    if (operation == 3) green(6);
    return expected;
}

void BridgeAllowsOnlyUnrelatedOrdinaryMutationsThroughFormalHistory() {
    for (unsigned operation = 0; operation < 8; ++operation) {
        Fixture f; BridgeOrdinaryFixture(f);
        const auto originalWire = f.Member("war3map.doo");
        auto changed = OrdinaryCurrent(f);
        auto& ordinary = changed.doodads[1];
        switch (operation) {
        case 0: ordinary.position[0] = 640; break;
        case 1: ordinary.position[2] = 64; break;
        case 2: ordinary.scale = {2, 0.5f, 3}; break;
        case 3: {
            auto created = ordinary; created.position = {256, 512, 37}; created.creationId = 101;
            changed.doodads.insert(changed.doodads.begin(), std::move(created)); break;
        }
        case 4: changed.doodads.erase(changed.doodads.begin() + 1); break;
        case 5: std::swap(changed.doodads[0], changed.doodads[1]); break;
        case 6: ordinary.rawcode = "NewD"; break;
        case 7: {
            ordinary.droppedItemTable = 23;
            PlacementItemSet drops; drops.items = {{"drop", 100}};
            ordinary.itemSets.push_back(std::move(drops)); break;
        }
        }
        const auto finalWire = Take(changed.Serialize());
        f.Paint(); Check(f.edits->EditDoodads(changed));
        const auto owner = Take(TerrainPathingSave::CaptureNative(*f.archive, f.original,
            *f.edits->Terrain(), f.gameRoot, kBudget, &finalWire));
        const auto g0 = Take(owner.GenerateNative(f.original, TerrainNativeStage::Before, kBudget));
        const auto g1 = Take(owner.GenerateNative(*f.edits->Terrain(), TerrainNativeStage::After, kBudget));
        const auto expectedBefore = BridgeOrdinaryExpectedPathing(f, false);
        const auto expectedAfter = BridgeOrdinaryExpectedPathing(f, true, operation);
        for (std::size_t i = 16; i < expectedAfter.size(); ++i) {
            Require(g0[i - 16] == (expectedBefore[i] & std::byte{0xee}),
                "complete G0 retains original bridge suppression and old ordinary contribution");
            Require(g1[i - 16] == (expectedAfter[i] & std::byte{0xee}),
                "complete G1 independently reflects final ordinary records around the unchanged bridges");
        }
        f.SaveExpected("bridge-ordinary-final.w3x", f.ExpectedTerrain(true), expectedAfter, &finalWire, true);
        Require(f.edits->Undo(), "unrelated ordinary mutation remains undoable after bridge native save");
        // 首次保存已建立地形基线；仅普通物Z的Undo/Redo精确保留原WPM。
        // 其它字段即使产生相同WPM，也必须重新完成G0/G1证明。
        f.SaveExpected("bridge-ordinary-undone.w3x", f.ExpectedTerrain(true),
            BridgeOrdinaryExpectedPathing(f, true), &originalWire, true, operation != 1);
        Require(f.edits->Redo(), "unrelated ordinary mutation remains redoable after native source rebase");
        f.SaveExpected("bridge-ordinary-redone.w3x", f.ExpectedTerrain(true), expectedAfter, &finalWire, true, operation != 1);
    }
    // ROC没有掉落字段；同一writer长度投影仍须精确定位42字节记录。
    Fixture roc; WalkableBridge(roc);
    auto source = Take(ParseDoodadPlacements(roc.Member("war3map.doo")));
    source.version = 7; source.subversion = 9;
    roc.Member("war3map.doo") = Take(source.Serialize()); roc.Open(); roc.Paint();
    auto moved = OrdinaryCurrent(roc); moved.doodads[1].position[0] = 640;
    Check(roc.edits->EditDoodads(moved)); const auto movedWire = Take(moved.Serialize());
    roc.SaveExpected("bridge-ordinary-roc.w3x", roc.ExpectedTerrain(true),
        BridgeOrdinaryExpectedPathing(roc, true, 0), &movedWire, true);
}

// 每座桥压掉的 4x4 格（给左下角），再叠上普通绿色阻挡的 04。只写字面值，不调用占地算法。
using BridgeCells = std::vector<std::array<unsigned, 2>>;
Bytes MovedBridgeExpectedPathing(Fixture& f, bool deep, const BridgeCells& bridges, const BridgeCells& blockers) {
    auto expected = f.ExpectedPathing(deep);
    const auto each = [&](const BridgeCells& corners, auto change) {
        for (const auto& [x0, y0] : corners) for (unsigned y = y0; y < y0 + 4; ++y) for (unsigned x = x0; x < x0 + 4; ++x)
            change(expected[16 + y * 32 + x]);
    };
    each(bridges, [](std::byte& cell) { cell = std::byte{0x11}; });
    each(blockers, [](std::byte& cell) { cell |= std::byte{4}; });
    return expected;
}

void BridgesMoveCopyAndDisappearWithTheirPathing() {
    struct Step {
        const char* name;
        std::function<void(DoodadPlacements&)> change;
        BridgeCells bridges, blockers;
        bool onlyHeight = false;
    };
    const auto first = [](auto change) {
        return [change](DoodadPlacements& placed) { change(placed.doodads.front()); };
    };
    const BridgeCells here{{16, 14}}, green{{14, 14}};
    // 原来一座桥在（544,512），占 x16..19、y14..17；一个绿色阻挡在（512,512），占 x14..17、y14..17。
    const std::vector<Step> steps{
        {"east", first([](auto& bridge) { bridge.position[0] = 640; }), {{18, 14}}, green},
        {"south", first([](auto& bridge) { bridge.position[1] = 256; }), {{16, 6}}, green},
        {"away-and-up", first([](auto& bridge) { bridge.position = {640, 256, 48}; }), {{18, 6}}, green},
        {"up", first([](auto& bridge) { bridge.position[2] = 16; }), here, green, true},
        {"other-fields", first([](auto& bridge) {
            bridge.scale = {2, 1, 1}; bridge.variation += 1; bridge.flags ^= 1; bridge.lifePercent = 99;
            bridge.creationId += 100; bridge.droppedItemTable = 17;
            PlacementItemSet drops; drops.items = {{"gold", 70}, {"lmbr", 30}}; bridge.itemSets.push_back(std::move(drops));
        }), here, green},
        {"order", [](DoodadPlacements& placed) { std::swap(placed.doodads[0], placed.doodads[1]); }, here, green},
        {"copy", [](DoodadPlacements& placed) {
            auto copied = placed.doodads.front(); copied.position = {256, 256, 0}; copied.creationId = 77;
            placed.doodads.push_back(std::move(copied));
        }, {{16, 14}, {6, 6}}, green},
        // 撤销这一步再保存，就是往一张没有桥的图里放第一座桥。
        {"remove", [](DoodadPlacements& placed) { placed.doodads.erase(placed.doodads.begin()); }, {}, green},
        {"dead", first([](auto& bridge) { bridge.lifePercent = 0; }), {}, green}, // 没有死亡占地
        {"bridge-to-blocker", first([](auto& bridge) { bridge.rawcode = "Bl01"; }), {}, {{14, 14}, {16, 14}}},
        {"blocker-to-bridge", [](DoodadPlacements& placed) { placed.doodads[1].rawcode = "Br01"; }, {{16, 14}, {14, 14}}, {}}};
    for (const auto& step : steps) for (const bool water : {false, true}) {
        Fixture f; WalkableBridge(f); f.Open();
        if (water) f.Paint();
        const auto before = f.Member("war3map.doo");
        auto changed = OrdinaryCurrent(f); step.change(changed);
        Check(f.edits->EditDoodads(changed));
        const auto after = Take(changed.Serialize());
        const auto terrain = f.ExpectedTerrain(water);
        const auto moved = MovedBridgeExpectedPathing(f, water, step.bridges, step.blockers);
        const auto still = MovedBridgeExpectedPathing(f, water, here, green);
        const auto name = std::string("bridge-") + step.name + (water ? "-deep" : "-dry");
        // 只改高度时占地没有变，已经核对过的通行原样保留。
        f.SaveExpected((name + ".w3x").c_str(), terrain, moved, &after, true, water || !step.onlyHeight);
        Require(f.edits->Undo(), "a saved bridge change remains undoable");
        f.SaveExpected((name + "-undone.w3x").c_str(), terrain, still, &before, true, !step.onlyHeight);
        Require(f.edits->Redo(), "an undone bridge change can be repeated after another save");
        f.SaveExpected((name + "-redone.w3x").c_str(), terrain, moved, &after, true, !step.onlyHeight);
    }
}

void BridgeWithoutFixedRotationTurnsItsFootprint() {
    // 桥的占地图左上角一格是黑的，不压地形；fixedRot 为负时按摆放的角度转。黑角原来在(16,14)，转 90 度后在(19,14)。
    Fixture f; WalkableBridge(f, true);
    f.Member("Units/DestructableData.slk") = Slk({"destructableID", "code", "walkable", "pathTex", "fixedRot"},
        {{"Br01", "Br01", "1", std::string(kBridgeTexture), "-1"}});
    f.Open(); f.Paint();
    const auto expected = [&](unsigned black) {
        auto pathing = MovedBridgeExpectedPathing(f, true, {{16, 14}}, {{14, 14}});
        pathing[16 + 14 * 32 + black] = black < 18 ? std::byte{0x1f} : std::byte{0x1b};
        return pathing;
    };
    const auto before = f.Member("war3map.doo");
    auto turned = OrdinaryCurrent(f); turned.doodads.front().rotation = 1.57079637f;
    Check(f.edits->EditDoodads(turned)); const auto after = Take(turned.Serialize());
    f.SaveExpected("bridge-turned.w3x", f.ExpectedTerrain(true), expected(19), &after, true);
    Require(f.edits->Undo(), "a saved turn remains undoable");
    f.SaveExpected("bridge-turned-back.w3x", f.ExpectedTerrain(true), expected(16), &before, true);
}

void UnknownObjectNextToABridgeIsStillRefused() {
    Fixture f; BridgeOrdinaryFixture(f); f.Paint();
    const auto sourceSha = f.archive->SourceSha256();
    auto changed = OrdinaryCurrent(f); changed.doodads[1].rawcode = "Gone";
    Check(f.edits->EditDoodads(changed));
    const auto wire = Take(changed.Serialize());
    Require(!f.Plan().SaveGate().Succeeded(), "an object without a known type cannot acquire a save gate");
    Require(f.edits->IsDirty() && f.edits->CanUndo() && Take(OrdinaryCurrent(f).Serialize()) == wire
        && Take(Sha256File(f.archive->SourcePath())) == sourceSha,
        "refusal preserves pending DOO, history and the actual original archive");
}

void BridgeOrdinaryFrozenOutputSourcesAndBudgetRemainBound() {
    Fixture f; BridgeOrdinaryFixture(f); f.Paint();
    auto changed = OrdinaryCurrent(f); changed.doodads[1].position[0] = 640;
    Check(f.edits->EditDoodads(changed)); const auto wire = Take(changed.Serialize());
    const auto owner = Take(TerrainPathingSave::CaptureNative(*f.archive, f.original,
        *f.edits->Terrain(), f.gameRoot, kBudget, &wire));
    Take(TerrainPathingSave::CaptureNative(*f.archive, f.original, *f.edits->Terrain(),
        f.gameRoot, owner.CaptureBudgetBytes(), &wire));
    Require(!TerrainPathingSave::CaptureNative(*f.archive, f.original, *f.edits->Terrain(),
        f.gameRoot, owner.CaptureBudgetBytes() - 1, &wire).Succeeded(),
        "mixed ordinary bridge capture still requires its exact cumulative resource budget");
    const auto plan = f.Plan(); const auto output = f.Output(plan);
    auto substituted = output;
    const auto doo = std::find_if(substituted.begin(), substituted.end(),
        [](const auto& member) { return member.name == "war3map.doo"; });
    Require(doo != substituted.end(), "mixed bridge save carries its complete final DOO");
    doo->data = f.Member("war3map.doo");
    Require(!plan.VerifyForSave(*f.edits, f.archive->SourceSha256(), substituted).Succeeded(),
        "a later output cannot silently restore unrelated ordinary fields after qualification");
    auto drift = output; auto texture = f.Member(kBridgeTexture); texture[21] ^= std::byte{1};
    drift.push_back({std::string(kBridgeTexture), std::move(texture)});
    Require(!plan.VerifyForSave(*f.edits, f.archive->SourceSha256(), drift).Succeeded(),
        "a qualified save never releases the resources its bridges were computed from");
    const auto saved = Take(MapArchiveSession::Open(Take(f.archive->SaveCandidate(f.root / "bridge-ordinary-frozen.w3x", output)).path));
    Check(plan.VerifyReadback(saved));
    const std::array<MemberReplacement, 1> replacement{{{"war3map.doo", f.Member("war3map.doo")}}};
    const auto wrong = Take(MapArchiveSession::Open(Take(saved.SaveCandidate(f.root / "bridge-ordinary-drift.w3x", replacement)).path));
    Require(!plan.VerifyReadback(wrong).Succeeded(), "readback independently binds every final ordinary and bridge byte");
}
