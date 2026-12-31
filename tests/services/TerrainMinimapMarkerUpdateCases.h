// 本文件只在 TerrainMinimapMarkersTests.cpp 的匿名命名空间中包含，复用原创归档夹具。
// 别的编辑器存的图：图标原来就是自动生成的，跟着单位、地图尺寸和可玩范围更新；手动摆的留着，只跟着地面换位置。
using MapFile = MemberReplacement;

std::vector<MinimapMarkerRecord> Rows(std::span<const std::byte> bytes) { return Take(ParseMapMinimapMarkers(bytes)).records; }
Bytes Icons(std::vector<MinimapMarkerRecord> rows) { return Take(SerializeMapMinimapMarkers({0, std::move(rows)})); }
Bytes MovedMine(const Fixture& fixture) {
    auto units = fixture.units; units.units[2].position[0] += 512;
    return Take(units.Serialize());
}
// 可玩范围往里收：左 2、右 2、下 1、上 1 格。
Bytes NarrowerArea(Fixture& fixture) {
    auto settings = Take(MapSettings::Parse(fixture.Member("war3map.w3i")));
    settings.cameraMargins = {2, 2, 1, 1}; settings.playableWidth = 12; settings.playableHeight = 6;
    return Take(settings.Serialize());
}
bool Has(const MapSaveTask& task, std::string_view code) {
    return std::any_of(task.diagnostics.begin(), task.diagnostics.end(), [&](const auto& item) { return item.code == code; });
}
bool HasProvenance(const MapArchiveSession& map) {
    const std::array<std::string, 1> name{kMinimapMarkerProvenance};
    return Take(map.CaptureExactMembers(name)).front().present;
}
// 按 output 存一份，返回存好的图。
MapArchiveSession Save(Fixture& fixture, MapSaveTask& task, std::string_view name, std::vector<MapFile> output) {
    fixture.Freeze(task, name); fixture.PrepareOrdinary(task);
    task.replacements = std::move(output);
    MapSaveService::Run(task);
    if (!task.succeeded) Check({task.diagnostics});
    return Take(MapArchiveSession::Open(task.target));
}

void OrdinaryMapsKeepTheirAutomaticIconsUpToDate() {
    Fixture fixture;
    const auto automatic = fixture.Capture()->Bytes();
    // 0.8.4 和更早的版本把开始位置的颜色算差 1，也得认得出来。
    auto stored = Rows(automatic); stored.back().colorBgra[0] -= 1;
    fixture.members.push_back({"war3map.mmp", Icons(stored)}); fixture.Open();
    {
        MapSaveTask task;
        const auto saved = Save(fixture, task, "script-only.w3x", {{"war3map.j", Text("// changed\n")}});
        Require(!task.minimapMarkers && Take(saved.ReadMember("war3map.mmp")) == Icons(stored), "没动图标要看的文件，图标一个字节都不动");
        Require(!Has(task, "TERRAIN_MMP_PRESERVED_LEGACY") && !HasProvenance(saved), "也不用提醒，不往地图里多放文件");
    }
    const auto moved = MovedMine(fixture);
    const std::vector<MapFile> output{{"war3mapUnits.doo", moved}};
    const auto expected = fixture.Capture(output)->Bytes();
    Require(expected != automatic, "夹具里挪了金矿，图标应该跟着变");
    MapSaveTask task;
    const auto saved = Save(fixture, task, "moved-mine.w3x", output);
    Require(Take(saved.ReadMember("war3map.mmp")) == expected, "金矿挪了，图标跟着挪");
    Require(!Has(task, "TERRAIN_MMP_PRESERVED_LEGACY") && !HasProvenance(saved), "和原版一样只写 war3map.mmp");
    // 存过一次以后还认得出来。
    fixture.source = std::make_unique<MapArchiveSession>(Take(MapArchiveSession::Open(task.target)));
    MapSaveTask narrower;
    const std::vector<MapFile> area{{"war3map.w3i", NarrowerArea(fixture)}};
    const auto wanted = fixture.Capture(area)->Bytes();
    Require(wanted != expected && Take(Save(fixture, narrower, "narrower.w3x", area).ReadMember("war3map.mmp")) == wanted,
        "可玩范围变了，图标按新范围重新算");
}

