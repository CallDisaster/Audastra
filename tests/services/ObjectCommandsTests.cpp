#include "ObjectCommandsFixture.h"
#include "War3MapCore/ObjectData/NativeObjectCodec.h"
#include "War3MapCore/ObjectData/NewObjectRules.h"
#include "War3MapCore/ObjectData/ObjectFieldLimits.h"
#include "War3MapCore/ObjectData/ObjectImport.h"
#include "War3MapCore/Services/ObjectFieldText.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>

namespace {
using namespace War3Map;
using namespace ObjectData;
using namespace Services;
using Tests::ObjectCommandsFixture;
void Require(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
// 新编号的首字母：单位和技能跟着基础物体，其余固定。
static_assert(FirstLetterOfNew(ObjectType::Unit, "Hpal") == 'H' && FirstLetterOfNew(ObjectType::Unit, "hfoo") == 'h');
static_assert(FirstLetterOfNew(ObjectType::Ability, "AHbz") == 'A' && FirstLetterOfNew(ObjectType::Ability, "Sch4") == 'S');
static_assert(FirstLetterOfNew(ObjectType::Buff, "BHbd") == 'B' && FirstLetterOfNew(ObjectType::Buff, "XHbz") == 'X');
static_assert(FirstLetterOfNew(ObjectType::Buff, "AEsd") == 'B' && FirstLetterOfNew(ObjectType::Buff, "AEtr") == 'B'
    && FirstLetterOfNew(ObjectType::Buff, "ANmd") == 'B');
static_assert(FirstLetterOfNew(ObjectType::Item, "ratf") == 'I' && FirstLetterOfNew(ObjectType::Upgrade, "Rhar") == 'R');
static_assert(FirstLetterOfNew(ObjectType::Doodad, "LRrk") == 'D' && FirstLetterOfNew(ObjectType::Destructable, "LTlt") == 'B');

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
        // 名字只写一处：魔法效果是“名字（只有编辑器）”，科技是第 1 级的名字。
        Require(copy->modifications.size() == 1 && copy->modifications.front().key.fieldId == kind.nameField
            && copy->modifications.front().key.level.value_or(0) == (kind.type == ObjectType::Upgrade ? 1u : 0u)
            && copy->modifications.front().value == Value{std::string("副本名称")}, "new objects are named like in the World Editor");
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
        const auto fresh = PlanObjectCreation(context, kind.base, {}, {});
        Require(fresh.Succeeded() && fresh.value->subject.rawcode == FirstLetterOfNew(kind.type, kind.base) + std::string("000"),
            "generated ids start with the letter of their kind");
        const auto custom = ListObjects(context, ObjectListScope::Custom);
        Require(custom.Succeeded() && custom.value->size() == 1 && custom.value->front().name == "副本名称", "custom list name from actual field");
    }
}
void NewBuffsNeverShareIdsWithAbilities() {
    // 照 A 开头的魔法效果新建：技能已经用了 A000，魔法效果从 B000 编起。
    ObjectCommandsFixture fixture;
    const auto add = [&](ObjectType type, const std::string& base, std::optional<std::string> id) {
        const auto created = PlanObjectCreation(fixture.Context(type), base, std::move(id), {});
        Require(created.Succeeded(), "object created");
        *fixture.documents[static_cast<std::size_t>(type)] = created.value->after;
        return created.value->subject.rawcode;
    };
    Require(add(ObjectType::Ability, "A001", {}) == "A000", "abilities start at A000");
    const auto donor = add(ObjectType::Buff, "B001", std::string("AEsx"));
    Require(add(ObjectType::Buff, donor, {}) == "B000", "buffs made from an A id start at B000");
    const auto effect = add(ObjectType::Buff, "B001", std::string("XHbx"));
    Require(add(ObjectType::Buff, effect, {}) == "X000", "effects keep their X");
    const std::vector<ObjectCreationRequest> requests{{donor, {}, {}}, {effect, {}, {}}};
    const auto batch = PlanObjectCreationBatch(fixture.Context(ObjectType::Buff), requests); // B001 是原版的
    Require(batch.Succeeded() && batch.value->createdIds == std::vector<std::string>{"B002", "X001"}, "batches use the same letters");
}
void NewIdsAvoidTheKindThatSharesThem() {
    // 图里有个编号 B000 的装饰物：新建可破坏物不能再给 B000，地图里摆着的只记编号。另外两对也一样。
    ObjectCommandsFixture fixture;
    struct Pair { ObjectType first; const char* base; const char* id; ObjectType second; const char* otherBase; const char* next; };
    for (const auto& pair : {Pair{ObjectType::Doodad, "D001", "B000", ObjectType::Destructable, "b001", "B001"},
             Pair{ObjectType::Destructable, "b001", "D000", ObjectType::Doodad, "D001", "D002"}, // D001 是原版的
             Pair{ObjectType::Unit, "u001", "I000", ObjectType::Item, "i001", "I001"}, Pair{ObjectType::Item, "i001", "u000", ObjectType::Unit, "u001", "u002"},
             Pair{ObjectType::Ability, "A001", "B000", ObjectType::Buff, "B001", "B002"}, Pair{ObjectType::Buff, "B001", "A000", ObjectType::Ability, "A001", "A002"}}) {
        const auto first = PlanObjectCreation(fixture.Context(pair.first), pair.base, std::string(pair.id), {});
        Require(first.Succeeded(), "the first kind takes the id");
        *fixture.documents[static_cast<std::size_t>(pair.first)] = first.value->after;
        const auto other = PlanObjectCreation(fixture.Context(pair.second), pair.otherBase, {}, {});
        Require(other.Succeeded() && other.value->subject.rawcode == pair.next, "the other kind starts with the next free one");
        const std::vector<ObjectCreationRequest> requests{{pair.otherBase, {}, {}}};
        const auto batch = PlanObjectCreationBatch(fixture.Context(pair.second), requests);
        Require(batch.Succeeded() && batch.value->createdIds.front() == pair.next, "batches do the same");
        const auto same = PlanObjectCreation(fixture.Context(pair.second), pair.otherBase, std::string(pair.id), {});
        Require(!same.Succeeded() && same.diagnostics.front().code == "OBJECT_ID_SHARED", "and an id written by hand is refused");
        fixture.documents[static_cast<std::size_t>(pair.first)] = std::make_unique<LniObjectDocument>(first.value->before);
    }
}
void ListedNamesAreTheEditorsAndTheirOwn() {
    // name 是物体自己的名字，编辑器里显示的（专名、后缀）另给；新建时写的是自己的名字。
    ObjectCommandsFixture fixture(false, false, true);
    const auto listed = [&](std::string_view id) {
        const auto rows = ListObjects(fixture.Context(ObjectType::Unit), ObjectListScope::All);
        Require(rows.Succeeded(), "objects listed");
        const auto row = std::ranges::find(*rows.value, id, [](const auto& item) { return std::string_view(item.key.rawcode); });
        Require(row != rows.value->end(), "object in the list");
        return std::pair{row->name, row->nameResolution.displayName};
    };
    Require(listed("u001") == std::pair{std::string("原始对象"), std::string("甲名 (测试)")}, "campaign units show their first proper name");
    const auto publish = [&](const auto& plan) {
        Require(plan.Succeeded(), "object edited");
        *fixture.documents[static_cast<std::size_t>(ObjectType::Unit)] = plan.value->after;
    };
    publish(PlanObjectCreation(fixture.Context(ObjectType::Unit), "u001", std::string("U101"), {}));
    Require(listed("U101") == std::pair{std::string("原始对象"), std::string("甲名 (测试)")}, "copies look like their base");
    publish(PlanObjectCreation(fixture.Context(ObjectType::Unit), "u001", std::string("U102"), std::string("我的英雄")));
    Require(listed("U102") == std::pair{std::string("我的英雄"), std::string("我的英雄 (测试)")}, "a name written by the author wins over the stock proper name");
    publish(PlanObjectFieldChanges(fixture.Context(ObjectType::Unit), "U102", std::vector<ObjectFieldChange>{
        {"upro", {}, {}, RawcodeListValue{{"丙名", "丁名"}}}, {"unsf", {}, {}, std::string()}}));
    Require(listed("U102") == std::pair{std::string("我的英雄"), std::string("丙名")}, "own proper names and an own empty suffix");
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
// 按钮位置看改完以后的 X 和 Y：格子里的、藏图标的 X = 0、Y = -11 直接写，别的在游戏里会崩溃，要作者明确说。
void ButtonPositionsAreJudgedInPairs() {
    ObjectCommandsFixture fixture; // 对象原来是普通 (2, 1)、关闭 (3, 1)，学习菜单没有填
    const auto ability = fixture.Context(ObjectType::Ability);
    const auto at = [](const char* name, std::int32_t value, bool asked = false) { return ObjectFieldChange{name, {}, {}, value, asked}; };
    const auto place = [](const ObjectCommandContext& context, const std::vector<ObjectFieldChange>& changes) {
        return PlanObjectFieldChanges(context, "A001", changes);
    };
    const auto refused = [](const auto& plan, const std::string& position) {
        if (plan.Succeeded() || plan.diagnostics.empty()) return false;
        const auto& problem = plan.diagnostics.front();
        return problem.code == "OBJECT_VALUE_OUT_OF_RANGE" && problem.message.find(position) != std::string::npos
            && problem.message.find("X 填 0、Y 填 -11") != std::string::npos && problem.message.find("崩溃") != std::string::npos;
    };
    const std::vector<std::pair<std::int32_t, std::int32_t>> outside{
        {1, -11}, {3, -11}, {0, -1}, {0, -2}, {0, -10}, {0, -12}, {-1, 0}, {-11, 0}, {4, 0}, {0, 3}};
    for (const auto& [x, y] : {std::pair{"abpx", "abpy"}, std::pair{"aubx", "auby"}, std::pair{"arpx", "arpy"}}) {
        const auto hidden = place(ability, {at(x, 0), at(y, -11)});
        const auto* changed = hidden.Succeeded() ? hidden.value->after.FindObject({ObjectType::Ability, "A001"}) : nullptr;
        Require(changed && changed->modifications.size() == 2 && changed->modifications[1].value == Value{std::int32_t{-11}},
            "a button is hidden without asking twice");
        for (const auto& [column, row] : outside) {
            Require(refused(place(ability, {at(x, column), at(y, row)}), "X = " + std::to_string(column) + "、Y = " + std::to_string(row)),
                "every other place outside the panel needs the request");
            Require(place(ability, {at(x, column, true), at(y, row, true)}).Succeeded(), "and is written on request");
        }
        Require(place(ability, {at(x, 3), at(y, 2)}).Succeeded(), "the last cell of the panel is an ordinary place");
    }
    Require(refused(place(ability, {at("abpy", -11)}), "X = 2、Y = -11"), "only the row: the column left behind crashes the game");
    // 学习菜单的位置原版和地图里都没有填：游戏读不到就按 0 算，所以只填 Y = -11 藏得住；另一半填错了照样崩溃。
    const auto unset = place(ability, {at("arpy", -11)});
    Require(unset.Succeeded() && place(ability, {at("arpy", 2)}).Succeeded(), "a half nobody wrote is zero for the game");
    Require(refused(place(ability, {at("arpy", 3)}), "X 没有填、Y = 3") && refused(place(ability, {at("arpx", -11)}), "X = -11、Y 没有填"),
        "it does not excuse the half that was written");
    // 图标藏着的时候只改 X 同样会崩溃，改回格子里就好。
    const auto hidden = place(ability, {at("abpx", 0), at("abpy", -11)});
    auto concealed = ability; concealed.document = &hidden.value->after;
    Require(refused(place(concealed, {at("abpx", 1)}), "X = 1、Y = -11"), "an ordinary column breaks a hidden button");
    Require(place(concealed, {at("abpy", 2)}).Succeeded() && place(concealed, {at("abpx", 1), at("abpy", 2)}).Succeeded(), "the button comes back");
    // 放行只管带着它的那一项；带的是超出格子的那一项就够了。
    Require(!place(ability, {at("abpx", -1, true), at("abpy", -1)}).Succeeded(), "one item does not open the other");
    const auto broken = place(ability, {at("abpx", 1), at("abpy", -11, true)});
    Require(broken.Succeeded(), "the item outside the panel carries the request");
    // 地图里本来就是会崩溃的一对：原样交回来不拦，改成藏图标的也不用放行。
    auto crashing = ability; crashing.document = &broken.value->after;
    Require(place(crashing, {at("abpx", 1), at("abpy", -11), ObjectFieldChange{"Hwe2", 1, {}, std::int32_t{3}}}).Succeeded(), "the values already there are not a change");
    Require(place(crashing, {at("abpx", 0)}).Succeeded() && refused(place(crashing, {at("abpx", 2)}), "X = 2、Y = -11"), "only the right column repairs it");
    // 整张图里找：坏的那一对找得到，藏图标的、格子里的不算。
    const auto crashes = FindCrashingButtons(crashing);
    Require(crashes.size() == 1 && crashes.front().object.rawcode == "A001" && crashes.front().kind == ButtonKind::Ordinary
        && crashes.front().position.Text() == "X = 1、Y = -11" && !crashes.front().name.empty(), "the map is searched for places that crash the game");
    auto halfway = ability; halfway.document = &unset.value->after;
    Require(FindCrashingButtons(concealed).empty() && FindCrashingButtons(halfway).empty() && FindCrashingButtons(ability).empty(),
        "hidden buttons and an ordinary one are fine");
    // 七类对象都算，普通、关闭、学习菜单各算各的；每对只认 X 和 Y 两个数值字段。
    ObjectFieldDefinition column;
    column.objectType = ObjectType::Upgrade; column.sourceField = "Buttonpos"; column.index = 0; column.nativeValueType = NativeValueType::Int32;
    auto row = column; row.index = 1;
    auto closed = row; closed.sourceField = "Unbuttonpos";
    auto third = column; third.index = 2;
    auto text = column; text.nativeValueType = NativeValueType::String;
    Require(ButtonOf(column) == ButtonKind::Ordinary && ButtonOf(row) == ButtonKind::Ordinary && ButtonOf(closed) == ButtonKind::Closed
        && !ButtonOf(third) && !ButtonOf(text), "each button has its own pair");
    ButtonPosition position;
    for (const auto* half : {&column, &row, &closed}) position.Read(ButtonKind::Ordinary, *half, Value{half == &closed ? 9 : half->index * -11});
    Require(position.x == 0 && position.y == -11 && position.Where() == ButtonPosition::Place::Hidden, "the other pair is left alone");
}
// 字段表的上下限平时照常检查；作者明确要范围以外的值时放开到正负 10 亿，填负数会出问题的字段说明后果。
// 原版和地图里都没有写值的字段：另外要才给，要到了就能写，写过的不再算。
void FieldsWithoutAValue() {
    ObjectCommandsFixture fixture;
    auto context = fixture.Context(ObjectType::Unit);
    const auto fields = ReadObjectFields(context, "u001");
    Require(fields.Succeeded() && std::none_of(fields.value->begin(), fields.value->end(), [](const auto& row) { return row.sourceKey == "buttonpos"; }),
        "reading an object lists what has a value");
    const auto unset = UnsetObjectFields(context, "u001", *fields.value);
    Require(unset.size() == 2 && unset[0].key.fieldId == "ubpx" && unset[1].key.fieldId == "ubpy", "both halves of the button position are left out");
    Require(unset[1].editable && !unset[1].overridden && unset[1].valueSource == "unset" && unset[1].sourceKey == "buttonpos"
        && unset[1].value == Value{std::int32_t{0}}, "the game takes zero for them");
    const std::vector change{ObjectFieldChange{"ubpy", {}, {}, std::int32_t{1}}};
    const auto written = PlanObjectFieldChanges(context, "u001", change);
    Require(written.Succeeded(), "a field without a value can be written");
    context.document = context.documents[static_cast<std::size_t>(ObjectType::Unit)] = &written.value->after;
    const auto after = ReadObjectFields(context, "u001");
    const auto rest = UnsetObjectFields(context, "u001", *after.value);
    Require(rest.size() == 1 && rest[0].key.fieldId == "ubpx", "a written field has a value");
    Require(UnsetObjectFields(context, "none", {}).empty(), "nothing for an object that does not exist");
}
// 很老的地图里“目标允许”不写等级，管着每一级：各级列出来的要是它的值；单独改了一级，别的几级不变。
void TargetsWithoutALevelCoverEveryLevel() {
    ObjectCommandsFixture fixture(false, false, false, true);
    auto context = fixture.Context(ObjectType::Ability);
    auto parsed = LniObjectCodec(ObjectType::Ability).Parse(Tests::ObjectBytes("[A001]\natar=\"alive,dead\"\n"));
    Require(parsed.Succeeded(), "an old map");
    const auto use = [&](const LniObjectDocument* document) { context.document = context.documents[static_cast<std::size_t>(ObjectType::Ability)] = document; };
    use(dynamic_cast<const LniObjectDocument*>(parsed.document.get()));
    const auto targets = [&] {
        const auto rows = ReadObjectFields(context, "A001");
        Require(rows.Succeeded(), "ability fields");
        std::map<std::uint32_t, std::string> listed;
        for (const auto& list : {*rows.value, UnsetObjectFields(context, "A001", *rows.value)})
            for (const auto& row : list) if (row.key.fieldId == "atar") listed.emplace(row.key.level.value_or(0), ValueToDisplayString(*row.value) + (row.overridden ? "*" : ""));
        std::string text;
        for (const auto& [level, value] : listed) text += std::to_string(level) + "=" + value + " ";
        return text;
    };
    Require(targets() == "0=alive,dead* 1=alive,dead 2=alive,dead 3=alive,dead ", "every level shows what the game reads");
    const auto second = PlanObjectFieldChanges(context, "A001", std::array{ObjectFieldChange{"atar", 2, {}, RawcodeListValue{{"air"}}}});
    Require(second.Succeeded(), second.diagnostics.empty() ? "one level of its own" : second.diagnostics.front().message.c_str());
    use(&second.value->after);
    Require(targets() == "0=alive,dead* 1=alive,dead 2=air* 3=alive,dead ", "the others stay");
}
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
    const auto* field = fixture.schema.FindNative(ObjectType::Unit, "uhpm");
    Require(field && !ButtonOf(*field) && NegativeValueTip(*field).empty(), "an ordinary number has no such meaning");
    Require(field && LimitsOf(*field) && LimitsText(*LimitsOf(*field)) == "1 到 1000" && LimitsOf(*field)->Contains(1) && !LimitsOf(*field)->Contains(0),
        "limits come from the field table");
    Require(LimitsText({0.5, {}}) == "不小于 0.5" && LimitsText({{}, 100.0}) == "不大于 100" && LimitsText({}).empty(), "one-sided limits read naturally");
    auto unreadable = *field; unreadable.maximum = "很多";
    Require(!LimitsOf(unreadable) && LimitsOf(unreadable, FieldRange::Forced), "a bound that is no number is reported, not guessed");
}
// 原版物编的框只认 \r\n，单独的 \n 会挤成一行；助手和界面交来的都是 \n。
void SeveralLinesUseTheEditorsLineBreaks() {
    ObjectCommandsFixture fixture;
    auto context = fixture.Context(ObjectType::Unit);
    const auto plan = [&](const std::string& text) {
        return PlanObjectFieldChanges(context, "u001", std::array{ObjectFieldChange{"unam", {}, {}, text}});
    };
    const auto written = [](const auto& result) {
        const auto* record = result.Succeeded() ? result.value->after.FindObject({ObjectType::Unit, "u001"}) : nullptr;
        if (record) for (const auto& field : record->modifications) if (field.key.fieldId == "unam") return ValueToDisplayString(field.value);
        return std::string("nothing");
    };
    const auto first = plan("甲\n乙\r丙\r\n丁");
    Require(written(first) == "甲\r\n乙\r\n丙\r\n丁", "every line break becomes the editor's");
    context.document = &first.value->after;
    const auto same = plan("甲\n乙\n丙\n丁");
    Require(same.Succeeded() && same.value->changes.Empty(), "the same lines are not a change");
    // 早先存成单独 \n 的：原样交回来一个字节都不动，改过就整段换过来。
    auto earlier = first.value->after;
    Require(earlier.SetModification({ObjectType::Unit, "u001"}, {"unam"}, Value{std::string("甲\n乙")}).Succeeded(), "text written by an earlier version");
    context.document = &earlier;
    const auto kept = plan("甲\n乙");
    Require(kept.Succeeded() && kept.value->changes.Empty() && written(kept) == "甲\n乙", "text handed back unchanged keeps its bytes");
    Require(written(plan("甲\n乙\n丙")) == "甲\r\n乙\r\n丙" && written(plan("甲\r\n乙")) == "甲\r\n乙", "changed text gets the editor's line breaks");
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
    const auto parsed = ParseObjectFieldText(*text.value, ObjectType::Unit);
    Require(parsed.Succeeded() && parsed.value->size() == 3, "rendered text parses back");
    std::vector<ObjectFieldChange> same;
    for (const auto& row : *parsed.value) same.push_back(row.change);
    const auto unchanged = PlanObjectFieldChanges(context, "u001", same);
    Require(unchanged.Succeeded() && unchanged.value->changes.Empty(), "roundtrip is a no-op");
    // 只写要改的行；显示名、注释、空行和 # 行都可省略或保留。
    const auto edit = ParseObjectFieldText("# 改血量\n\n生命值 (uhpm) = 300  // 旧 250\nuspe = false\r\n", ObjectType::Unit);
    Require(edit.Succeeded() && edit.value->size() == 2 && edit.value->at(0).line == 3 && edit.value->at(1).line == 4, "edit lines");
    Require(std::get<std::int32_t>(edit.value->at(0).change.value) == 300 && !std::get<bool>(edit.value->at(1).change.value), "edit values");
    const auto leveled = ParseObjectFieldText("伤害 (adat:2) = 50\n模型 (umdl) = \"a\\\\b \\\"c\\\"\"\n缩放 = 1.5\n列表 = []", ObjectType::Ability);
    Require(leveled.Succeeded() && leveled.value->at(0).change.level == 2u && !leveled.value->at(0).change.variation
        && std::get<std::string>(leveled.value->at(1).change.value) == "a\\b \"c\"" && std::get<float>(leveled.value->at(2).change.value) == 1.5f
        && std::get<RawcodeListValue>(leveled.value->at(3).change.value).values.empty(), "levels, escapes, decimals");
    const auto bad = ParseObjectFieldText("(uhpm) = 1\n(uhpm:0) = 1\n(uspe) = yes\n(umdl) = \"open\nnothing here", ObjectType::Unit);
    Require(!bad.Succeeded() && bad.diagnostics.size() == 4, "every bad line reported");
    Require(bad.diagnostics[0].message.starts_with("第 2 行") && bad.diagnostics[3].message.starts_with("第 5 行"), "line numbers");
    Require(!ParseObjectFieldText("# only comment\n", ObjectType::Unit).Succeeded(), "empty text rejected");
    Require(!ParseObjectFieldText("(adat:1:2) = 1", ObjectType::Ability).Succeeded(), "one number behind the field");
}
// 装饰物每种变化各有一套颜色，编号从 1 起，和原版编辑器一样只列实有的几种。
void DoodadColoursPerVariation() {
    ObjectCommandsFixture fixture;
    const auto context = fixture.Context(ObjectType::Doodad);
    using Colours = std::map<std::uint32_t, std::int32_t>;
    const auto colours = [&](const LniObjectDocument* document) {
        auto where = context;
        if (document) { where.document = document; where.documents[static_cast<std::size_t>(ObjectType::Doodad)] = document; }
        Colours listed;
        const auto rows = ReadObjectFields(where, "D001");
        Require(rows.Succeeded(), "doodad fields");
        for (const auto& row : *rows.value) if (row.key.fieldId == "dvr1") {
            Require(row.editable && row.value && !row.key.level.value_or(0), "every listed colour can be written");
            listed.emplace(row.key.variation.value_or(0), std::get<std::int32_t>(*row.value));
        }
        return listed;
    };
    const auto change = [&](std::string field, std::optional<std::uint32_t> variation, std::int32_t value) {
        return PlanObjectFieldChanges(context, "D001", std::array{ObjectFieldChange{std::move(field), {}, variation, value}});
    };
    Require(colours(nullptr) == Colours{{1, 255}, {2, 200}}, "only the variations it has");
    const auto second = change("dvr1", 2, 40);
    Require(second.Succeeded() && colours(&second.value->after) == Colours{{1, 255}, {2, 40}}, "the second one");
    const auto& written = second.value->after.FindObject({ObjectType::Doodad, "D001"})->modifications;
    Require(written.size() == 1 && written.front().key.variation == 2u && !written.front().key.dataIndex.value_or(0), "written the way the World Editor does");
    const auto first = change("dvr1", {}, 41);
    Require(first.Succeeded() && colours(&first.value->after).at(1) == 41, "without a number it is the first one");
    const auto more = change("dvar", {}, 3);
    Require(more.Succeeded() && colours(&more.value->after) == Colours{{1, 255}, {2, 200}, {3, 150}}
        && more.value->after.FindObject({ObjectType::Doodad, "D001"})->modifications.size() == 1, "one more variation shows its original colour");
    const auto beyond = change("dvr1", 5, 7);
    Require(beyond.Succeeded() && colours(&beyond.value->after) == Colours{{1, 255}, {2, 200}, {5, 7}}, "what the map writes itself is always listed");
    Require(change("dvr1", 10, 7).Succeeded() && !change("dvr1", 11, 7).Succeeded() && !change("dvr1", 0, 7).Succeeded()
        && !change("dvar", 1, 2).Succeeded(), "ten variations and no more");
    Require(!PlanObjectFieldChanges(context, "D001", std::array{ObjectFieldChange{"dvr1", 1, {}, std::int32_t{7}}}).Succeeded(), "a doodad has no levels");
    // 文字写法：冒号后面就是第几种变化，读出来的能原样写回去。
    auto edited = context; edited.document = &second.value->after;
    const auto rows = ReadObjectFields(edited, "D001");
    const auto text = RenderObjectFieldText(*rows.value);
    Require(text.Succeeded() && *text.value == "红色 (dvr1:2) = 40\n", "text form");
    const auto parsed = ParseObjectFieldText(*text.value, ObjectType::Doodad);
    Require(parsed.Succeeded() && parsed.value->front().change.variation == 2u && !parsed.value->front().change.level, "text form read back");
    const std::array same{parsed.value->front().change};
    const auto unchanged = PlanObjectFieldChanges(edited, "D001", same);
    Require(unchanged.Succeeded() && unchanged.value->changes.Empty(), "reading and writing changes nothing");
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
        const auto refused = PlanObjectDeletion(context, "U001", assessment);
        Require(!refused.Succeeded(), "caller disposition cannot forge complete deletion proof");
        const bool used = disposition == ObjectDeletionDisposition::BlockedReferences;
        Require(refused.diagnostics.front().code == (used ? "OBJECT_DELETE_REFERENCED" : kObjectDeletionNeedsAuthor)
            && (refused.diagnostics.front().message.find("请作者在物体编辑器里") == std::string::npos) == used, "the refusal says who can delete it");
    }
    // 作者点头也删不了的各说各的原因，不算“只差作者同意”：宿主不会拿这些去问。
    const auto code = [&](const std::string& id) { return PlanObjectDeletion(context, id, assessment).diagnostics.front().code; };
    assessment.coverage = {{"war3map.wtg", ReferenceInputState::Partial, "读到一半"}};
    Require(code("U001") == "OBJECT_DELETE_COVERAGE_INCOMPLETE", "a source read halfway is not a question");
    assessment.coverage = {{"war3map.wtg", ReferenceInputState::Ready, {}}, {"war3map.w3q", ReferenceInputState::Missing, {}}};
    assessment.reasons = {{"something-new", "war3map.wtg", "以后新加的原因"}};
    Require(code("U001") == "OBJECT_DELETE_COVERAGE_INCOMPLETE", "an unknown reason is not a question");
    assessment.reasons = {{"possible-script-reference", "war3map.j", "代码里有同样的编号"}};
    Require(code("U001") == kObjectDeletionNeedsAuthor, "what the author can judge is a question");
    IndexedObjectReference used; used.rawcode = "U001"; used.targetTypes = {ObjectType::Unit}; used.exactType = true; used.location = "[U002]/uabi";
    assessment.objectReferences.definite = {used};
    Require(code("U001") == "OBJECT_DELETE_REFERENCED", "a definite use is not a question");
    Require(code("U009") == "OBJECT_NOT_IN_MAP", "nothing to delete is not a question");
    assessment.subject.rawcode = "U002";
    Require(code("U001") == "OBJECT_DELETE_AUDIT_MISMATCH", "the findings of another object do not count");
    Require(context.document->FindObject({ObjectType::Unit, "U001"}), "rejected deletion preserved exact object");
}
// 科技效果“生命值奖励”，固定值和百分比两种都提醒；别的效果、别的字段不提醒。
void LifeUpgradesCarryANote() {
    ObjectFieldDefinition effect; effect.objectType = ObjectType::Upgrade; effect.valueType = "upgradeEffect";
    for (const char* code : {"rhpx", "rhpo"})
        Require(ValueTip(effect, Value{std::string(code)}).find("设置生命上限") != std::string_view::npos, "both life effects are explained");
    Require(ValueTip(effect, Value{std::string("rarm")}).empty() && ValueTip(effect, Value{std::int32_t{1}}).empty(), "other effects are not");
    effect.valueType = "string"; Require(ValueTip(effect, Value{std::string("rhpx")}).empty(), "a text that looks the same is not");
    effect.valueType = "upgradeEffect"; effect.objectType = ObjectType::Unit;
    Require(ValueTip(effect, Value{std::string("rhpx")}).empty(), "only upgrades have effects");
}
// 原始物体找不到的自定义物体：直接找不到、隔着图里另一个物体找不到、绕成一圈都算；改原版物体的、找得到的不算。
void ObjectsWithoutAnOriginalAreFound() {
    ObjectCommandsFixture fixture;
    for (const auto& kind : ObjectCommandsFixture::kinds) {
        auto native = NativeObjectDocument::CreateEmpty(kind.type);
        Require(native.Succeeded(), "empty native table");
        const std::string first(1, kind.custom[0]);
        for (const auto& [id, base] : {std::pair{first + "900", std::string("zzzz")}, std::pair{first + "901", first + "900"},
                 std::pair{first + "902", std::string(kind.base)}, std::pair{first + "903", first + "902"},
                 std::pair{first + "905", first + "906"}, std::pair{first + "906", first + "905"}})
            Require(native.value->AddCustomObject(id, base).Succeeded(), "a custom object of the map");
        Require(native.value->AddOriginalObject(kind.base).Succeeded() && native.value->AddOriginalObject("yyyy").Succeeded(), "changed original objects");
        const auto bytes = NativeObjectCodec(kind.type).Serialize(*native.value);
        Require(bytes.Succeeded(), "serialize the native table");
        const auto text = ConvertNativeObjectDataToLni(kind.type, *bytes.value);
        Require(text.Succeeded(), "convert the native table");
        auto parsed = LniObjectCodec(kind.type).Parse(*text.value);
        const auto* document = parsed.Succeeded() ? dynamic_cast<const LniObjectDocument*>(parsed.document.get()) : nullptr;
        Require(document != nullptr, "the map's objects are read");
        auto context = fixture.Context(kind.type); context.document = document;
        std::string found;
        for (const auto& item : FindBaselessObjects(context)) found += item.object.rawcode + '<' + item.base + ' ';
        // 单位的父物体是图里的自定义物体，在游戏里也造不出来。
        const auto expected = kind.type == ObjectType::Unit
            ? first + "900<zzzz " + first + "901<" + first + "900 " + first + "903<" + first + "902 " + first + "905<" + first + "906 " + first + "906<" + first + "905 "
            : first + "900<zzzz " + first + "901<zzzz " + first + "905<" + first + "905 " + first + "906<" + first + "906 ";
        Require(found == expected, "every object without an original is named with the object that is missing");
        context.standard = nullptr;
        Require(FindBaselessObjects(context).empty(), "without the game's own objects nothing is said");
    }
}
void CopyModifiedStandardObjectWithMismatchedWireTypeProjectsCleanly() {
    // 地图里已改过的原版单位（例如 u001 的整数生命值在原生物编里以 Real/Unreal 存成浮点）：
    // 用 PlanObjectCreation 复制出自定义单位后，直接投影回原生文档（小地图冻结与存图同一路径）
    // 必须保留原版实际存储类型，随后再用 PlanObjectFieldChanges 改写该字段也应正常通过。
    ObjectCommandsFixture fixture;
    auto native = NativeObjectDocument::CreateEmpty(ObjectType::Unit);
    Require(native.Succeeded() && native.value, "empty native unit table");
    Require(native.value->AddOriginalObject("u001").Succeeded()
        && native.value->AddModification({ObjectType::Unit, "u001"}, {"uhpm"}, NativeValueType::Unreal, 250.0f).Succeeded(),
        "modified standard unit with Unreal wire type on int metadata field");
    const auto nativeBytes = NativeObjectCodec(ObjectType::Unit).Serialize(*native.value);
    Require(nativeBytes.Succeeded() && nativeBytes.value, "serialize modified standard unit");
    const auto lniBytes = ConvertNativeObjectDataToLni(ObjectType::Unit, *nativeBytes.value);
    Require(lniBytes.Succeeded() && lniBytes.value, "convert modified standard unit to LNI");
    auto parsed = LniObjectCodec(ObjectType::Unit).Parse(*lniBytes.value);
    auto* editable = parsed.Succeeded() ? dynamic_cast<LniObjectDocument*>(parsed.document.get()) : nullptr;
    Require(editable != nullptr, "parse editable LNI");
    *fixture.documents[0] = *editable;

    auto context = fixture.Context(ObjectType::Unit);
    const auto created = PlanObjectCreation(context, "u001", std::string("U002"), std::string("复制体"));
    Require(created.Succeeded(), "plan creation from modified standard unit");
    auto projected = *native.value;
    Require(ApplyLniChangesToNative(projected, created.value->after, &fixture.schema, &fixture.standard).Succeeded(),
        "created custom unit from modified standard unit projects to native without type mismatch");
    Require(projected.ModificationValueType({ObjectType::Unit, "U002"}, {"uhpm"}) == NativeValueType::Unreal,
        "projected custom unit preserves standard override Unreal wire type");

    // 保存前改写为合法 int32 走元数据 Int32；保存后再改写 int32 沿用原有 Unreal 存储类型。
    *fixture.documents[0] = created.value->after;
    context = fixture.Context(ObjectType::Unit);
    const auto edited = PlanObjectFieldChanges(context, "U002", std::array{ObjectFieldChange{"uhpm", {}, {}, std::int32_t{400}}});
    Require(edited.Succeeded(), "edit copied custom unit int field");
    auto beforeSaveEdit = *native.value;
    Require(ApplyLniChangesToNative(beforeSaveEdit, edited.value->after, &fixture.schema, &fixture.standard).Succeeded()
        && beforeSaveEdit.ModificationValueType({ObjectType::Unit, "U002"}, {"uhpm"}) == NativeValueType::Int32,
        "pre-save integer edit writes standard Int32 wire type");
    auto afterEdit = projected;
    auto savedLni = edited.value->after;
    savedLni.DropSavedCloneSources(projected);
    Require(ApplyLniChangesToNative(afterEdit, savedLni, &fixture.schema, &fixture.standard).Succeeded(),
        "subsequent integer edit projects cleanly onto Unreal wire storage");
}
}
int main() {
    try { AllKindsReadCreateAndRoundtrip(); ListedNamesAreTheEditorsAndTheirOwn(); DoodadColoursPerVariation(); NewBuffsNeverShareIdsWithAbilities(); NewIdsAvoidTheKindThatSharesThem(); BatchCreationMatchesSequentialCreation(); AtomicFieldTypesAndReferences(); FieldsWithoutAValue(); TargetsWithoutALevelCoverEveryLevel(); ValuesBeyondTheListedRange(); ButtonPositionsAreJudgedInPairs(); ObjectsWithoutAnOriginalAreFound(); SeveralLinesUseTheEditorsLineBreaks(); CompactTextRoundtrip(); DeletionRemainsFailClosed(); LifeUpgradesCarryANote(); CopyModifiedStandardObjectWithMismatchedWireTypeProjectsCleanly();
        std::cout << "ObjectCommands tests passed\n"; return 0;
    } catch (const std::exception& error) { std::cerr << "ObjectCommands test failure: " << error.what() << '\n'; return 1; }
}
