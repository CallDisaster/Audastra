#include "CollabTestSupport.h"

#include <bit>
#include <chrono>
#include <iostream>
#include <limits>

// 两个人碰到一起时的具体结果：重名、撤销找回、互相拖动、写不进去和发不出去的内容。
namespace CollabTest {
namespace {
StableId FirstArgument(const TriggerDocument& document, std::size_t trigger, std::size_t row = 0) {
    return document.argumentNodes[Root(document, trigger, row).arguments[0]].id;
}
std::string Shown(const TriggerDocument& document, StableId argument) {
    const auto* row = Editor::FindArgument(const_cast<TriggerDocument&>(document), argument);
    return row ? row->value.text : std::string("(missing)");
}
void Set(TriggerDocument& document, StableId argument, std::int32_t type, const std::string& value) {
    Require(Editor::SetScalarArgument(document, argument, type, value).Succeeded(), "set " + value);
}
void AddVariable(TriggerDocument& document, const std::string& name, const std::string& type) {
    Require(Editor::AddVariable(document, name, type).Succeeded(), "add " + name);
}
void Rename(const Library& library, TriggerDocument& document, StableId variable, const std::string& name) {
    const auto renamed = Editor::RenameVariableAtomic(document, library.catalog, variable, name);
    Require(renamed.Succeeded(), "rename to " + name + ": " + Reason(renamed.diagnostics));
}
StableId AddTrigger(TriggerDocument& document, const std::string& name) {
    const auto id = Editor::AddTrigger(document, document.categories.front().categoryId, name);
    Require(id.Succeeded(), "add trigger " + name);
    return *id.value;
}
const VariableRecord* Variable(const TriggerDocument& document, std::string_view name) {
    const auto found = std::ranges::find_if(document.variables, [&](const auto& row) { return row.name.text == name; });
    return found == document.variables.end() ? nullptr : &*found;
}
ItemValue Doc(const Peer& peer, const ItemKey& key) { return peer.workspace.State().Items().at(key).doc; }
} // namespace

void TestNames(const Library& library) {
    for (const bool authorAnswers : {true, false}) { // 两人几乎同时建同名变量，互相看到之前房间就都收下了
        Pair pair(library);
        const auto id = FirstArgument(pair.base, 1);
        AddVariable(pair.a->document, "Same", "integer");
        AddVariable(pair.b->document, "Same", "integer");
        Set(pair.b->document, id, 1, "Same");
        pair.a->workspace.RecordLocal();
        pair.b->workspace.RecordLocal();
        auto late = pair.b->workspace.TakeOutgoing("edit", 0);
        Require(late && pair.Send(*pair.a) && pair.Post(*pair.b, std::move(*late)), "both are accepted");
        if (authorAnswers) pair.Take(*pair.b);
        else { pair.Take(*pair.a); Require(pair.Send(*pair.a), "the host renames it when nobody else does"); }
        (void)pair.Meet();
        const auto& document = pair.a->document;
        Require(document.variables.size() == 4 && Variable(document, "Same") && Variable(document, "Same_2"), "both variables are kept");
        Require(Variable(document, "Same_2")->id > Variable(document, "Same")->id && Shown(document, id) == "Same_2", "the later one is renamed with its uses");
    }
    { // 换名称时一起换
        Pair pair(library, false);
        const auto id = FirstArgument(pair.base, 1);
        const auto count = pair.base.variables[0].id, heroes = pair.base.variables[1].id;
        Rename(library, pair.a->document, count, "Between");
        Rename(library, pair.a->document, heroes, "Count");
        Rename(library, pair.a->document, count, "Heroes");
        Set(pair.b->document, id, 1, "Count");
        (void)pair.Meet();
        Require(Shown(pair.a->document, id) == "Heroes" && Variable(pair.b->document, "Count")->id == heroes, "a new use follows its variable through a swap");
    }
    { // 改名和改别的内容互不影响；代码里的写法也跟着换
        Pair pair(library, false);
        const auto count = pair.base.variables[0].id;
        Rename(library, pair.a->document, count, "Total");
        auto& row = pair.b->document.variables[0];
        row.value = {"25", row.value.encoding, {}};
        row.hasDefault = 1;
        Require(Editor::SetGlobalCustomCode(pair.b->document, "function Step takes nothing returns nothing\n    set udg_Count = udg_Count + udg_Counter\nendfunction\n").Succeeded(), "code");
        Require(pair.Meet().empty(), "a rename does not clash with a new default");
        const auto* total = Variable(pair.a->document, "Total");
        Require(total && total->id == count && total->value.text == "25" && total->hasDefault == 1, "both edits are kept");
        Require(pair.a->document.wct.customCode.text.find("set udg_Total = udg_Total + udg_Counter") != std::string::npos, "code follows the rename: " + pair.a->document.wct.customCode.text);
    }
    { // 撤销删除时名称已经被别人占了：找回来的换名称，连同一起找回来的引用
        Pair pair(library, false);
        const auto id = FirstArgument(pair.base, 1), other = FirstArgument(pair.base, 2);
        Set(pair.a->document, id, 1, "Count");
        (void)pair.Meet();
        const ItemKey variable = MakeItemKey(ItemKind::Variable, pair.base.variables[0].id), trigger = MakeItemKey(ItemKind::Trigger, pair.base.triggers[1].id);
        const auto variableBefore = Doc(*pair.a, variable), triggerBefore = Doc(*pair.a, trigger);
        Require(Editor::RemoveVariable(pair.a->document, "Count").Succeeded() && Editor::RemoveTrigger(pair.a->document, pair.base.triggers[1].id).Succeeded(), "remove both");
        (void)pair.Meet();
        AddVariable(pair.b->document, "Count", "unit");
        Set(pair.b->document, other, 1, "Count");
        (void)pair.Meet();
        const std::vector<SharedWorkspace::Revision> undo{{variable, nullptr, variableBefore}, {trigger, nullptr, triggerBefore}};
        const auto result = pair.a->workspace.Revise(undo);
        Require(result.changed && result.blocked.empty() && result.renamed.size() == 1 && result.renamed[0].from == "Count" && result.renamed[0].to == "Count_2", "the restored variable gives way");
        (void)pair.Meet();
        Require(Shown(pair.b->document, id) == "Count_2" && Shown(pair.b->document, other) == "Count", "restored uses follow, later uses stay");
    }
    { // 撤销找回的动作写着旧名称，变量后来改了名
        Pair pair(library, false);
        const auto id = FirstArgument(pair.base, 1);
        const auto key = MakeItemKey(ItemKind::Trigger, pair.base.triggers[1].id);
        Set(pair.a->document, id, 1, "Count");
        (void)pair.Meet();
        const auto before = Doc(*pair.a, key);
        Require(Editor::RemoveEcaSubtree(pair.a->document, Root(pair.a->document, 1, 0).id).Succeeded(), "remove the action");
        (void)pair.Meet();
        const auto after = Doc(*pair.a, key);
        Rename(library, pair.b->document, pair.base.variables[0].id, "Total");
        (void)pair.Meet();
        const SharedWorkspace::Revision undo{key, after, before};
        Require(pair.a->workspace.Revise({&undo, 1}).changed, "undo the removal");
        (void)pair.Meet();
        Require(Shown(pair.b->document, id) == "Total", "the restored action uses the present name");
    }
    enum class Way { Together, Apart, Redone };
    for (const auto way : {Way::Together, Way::Apart, Way::Redone}) { // 改过名以后，旧名称又给了新建的：写着它的引用指的是新建的那一个
        Pair pair(library, false);
        const auto use = FirstArgument(pair.base, 1), runs = pair.base.argumentNodes[Root(pair.base, 1, 3).arguments[0]].id;
        const auto count = pair.base.variables[0].id, start = pair.base.triggers[3].id;
        const auto startName = pair.base.triggers[3].name.text;
        const auto symbol = TriggerDirectoryEditor::TriggerSymbol(pair.base.triggers[3].name);
        Rename(library, pair.a->document, count, "Total");
        Require(Editor::RenameTriggerAtomic(pair.a->document, library.catalog, start, "Later").Succeeded(), "rename the trigger");
        (void)pair.Meet();
        const auto user = MakeItemKey(ItemKind::Trigger, pair.base.triggers[1].id);
        const auto userBefore = Doc(*pair.b, user);
        AddVariable(pair.b->document, "Count", "integer");
        const auto added = AddTrigger(pair.b->document, startName);
        Editor::FindTrigger(pair.b->document, added)->customText.text = "call Step(udg_Count, " + symbol + ")\n";
        if (way == Way::Apart) { // 新建的先到，引用随后；对方一次收下两份
            pair.b->workspace.RecordLocal();
            Require(pair.Send(*pair.b), "the new rows go first");
        }
        Set(pair.b->document, use, 1, "Count");
        Set(pair.b->document, runs, 1, symbol);
        (void)pair.Meet();
        const auto variable = MakeItemKey(ItemKind::Variable, Variable(pair.b->document, "Count")->id), trigger = MakeItemKey(ItemKind::Trigger, added);
        if (way == Way::Redone) {
            const auto variableNow = Doc(*pair.b, variable), triggerNow = Doc(*pair.b, trigger), userNow = Doc(*pair.b, user);
            const std::vector<SharedWorkspace::Revision> undo{{variable, variableNow, nullptr}, {trigger, triggerNow, nullptr}, {user, userNow, userBefore}},
                redo{{variable, nullptr, variableNow}, {trigger, nullptr, triggerNow}, {user, userBefore, userNow}};
            for (const auto* step : {&undo, &redo}) {
                Require(pair.b->workspace.Revise(*step).changed, "undo and redo");
                (void)pair.Meet();
            }
        }
        for (const auto* peer : {pair.a.get(), pair.b.get()}) {
            const auto* fresh = Variable(peer->document, "Count");
            const auto* old = Variable(peer->document, "Total");
            Require(fresh && old && old->id == count && fresh->id == ItemStableId(variable), "both variables are there");
            Require(Shown(peer->document, use) == "Count" && Shown(peer->document, runs) == symbol, "the new uses stay with the new rows: " + Shown(peer->document, use) + ", " + Shown(peer->document, runs));
            Require(Editor::FindTrigger(const_cast<TriggerDocument&>(peer->document), added)->customText.text == "call Step(udg_Count, " + symbol + ")\n", "so does the code");
        }
        Require(Editor::RemoveVariable(pair.a->document, "Count").Succeeded(), "drop the new variable");
        (void)pair.Meet();
        Set(pair.b->document, FirstArgument(pair.base, 2), 1, "Count");
        (void)pair.Meet();
        Require(Shown(pair.a->document, FirstArgument(pair.base, 2)) == "Count", "a name whose last owner is gone is not handed back to an earlier one");
    }
    for (const bool swapped : {false, true}) { // 让出来的名称在同一份修改里就给了另一行，谁先处理都一样；那一行删掉以后，也不再算回原来那一行
        Pair pair(library, false);
        const auto &giver = pair.base.variables[swapped ? 1 : 0], &taker = pair.base.variables[swapped ? 0 : 1];
        const auto name = giver.name.text;
        const auto use = FirstArgument(pair.base, 2);
        Rename(library, pair.b->document, giver.id, "Given");
        Rename(library, pair.b->document, taker.id, name);
        (void)pair.Meet();
        Require(Editor::RemoveVariable(pair.b->document, name).Succeeded(), "drop the new owner");
        (void)pair.Meet();
        Set(pair.b->document, use, 1, name);
        (void)pair.Meet();
        Require(Shown(pair.a->document, use) == name && Shown(pair.b->document, use) == name, "a use of " + name + " is left alone: " + Shown(pair.a->document, use));
    }
    { // 触发器在脚本里的名称相同也算重名，中文名称按原字节换算
        Pair pair(library);
        const auto runs = pair.base.argumentNodes[Root(pair.base, 1, 3).arguments[0]].id;
        for (const auto& [mine, theirs] : {std::pair{"Wave Start", "Wave_Start"}, std::pair{"开场", "开场"}}) {
            (void)AddTrigger(pair.a->document, mine);
            const auto added = AddTrigger(pair.b->document, theirs);
            Set(pair.b->document, runs, 1, TriggerDirectoryEditor::TriggerSymbol(Editor::FindTrigger(pair.b->document, added)->name));
            (void)pair.Meet();
            const auto* row = Editor::FindTrigger(pair.a->document, added);
            Require(row && row->name.text == std::string(theirs) + "_2", "the later trigger is renamed: " + (row ? row->name.text : std::string("missing")));
            Require(Shown(pair.a->document, runs) == TriggerDirectoryEditor::TriggerSymbol(row->name), "its uses follow");
        }
    }
}

void TestHardCases(const Library& library) {
    { // 写不进去的一条不挡住别的
        Pair pair(library);
        const ItemKey newer{static_cast<ItemKind>(40), "from a newer version"};
        pair.Outside(newer, MakeItemValue("something else"));
        for (auto* peer : {pair.a.get(), pair.b.get()}) {
            const auto outcome = peer->workspace.Integrate();
            Require(outcome.rejected == std::vector{newer} && !outcome.changed, "it is reported once");
            Require(peer->workspace.Held(newer) && peer->workspace.HeldItems() == std::vector{newer} && !peer->workspace.HasIncoming(), "it is held");
            Require(peer->workspace.Integrate().rejected.empty(), "and not again");
        }
        const auto id = FirstArgument(pair.base, 0);
        Set(pair.b->document, id, 3, "41");
        (void)pair.Meet();
        Require(Shown(pair.a->document, id) == "41", "other edits still travel");
        pair.Outside(newer, MakeItemValue("changed once more"));
        Require(pair.a->workspace.Integrate().rejected.size() == 1, "a new version is tried again");
        (void)pair.b->workspace.Integrate();
        (void)pair.Meet();
    }
    { // 本机发不出去的内容留在本机，改好以后照常发出
        Pair pair(library);
        const auto key = MakeItemKey(ItemKind::Trigger, pair.base.triggers[0].id);
        const auto old = pair.a->document.triggers[0].customText;
        pair.a->document.triggers[0].customText = {std::string(kMaximumItemBytes + 10, 'x'), old.encoding, {}};
        const auto id = FirstArgument(pair.base, 2);
        Set(pair.a->document, id, 3, "17");
        pair.a->workspace.RecordLocal();
        Require(pair.a->workspace.HeldItems() == std::vector{key}, "a trigger that is far too large stays here");
        Require(pair.Send(*pair.a) && !pair.a->workspace.HasUnsent(), "the rest is sent");
        pair.Take(*pair.b);
        Require(Shown(pair.b->document, id) == "17", "and arrives");
        Set(pair.b->document, FirstArgument(pair.base, 0), 3, "18"); // 别人同时改了留在本机的那一个
        pair.b->workspace.RecordLocal();
        Require(pair.Send(*pair.b), "b edits the held trigger");
        pair.Take(*pair.a);
        pair.a->document.triggers[0].customText = {"call DoNothing()\n", old.encoding, {}};
        pair.a->workspace.RecordLocal();
        Require(pair.a->workspace.HeldItems().empty(), "nothing is held any more");
        (void)pair.Meet();
        Require(pair.b->document.triggers[0].customText.text == "call DoNothing()\n" && Shown(pair.a->document, FirstArgument(pair.base, 0)) == "18", "both sides catch up");
        pair.a->document.triggers[0].customText = {std::string(kMaximumItemBytes + 10, 'x'), old.encoding, {}};
        const auto refused = pair.a->workspace.Capture();
        Require(!refused.Succeeded() && refused.diagnostics.front().message.find(pair.base.triggers[0].name.text) != std::string::npos, "a room cannot open with it, and says why");
    }
    { // 几十 MB 的修改分几份发
        Pair pair(library);
        for (std::size_t i = 0; i < 5; ++i) pair.a->document.triggers[i].customText = {std::string(5'000'000 + i, 'y'), pair.base.triggers[i].customText.encoding, {}};
        pair.a->workspace.RecordLocal();
        std::size_t parts = 0;
        while (auto change = pair.a->workspace.TakeOutgoing("edit", 0)) {
            std::size_t bytes = 0;
            for (const auto& write : change->writes) bytes += write.value ? write.value->size() : 0;
            Require(bytes <= kMaximumChangeBytes && ++parts < 10, "each part has a limit");
            Require(pair.Post(*pair.a, std::move(*change)), "part accepted");
        }
        Require(parts == 2, "sent in two parts: " + std::to_string(parts));
        (void)pair.Meet();
        Require(pair.b->document.triggers[4].customText.text.size() == 5'000'004, "everything arrives");
    }
    { // 把两个块互相拖进对方，三个块围成一圈
        Pair pair(library);
        std::vector<StableId> blocks;
        const auto trigger = pair.base.triggers[0].id;
        for (int i = 0; i < 3; ++i) {
            const auto added = Editor::AppendRootEca(pair.a->document, library.catalog, trigger, UiDefinitionKind::Action, "IfThenElseMultiple");
            Require(added.Succeeded(), "block");
            blocks.push_back(Root(pair.a->document, 0, pair.a->document.triggers[0].ecas.size() - 1).id);
        }
        (void)pair.Meet();
        const auto count = pair.a->document.ecaNodes.size();
        const auto move = [&](Peer& peer, StableId node, StableId into) { Require(Editor::MoveEca(peer.document, node, 0, into, 1).Succeeded(), "move"); };
        const auto leaf = Root(pair.base, 0, 1).id, leaf2 = Root(pair.base, 0, 2).id;
        const auto parent = [&](StableId node) { return Editor::LocateEcaPlacement(pair.a->document, node).parentEcaId; };
        move(*pair.a, blocks[0], blocks[1]);
        move(*pair.a, leaf, blocks[0]);
        move(*pair.b, blocks[1], blocks[0]);
        move(*pair.b, leaf2, blocks[1]);
        auto notices = pair.Meet();
        Require(notices.size() == 1 && notices[0].conflicts.size() == 1 && notices[0].conflicts[0].node == blocks[1] && notices[0].conflicts[0].field == "position", "only the crossed move is reported");
        Require(parent(blocks[0]) == blocks[1] && !parent(blocks[1]) && parent(leaf) == blocks[0] && parent(leaf2) == blocks[1] && pair.a->document.ecaNodes.size() == count, "the other moves are kept");
        Require(Editor::MoveEca(pair.a->document, blocks[0], trigger, 0, std::nullopt).Succeeded(), "back to the outside");
        (void)pair.Meet();
        move(*pair.a, blocks[0], blocks[1]);
        move(*pair.b, blocks[1], blocks[2]);
        move(*pair.b, blocks[2], blocks[0]);
        notices = pair.Meet();
        Require(!notices.empty() && parent(blocks[0]) == blocks[1] && pair.a->document.ecaNodes.size() == count && Editor::LocateEcaPlacement(pair.a->document, blocks[2]).found, "three blocks in a circle come apart");
    }
    { // 两边的新类别撞号，号码已经用到最大
        Pair pair(library);
        for (auto* peer : {pair.a.get(), pair.b.get()}) {
            const auto number = TriggerDirectoryEditor::AddCategory(peer->document, "Late");
            Require(number.Succeeded(), "category");
            auto& row = peer->document.categories.back();
            row.categoryId = (std::numeric_limits<std::int32_t>::max)();
            Require(Editor::AddTrigger(peer->document, row.categoryId, peer == pair.a.get() ? "InsideA" : "InsideB").Succeeded(), "inside");
        }
        (void)pair.Meet();
        std::set<std::int32_t> numbers;
        std::string list;
        for (const auto& row : pair.a->document.categories) list += std::to_string(row.categoryId) + " ";
        for (const auto& row : pair.a->document.categories) Require(row.categoryId >= 0 && numbers.insert(row.categoryId).second, "numbers stay in range and distinct: " + list);
        Require(numbers.size() == 5, "both folders are kept");
        for (const auto& row : pair.a->document.triggers) Require(numbers.contains(row.categoryId), "every trigger keeps its folder");
    }
    { // 先后键不能以零结尾，否则前面插不进东西
        CategoryItem item{"a", 7, 0, {}};
        const auto key = MakeItemKey(ItemKind::Category, 77);
        const auto readable = [&](std::string order) { item.order = std::move(order); return ReadableItem(key, MakeItemValue(EncodeItem(item))); };
        Require(readable("a") && !readable("") && !readable(std::string("a\0", 2)) && !readable(std::string(2000, 'b')), "order keys are checked");
    }
    { // 零的正负号、不是数字的值：按存储内容比较，不来回发
        using namespace ObjectData;
        Pair pair(library);
        const ObjectKey unit{ObjectType::Unit, "u001"};
        const ModificationKey field{"umvf", std::nullopt, std::nullopt, std::nullopt};
        const auto set = [&](Peer& peer, float value) {
            peer.objects.Touch(ObjectType::Unit);
            const auto status = peer.units->SetModification(unit, field, Value(value));
            Require(status.Succeeded(), "set real " + std::to_string(value) + ": " + Reason(status.diagnostics));
        };
        const auto now = [&](const Peer& peer) {
            for (const auto& row : peer.units->FindObject(unit)->modifications) if (row.key == field) if (const auto* value = std::get_if<float>(&row.value)) return std::bit_cast<std::uint32_t>(*value);
            return 1u;
        };
        for (const float value : {0.0f, -0.0f, 2.5f, -0.0f}) {
            set(*pair.a, value);
            (void)pair.Meet();
            Require(now(*pair.b) == std::bit_cast<std::uint32_t>(value), "the exact value arrives");
        }
        const auto key = MakeObjectItemKey(unit);
        auto item = *DecodeObjectItem(*Doc(*pair.a, key));
        for (auto& row : item.fields) if (row.key == field) row.value = Value(std::bit_cast<float>(0x7fc00001u));
        pair.Outside(key, MakeItemValue(EncodeItem(item)));
        for (auto* peer : {pair.a.get(), pair.b.get()}) Require(peer->workspace.Integrate().rejected == std::vector{key} && !peer->workspace.HasUnsent(), "a value no file can hold stays out");
    }
    { // 存不进地图文件的物体内容不进房间
        using namespace ObjectData;
        Pair pair(library);
        const auto key = MakeObjectItemKey({ObjectType::Unit, "u002"});
        const auto good = *DecodeObjectItem(*Doc(*pair.a, key));
        const auto readable = [&](const ItemKey& where, const ObjectItem& item) { return ReadableItem(where, MakeItemValue(EncodeItem(item))); };
        Require(readable(key, good) && good.fields.size() == 3, "the original is fine");
        const auto damaged = [&](const char* what, auto&& change) { auto item = good; change(item); Require(!readable(key, item), what); };
        damaged("not a number", [](ObjectItem& item) { item.fields[0].value = Value(std::numeric_limits<float>::quiet_NaN()); });
        damaged("a field id no map file can hold", [](ObjectItem& item) { item.fields[2].key.fieldId = "zzzzz"; });
        damaged("the same field twice", [](ObjectItem& item) { item.fields[1] = item.fields[0]; });
        damaged("fields out of order", [](ObjectItem& item) { std::swap(item.fields[0], item.fields[2]); });
        damaged("a level that does not fit", [](ObjectItem& item) { item.fields[2].key.level = 0xffffffffu; });
        damaged("a base that is no object code", [](ObjectItem& item) { item.parent = "toolong"; });
        Require(!readable(MakeObjectItemKey({ObjectType::Unit, "u]2\n"}), good), "a code that would break the document");
    }
    { // 撤销写不回去：一处也不动，并说出是哪一条
        Pair pair(library);
        const auto key = MakeObjectItemKey({ObjectData::ObjectType::Unit, "u001"});
        const auto now = Doc(*pair.a, key);
        auto item = *DecodeObjectItem(*now);
        item.fields.front().opaque = true;
        const SharedWorkspace::Revision undo{key, now, MakeItemValue(EncodeItem(item))};
        const auto result = pair.a->workspace.Revise({&undo, 1});
        Require(result.refused == std::vector{key} && !result.changed && result.blocked.empty(), "the refused place is named");
        Require(SameValue(Doc(*pair.a, key), now) && !pair.a->workspace.HasUnsent(), "nothing was written or sent");
        (void)pair.Meet();
    }
    { // 房间重开以后版本号从头算：上次写不进来的那一条，号码碰巧相同也要再试
        Pair pair(library);
        const auto key = MakeObjectItemKey({ObjectData::ObjectType::Unit, "u001"});
        auto item = *DecodeObjectItem(*Doc(*pair.a, key));
        const auto good = [&] { auto better = item; better.fields.front().value = ObjectData::Value(std::int32_t{777}); return MakeItemValue(EncodeItem(better)); }();
        item.fields.front().opaque = true;
        pair.Outside(key, MakeItemValue(EncodeItem(item)));
        auto& workspace = pair.a->workspace;
        Require(workspace.Integrate().rejected == std::vector{key}, "it does not fit at first");
        workspace.State().CatchUp(key, good, workspace.State().Items().at(key).version, workspace.State().Sequence());
        Require(!workspace.HasIncoming(), "the same number looks like the same content");
        workspace.RetryRefused();
        Require(workspace.HasIncoming() && workspace.Integrate().changed && SameValue(Doc(*pair.a, key), good) && workspace.HeldItems().empty(), "after a reopening it is tried again");
    }
    { // 开房时就读不懂的物体：不挡着开房，也不报成“只留在本机”；在房间里改过它才算
        using namespace ObjectData;
        const ObjectKey odd{ObjectType::Unit, "u002"};
        const auto key = MakeObjectItemKey(odd);
        auto units = ParseUnits("[u001]\n_parent = \"hpea\"\nunam = \"Worker One\"\n\n[u002]\n_parent = \"hfoo\"\nlongname = \"x\"\nunam = \"Guard Two\"\n");
        ObjectSource source([&](ObjectType type) { return type == ObjectType::Unit ? units.get() : nullptr; });
        const auto items = source.Reset();
        Require(items.Succeeded() && items.value->size() == 1 && !items.value->contains(key) && source.Skipped().empty(), "the room opens without it");
        Require(units->SetModification(odd, {"unam", std::nullopt, std::nullopt, std::nullopt}, Value(std::string("Guard Three"))).Succeeded(), "edit it");
        source.Touch(ObjectType::Unit);
        Require(source.Collect().empty() && source.Skipped() == std::vector{key}, "a change to it stays here, and that is said");
        Require(units->RemoveModification(odd, {"longname", std::nullopt, std::nullopt, std::nullopt}).Succeeded(), "drop the odd field");
        source.Touch(ObjectType::Unit);
        const auto edits = source.Collect();
        Require(edits.size() == 1 && edits.front().key == key && edits.front().after && source.Skipped().empty(), "once it can be read it is shared");
    }
    { // 一个物体写不进去：保持原样，同一批的别的物体照常
        using namespace ObjectData;
        Pair pair(library);
        const auto key = MakeObjectItemKey({ObjectType::Unit, "u001"}), other = MakeObjectItemKey({ObjectType::Unit, "u002"});
        auto item = *DecodeObjectItem(*pair.ledger.Items().at(key).value), second = *DecodeObjectItem(*pair.ledger.Items().at(other).value);
        item.fields.front().opaque = true; // 本机这里不是读不懂的内容，对不上
        second.fields.front().value = Value("Guard Three");
        const auto before = Doc(*pair.b, key);
        pair.Outside(key, MakeItemValue(EncodeItem(item)));
        pair.Outside(other, MakeItemValue(EncodeItem(second)));
        for (auto* peer : {pair.a.get(), pair.b.get()}) {
            const auto outcome = peer->workspace.Integrate();
            Require(outcome.rejected == std::vector{key} && outcome.changed && SameValue(Doc(*peer, key), before), "only that object is refused");
        }
        (void)pair.Meet();
    }
    { // 回执对不上就重新对照，不当作成功
        Pair pair(library);
        Set(pair.a->document, FirstArgument(pair.base, 0), 3, "5");
        pair.a->workspace.RecordLocal();
        const auto change = pair.a->workspace.TakeOutgoing("edit", 0);
        auto& state = pair.a->workspace.State();
        Require(change && !state.OnAccepted(change->clientNumber + 1, state.Sequence() + 1) && !state.OnAccepted(change->clientNumber, state.Sequence() + 2), "a gap is noticed");
        Require(state.OnAccepted(change->clientNumber, state.Sequence() + 1) && !state.OnAccepted(change->clientNumber, state.Sequence() + 1), "one receipt per change");
    }
    { // 编号已经被别处用着、标志或文字不合规的触发器：写进去整张地图都存不了，所以不收
        const auto document = StartDocument(library.catalog);
        TriggerBinding source;
        const auto items = source.Reset(document);
        Require(items.Succeeded(), "capture");
        const auto first = MakeItemKey(ItemKind::Trigger, document.triggers[0].id);
        const auto item = *DecodeTriggerItem(*items.value->at(first));
        const auto refused = [&](const ItemKey& key, const TriggerItem& changed) {
            auto target = document;
            TriggerBinding binding;
            Require(binding.Reset(target).Succeeded(), "reset");
            const std::pair<ItemKey, ItemValue> write{key, MakeItemValue(EncodeItem(changed))};
            const auto report = binding.Apply(target, library.catalog, {&write, 1});
            Require(WtgWctCodec{}.Validate(target, library.catalog).Succeeded(), "the document stays valid");
            return report.rejected.size() == 1;
        };
        Require(!refused(first, item), "the original is fine");
        auto changed = item;
        changed.ecas[0].id = Root(document, 1, 0).id;
        Require(ReadableItem(first, MakeItemValue(EncodeItem(changed))) && refused(first, changed), "an id of another trigger");
        changed = item;
        changed.ecas[0].arguments[0].id = document.variables[0].id;
        Require(refused(first, changed), "an id of a variable");
        Require(refused(MakeItemKey(ItemKind::Trigger, document.variables[0].id), item), "a trigger with the id of a variable");
        changed = item;
        changed.ecas[1].id = changed.ecas[0].id;
        Require(!ReadableItem(first, MakeItemValue(EncodeItem(changed))), "an id used twice");
        changed = item;
        changed.enabled = 2;
        Require(!ReadableItem(first, MakeItemValue(EncodeItem(changed))), "a flag out of range");
        changed = item;
        changed.ecas[0].arguments[0].type = 9;
        Require(!ReadableItem(first, MakeItemValue(EncodeItem(changed))), "an unknown argument type");
        changed = item;
        changed.category = 0;
        Require(!ReadableItem(first, MakeItemValue(EncodeItem(changed))), "a trigger outside every folder");
        changed = item;
        changed.name.bytes = "\xff\xff\xff";
        Require(!ReadableItem(first, MakeItemValue(EncodeItem(changed))), "text that is no text");
        // 编号表里同一个编号给了两处，或者根本不像编号
        const auto table = source.IdentityTable(document);
        const auto accepted = [&](auto&& change) { auto damaged = table; change(damaged); return TriggerIdentityTable::Decode(damaged.Encode()).has_value(); };
        Require(accepted([](auto&) {}), "the original table is fine");
        Require(!accepted([](auto& rows) { rows.ecas[1] = rows.ecas[0]; }) && !accepted([](auto& rows) { rows.arguments[0] = rows.triggers[0].id; })
            && !accepted([](auto& rows) { rows.variables[0].id = rows.categories[0].id; }) && !accepted([](auto& rows) { rows.ecas[0] = 0; }), "every id belongs to one row");
    }
    { // 特别大的行号会让之后谁都新建不了
        Pair pair(library);
        for (const auto& [key, entry] : pair.ledger.Items()) {
            auto row = ItemMapRow(key);
            if (!row || !entry.value || key.kind != ItemKind::Unit) continue;
            row->number = 0x7fffffff;
            Require(ReadableItem(key, entry.value) && !ReadableItem(MakeMapItemKey(ItemKind::Unit, *row), entry.value), "row numbers have a limit");
            row->number = -1;
            Require(!ReadableItem(MakeMapItemKey(ItemKind::Unit, *row), entry.value), "and are not negative");
        }
    }
}

// 几千个物体的地图：别人一次新建几百个、改几百处时，本机界面线程要停多久。
void TestManyObjects(const Library&) {
    using namespace ObjectData;
    constexpr int kObjects = 3000, kFields = 30;
    const auto code = [](char first, int number) {
        std::string text{first, '0', '0', '0'};
        for (int i = 3; i > 0; --i, number /= 36) text[static_cast<std::size_t>(i)] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"[number % 36];
        return text;
    };
    std::string text;
    for (int i = 0; i < kObjects; ++i) {
        text += "[" + code('u', i) + "]\n_parent = \"hfoo\"\n";
        for (int k = 0; k < kFields; ++k) text += code('f', k) + " = " + std::to_string(i + k) + "\n";
        text += "\n";
    }
    auto document = ParseUnits(text);
    ObjectSource source([&](ObjectType type) { return type == ObjectType::Unit ? document.get() : nullptr; });
    const auto begin = std::chrono::steady_clock::now();
    auto last = begin;
    const auto lap = [&](const char* what) {
        const auto now = std::chrono::steady_clock::now();
        std::cout << "  " << what << " " << std::chrono::duration_cast<std::chrono::microseconds>(now - std::exchange(last, now)).count() / 1000.0 << " ms\n";
    };
    Require(source.Reset().Succeeded(), "capture");
    lap("read 3000 objects");
    const auto apply = [&](char first, int from, int count, bool fresh, const char* what) {
        std::vector<std::pair<ItemKey, ItemValue>> items;
        for (int i = from; i < from + count; ++i) {
            ObjectItem item;
            item.parent = "hfoo";
            for (int k = 0; k < kFields; ++k) item.fields.push_back({{code('f', k), std::nullopt, std::nullopt, std::nullopt}, Value(std::int32_t{i + k}), false});
            if (!fresh) { item.fields[3].value = Value(std::int32_t{-1}); item.fields.push_back({{"g001", std::nullopt, std::nullopt, std::nullopt}, Value(std::string("added")), false}); }
            std::ranges::sort(item.fields, {}, [](const auto& row) { return row.key.fieldId; });
            items.emplace_back(MakeObjectItemKey({ObjectType::Unit, code(first, i)}), MakeItemValue(EncodeItem(item)));
        }
        last = std::chrono::steady_clock::now();
        Require(source.Apply(items).empty(), what);
        lap(what);
        Require(source.Collect().empty(), "what was just written is not a local edit");
        lap("  check for local edits");
    };
    apply('u', 1000, 1, false, "change one object");
    apply('u', 1200, 300, false, "change 300 objects, one new field each");
    apply('n', 0, 300, true, "add 300 objects with 30 fields");
}

} // namespace CollabTest
