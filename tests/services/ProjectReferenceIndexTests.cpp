#include "War3MapCore/Services/ProjectReferenceIndex.h"
#include "War3MapCore/MapData/MapPlacements.h"
#include "War3MapCore/MapData/MapSettings.h"
#include "War3MapCore/MapDocument.h"
#include "War3MapCore/ObjectData/ObjectFieldSchema.h"
#include "War3MapCore/Trigger/TriggerDocument.h"

#include "../MapDataFixtures.h"

#include <iostream>
#include <span>
#include <stdexcept>
#include <string>

namespace {

using namespace War3Map;
using namespace War3Map::Services;

void Expect(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

std::uint32_t AddArgument(Trigger::TriggerDocument& document, std::int32_t type, std::string value) {
    Trigger::ArgumentNode argument;
    argument.id = 1000 + document.argumentNodes.size();
    argument.type = type;
    argument.value.text = std::move(value);
    document.argumentNodes.push_back(std::move(argument));
    return static_cast<std::uint32_t>(document.argumentNodes.size() - 1);
}

std::uint32_t AddEca(Trigger::TriggerDocument& document, std::int32_t type, std::string name,
    std::vector<std::uint32_t> arguments, bool enabled = true) {
    Trigger::EcaNode eca;
    eca.id = 2000 + document.ecaNodes.size();
    eca.type = type;
    eca.name.text = std::move(name);
    eca.enabled = enabled ? 1 : 0;
    eca.arguments = std::move(arguments);
    document.ecaNodes.push_back(std::move(eca));
    return static_cast<std::uint32_t>(document.ecaNodes.size() - 1);
}

// 原创合成工程：两个触发器、一个带初值的变量、两个物编对象。
Trigger::TriggerDocument MakeTriggers() {
    Trigger::TriggerDocument document;
    Trigger::VariableRecord wave;
    wave.name.text = "Wave";
    wave.hasDefault = 1;
    wave.value.text = "hfoo";
    document.variables.push_back(wave);

    // 动作 CreateUnit(玩家预设, 'hfoo', GetRandomLoc(变量 udg_SpawnArea))
    const auto nestedArgument = AddArgument(document, 1, "udg_SpawnArea");
    const auto call = AddEca(document, 3, "GetRandomLoc", {nestedArgument});
    auto callArgument = AddArgument(document, 2, "GetRandomLoc");
    document.argumentNodes[callArgument].insertCall = 1;
    document.argumentNodes[callArgument].callEca = call;
    const auto create = AddEca(document, 2, "CreateUnit",
        {AddArgument(document, 0, "Player00"), AddArgument(document, 3, "hfoo"), callArgument});
    const auto event = AddEca(document, 0, "MapInitializationEvent", {});
    // 禁用的语句：引用仍列出，但标为禁用。
    const auto disabled = AddEca(document, 2, "RemoveUnit", {AddArgument(document, 3, "Hpal")}, false);

    Trigger::TriggerRecord setup;
    setup.id = 1;
    setup.name.text = "Setup";
    setup.ecas = {event, create, disabled};
    document.triggers.push_back(setup);

    // 已禁用的触发器：其中所有引用都视为禁用。
    const auto other = AddEca(document, 2, "CreateUnit", {AddArgument(document, 3, "hfoo")});
    Trigger::TriggerRecord off;
    off.id = 2;
    off.name.text = "Off";
    off.enabled = 0;
    off.ecas = {other};
    document.triggers.push_back(off);
    return document;
}

void TestTriggerAndObjectReferences() {
    const auto triggers = MakeTriggers();
    ObjectData::ObjectRecord custom;
    custom.key = {ObjectData::ObjectType::Unit, "h000"};
    custom.parentRawcode = "hfoo";
    ObjectData::ObjectModification upgrade;
    upgrade.key.fieldId = "upgs";
    upgrade.value = ObjectData::RawcodeListValue{{"Rhme", "Rhar"}};
    custom.modifications.push_back(upgrade);
    const std::vector<ObjectData::ObjectRecord> units{custom};
    const std::vector<ObjectData::ObjectRecordSource> sources{
        {ObjectData::ObjectType::Unit, "war3map.w3u", ObjectData::ReferenceInputState::Ready, units}};

    ProjectReferenceInputs inputs;
    inputs.triggers = &triggers;
    inputs.objects = sources;
    const auto index = ProjectReferenceIndex::Build(inputs);

    const std::vector<std::string> footman{"hfoo"};
    const auto usages = index.UsagesOf(footman);
    // Setup 的 CreateUnit、Off 的 CreateUnit、变量 Wave 初值、h000 的父对象。
    Expect(usages.size() == 4, "hfoo usages: expected 4, got " + std::to_string(usages.size()));
    Expect(usages[0]->module == UsageModule::Triggers && usages[0]->owner == "Setup" &&
        usages[0]->place == UsagePlace::Action && !usages[0]->disabled, "active trigger statement");
    Expect(usages[1]->owner == "Off" && usages[1]->disabled, "statement in disabled trigger must be marked");
    Expect(usages[2]->module == UsageModule::Variables && usages[2]->owner == "Wave", "variable initial value");
    Expect(usages[3]->module == UsageModule::Objects && usages[3]->place == UsagePlace::ObjectParent &&
        usages[3]->ownerObject && usages[3]->ownerObject->rawcode == "h000", "object parent reference");

    // 物体自身的字段不算对自己的引用。
    const std::vector<std::string> self{"h000"};
    Expect(index.UsagesOf(self).empty(), "unreferenced custom object");
    const std::vector<std::string> armor{"Rhar"};
    const auto armorUses = index.UsagesOf(armor);
    Expect(armorUses.size() == 1 && armorUses[0]->detail == "upgs", "list field token with field id");
    Expect(index.UsagesOf(armor, ObjectOwnerId({ObjectData::ObjectType::Unit, "h000"})).empty(), "exclude owner");

    // 嵌套调用中的变量归到外层语句；udg_ 前缀同时登记裸名。
    const std::vector<std::string> area{"SpawnArea"};
    const auto areaUses = index.UsagesOf(area);
    Expect(areaUses.size() == 1 && areaUses[0]->ecaIndex && triggers.ecaNodes[*areaUses[0]->ecaIndex].name.text == "CreateUnit",
        "nested call argument belongs to the enclosing statement");

    const std::vector<std::string> paladin{"Hpal"};
    const auto paladinUses = index.UsagesOf(paladin);
    Expect(paladinUses.size() == 1 && paladinUses[0]->disabled, "disabled statement keeps its reference");

    Expect(index.CallsOf("CreateUnit").size() == 2, "function calls");
    Expect(index.CallsOf("GetRandomLoc").size() == 1, "nested function call");
    Expect(index.CallsOf("Missing").empty(), "unknown function");
    const auto functions = index.CalledFunctions();
    Expect(functions.size() == 4, "called function catalog");

    const auto& outgoing = index.Outgoing(TriggerOwnerId(1));
    Expect(outgoing.contains("hfoo") && outgoing.contains("Player00") && outgoing.contains("SpawnArea"), "outgoing tokens");
    Expect(index.Outgoing("trigger:999").empty(), "unknown owner");
    Expect(!index.Coverage().empty(), "coverage is reported");
}

// 魔法效果和可破坏物都从 B 开始编号，同一个编号两类都有很常见：分得清指的是哪一类。同一个字段的各级只算一处。
void TestFieldsKnowWhichKindTheyMean() {
    using namespace ObjectData;
    const std::string metadata = "ID;PWXL\nC;X1;Y1;K\"ID\"\nC;X2;K\"field\"\nC;X3;K\"slk\"\nC;X4;K\"type\"\nC;X5;K\"repeat\"\n"
        "C;X1;Y2;K\"abuf\"\nC;X2;K\"BuffID\"\nC;X3;K\"AbilityData\"\nC;X4;K\"buffList\"\nC;X5;K4\nE\n";
    ObjectFieldSchemaOptions options;
    options.sources = {{ObjectType::Ability, "ability.slk"}};
    options.stringFiles.clear(); options.worldEditDataFile.clear(); options.unitEditorDataFile.clear();
    const auto schema = ObjectFieldSchema::Load([&](const std::string& path) {
        const auto bytes = std::as_bytes(std::span(metadata));
        return path == "ability.slk" ? Result<std::vector<std::byte>>::Success({bytes.begin(), bytes.end()})
                                     : Result<std::vector<std::byte>>::Failure("Test", "missing", path);
    }, options);
    Expect(schema.Succeeded(), "synthetic ability metadata");

    ObjectRecord ability;
    ability.key = {ObjectType::Ability, "A000"};
    ability.parentRawcode = "AHbz";
    for (const std::uint32_t level : {1U, 2U, 3U}) {
        ObjectModification field;
        field.key.fieldId = "abuf"; field.key.level = level; field.key.dataIndex = 0;
        field.value = std::string(level == 3 ? "B000,B001" : "B000");
        ability.modifications.push_back(field);
    }
    const std::vector abilities{ability};
    const std::vector<ObjectRecordSource> sources{{ObjectType::Ability, "war3map.w3a", ReferenceInputState::Ready, abilities}};
    ProjectReferenceInputs inputs;
    inputs.objects = sources;
    inputs.schema = &*schema.value;
    const auto index = ProjectReferenceIndex::Build(inputs);
    const std::string buff = "B000";
    const auto uses = index.UsagesOf(std::span(&buff, 1));
    Expect(uses.size() == 1 && uses[0]->detail == "abuf" && !uses[0]->possible, "three levels of one field are one place");
    Expect(MayTarget(uses[0]->targets, ObjectType::Buff) && !MayTarget(uses[0]->targets, ObjectType::Destructable), "a buff, not a destructable");
    const auto& used = index.Outgoing(ObjectOwnerId(ability.key));
    Expect(used.size() == 3 && used.contains("B001") && MayTarget(used.at(buff), ObjectType::Buff)
        && !MayTarget(used.at(buff), ObjectType::Destructable), "what the ability uses, with its kind");
    Expect(MayTarget(0, ObjectType::Doodad), "unknown means any kind");
}

// 放置引用带建索引时的完整实例身份，世界页据此选中；序号错位时身份不再吻合。
void TestPlacementIdentity() {
    MapData::UnitPlacements units;
    for (const auto& [rawcode, creation] : {std::pair{"hfoo", 11}, std::pair{"hkni", 12}}) {
        MapData::UnitPlacement unit;
        unit.rawcode = rawcode;
        unit.creationId = creation;
        units.units.push_back(unit);
    }
    const auto bytes = units.Serialize();
    Expect(bytes.Succeeded() && bytes.value.has_value(), "synthetic units placement serializes");
    const auto map = MapDocument::FromMembers(std::vector<MapArchiveMember>{{"war3mapUnits.doo", *bytes.value}});
    Expect(map.Units().has_value(), "synthetic units placement parses");
    ProjectReferenceInputs inputs;
    inputs.map = &map;
    const auto index = ProjectReferenceIndex::Build(inputs);
    const auto knight = index.UsagesOf(std::vector<std::string>{"hkni"});
    Expect(knight.size() == 1 && knight[0]->module == UsageModule::World && knight[0]->placement, "placed unit usage");
    const auto& placement = *knight[0]->placement;
    Expect(!placement.doodads && placement.index == 1 && placement.rawcode == "hkni" && placement.creationId == 12,
        "placement identity matches the indexed record");
}

// 地图设置的随机表里写着它就是在用，说得出哪一张；同一张表里写了几行只算一处。
void TestSettingsCountAsUse() {
    auto settings = MapData::MapSettings::Parse(MapDataFixtures::FullMapSettingsV25().bytes);
    Expect(settings.Succeeded() && settings.value->custom, "synthetic settings parse");
    auto& loot = settings.value->custom->randomItems.at(0);
    loot.sets.at(1).push_back({10, loot.sets.at(0).at(0).id});
    const auto bytes = settings.value->Serialize();
    Expect(bytes.Succeeded(), "synthetic settings serialize");
    const auto map = MapDocument::FromMembers(std::vector<MapArchiveMember>{{"war3map.w3i", *bytes.value}});
    ProjectReferenceInputs inputs;
    inputs.map = &map;
    const auto index = ProjectReferenceIndex::Build(inputs);
    const auto uses = index.UsagesOf(std::vector<std::string>{"phea"});
    Expect(uses.size() == 2 && uses[0]->module == UsageModule::MapSettings && uses[1]->module == UsageModule::MapSettings, "one place per table");
    const auto& items = uses[0]->place == UsagePlace::RandomItems ? *uses[0] : *uses[1];
    const auto& units = uses[0]->place == UsagePlace::RandomItems ? *uses[1] : *uses[0];
    Expect(items.place == UsagePlace::RandomItems && items.detail == "Loot" && units.place == UsagePlace::RandomUnits
        && units.detail == "Patrol" && !items.possible && !units.possible, "the tables are named");
    const auto upgrade = index.UsagesOf(std::vector<std::string>{"Rhme"});
    Expect(upgrade.size() == 1 && upgrade[0]->place == UsagePlace::Technology, "availability of an upgrade");
}

} // namespace

int main() {
    try {
        TestTriggerAndObjectReferences();
        TestFieldsKnowWhichKindTheyMean();
        TestPlacementIdentity();
        TestSettingsCountAsUse();
        std::cout << "ProjectReferenceIndex tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "ProjectReferenceIndex test failure: " << error.what() << '\n';
        return 1;
    }
}
