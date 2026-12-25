#include "ObjectCommandsFixture.h"
#include "War3MapCore/ObjectData/ObjectFieldLimits.h"
#include "War3MapCore/Services/ObjectFieldText.h"

#include <cmath>
#include <iostream>
#include <limits>

namespace {
using namespace War3Map;
using namespace ObjectData;
using namespace Services;
using Tests::ObjectCommandsFixture;
void Require(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
void AllKindsReadCreateAndRoundtrip() {
    ObjectCommandsFixture fixture;
    for (const auto& kind : ObjectCommandsFixture::kinds) {
        auto context = fixture.Context(kind.type);
        const auto rows = ListObjects(context, ObjectListScope::All);
        Require(rows.Succeeded() && rows.value->size() == 1 && rows.value->front().source == "standard", "seven kinds standard list");
        const auto fields = ReadObjectFields(context, kind.base);
        Require(fields.Succeeded() && !fields.value->empty(), "seven kinds metadata fields");
        const auto created = PlanObjectCreation(context, kind.base, std::string(kind.custom), std::string("副本名称"));
        Require(created.Succeeded(), "seven kinds create and name");
        const auto* copy = created.value->after.FindObject({kind.type, kind.custom});
        Require(copy && copy->parentRawcode == kind.base && copy->stableId == MakeObjectStableId(copy->key), "creation stable typed identity");
        const auto encoded = LniObjectCodec(kind.type).Serialize(created.value->after);
        Require(encoded.Succeeded(), "creation serialized");
        const auto decoded = LniObjectCodec(kind.type).Parse(*encoded.value);
        const auto* document = decoded.Succeeded() ? dynamic_cast<const LniObjectDocument*>(decoded.document.get()) : nullptr;
        Require(document && DiffObjects(created.value->after.Objects(), document->Objects()).Empty(), "creation semantic roundtrip");
        *fixture.documents[static_cast<std::size_t>(kind.type)] = created.value->after;
        context = fixture.Context(kind.type);
        Require(!PlanObjectCreation(context, kind.base, std::string(kind.custom), {}).Succeeded(), "id collision rejected");
        const auto automatic = PlanObjectCreation(context, kind.custom, {}, {});
        Require(automatic.Succeeded() && automatic.value->subject.rawcode != kind.custom, "clone custom with generated id");
        const auto custom = ListObjects(context, ObjectListScope::Custom);
        Require(custom.Succeeded() && custom.value->size() == 1 && custom.value->front().name == "副本名称", "custom list name from actual field");
    }
}
void BatchCreationMatchesSequentialCreation() {
    // 批量新建只复制一次文档：id 分配、名称和字段结果须与逐个新建完全相同。
    ObjectCommandsFixture fixture;
    const auto context = fixture.Context(ObjectType::Unit);
    std::vector<ObjectCreationRequest> requests;
    for (const char* name : {"甲", "乙", "丙"})
        requests.push_back({"u001", std::string(name), {ObjectFieldChange{"uhpm", {}, {}, std::int32_t{300}}}});
    const auto batch = PlanObjectCreationBatch(context, requests);
    Require(batch.Succeeded() && batch.value->createdIds.size() == 3, "batch creates every request");
    LniObjectDocument sequential = *context.document;
    for (std::size_t index = 0; index < requests.size(); ++index) {
        auto step = fixture.Context(ObjectType::Unit);
        step.document = &sequential;
        step.documents[static_cast<std::size_t>(ObjectType::Unit)] = &sequential;
        const auto created = PlanObjectCreation(step, "u001", {}, requests[index].name);
        Require(created.Succeeded() && created.value->subject.rawcode == batch.value->createdIds[index], "batch ids follow sequential allocation");
        auto edit = step; LniObjectDocument named = created.value->after; edit.document = &named;
        edit.documents[static_cast<std::size_t>(ObjectType::Unit)] = &named;
        const auto health = PlanObjectFieldChanges(edit, created.value->subject.rawcode, requests[index].fields);
        Require(health.Succeeded(), "sequential field change");
        sequential = health.value->after;
    }
    Require(DiffObjects(sequential.Objects(), batch.value->plan.after.Objects()).Empty(), "batch document equals sequential result");
    Require(batch.value->plan.subject.rawcode == batch.value->createdIds.front() && !batch.value->plan.changes.Empty(),
        "batch plan names its first object and carries the diff");
    auto broken = requests;
    broken[1].fields.front().value = std::string("not a number");
    std::size_t failed = broken.size();
    Require(!PlanObjectCreationBatch(context, broken, &failed).Succeeded() && failed == 1, "batch failure names the failing request");
    Require(!PlanObjectCreationBatch(context, {}).Succeeded(), "empty batch rejected");
}
void AtomicFieldTypesAndReferences() {
    ObjectCommandsFixture fixture;
    const auto context = fixture.Context(ObjectType::Unit);
    const auto original = context.document->DocumentFingerprint();
    const std::array valid{ObjectFieldChange{"uhpm", {}, {}, std::int32_t{250}},
        ObjectFieldChange{"uabi", {}, {}, RawcodeListValue{{"A001", "A001"}}},
        ObjectFieldChange{"uspe", {}, {}, true}, ObjectFieldChange{"urac", {}, {}, std::string("orc")}};
    const auto edited = PlanObjectFieldChanges(context, "u001", valid);
    Require(edited.Succeeded() && context.document->DocumentFingerprint() == original, "plan does not publish mutation");
    const auto* record = edited.value->after.FindObject({ObjectType::Unit, "u001"});
    Require(record && record->modifications.size() == 4, "valid batch changed all fields");
    for (const auto& field : record->modifications) if (field.key.fieldId == "uabi")
        Require(std::get<std::string>(field.value) == "A001,A001", "list preserves order and duplicate instances");
    for (const auto& invalid : std::vector<ObjectFieldChange>{
        {"uhpm", {}, {}, std::string("250")}, {"uhpm", {}, {}, std::int32_t{0}},
        {"ussc", {}, {}, (std::numeric_limits<float>::infinity)()}, {"urac", {}, {}, std::string("invalid")},
        {"uabi", {}, {}, std::string("A001")}, {"uabi", {}, {}, RawcodeListValue{{"A999"}}},
        {"uspe", {}, {}, std::int32_t{1}}, {"uhpm", 1, {}, std::int32_t{250}},
        {"uhpm", {}, 1, std::int32_t{250}}}) {
        const std::array batch{valid.front(), invalid};
        Require(!PlanObjectFieldChanges(context, "u001", batch).Succeeded(), "bad trailing field rejects whole batch");
        Require(context.document->DocumentFingerprint() == original, "rejected batch preserves source");
    }
    // 枚举校验失败须直接列出合法选项，方便人机立刻修正。
    const auto badRace = PlanObjectFieldChanges(context, "u001", std::array{ObjectFieldChange{"urac", {}, {}, std::string("invalid")}});
    Require(!badRace.Succeeded() && !badRace.diagnostics.empty()
        && badRace.diagnostics.front().code == "OBJECT_ENUM_INVALID"
        && badRace.diagnostics.front().message.find("urac 不接受选项：invalid") != std::string::npos
        && badRace.diagnostics.front().message.find("human（人类）") != std::string::npos
        && badRace.diagnostics.front().message.find("orc（兽族）") != std::string::npos,
        "enum error lists valid options with display names");
    // 可留空枚举和超长选项枚举分别提示空字符串与有界截断。
    {
        std::map<std::string, std::string> extraFiles;
        extraFiles["world.txt"] = "[ObjectEditorCategories]\nstats=状态\n";
        std::string editor = "[moveType]\n00=foot,步行\n01=fly,飞行\nNumValues=2\n[manyEnum]\n";
        for (int i = 0; i < 30; ++i) {
            const std::string tag = (i < 10 ? "0" : "") + std::to_string(i);
            editor += tag + "=opt" + tag + ",选项" + tag + "\n";
        }
        editor += "NumValues=30\n";
        extraFiles["editor.txt"] = std::move(editor);
        extraFiles["unit.meta"] = Tests::ObjectTable({
            {{"ID", "unam"}, {"field", "Name"}, {"slk", "Profile"}, {"index", "0"}, {"type", "string"}, {"displayName", "名称"}},
            {{"ID", "umvt"}, {"field", "movetp"}, {"slk", "UnitData"}, {"type", "moveType"}, {"canBeEmpty", "1"}},
            {{"ID", "utar"}, {"field", "targs"}, {"slk", "UnitData"}, {"type", "manyEnum"}},
        });
        ObjectFieldSchemaOptions schemaOptions;
        schemaOptions.stringFiles.clear();
        schemaOptions.worldEditDataFile = "world.txt";
        schemaOptions.unitEditorDataFile = "editor.txt";
        schemaOptions.sources.push_back({ObjectType::Unit, "unit.meta"});
        const StandardObjectCatalog::FileReader reader = [&extraFiles](const std::string& name) {
            const auto found = extraFiles.find(name);
            return found == extraFiles.end() ? Result<std::vector<std::byte>>::Failure("Test", "missing", name)
                : Result<std::vector<std::byte>>::Success(Tests::ObjectBytes(found->second));
        };
        const auto loaded = ObjectFieldSchema::Load(reader, schemaOptions);
        Require(loaded.Succeeded(), "load extra enum schema");
        auto enumCtx = fixture.Context(ObjectType::Unit);
        enumCtx.schema = &(*loaded.value);
        const auto badMove = PlanObjectFieldChanges(enumCtx, "u001", std::array{ObjectFieldChange{"umvt", {}, {}, std::string("none")}});
        Require(!badMove.Succeeded() && !badMove.diagnostics.empty()
            && badMove.diagnostics.front().code == "OBJECT_ENUM_INVALID"
            && badMove.diagnostics.front().message.find("可留空 \"\"") != std::string::npos
            && badMove.diagnostics.front().message.find("foot（步行）") != std::string::npos
            && badMove.diagnostics.front().message.find("fly（飞行）") != std::string::npos,
            "emptyable enum error mentions empty string and valid values");
        const auto badMany = PlanObjectFieldChanges(enumCtx, "u001", std::array{ObjectFieldChange{"utar", {}, {}, std::string("bad")}});
        Require(!badMany.Succeeded() && !badMany.diagnostics.empty()
            && badMany.diagnostics.front().code == "OBJECT_ENUM_INVALID"
            && badMany.diagnostics.front().message.find("opt00（选项00）") != std::string::npos
            && badMany.diagnostics.front().message.find("opt23（选项23）") != std::string::npos
            && badMany.diagnostics.front().message.find("opt24") == std::string::npos
            && badMany.diagnostics.front().message.find("等共 30 项，可用 objects_field_options 查询全部") != std::string::npos,
            "large enum error is bounded to 24 options with total count");
    }
    const std::array duplicate{valid.front(), ObjectFieldChange{"HP", {}, {}, std::int32_t{300}}};
    Require(!PlanObjectFieldChanges(context, "u001", duplicate).Succeeded(), "canonical duplicate aliases reject");
    const auto ability = fixture.Context(ObjectType::Ability);
    const std::array level{ObjectFieldChange{"adat", 2, {}, std::int32_t{50}}};
    const auto changedLevel = PlanObjectFieldChanges(ability, "A001", level);
    Require(changedLevel.Succeeded(), "ability native level supported");
    const auto* changedAbility = changedLevel.value->after.FindObject({ObjectType::Ability, "A001"});
    Require(changedAbility && changedAbility->modifications[0].key.level == 2u && changedAbility->modifications[0].key.dataIndex == 1u, "exact native level/data index");
    Require(!ResolveObjectField(ability, "A001", "adat", 0).Succeeded(), "level zero never silently becomes first level");
    Require(!ResolveObjectField(ability, "A001", "dataa1", 2).Succeeded(), "source key level mismatch rejects");
}
// 字段表的上下限平时照常检查；作者明确要范围以外的值时放开到正负 10 亿，填负数会出问题的字段说明后果。
void ValuesBeyondTheListedRange() {
    ObjectCommandsFixture fixture;
    const auto unit = fixture.Context(ObjectType::Unit), ability = fixture.Context(ObjectType::Ability);
    const auto message = [](const auto& result) { return result.diagnostics.empty() ? std::string{} : result.diagnostics.front().message; };
    const auto refused = PlanObjectFieldChanges(unit, "u001", std::array{ObjectFieldChange{"uhpm", {}, {}, std::int32_t{-5}}});
    Require(!refused.Succeeded() && refused.diagnostics.front().code == "OBJECT_VALUE_OUT_OF_RANGE"
        && message(refused).find("1 到 1000") != std::string::npos && message(refused).find("allow_out_of_range") != std::string::npos,
        "a refused number names the range and the way past it");
    const auto forced = PlanObjectFieldChanges(unit, "u001", std::array{ObjectFieldChange{"uhpm", {}, {}, std::int32_t{-5}, true},
        ObjectFieldChange{"ussc", {}, {}, -1.5f, true}});
    Require(forced.Succeeded(), "values beyond the listed range are written on request");
    const auto* record = forced.value->after.FindObject({ObjectType::Unit, "u001"});
    Require(record && record->modifications.size() == 2 && record->modifications[0].value == Value{std::int32_t{-5}}
        && record->modifications[1].value == Value{-1.5f}, "the exact values are kept");
    Require(!PlanObjectFieldChanges(unit, "u001", std::array{ObjectFieldChange{"uhpm", {}, {}, std::int32_t{-2000000000}, true}}).Succeeded(),
        "one thousand million is the limit even then");
    auto written = unit; written.document = &forced.value->after;
    const auto returned = PlanObjectFieldChanges(written, "u001", std::array{ObjectFieldChange{"uhpm", {}, {}, std::int32_t{-5}},
        ObjectFieldChange{"ussc", {}, {}, 1.5f}});
    Require(returned.Succeeded() && returned.value->HasChanges(), "a value that already lies outside may be handed back unchanged");
    Require(!PlanObjectFieldChanges(written, "u001", std::array{ObjectFieldChange{"uhpm", {}, {}, std::int32_t{-6}}}).Succeeded(),
        "another value outside the range still needs the request");
    const auto count = PlanObjectFieldChanges(ability, "A001", std::array{ObjectFieldChange{"Hwe2", 1, {}, std::int32_t{-1}}});
    Require(!count.Succeeded() && message(count).find("1 到 24") != std::string::npos && message(count).find("崩溃") != std::string::npos,
        "a negative number of summoned units says what the game does");
    Require(PlanObjectFieldChanges(ability, "A001", std::array{ObjectFieldChange{"Hwe2", 1, {}, std::int32_t{-1}, true}}).Succeeded(),
        "and can still be written on request");
    for (const auto* position : {"abpx", "abpy", "auby", "arpy"}) {
        const auto hidden = PlanObjectFieldChanges(ability, "A001", std::array{ObjectFieldChange{position, {}, {}, std::int32_t{-11}}});
        const auto* changed = hidden.Succeeded() ? hidden.value->after.FindObject({ObjectType::Ability, "A001"}) : nullptr;
        Require(changed && changed->modifications.size() == 1 && changed->modifications[0].value == Value{std::int32_t{-11}},
            "a button is hidden by a negative position without asking twice");
        const auto beyond = PlanObjectFieldChanges(ability, "A001", std::array{ObjectFieldChange{position, {}, {}, std::int32_t{4}}});
        Require(!beyond.Succeeded() && beyond.diagnostics.front().code == "OBJECT_VALUE_OUT_OF_RANGE", "a position to the right or below still needs the request");
    }
    const auto* field = fixture.schema.FindNative(ObjectType::Unit, "uhpm");
    Require(field && !IsButtonPosition(*field) && NegativeValueTip(*field).empty(), "an ordinary number has no such meaning");
    Require(field && LimitsOf(*field) && LimitsText(*LimitsOf(*field)) == "1 到 1000" && LimitsOf(*field)->Contains(1) && !LimitsOf(*field)->Contains(0),
        "limits come from the field table");
    Require(LimitsText({0.5, {}}) == "不小于 0.5" && LimitsText({{}, 100.0}) == "不大于 100" && LimitsText({}).empty(), "one-sided limits read naturally");
    auto unreadable = *field; unreadable.maximum = "很多";
    Require(!LimitsOf(unreadable) && LimitsOf(unreadable, FieldRange::Forced), "a bound that is no number is reported, not guessed");
}
void CompactTextRoundtrip() {
    ObjectCommandsFixture fixture;
    auto context = fixture.Context(ObjectType::Unit);
    const std::array edits{ObjectFieldChange{"uhpm", {}, {}, std::int32_t{250}},
        ObjectFieldChange{"uabi", {}, {}, RawcodeListValue{{"A001", "A001"}}}, ObjectFieldChange{"uspe", {}, {}, true}};
    const auto edited = PlanObjectFieldChanges(context, "u001", edits);
    Require(edited.Succeeded(), "text fixture edit");
    *fixture.documents[0] = edited.value->after; context = fixture.Context(ObjectType::Unit);
    const auto fields = ReadObjectFields(context, "u001");
    Require(fields.Succeeded(), "text fixture fields");
    const auto text = RenderObjectFieldText(*fields.value);
    Require(text.Succeeded(), "render overridden fields");
    Require(text.value->find("(uhpm) = 250\n") != std::string::npos, "integer line");
    Require(text.value->find("(uabi) = ['A001', 'A001']") != std::string::npos, "ordered list keeps duplicates");
    Require(text.value->find("(uspe) = true") != std::string::npos, "boolean line");
    ObjectFieldTextOptions all; all.all = true;
    const auto full = RenderObjectFieldText(*fields.value, all);
    Require(full.Succeeded() && full.value->size() > text.value->size(), "all lists inherited fields");
    // 原样写回：解析成功且不产生任何变化。
    const auto parsed = ParseObjectFieldText(*text.value);
    Require(parsed.Succeeded() && parsed.value->size() == 3, "rendered text parses back");
    std::vector<ObjectFieldChange> same;
    for (const auto& row : *parsed.value) same.push_back(row.change);
    const auto unchanged = PlanObjectFieldChanges(context, "u001", same);
    Require(unchanged.Succeeded() && unchanged.value->changes.Empty(), "roundtrip is a no-op");
    // 只写要改的行；显示名、注释、空行和 # 行都可省略或保留。
    const auto edit = ParseObjectFieldText("# 改血量\n\n生命值 (uhpm) = 300  // 旧 250\nuspe = false\r\n");
    Require(edit.Succeeded() && edit.value->size() == 2 && edit.value->at(0).line == 3 && edit.value->at(1).line == 4, "edit lines");
    Require(std::get<std::int32_t>(edit.value->at(0).change.value) == 300 && !std::get<bool>(edit.value->at(1).change.value), "edit values");
    const auto leveled = ParseObjectFieldText("伤害 (adat:2) = 50\n模型 (umdl:1:3) = \"a\\\\b \\\"c\\\"\"\n缩放 = 1.5\n列表 = []");
    Require(leveled.Succeeded() && leveled.value->at(0).change.level == 2u && leveled.value->at(1).change.variation == 3u
        && std::get<std::string>(leveled.value->at(1).change.value) == "a\\b \"c\"" && std::get<float>(leveled.value->at(2).change.value) == 1.5f
        && std::get<RawcodeListValue>(leveled.value->at(3).change.value).values.empty(), "levels, variations, escapes, decimals");
    const auto bad = ParseObjectFieldText("(uhpm) = 1\n(uhpm:0) = 1\n(uspe) = yes\n(umdl) = \"open\nnothing here");
    Require(!bad.Succeeded() && bad.diagnostics.size() == 4, "every bad line reported");
    Require(bad.diagnostics[0].message.starts_with("第 2 行") && bad.diagnostics[3].message.starts_with("第 5 行"), "line numbers");
    Require(!ParseObjectFieldText("# only comment\n").Succeeded(), "empty text rejected");
}
void DeletionRemainsFailClosed() {
    ObjectCommandsFixture fixture;
    auto context = fixture.Context(ObjectType::Unit);
    const auto created = PlanObjectCreation(context, "u001", std::string("U001"), {});
    Require(created.Succeeded(), "delete fixture creation");
    *fixture.documents[0] = created.value->after; context = fixture.Context(ObjectType::Unit);
    ObjectDeletionAssessment assessment; assessment.subject = {ObjectType::Unit, "U001"};
    for (const auto disposition : {ObjectDeletionDisposition::BlockedReferences, ObjectDeletionDisposition::BlockedUnknown, ObjectDeletionDisposition::Eligible}) {
        assessment.disposition = disposition;
        Require(!PlanObjectDeletion(context, "U001", assessment).Succeeded(), "caller disposition cannot forge complete deletion proof");
    }
    Require(context.document->FindObject(assessment.subject), "rejected deletion preserved exact object");
}
}
int main() {
    try { AllKindsReadCreateAndRoundtrip(); BatchCreationMatchesSequentialCreation(); AtomicFieldTypesAndReferences(); ValuesBeyondTheListedRange(); CompactTextRoundtrip(); DeletionRemainsFailClosed();
        std::cout << "ObjectCommands tests passed\n"; return 0;
    } catch (const std::exception& error) { std::cerr << "ObjectCommands test failure: " << error.what() << '\n'; return 1; }
}