void SavesThatDoNotTouchIconsWriteNothing() {
    Fixture fixture;
    fixture.members.push_back({"war3map.mmp", fixture.Capture()->Bytes()}); fixture.Open();
    auto units = fixture.units; units.units[3].position[0] += 64; // 没有图标的单位
    MapSaveTask task;
    const auto saved = Save(fixture, task, "no-icon-change.w3x", {{"war3mapUnits.doo", Take(units.Serialize())}});
    Require(!task.minimapMarkers && !Has(task, "TERRAIN_MMP_PRESERVED_LEGACY")
        && Take(saved.ReadMember("war3map.mmp")) == fixture.Member("war3map.mmp"), "图标算出来和现在一样，就不重写");
}

// 空的图标文件和没有一样，没动单位也补上。
void EmptyIconFileIsFilledIn() {
    Fixture fixture;
    const auto automatic = fixture.Capture()->Bytes();
    fixture.members.push_back({"war3map.mmp", {}}); fixture.Open();
    MapSaveTask task;
    const auto saved = Save(fixture, task, "empty-icons.w3x", {{"war3map.j", Text("// changed\n")}});
    Require(Rows(automatic).size() > 1 && Take(saved.ReadMember("war3map.mmp")) == automatic, "空文件按单位补上图标");
}

// 只刷了地面，画面范围没变：手动摆的也好、自动的也好，都不用动，也不用提醒。
void PaintingTheGroundLeavesIconsAlone() {
    Fixture fixture;
    fixture.members.push_back({"war3map.mmp", Icons({{0, {12, 130}, {9, 200, 30, 255}}})}); fixture.Open();
    auto raised = fixture.terrain; raised.vertices[0].groundHeightRaw += 4;
    RefreshTerrainDerived(raised, 0, 0, 17, 9);
    const std::vector<MapFile> output{{"war3map.w3e", Take(SerializeMapTerrain(raised))}};
    const auto planned = Take(PlanMinimapMarkers(*fixture.source, fixture.game, output, {}));
    Require(!planned.owner && planned.notes.empty(), "范围没变就不用算图标");
}

void HandMadeIconsStayAndFollowTheGround() {
    Fixture fixture;
    auto rows = Rows(fixture.Capture()->Bytes());
    rows[0].positionRaw = {77, 99}; rows.push_back({0, {12, 130}, {9, 200, 30, 255}}); // 别的工具挪过一个、加过一个
    fixture.members.push_back({"war3map.mmp", Icons(rows)}); fixture.Open();
    MapSaveTask kept;
    const auto same = Save(fixture, kept, "hand-made.w3x", {{"war3mapUnits.doo", MovedMine(fixture)}});
    Require(Take(same.ReadMember("war3map.mmp")) == Icons(rows) && Has(kept, "TERRAIN_MMP_PRESERVED_LEGACY"), "手动摆的图标原样留着，并说明");
    const std::vector<MapFile> area{{"war3map.w3i", NarrowerArea(fixture)}};
    const auto from = Take(TerrainMinimapMarkers::Frame(*fixture.source, fixture.game));
    const auto to = Take(TerrainMinimapMarkers::Frame(*fixture.source, fixture.game, area));
    Require(!(from == to), "夹具里的可玩范围确实变了");
    auto wanted = rows;
    for (auto& row : wanted) row.positionRaw = MoveNativeMinimapMarker(from, to, row.positionRaw);
    MapSaveTask task;
    const auto saved = Save(fixture, task, "hand-made-narrower.w3x", area);
    Require(wanted != rows && Take(saved.ReadMember("war3map.mmp")) == Icons(wanted) && !HasProvenance(saved),
        "可玩范围变了，手动图标跟着地面换位置，个数、种类和颜色不变");
    Check(task.minimapMarkers->VerifyReadback(saved));
}

