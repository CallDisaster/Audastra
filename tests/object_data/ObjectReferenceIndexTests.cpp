#include "War3MapCore/MapData/MapPlacements.h"
#include "War3MapCore/MapDocument.h"
#include "War3MapCore/ObjectData/ObjectFieldSchema.h"
#include "War3MapCore/ObjectData/ObjectReferenceIndex.h"

#include "../MapDataFixtures.h"

#include <algorithm>
#include <array>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
using namespace War3Map;
using namespace War3Map::ObjectData;

void Require(bool condition, std::string_view message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

std::vector<std::byte> Bytes(std::string_view text) {
    const auto* first = reinterpret_cast<const std::byte*>(text.data());
    return {first, first + text.size()};
}

void Transform(MapDataFixtures::Fixture& fixture, std::string_view rawcode) {
    fixture.Raw(rawcode);
    fixture.Int(0);
    for (int i = 0; i < 4; ++i) fixture.Float(0);
    for (int i = 0; i < 3; ++i) fixture.Float(1);
}

std::vector<std::byte> UnitBytes() {
    MapDataFixtures::Fixture fixture;
    fixture.Raw("W3do"); fixture.Int(8); fixture.Int(11); fixture.Int(2);
    Transform(fixture, "H001");
    fixture.Byte(0); fixture.Int(0); fixture.Byte(0); fixture.Byte(0);
    fixture.Int(-1); fixture.Int(-1); fixture.Int(-1);
    fixture.Int(1); fixture.Int(1); fixture.Raw("I001"); fixture.Int(100);
    fixture.Int(0); fixture.Float(0);
    for (int i = 0; i < 4; ++i) fixture.Int(0);
    fixture.Int(1); fixture.Int(0); fixture.Raw("I002");
    fixture.Int(1); fixture.Raw("A001"); fixture.Int(0); fixture.Int(1);
    fixture.Int(-1); fixture.Int(-1); fixture.Int(-1); fixture.Int(101);
    Transform(fixture, "uDNR");
    fixture.Byte(0); fixture.Int(0); fixture.Byte(0); fixture.Byte(0);
    fixture.Int(-1); fixture.Int(-1); fixture.Int(-1); fixture.Int(0);
    fixture.Int(0); fixture.Float(0);
    for (int i = 0; i < 4; ++i) fixture.Int(0);
    fixture.Int(0); fixture.Int(0);
    fixture.Int(2); fixture.Int(1); fixture.Raw("hfoo"); fixture.Int(100);
    fixture.Int(-1); fixture.Int(-1); fixture.Int(102);
    return fixture.bytes;
}

std::vector<std::byte> DoodadBytes() {
    MapDataFixtures::Fixture fixture;
    fixture.Raw("W3do"); fixture.Int(8); fixture.Int(11); fixture.Int(1);
    Transform(fixture, "LTlt");
    fixture.Byte(0); fixture.Byte(100); fixture.Int(-1);
    fixture.Int(1); fixture.Int(1); fixture.Raw("I003"); fixture.Int(100);
    fixture.Int(201);
    fixture.Int(0); fixture.Int(1);
    fixture.Raw("YTst"); fixture.Int(0); fixture.Int(1); fixture.Int(2);
    return fixture.bytes;
}

ObjectFieldSchema Schema() {
    const std::string metadata =
        "ID;PWXL\n"
        "C;X1;Y1;K\"ID\"\n"
        "C;X2;Y1;K\"field\"\n"
        "C;X3;Y1;K\"slk\"\n"
        "C;X4;Y1;K\"type\"\n"
        "C;X1;Y2;K\"uabi\"\n"
        "C;X2;Y2;K\"abilList\"\n"
        "C;X3;Y2;K\"UnitAbilities\"\n"
        "C;X4;Y2;K\"abilityList\"\n"
        "C;X1;Y3;K\"ureq\"\n"
        "C;X2;Y3;K\"Requires\"\n"
        "C;X3;Y3;K\"UnitData\"\n"
        "C;X4;Y3;K\"techList\"\n"
        "C;X1;Y4;K\"unam\"\n"
        "C;X2;Y4;K\"Name\"\n"
        "C;X3;Y4;K\"Profile\"\n"
        "C;X4;Y4;K\"string\"\n"
        "E\n";
    const std::string upgrades =
        "ID;PWXL\n"
        "C;X1;Y1;K\"ID\"\n"
        "C;X2;Y1;K\"field\"\n"
        "C;X3;Y1;K\"slk\"\n"
        "C;X4;Y1;K\"type\"\n"
        "C;X5;Y1;K\"effectType\"\n"
        "C;X1;Y2;K\"gnam\"\n"
        "C;X2;Y2;K\"Name\"\n"
        "C;X3;Y2;K\"Profile\"\n"
        "C;X4;Y2;K\"string\"\n"
        "C;X1;Y3;K\"gco1\"\n"
        "C;X2;Y3;K\"code1\"\n"
        "C;X3;Y3;K\"UpgradeData\"\n"
        "C;X4;Y3;K\"string\"\n"
        "C;X5;Y3;K\"Code\"\n"
        "C;X1;Y4;K\"gco2\"\n"
        "C;X2;Y4;K\"code2\"\n"
        "C;X3;Y4;K\"UpgradeData\"\n"
        "C;X4;Y4;K\"string\"\n"
        "C;X5;Y4;K\"Code\"\n"
        "E\n";
    ObjectFieldSchemaOptions options;
    options.sources = {{ObjectType::Unit, "unit.slk"}, {ObjectType::Upgrade, "upgrade.slk"}};
    options.stringFiles.clear();
    options.worldEditDataFile.clear();
    options.unitEditorDataFile.clear();
    auto schema = ObjectFieldSchema::Load(
        [&](const std::string& path) {
            if (path == "unit.slk") return Result<std::vector<std::byte>>::Success(Bytes(metadata));
            if (path == "upgrade.slk") return Result<std::vector<std::byte>>::Success(Bytes(upgrades));
            return Result<std::vector<std::byte>>::Failure("Test", "missing", path);
        }, options);
    Require(schema.Succeeded(), "synthetic metadata schema");
    return std::move(*schema.value);
}

ObjectModification Modification(std::string field, Value value) {
    ObjectModification modification;
    modification.key.fieldId = std::move(field);
    modification.value = std::move(value);
    return modification;
}

ObjectRecord Custom(ObjectType type, std::string rawcode) {
    ObjectRecord record;
    record.key = {type, std::move(rawcode)};
    record.parentRawcode = "base";
    return record;
}

// 七类物编文件一个都没有；次序和 ObjectType 一样。
std::vector<ObjectRecordSource> EveryKindMissing() {
    std::vector<ObjectRecordSource> sources;
    for (const auto type : {ObjectType::Unit, ObjectType::Ability, ObjectType::Item, ObjectType::Buff,
            ObjectType::Upgrade, ObjectType::Doodad, ObjectType::Destructable})
        sources.push_back({type, std::string(NativeFileName(type)), ReferenceInputState::Missing, {}});
    return sources;
}

const ReferenceInputCoverage& Coverage(const ObjectReferenceIndex& index, std::string_view member) {
    const auto found = std::find_if(index.Coverage().begin(), index.Coverage().end(),
        [member](const ReferenceInputCoverage& value) { return value.memberName == member; });
    Require(found != index.Coverage().end(), "expected coverage member");
    return *found;
}

void TestKnownAndPossibleReferences() {
    auto schema = Schema();
    ObjectRecord object;
    object.key = {ObjectType::Unit, "H001"};
    object.parentRawcode = "hfoo";
    object.modifications = {
        Modification("uabi", RawcodeListValue{{"A001", "A002"}}),
        Modification("ureq", RawcodeValue{"R001"}),
        Modification("unam", std::string{"A003"}),
        Modification("xxxx", RawcodeValue{"I001"}),
    };
    const std::array records{object};
    const std::array sources{ObjectRecordSource{
        ObjectType::Unit, "table/unit.ini", ReferenceInputState::Ready, records}};
    const std::vector<MapArchiveMember> members{
        {"war3mapUnits.doo", UnitBytes()},
        {"war3map.doo", DoodadBytes()},
    };
    const auto map = MapDocument::FromMembers(members);
    Require(map.Units().has_value() && map.Doodads().has_value(), "typed placement fixtures");
    const auto index = ObjectReferenceIndex::Build(sources, map, &schema);
    Require(Coverage(index, "table/unit.ini").state == ReferenceInputState::Partial,
        "unknown rawcode field leaves target coverage partial");
    Require(Coverage(index, "war3mapUnits.doo").state == ReferenceInputState::Ready,
        "parsed placements covered");
    Require(Coverage(index, "war3map.doo").state == ReferenceInputState::Ready,
        "parsed doodads covered");
    Require(Coverage(index, "ability").state == ReferenceInputState::Missing,
        "omitted object type is not an empty complete source");

    const auto ability = index.Find({ObjectType::Ability, "A001"});
    Require(ability.definite.size() == 2 && ability.possible.empty(),
        "metadata ability and placed ability are definite");
    Require(index.Find({ObjectType::Ability, "A003"}).definite.empty()
        && index.Find({ObjectType::Ability, "A003"}).possible.empty(),
        "plain string is never guessed as rawcode");
    const auto unit = index.Find({ObjectType::Unit, "H001"});
    Require(unit.definite.empty() && unit.possible.size() == 1,
        "unit/item placement requires type disambiguation");
    const auto parent = index.Find({ObjectType::Unit, "hfoo"});
    Require(parent.definite.size() == 2 && parent.possible.empty(),
        "parent and random custom unit choice have known type");
    Require(index.Find({ObjectType::Item, "hfoo"}).definite.empty()
        && index.Find({ObjectType::Item, "hfoo"}).possible.empty(),
        "exact parent and random choice do not leak to item type");
    Require(index.Find({ObjectType::Item, "I002"}).definite.size() == 1,
        "placed inventory item has known type");
    Require(index.Find({ObjectType::Item, "I003"}).definite.size() == 1,
        "doodad drop item has known type");
    Require(index.Find({ObjectType::Doodad, "LTlt"}).possible.size() == 1
        && index.Find({ObjectType::Destructable, "LTlt"}).possible.size() == 1,
        "doodad/destructable instance stays ambiguous");
    Require(index.Find({ObjectType::Unit, "R001"}).possible.size() == 1
        && index.Find({ObjectType::Upgrade, "R001"}).possible.size() == 1,
        "tech list metadata preserves two valid target categories");
    Require(index.Find({ObjectType::Ability, "I001"}).possible.size() == 1,
        "typed rawcode with unknown metadata is conservatively possible");
    Require(index.Find({ObjectType::Unit, "uDNR"}).possible.empty(),
        "random unit placeholder is not a placed type reference");
}

// 地图里的引用字段存的是一段文字，编号之间用逗号隔开；LNI 里字段写的是名字。
void TestFieldTextAsStoredInMaps() {
    const auto schema = Schema();
    ObjectRecord object;
    object.key = {ObjectType::Unit, "h001"};
    object.modifications = {
        Modification("uabi", std::string{"A001,AInv, A002,_,,TRIGSTR_8"}),
        Modification("ureq", std::string{"R001"}),
        Modification("unam", std::string{"A003"}),
        Modification("abilList", std::string{"A004"}),
    };
    const std::array records{object};
    const std::array sources{ObjectRecordSource{ObjectType::Unit, "war3map.w3u", ReferenceInputState::Ready, records}};
    const auto index = ObjectReferenceIndex::Build(sources, MapDocument::FromMembers({}), &schema);
    Require(Coverage(index, "war3map.w3u").state == ReferenceInputState::Ready, "text that is no id leaves the source complete");
    const auto second = index.Find({ObjectType::Ability, "A002"});
    Require(second.definite.size() == 1 && second.possible.empty() && second.definite[0].fieldId == "uabi"
        && second.definite[0].ownerObject == object.key && second.definite[0].location.ends_with(".value[2]"),
        "every id of a list written as text is found at its place");
    Require(index.Find({ObjectType::Ability, "A001"}).definite.size() == 1
        && index.Find({ObjectType::Ability, "AInv"}).definite.size() == 1, "the other ids of the list");
    Require(index.Find({ObjectType::Ability, "A004"}).definite.size() == 1, "a field written by its name");
    Require(index.Find({ObjectType::Ability, "A003"}).definite.empty() && index.Find({ObjectType::Ability, "A003"}).possible.empty(),
        "a name of four letters is no reference");
    Require(index.Find({ObjectType::Unit, "R001"}).possible.size() == 1 && index.Find({ObjectType::Upgrade, "R001"}).possible.size() == 1,
        "a requirement may be a unit or an upgrade");
    Require(index.References().size() == 5, "nothing else is taken for an id");

    // 没选游戏目录时没有字段定义，认不出哪些字段写着编号：都按可能引用列出来，不说成没有引用。
    const auto blind = ObjectReferenceIndex::Build(sources, MapDocument::FromMembers({}));
    for (const auto* id : {"A002", "A003", "A004"})
        Require(blind.Find({ObjectType::Ability, id}).definite.empty() && blind.Find({ObjectType::Ability, id}).possible.size() == 1,
            "without definitions every id in a text may be a reference");
    Require(Coverage(blind, "war3map.w3u").state == ReferenceInputState::Ready, "and the source itself is complete");
}

// 放置的单位和物品在同一个文件里，科技需求可以是单位也可以是科技：图里只有一类定义了这个编号，就是它。
void TestTheOnlyKindThatDefinesTheId() {
    const auto schema = Schema();
    auto hero = Custom(ObjectType::Unit, "H001");
    hero.modifications = {Modification("ureq", std::string{"R001,hfoo"})};
    const std::vector units{hero}, upgrades{Custom(ObjectType::Upgrade, "R001")}, items{Custom(ObjectType::Item, "H001")};
    const auto map = MapDocument::FromMembers(std::vector<MapArchiveMember>{
        {"war3mapUnits.doo", UnitBytes()}, {"war3map.doo", DoodadBytes()}});
    const auto build = [&](std::span<const ObjectRecord> itemRecords, ReferenceInputState itemState) {
        auto sources = EveryKindMissing();
        sources[0].state = sources[4].state = ReferenceInputState::Ready;
        sources[0].records = units; sources[4].records = upgrades;
        sources[2].state = itemState; sources[2].records = itemRecords;
        return ObjectReferenceIndex::Build(sources, map, &schema);
    };
    const auto index = build({}, ReferenceInputState::Missing);
    const auto placed = index.Find({ObjectType::Unit, "H001"});
    Require(placed.definite.size() == 1 && placed.possible.empty() && placed.definite[0].placementIndex == 0U, "the placed custom unit");
    Require(index.Find({ObjectType::Item, "H001"}).possible.empty(), "is no longer taken for an item");
    Require(index.Find({ObjectType::Upgrade, "R001"}).definite.size() == 1 && index.Find({ObjectType::Unit, "R001"}).possible.empty(),
        "a required custom upgrade");
    Require(index.Find({ObjectType::Unit, "hfoo"}).possible.size() == 1, "an original id stays open");
    Require(index.Find({ObjectType::Doodad, "LTlt"}).possible.size() == 1, "an original doodad stays open");
    Require(build(items, ReferenceInputState::Ready).Find({ObjectType::Unit, "H001"}).possible.size() == 1, "two kinds with the same id");
    Require(build({}, ReferenceInputState::Unreadable).Find({ObjectType::Unit, "H001"}).possible.size() == 1, "a kind that could not be read");
}

// 科技的“效果代码”：字段表里只写着是文字，装的是技能或者单位。
void TestUpgradeEffectCodes() {
    const auto schema = Schema();
    auto upgrade = Custom(ObjectType::Upgrade, "R001");
    upgrade.modifications = {Modification("gco1", std::string{"A001"}), Modification("code2", std::string{"h001"}),
        Modification("gnam", std::string{"A001"})};
    auto original = Custom(ObjectType::Upgrade, "R002");
    original.modifications = {Modification("gco1", std::string{"Arai"})};
    const std::vector units{Custom(ObjectType::Unit, "h001")}, abilities{Custom(ObjectType::Ability, "A001")}, upgrades{upgrade, original};
    auto sources = EveryKindMissing();
    sources[0].state = sources[1].state = sources[4].state = ReferenceInputState::Ready;
    sources[0].records = units; sources[1].records = abilities; sources[4].records = upgrades;
    const auto index = ObjectReferenceIndex::Build(sources, MapDocument::FromMembers(std::vector<MapArchiveMember>{}), &schema);
    const auto ability = index.Find({ObjectType::Ability, "A001"}), unit = index.Find({ObjectType::Unit, "h001"});
    Require(ability.definite.size() == 1 && ability.possible.empty() && ability.definite[0].fieldId == "gco1", "the ability an upgrade improves");
    Require(unit.definite.size() == 1 && unit.possible.empty() && unit.definite[0].fieldId == "code2", "the unit whose limit an upgrade raises");
    Require(index.Find({ObjectType::Ability, "Arai"}).possible.size() == 1 && index.Find({ObjectType::Item, "Arai"}).possible.empty(),
        "an original id can be an ability or a unit");
}

// 地图设置里也写着物体编号：科技可用性、随机单位组、随机物品表。
void TestMapSettings() {
    const auto map = MapDocument::FromMembers(std::vector<MapArchiveMember>{{"war3map.w3i", MapDataFixtures::FullMapSettingsV25().bytes}});
    const auto index = ObjectReferenceIndex::Build({}, map);
    Require(Coverage(index, "war3map.w3i").state == ReferenceInputState::Ready, "settings are covered");
    const auto upgrade = index.Find({ObjectType::Upgrade, "Rhme"});
    Require(upgrade.definite.size() == 1 && upgrade.definite[0].origin == IndexedReferenceOrigin::Technology, "availability of an upgrade");
    const auto unit = index.Find({ObjectType::Unit, "hfoo"});
    Require(unit.definite.size() == 1 && unit.definite[0].origin == IndexedReferenceOrigin::RandomUnitTable
        && unit.definite[0].fieldId == "Patrol" && unit.definite[0].location == "random_units[4].row[0][0]", "a unit of a random group");
    Require(unit.possible.size() == 1 && unit.possible[0].origin == IndexedReferenceOrigin::Technology,
        "what a player may not use can be a unit, an item or an ability");
    const auto item = index.Find({ObjectType::Item, "phea"});
    Require(item.definite.size() == 2 && index.Find({ObjectType::Unit, "phea"}).definite.empty(), "the item column of the group and the item table");
    Require(index.References().size() == 11, "the empty place of the group is no reference");

    // 有的图用一个 0xff 写明没有这几张表；表后面还有别的内容的，表本身照样读全了。读到一半的才算没读全。
    const auto state = [](std::vector<std::byte> bytes, std::size_t references) {
        const auto document = MapDocument::FromMembers(std::vector<MapArchiveMember>{{"war3map.w3i", std::move(bytes)}});
        const auto built = ObjectReferenceIndex::Build({}, document);
        Require(built.References().size() == references, "references of the tables that are there");
        return Coverage(built, "war3map.w3i").state;
    };
    const auto whole = MapDataFixtures::FullMapSettingsV25();
    auto omitted = whole.bytes;
    omitted.resize(whole.offsets.at("upgrades"));
    auto broken = omitted;
    omitted.push_back(std::byte{0xff});
    broken.push_back(std::byte{1});
    auto longer = whole.bytes;
    longer.push_back(std::byte{7});
    Require(state(omitted, 0) == ReferenceInputState::Ready, "left out on purpose means there are none");
    Require(state(longer, 11) == ReferenceInputState::Ready, "the tables before an unknown tail are complete");
    Require(state(broken, 0) == ReferenceInputState::Invalid, "tables that break off are not seen");
}

// 两个实例共用一个创建编号：整张表已经读全，引用也就看全了。
void TestRepeatedCreationNumbers() {
    MapData::UnitPlacements placed;
    for (int i = 0; i < 2; ++i) { MapData::UnitPlacement unit; unit.rawcode = "h001"; unit.creationId = 7; placed.units.push_back(unit); }
    const auto bytes = placed.Serialize();
    Require(bytes.Succeeded(), "repeated numbers serialize");
    const auto map = MapDocument::FromMembers(std::vector<MapArchiveMember>{{"war3mapUnits.doo", *bytes.value}});
    Require(map.Member(MapDataKind::Units).OnlyRepeatedIdentity(), "the fixture is complete except for the numbers");
    const auto index = ObjectReferenceIndex::Build({}, map);
    Require(Coverage(index, "war3mapUnits.doo").state == ReferenceInputState::Ready && index.References().size() == 2, "both are seen");
}

void TestIncompleteInputsAndOrdering() {
    ObjectRecord object;
    object.key = {ObjectType::Unit, "H001"};
    object.modifications = {Modification("xraw", RawcodeValue{"BAD"})};
    const std::array records{object};
    const std::array source{ObjectRecordSource{
        ObjectType::Unit, "table/unit.ini", ReferenceInputState::Invalid, records}};
    std::vector<MapArchiveMember> members{{"war3mapUnits.doo", UnitBytes()},
        {"war3map.doo", DoodadBytes()}};
    members[0].data = Bytes("bad");
    auto map = MapDocument::FromMembers(members);
    auto index = ObjectReferenceIndex::Build(source, map);
    Require(Coverage(index, "table/unit.ini").state == ReferenceInputState::Invalid,
        "invalid object source remains invalid after malformed typed field");
    Require(Coverage(index, "war3mapUnits.doo").state == ReferenceInputState::Invalid,
        "invalid placement source cannot be treated as no references");
    Require(index.Find({ObjectType::Unit, "H001"}).possible.empty(),
        "invalid placement did not expose fake partial placements");
    Require(index.Find({ObjectType::Ability, "BAD"}).possible.empty(),
        "malformed rawcode is not indexed as valid object identity");

    members[0].data = UnitBytes();
    map = MapDocument::FromMembers(members);
    const auto first = ObjectReferenceIndex::Build(source, map);
    const auto second = ObjectReferenceIndex::Build(source, map);
    Require(first.References().size() == second.References().size(), "deterministic size");
    for (std::size_t i = 0; i < first.References().size(); ++i) {
        Require(first.References()[i].rawcode == second.References()[i].rawcode
            && first.References()[i].location == second.References()[i].location
            && first.References()[i].memberName == second.References()[i].memberName,
            "deterministic reference ordering");
    }
}

} // namespace

int main() {
    try {
        TestKnownAndPossibleReferences();
        TestFieldTextAsStoredInMaps();
        TestTheOnlyKindThatDefinesTheId();
        TestUpgradeEffectCodes();
        TestMapSettings();
        TestRepeatedCreationNumbers();
        TestIncompleteInputsAndOrdering();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    std::cout << "Read-only object reference index checks passed\n";
    return 0;
}
