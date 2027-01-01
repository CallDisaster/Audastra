#include "War3MapCore/Services/ObjectDeletionAssessment.h"

#include "War3MapCore/MapDocument.h"
#include "War3MapCore/Trigger/TriggerDocument.h"
#include "War3MapCore/Trigger/UiCatalog.h"

#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace War3Map;
using namespace War3Map::ObjectData;
using namespace War3Map::Services;

constexpr std::array<ObjectType, 7> kTypes{
    ObjectType::Unit, ObjectType::Ability, ObjectType::Item, ObjectType::Buff,
    ObjectType::Upgrade, ObjectType::Doodad, ObjectType::Destructable,
};

void Expect(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

bool HasReason(const ObjectDeletionAssessment& assessment, const std::string& code) {
    for (const auto& reason : assessment.reasons) {
        if (reason.code == code) return true;
    }
    return false;
}

std::vector<ObjectRecordSource> Sources(
    const std::vector<ObjectRecord>& units,
    const std::vector<ObjectRecord>& abilities = {}) {
    std::vector<ObjectRecordSource> result;
    for (const auto type : kTypes) {
        result.push_back({type, std::string(NativeFileName(type)), ReferenceInputState::Ready, {}});
        if (type == ObjectType::Unit) result.back().records = units;
        if (type == ObjectType::Ability) result.back().records = abilities;
    }
    return result;
}

ObjectRecord Custom(std::string rawcode, std::string parent = "hfoo") {
    ObjectRecord record;
    record.key = {ObjectType::Unit, std::move(rawcode)};
    record.parentRawcode = std::move(parent);
    return record;
}

void TestKnownParentReferenceBlocks() {
    const std::vector<ObjectRecord> units{Custom("H000"), Custom("H001", "H000")};
    const auto sources = Sources(units);
    const MapDocument map = MapDocument::FromMembers({});
    ProjectReferenceInputs inputs;
    inputs.objects = sources;
    inputs.map = &map;

    const auto assessment = AssessObjectDeletion(inputs, {ObjectType::Unit, "H000"});
    Expect(assessment.disposition == ObjectDeletionDisposition::BlockedReferences,
        "known typed parent reference must block deletion");
    Expect(assessment.objectReferences.definite.size() == 1,
        "typed parent reference must be reported");
    Expect(HasReason(assessment, "definite-object-reference"),
        "known reference must identify its source");
}

// 自己写着自己、和一起删掉的互相写着：字段也跟着没了，不算还在用。
void TestReferencesThatGoAwayTogether() {
    auto self = Custom("H000");
    ObjectModification field;
    field.key.fieldId = "test";
    field.value = RawcodeListValue{{"H000"}};
    self.modifications.push_back(field);
    const std::vector<ObjectRecord> units{self, Custom("H001", "H000"), Custom("H002", "H000")};
    const auto sources = Sources(units);
    const MapDocument map = MapDocument::FromMembers({});
    ProjectReferenceInputs inputs;
    inputs.objects = sources;
    inputs.map = &map;
    const std::array<ObjectKey, 3> batch{units[0].key, units[1].key, units[2].key};
    const auto assess = [&](std::size_t together) {
        return AssessObjectDeletion(inputs, batch[0], {}, {}, std::span(batch).first(together));
    };
    const auto alone = assess(0);
    Expect(alone.objectReferences.possible.empty(), "its own field is no reference");
    Expect(alone.objectReferences.definite.size() == 2 && alone.disposition == ObjectDeletionDisposition::BlockedReferences, "two others use it");
    Expect(assess(2).objectReferences.definite.size() == 1, "the one that stays still uses it");
    const auto all = assess(3);
    Expect(all.objectReferences.definite.empty() && all.disposition == ObjectDeletionDisposition::BlockedUnknown
        && !HasReason(all, "definite-object-reference"), "nothing is left that uses it");
}

void TestZeroStaticMatchesNeverAuthorizesDeletion() {
    const std::vector<ObjectRecord> units{Custom("H000")};
    const auto sources = Sources(units);
    const MapDocument map = MapDocument::FromMembers({});
    ProjectReferenceInputs inputs;
    inputs.objects = sources;
    inputs.map = &map;

    const auto assessment = AssessObjectDeletion(inputs, {ObjectType::Unit, "H000"});
    Expect(assessment.objectReferences.definite.empty() && assessment.objectReferences.possible.empty(),
        "fixture has no visible static references");
    Expect(assessment.disposition == ObjectDeletionDisposition::BlockedUnknown,
        "static zero matches must not imply deletion approval");
    Expect(HasReason(assessment, "triggers-unavailable"), "missing trigger input must be explicit");
    Expect(HasReason(assessment, "source-incomplete"), "missing placement members must be explicit");
    Expect(HasReason(assessment, "script-source-unverified"), "unknown JASS source must be explicit");
}

void TestPossibleReferenceAndIncompleteObjectField() {
    const std::vector<ObjectRecord> units{Custom("H000")};
    ObjectRecord ability;
    ability.key = {ObjectType::Ability, "A000"};
    ObjectModification field;
    field.key.fieldId = "test";
    field.value = RawcodeValue{"H000"};
    ability.modifications.push_back(field);
    const std::vector<ObjectRecord> abilities{ability};
    const auto sources = Sources(units, abilities);
    const MapDocument map = MapDocument::FromMembers({});
    ProjectReferenceInputs inputs;
    inputs.objects = sources;
    inputs.map = &map;

    const auto assessment = AssessObjectDeletion(inputs, {ObjectType::Unit, "H000"});
    Expect(assessment.disposition == ObjectDeletionDisposition::BlockedUnknown,
        "untyped rawcode field must remain uncertain");
    Expect(assessment.objectReferences.possible.size() == 1,
        "possible typed reference must be retained");
    Expect(HasReason(assessment, "possible-object-reference"),
        "possible reference reason must be visible");
}

void TestCustomTextDynamicValueAndGuiToken() {
    const std::vector<ObjectRecord> units{Custom("H000")};
    const auto sources = Sources(units);
    const MapDocument map = MapDocument::FromMembers({});
    Trigger::TriggerDocument triggers;
    triggers.wct.customCode.text = "function Custom takes nothing returns nothing\nset id = 'H000'";
    Trigger::ArgumentNode argument;
    argument.type = 1;
    argument.value.text = "H000";
    triggers.argumentNodes.push_back(argument);
    Trigger::EcaNode action;
    action.name.text = "CreateUnit";
    action.arguments.push_back(0);
    triggers.ecaNodes.push_back(action);
    Trigger::TriggerRecord trigger;
    trigger.name.text = "Custom";
    trigger.customTextFlag = 1;
    trigger.customText.text = "call CreateUnit(...)";
    trigger.ecas.push_back(0);
    triggers.triggers.push_back(trigger);

    ProjectReferenceInputs inputs;
    inputs.objects = sources;
    inputs.map = &map;
    inputs.triggers = &triggers;
    const auto assessment = AssessObjectDeletion(inputs, {ObjectType::Unit, "H000"});
    Expect(assessment.disposition == ObjectDeletionDisposition::BlockedUnknown,
        "custom code and dynamic GUI input must block eligibility");
    Expect(HasReason(assessment, "wct-custom-code"), "WCT custom code reason missing");
    Expect(HasReason(assessment, "trigger-custom-text"), "trigger custom text reason missing");
    Expect(!HasReason(assessment, "dynamic-gui-value"), "a variable alone is not a computed ID: its assignment is what counts");
    Expect(HasReason(assessment, "untyped-gui-reference"), "untyped GUI match reason missing");
    Expect(assessment.untypedGuiReferences.size() == 1, "GUI reference location must be available");
    Expect(assessment.computedIdCount == 0, "nothing here computes an ID");
    Expect(assessment.scriptHintCount == 1 && assessment.scriptHints.front().line == 2,
        "WCT candidate rawcode line must be available without treating it as a proven reference");
}

void Write(const std::filesystem::path& path, const std::string& text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

// 参数要单位类型：写死的编号和变量不列；随机选取、从表里读列出来；从已有单位读的不列；别的物体类型不混进来。
void TestComputedIdsFromTriggers() {
    const auto root = std::filesystem::temp_directory_path()
        / ("audastra-computed-ids-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Write(root / "ui/config", "base\n");
    Write(root / "ui/base/define.txt", "[TriggerTypes]\ninteger=0,1,1,Integer,integer\nstring=0,1,1,String,string\n"
        "unit=0,1,1,Unit,unit\nunitcode=0,1,1,UnitCode,integer\nabilcode=0,1,1,AbilityCode,integer\n"
        "scriptcode=0,0,0,Script\n");
    Write(root / "ui/base/action.txt", "[SetVariable]\ntitle=\"Set\"\n[[.args]]\ntype=AnyGlobal\n[[.args]]\ntype=Null\n"
        "[CreateUnit]\ntitle=\"Create\"\n[[.args]]\ntype=unitcode\n"
        "[AddAbility]\ntitle=\"Add\"\n[[.args]]\ntype=abilcode\n");
    Write(root / "ui/base/call.txt", "[RandomUnitType]\ntitle=\"Random\"\nreturns=unitcode\n[[.args]]\ntype=integer\n"
        "[GetUnitTypeId]\ntitle=\"Type of\"\nreturns=unitcode\n[[.args]]\ntype=unit\n"
        "[LoadNumber]\ntitle=\"Load\"\nreturns=integer\n[[.args]]\ntype=string\n"
        "[ReadLocal]\ntitle=\"Local\"\nreturns=AnyReturnType\n[[.args]]\ntype=string\n"
        "[ReadCode]\ntitle=\"Code\"\nreturns=AnyReturnType\n[[.args]]\ntype=scriptcode\n"
        "[GetTriggerUnit]\ntitle=\"Trigger unit\"\nreturns=unit\n");
    auto loaded = Trigger::UiCatalog::Load(root);
    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
    Expect(loaded.Succeeded() && loaded.value.has_value(), "synthetic catalog must load");
    const auto& catalog = *loaded.value;

    Trigger::TriggerDocument document;
    Trigger::VariableRecord variable;
    variable.name.text = "Kind"; variable.typeName.text = "unitcode";
    document.variables.push_back(variable);
    const auto argument = [&](std::int32_t type, std::string text, std::optional<std::uint32_t> call = {}) {
        Trigger::ArgumentNode node;
        node.type = type; node.value.text = std::move(text); node.callEca = call; node.insertCall = call ? 1 : 0;
        document.argumentNodes.push_back(node);
        return static_cast<std::uint32_t>(document.argumentNodes.size() - 1);
    };
    const auto eca = [&](std::int32_t type, std::string name, std::vector<std::uint32_t> arguments) {
        Trigger::EcaNode node;
        node.type = type; node.name.text = std::move(name); node.arguments = std::move(arguments);
        document.ecaNodes.push_back(node);
        return static_cast<std::uint32_t>(document.ecaNodes.size() - 1);
    };
    const auto call = [&](std::string name, std::vector<std::uint32_t> arguments) {
        const auto node = eca(3, name, std::move(arguments));
        return argument(2, std::move(name), node);
    };
    const auto trigger = [&](std::uint32_t id, std::vector<std::uint32_t> ecas) {
        Trigger::TriggerRecord record;
        record.id = id; record.name.text = "T" + std::to_string(id); record.ecas = std::move(ecas);
        document.triggers.push_back(record);
    };
    trigger(1, {eca(2, "CreateUnit", {argument(3, "H000")}), eca(2, "CreateUnit", {argument(1, "Kind")})});
    trigger(2, {eca(2, "SetVariable", {argument(1, "Kind"), call("RandomUnitType", {argument(3, "3")})}),
        eca(2, "CreateUnit", {call("RandomUnitType", {argument(3, "5")})})});
    trigger(3, {eca(2, "CreateUnit", {call("GetUnitTypeId", {call("GetTriggerUnit", {})})})});
    trigger(4, {eca(2, "CreateUnit", {call("LoadNumber", {argument(3, "k")})}),
        eca(2, "CreateUnit", {call("ReadLocal", {argument(3, "k")})}), eca(2, "CreateUnit", {call("ReadCode", {argument(3, "x")})})});
    trigger(5, {eca(2, "AddAbility", {call("LoadNumber", {argument(3, "k")})})});

    const std::vector<ComputedIdPlace> units{{2, "RandomUnitType", {}, 0}, {4, "LoadNumber", {}, 0}, {4, "ReadCode", {}, 0}};
    Expect(FindComputedObjectIds(document, catalog, ObjectType::Unit) == units, "computed unit types, once per trigger and function");
    const std::vector<ComputedIdPlace> abilities{{5, "LoadNumber", {}, 0}};
    Expect(FindComputedObjectIds(document, catalog, ObjectType::Ability) == abilities, "computed abilities only");
    Expect(FindComputedObjectIds(document, catalog, ObjectType::Doodad).empty(), "no doodad types here");

    const std::vector<ObjectRecord> records{Custom("H000")};
    const auto sources = Sources(records);
    const MapDocument map = MapDocument::FromMembers({});
    ProjectReferenceInputs inputs;
    inputs.objects = sources; inputs.map = &map; inputs.triggers = &document; inputs.catalog = &catalog;
    const auto assessment = AssessObjectDeletion(inputs, {ObjectType::Unit, "H000"});
    Expect(HasReason(assessment, "dynamic-gui-value") && assessment.computedIdCount == 3 && assessment.computedIds == units,
        "the assessment carries the places");
    const auto objects = ObjectReferenceIndex::Build(sources, map);
    const auto project = ProjectReferenceIndex::Build(inputs);
    const auto reused = AssessObjectDeletion(inputs, {ObjectType::Unit, "H000"}, {}, {&objects, &project, &units});
    Expect(reused.computedIds == assessment.computedIds && reused.reasons.size() == assessment.reasons.size()
        && reused.untypedGuiReferences.size() == assessment.untypedGuiReferences.size(), "prebuilt indexes give the same answer");
}

void TestComputedIdsInScripts() {
    const auto lines = [](std::string_view text, const std::string& source) {
        std::vector<ComputedIdPlace> places;
        ScanComputedObjectIds(text, source, places);
        std::vector<std::size_t> result;
        for (const auto& place : places) {
            Expect(place.source == source && place.triggerId == 0 && place.function.empty(), "script place");
            result.push_back(place.line);
        }
        return result;
    };
    Expect(lines("call F('H000')\n// S2Id(x)\nset a = 'H000' + i\nset b = i + 'H000'\nset c = \"S2Id(\" + s\n"
        "set d = S2Id(s) + S2Id(t)\nset e = MyS2Id(s)\nset f = S2Id(\"H000\")\nset g = S2Id(\"H00\" + I2S(i))\n", "a.j")
        == std::vector<std::size_t>{3, 4, 6, 9}, "JASS conversions and rawcode arithmetic");
    Expect(lines("local a = FourCC('H000')\nlocal b = FourCC(name)\n-- FourCC(name)\nlocal c = 'S2Id(' .. x\n"
        "local d = FourCC('H00' .. i)\n", "a.lua") == std::vector<std::size_t>{2, 5}, "Lua FourCC with a computed name");
}

// 编号也可能写成同一个数。
void TestRawcodeWrittenAsNumber() {
    const std::vector<ObjectRecord> units{Custom("H000")};
    const auto sources = Sources(units);
    const MapDocument map = MapDocument::FromMembers({});
    ProjectReferenceInputs inputs;
    inputs.objects = sources; inputs.map = &map;
    const std::string script = "set a = 0x48303030\nset b = $48303030\nset c = 1211117616\nset d = 12111176160\nset e = x1211117616\n";
    const std::array<ScriptSourceInput, 1> scripts{{{"a.j", {reinterpret_cast<const std::byte*>(script.data()), script.size()}}}};
    const auto assessment = AssessObjectDeletion(inputs, {ObjectType::Unit, "H000"}, scripts);
    Expect(assessment.scriptHintCount == 3 && assessment.scriptHints[0].line == 1 && assessment.scriptHints[1].line == 2
        && assessment.scriptHints[2].line == 3, "hexadecimal and decimal forms of the rawcode");
}

void TestSuppliedScriptBytesAreHintsNotAuthorization() {
    const std::vector<ObjectRecord> units{Custom("H000")};
    const auto sources = Sources(units);
    const MapDocument map = MapDocument::FromMembers({});
    ProjectReferenceInputs inputs;
    inputs.objects = sources;
    inputs.map = &map;

    const std::string script = "// H000 in a comment\ncall SetType('H000')\n";
    const std::array<ScriptSourceInput, 1> scripts{{{"war3map.j",
        {reinterpret_cast<const std::byte*>(script.data()), script.size()}}}};
    auto assessment = AssessObjectDeletion(inputs, {ObjectType::Unit, "H000"}, scripts);
    Expect(assessment.disposition == ObjectDeletionDisposition::BlockedUnknown,
        "supplying actual script bytes must not claim complete semantic coverage");
    Expect(assessment.scriptHintCount == 2 && assessment.scriptHints.size() == 2,
        "all rawcode text candidates must be counted");
    Expect(assessment.scriptHints[0].line == 1 && assessment.scriptHints[1].line == 2,
        "candidate source line must be correct");
    Expect(HasReason(assessment, "possible-script-reference"),
        "script candidate reason must distinguish hints from proven references");
    Expect(HasReason(assessment, "script-source-unverified"),
        "provided scripts do not prove inventory or dynamic values complete");

    const std::string unrelated = "call DoNothing()";
    const std::array<ScriptSourceInput, 1> noMatch{{{"war3map.j",
        {reinterpret_cast<const std::byte*>(unrelated.data()), unrelated.size()}}}};
    assessment = AssessObjectDeletion(inputs, {ObjectType::Unit, "H000"}, noMatch);
    Expect(assessment.scriptHintCount == 0 && assessment.disposition == ObjectDeletionDisposition::BlockedUnknown,
        "zero rawcode text matches still must not authorize deletion");
}

void TestInvalidSourcesAndOriginalObject() {
    const std::vector<ObjectRecord> units{Custom("H000")};
    auto sources = Sources(units);
    sources.front().state = ReferenceInputState::Invalid;
    const MapDocument map = MapDocument::FromMembers({});
    ProjectReferenceInputs inputs;
    inputs.objects = sources;
    inputs.map = &map;
    auto assessment = AssessObjectDeletion(inputs, {ObjectType::Unit, "H000"});
    Expect(assessment.disposition == ObjectDeletionDisposition::BlockedUnknown,
        "invalid object source must block eligibility");
    Expect(HasReason(assessment, "source-incomplete"), "invalid source reason missing");

    ObjectRecord original;
    original.key = {ObjectType::Unit, "hfoo"};
    const std::vector<ObjectRecord> originalUnits{original};
    sources = Sources(originalUnits);
    inputs.objects = sources;
    assessment = AssessObjectDeletion(inputs, original.key);
    Expect(HasReason(assessment, "original-object"), "original object cannot be deleted");
    Expect(assessment.disposition == ObjectDeletionDisposition::BlockedUnknown,
        "original object must not become eligible");
}

} // namespace

int main() {
    try {
        TestKnownParentReferenceBlocks();
        TestZeroStaticMatchesNeverAuthorizesDeletion();
        TestPossibleReferenceAndIncompleteObjectField();
        TestReferencesThatGoAwayTogether();
        TestCustomTextDynamicValueAndGuiToken();
        TestComputedIdsFromTriggers();
        TestComputedIdsInScripts();
        TestRawcodeWrittenAsNumber();
        TestSuppliedScriptBytesAreHintsNotAuthorization();
        TestInvalidSourcesAndOriginalObject();
        std::cout << "ObjectDeletionAssessment tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "ObjectDeletionAssessment test failure: " << error.what() << '\n';
        return 1;
    }
}