void AuthorIconsOnOrdinaryMapsKeepWorkingAfterTheAreaChanges() {
    Fixture fixture;
    fixture.members.push_back({"war3map.mmp", fixture.Capture()->Bytes()}); fixture.Open();
    const auto state = Take(MinimapMarkerEdits::Read(*fixture.source));
    const auto view = Take(state.View());
    const MinimapMarkerRecord own{1, {150, 100}, {1, 2, 3, 255}};
    // 删掉商店（第 0 行）的图标，自己放一个。
    const std::array edits{MinimapMarkerEdit{MinimapMarkerOperation::Remove, 0, {}}, MinimapMarkerEdit{MinimapMarkerOperation::Add, 0, own}};
    MapSaveTask first;
    auto map = Save(fixture, first, "author.w3x", {{kMinimapMarkerProvenance, Take(state.Apply(view.revision, edits))}});
    auto now = Take(Take(MinimapMarkerEdits::Read(map)).View());
    Require(!now.legacy && now.records.size() == 4 && now.origins.front() == MinimapMarkerOrigin::Generated
        && now.records.back() == own && now.origins.back() == MinimapMarkerOrigin::Author, "其余图标认成自动的，自己放的另记");
    fixture.source = std::make_unique<MapArchiveSession>(std::move(map));
    const std::vector<MapFile> area{{"war3map.w3i", NarrowerArea(fixture)}, {"war3mapUnits.doo", MovedMine(fixture)}};
    const auto from = Take(TerrainMinimapMarkers::Frame(*fixture.source, fixture.game));
    const auto to = Take(TerrainMinimapMarkers::Frame(*fixture.source, fixture.game, area));
    auto wanted = Rows(fixture.Capture(area)->Bytes());
    wanted.erase(wanted.begin()); // 商店还是不要
    wanted.push_back({own.typeRaw, MoveNativeMinimapMarker(from, to, own.positionRaw), own.colorBgra});
    MapSaveTask second;
    const auto saved = Save(fixture, second, "author-narrower.w3x", area);
    Require(Rows(Take(saved.ReadMember("war3map.mmp"))) == wanted, "删掉的没有跑回来，自己放的跟着地面，自动的按新范围算");
    // 再存一次（换过的位置已经记准了），删掉的照样不回来。
    fixture.source = std::make_unique<MapArchiveSession>(Take(MapArchiveSession::Open(second.target)));
    auto units = fixture.units; units.units[2].position[0] += 1024;
    MapSaveTask third;
    const auto last = Save(fixture, third, "author-again.w3x", {{"war3mapUnits.doo", Take(units.Serialize())}});
    Require(Rows(Take(last.ReadMember("war3map.mmp"))).size() == 4, "之后照常更新，删掉的还是不要");
}

// 0.8.4 存过的图，作者把旧图标全删了，当时没记下它们是自动的。之后挪了金矿，也不该又冒出图标来。
void IconsRemovedInAnOlderVersionStayAway() {
    Fixture fixture;
    fixture.members.push_back({"war3map.mmp", fixture.Capture()->Bytes()}); fixture.Open();
    const auto state = Take(MinimapMarkerEdits::Read(*fixture.source));
    const auto view = Take(state.View());
    const std::vector<MinimapMarkerEdit> all(view.records.size(), MinimapMarkerEdit{MinimapMarkerOperation::Remove, 0, {}});
    const auto staged = Take(state.Apply(view.revision, all));
    const auto stored = Take(Take(MinimapMarkerEdits::Read(*fixture.source, staged)).Project({}));
    fixture.Member("war3map.mmp") = stored.markers;
    fixture.members.push_back({kMinimapMarkerProvenance, stored.provenance}); fixture.Open();
    MapSaveTask task;
    const auto saved = Save(fixture, task, "removed-all.w3x", {{"war3mapUnits.doo", MovedMine(fixture)}});
    Require(Rows(Take(saved.ReadMember("war3map.mmp"))).empty(), "删光的图标不会自己回来");
}

