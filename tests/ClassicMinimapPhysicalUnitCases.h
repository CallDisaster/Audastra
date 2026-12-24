#pragma once

void TestDuplicateUnitIdsOnlyGrantPhysicalMinimapReads() {
    UnitPlacements placements;
    for (int i = 0; i < 2; ++i) {
        UnitPlacement unit; unit.rawcode = "hfoo"; unit.creationId = 7; unit.scale = {1, 1, 1};
        unit.position = {128.f + i * 128.f, 256.f, 0.f}; placements.units.push_back(unit);
    }
    const auto repeated = Take(placements.Serialize());
    Fixture fixture(repeated, MapDataFixtures::EmptyDoodadsV8Sub11(), repeated);
    auto source = fixture.Source("duplicate-unit-ids.w3x");
    const auto before = Take(fixture.edits.Snapshot(MapDataKind::Units));
    Require(before.Member(MapDataKind::Units).state == MapDataState::Partial && before.Units()
        && before.Units()->units.size() == 2, "重复ID是已完整解析的Partial，不伪造Ready");
    auto assets = Take(CaptureClassicMinimapObjectAssets(CaptureTerrain(fixture, source), source, fixture.edits));
    Require(assets.Units().units.size() == 2 && assets.Units().units[0].creationId == 7
        && assets.Units().units[1].creationId == 7 && !fixture.edits.IsDirty(), "读取保留全部物理行、重复ID与干净会话");
    const auto candidate = Take(BuildClassicMinimapCandidate(assets, FlatPostprocess()));
    placements.units[1].creationId = 8;
    const auto unique = Take(placements.Serialize());
    Fixture control(unique, MapDataFixtures::EmptyDoodadsV8Sub11(), unique);
    auto controlSource = control.Source("unique-unit-ids.w3x");
    auto controlAssets = Take(CaptureClassicMinimapObjectAssets(CaptureTerrain(control, controlSource), controlSource, control.edits));
    const auto expected = Take(BuildClassicMinimapCandidate(controlAssets, FlatPostprocess()));
    Require(candidate.raw.rgba == expected.raw.rgba && candidate.manifest.blpSha256 == expected.manifest.blpSha256,
        "初始化ID不参与0x08保存像素，重复与唯一ID的实际图像逐字节相同");
    const auto current = VerifyClassicMinimapObjectAssetsCurrent(assets, source, fixture.edits, {});
    Require(current.Succeeded(), "物理行当前来源复核：" + (current.diagnostics.empty() ? std::string{} : current.diagnostics.front().code));
    const auto frozen = VerifyClassicMinimapObjectAssetsFrozenOutput(assets, source, {});
    Require(frozen.Succeeded(), "物理行冻结来源复核：" + (frozen.diagnostics.empty() ? std::string{} : frozen.diagnostics.front().code));
    auto changed = Take(ParseUnitPlacements(repeated)); changed.units[0].owner = 1;
    Require(!fixture.edits.EditUnits(changed).Succeeded(), "只读小地图资格不授予重复ID单位的编辑定位");
    const auto after = Take(fixture.edits.Snapshot(MapDataKind::Units));
    Require(after.Member(MapDataKind::Units).state == MapDataState::Partial
        && after.Member(MapDataKind::Units).sources.front().data == repeated, "编辑拒绝后不改成员原字或Partial状态");
    const std::array<MemberReplacement, 1> wrong{{{"war3mapUnits.doo", unique}}};
    Require(!VerifyClassicMinimapObjectAssetsFrozenOutput(assets, source, wrong).Succeeded(),
        "即使像素相同也不能将重复ID源偷换为唯一ID输出");
    auto truncated = repeated; truncated.pop_back();
    Fixture invalid(truncated, MapDataFixtures::EmptyDoodadsV8Sub11(), truncated);
    auto invalidSource = invalid.Source("truncated-units.w3x");
    Rejected(CaptureClassicMinimapObjectAssets(CaptureTerrain(invalid, invalidSource), invalidSource, invalid.edits));
}

// 装饰物也一样：两棵树共用编号，挪了单位或改了地形以后小地图照样画得出来，和编号不重复时一模一样。
void TestDuplicateDoodadIdsDrawTheSameMinimap() {
    const auto draw = [](bool repeat) {
        auto doodads = Take(ParseDoodadPlacements(DoodadBytes(true, false)));
        doodads.doodads.push_back(doodads.doodads.front());
        doodads.doodads.back().position = {128, 256, 0};
        if (!repeat) doodads.doodads.back().creationId = 2;
        const auto bytes = Take(doodads.Serialize());
        Fixture fixture(MapDataFixtures::EmptyUnitsV8Sub11(), bytes, MapDataFixtures::EmptyUnitsV8Sub11(), bytes);
        auto source = fixture.Source(repeat ? "duplicate-doodad-ids.w3x" : "unique-doodad-ids.w3x", false, false, true);
        const auto assets = Take(CaptureClassicMinimapObjectAssets(CaptureTerrain(fixture, source), source, fixture.edits));
        Require(assets.Doodads().doodads.size() == 2 && !fixture.edits.IsDirty(), "两棵树都读到，读取不改动地图");
        Require(VerifyClassicMinimapObjectAssetsCurrent(assets, source, fixture.edits, {}).Succeeded()
            && VerifyClassicMinimapObjectAssetsFrozenOutput(assets, source, {}).Succeeded(), "保存前后的核对也认这张表");
        doodads.doodads[0].position[0] += 64;
        Require(fixture.edits.EditDoodads(doodads).Succeeded() != repeat, "编号重复的表仍然不能直接编辑");
        return Take(BuildClassicMinimapCandidate(assets, FlatPostprocess()));
    };
    const auto repeated = draw(true), unique = draw(false);
    Require(repeated.raw.rgba == unique.raw.rgba && repeated.manifest.blpSha256 == unique.manifest.blpSha256, "画出来的小地图逐字节相同");
}