void ResetBringsAutomaticIconsBack() {
    Fixture fixture;
    fixture.members.push_back({"war3map.mmp", Icons({{0, {12, 130}, {9, 200, 30, 255}}})}); fixture.Open();
    const auto state = Take(MinimapMarkerEdits::Read(*fixture.source));
    const std::array reset{MinimapMarkerEdit{MinimapMarkerOperation::Reset, 0, {}}};
    const auto revision = Take(state.View()).revision;
    Rejected(state.Apply(revision, reset), "MINIMAP_MARKER_VALUE");
    const auto automatic = fixture.Capture()->Bytes();
    const auto staged = Take(state.Apply(revision, reset, automatic));
    const auto view = Take(Take(MinimapMarkerEdits::Read(*fixture.source, staged)).View());
    Require(!view.legacy && view.records == Rows(automatic) && std::ranges::all_of(view.origins,
        [](auto origin) { return origin == MinimapMarkerOrigin::Generated; }), "点完马上看得到自动图标");
    MapSaveTask task;
    const auto saved = Save(fixture, task, "reset.w3x", {{kMinimapMarkerProvenance, staged}});
    Require(Take(saved.ReadMember("war3map.mmp")) == automatic, "存下来的就是自动图标");
}

// 游戏自带的表里，法阵一类建筑的 nbmmIcon 写的是“-”；随机单位没有定义；技能的来源可以隔着好几层，也可以改过原始技能。
void PlainGameTablesAndLeftoversDoNotBlockIcons() {
    Fixture fixture;
    fixture.Member("Units/UnitUI.slk") = Slk({"unitUIID", "nbmmIcon"}, {{"S001", "1"}, {"M001", "0"}, {"P001", "1"}, {"N001", "-"}, {"R001", "1"}});
    fixture.units.units.push_back(Unit("uDNR", 15, 0, 0, 9)); fixture.UpdateUnits();
    const auto owner = fixture.Capture();
    Require(owner->MarkerCount() == 4, "“-”当 0，没有定义的摆放只是没有图标");
    auto abilities = Take(NativeObjectDocument::CreateEmpty(ObjectType::Ability));
    Check(abilities.AddOriginalObject("Ab01")); // 地图改过原始技能
    Check(abilities.AddCustomObject("As01", "Ab01")); Check(abilities.AddCustomObject("As02", "As01"));
    const std::vector<MapFile> output{{"war3map.w3a", Take(NativeObjectCodec(ObjectType::Ability).Serialize(abilities))},
        {"Units/UnitAbilities.slk", Slk({"unitAbilID", "abilList"}, {{"S001", "_"}, {"M001", "As02"}, {"P001", "_"}, {"N001", "_"}, {"R001", "_"}})}};
    Require(fixture.Capture(output)->Bytes() == owner->Bytes(), "隔了两层的金矿技能也认得出来");
}

void MinimapMarkerUpdateCases() {
    OrdinaryMapsKeepTheirAutomaticIconsUpToDate(); SavesThatDoNotTouchIconsWriteNothing(); EmptyIconFileIsFilledIn();
    PaintingTheGroundLeavesIconsAlone(); HandMadeIconsStayAndFollowTheGround();
    AuthorIconsOnOrdinaryMapsKeepWorkingAfterTheAreaChanges(); IconsRemovedInAnOlderVersionStayAway();
    ResetBringsAutomaticIconsBack(); PlainGameTablesAndLeftoversDoNotBlockIcons();
}
