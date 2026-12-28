#pragma once

#include "SharedMapSupport.h"
#include "War3MapCore/Collab/ObjectItems.h"
#include "War3MapCore/Collab/SharedWorkspace.h"
#include "War3MapCore/Collab/TerrainItems.h"
#include "War3MapCore/Trigger/TriggerCodec.h"
#include "War3MapCore/Trigger/TriggerDirectory.h"
#include "War3MapCore/Trigger/TriggerEditing.h"

#include <Windows.h>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <source_location>
#include <stdexcept>

// 联机测试共用：一小套原创函数库、一份起始触发器文档，以及会随机修改自己那份文档的成员。
namespace CollabTest {
using namespace War3Map;
using namespace War3Map::Collab;
using namespace War3Map::Trigger;
using Editor = TriggerDocumentEditor;

inline void Require(bool value, const std::string& message) { if (!value) throw std::runtime_error(message); }
inline std::string Reason(const std::vector<War3Map::Diagnostic>& diagnostics) {
    return diagnostics.empty() ? "?" : diagnostics.front().code + " " + diagnostics.front().message;
}
inline void Write(const std::filesystem::path& file, std::string_view text) {
    std::filesystem::create_directories(file.parent_path());
    std::ofstream stream(file, std::ios::binary);
    stream << text;
    Require(stream.good(), "write synthetic catalog");
}

inline std::string Visible(std::string_view bytes) {
    std::string shown;
    for (const unsigned char code : bytes) shown += code >= 32 && code < 127 ? std::string(1, static_cast<char>(code)) : "<" + std::to_string(code) + ">";
    return shown;
}

struct Library {
    std::filesystem::path root = std::filesystem::temp_directory_path() / ("Audastra-Collab-"
        + std::to_string(GetCurrentProcessId()) + '-' + std::to_string(GetTickCount64()));
    UiCatalog catalog;
    Library() {
        Write(root / "ui/config", "base\n");
        Write(root / "ui/base/define.txt", "[TriggerTypes]\ninteger=0,1,1,Integer,integer\nreal=0,1,1,Real,real\nstring=0,1,1,String,string\n"
            "trigger=0,1,0,Trigger,trigger\nunit=0,1,1,Unit,unit\n");
        Write(root / "ui/base/action.txt", "[Block]\n[StoreInteger]\n[[.args]]\ntype=integer\n[StoreString]\n[[.args]]\ntype=string\n"
            "[RunTrigger]\n[[.args]]\ntype=trigger\n[MoveUnit]\n[[.args]]\ntype=unit\n[[.args]]\ntype=real\n[[.args]]\ntype=real\n"
            "[IfThenElseMultiple]\n");
        Write(root / "ui/base/event.txt", "[TriggerRegisterUnitEvent]\n[[.args]]\ntype=unit\n");
        Write(root / "ui/base/call.txt", "[ReadInteger]\nreturns=integer\n[AddInteger]\nreturns=integer\n[[.args]]\ntype=integer\n[[.args]]\ntype=integer\n"
            "[GetTriggerUnit]\nreturns=unit\n[GetUnitLevel]\nreturns=integer\n[[.args]]\ntype=unit\n");
        Write(root / "ui/base/condition.txt", "[IsReady]\nreturns=boolean\n[[.args]]\ntype=integer\n");
        auto loaded = UiCatalog::Load(root / "ui");
        Require(loaded.Succeeded(), "load catalog");
        catalog = std::move(*loaded.value);
    }
    ~Library() { std::error_code error; std::filesystem::remove_all(root, error); }
};

inline StableId CategoryId(const TriggerDocument& document, std::int32_t number) {
    for (const auto& row : document.categories) if (row.categoryId == number) return row.id;
    return 0;
}
inline TriggerDocument StartDocument(const UiCatalog& catalog, bool withCode = true) {
    auto empty = WtgWctCodec{}.CreateEmpty(catalog);
    Require(empty.Succeeded(), "empty document");
    auto document = std::move(*empty.value);
    for (int folder = 0; folder < 3; ++folder) {
        const auto number = TriggerDirectoryEditor::AddCategory(document, "Folder" + std::to_string(folder));
        Require(number.Succeeded(), "category");
        for (int index = 0; index < 4; ++index) {
            const auto trigger = Editor::AddTrigger(document, *number.value, "Start" + std::to_string(folder * 4 + index));
            Require(trigger.Succeeded(), "trigger");
            for (const auto* action : {"StoreInteger", "Block", "MoveUnit", "RunTrigger"})
                Require(Editor::AppendRootEca(document, catalog, *trigger.value, UiDefinitionKind::Action, action).Succeeded(), "action");
        }
    }
    Require(Editor::AddVariable(document, "Count", "integer").Succeeded() && Editor::AddVariable(document, "Heroes", "unit", true).Succeeded(), "variables");
    if (withCode) document.wct.customCode.text = "globals\nendglobals\nfunction A takes nothing returns nothing\nendfunction\n";
    const auto encoded = WtgWctCodec{}.Serialize(document, catalog);
    Require(encoded.Succeeded(), "encode: " + Reason(encoded.diagnostics));
    auto parsed = WtgWctCodec{}.Parse(encoded.value->wtg, encoded.value->wct, catalog);
    Require(parsed.Succeeded(), "parse");
    return std::move(*parsed.value);
}

// 只比较两份文档对使用者可见的全部内容与编号，不比较来源位置。
inline std::string Fingerprint(const TriggerDocument& document, const std::map<ItemKey, SharedState::Entry>& items) {
    const auto bytes = WtgWctCodec{}.EncodeForIdentity(document);
    Require(bytes.Succeeded(), "encode for compare");
    std::string text(reinterpret_cast<const char*>(bytes.value->wtg.data()), bytes.value->wtg.size());
    text.append(reinterpret_cast<const char*>(bytes.value->wct.data()), bytes.value->wct.size());
    for (const auto& [key, entry] : items) if (entry.doc) { text += key.id; text += *entry.doc; }
    return text;
}

inline std::unique_ptr<ObjectData::LniObjectDocument> ParseUnits(std::string_view text) {
    auto parsed = ObjectData::LniObjectCodec(ObjectData::ObjectType::Unit).Parse(std::as_bytes(std::span(text)));
    Require(parsed.Succeeded(), "parse units");
    auto* document = dynamic_cast<ObjectData::LniObjectDocument*>(parsed.document.release());
    Require(document != nullptr, "unit document");
    return std::unique_ptr<ObjectData::LniObjectDocument>(document);
}
inline const std::string kStartUnits =
    "[u001]\n_parent = \"hpea\"\nunam = \"Worker One\"\nuhpm = 250\n\n[u002]\n_parent = \"hfoo\"\nunam = \"Guard Two\"\nuhpm = 420\nuabi = \"A000,A001\"\n\n"
    "[hfoo]\nunam = \"Changed Original\"\n";

// 两份应当相同的内容差在哪里，写进失败信息。
inline std::string Difference(const TriggerDocument& left, const std::map<ItemKey, SharedState::Entry>& leftItems,
    const TriggerDocument& right, const std::map<ItemKey, SharedState::Entry>& rightItems) {
    std::string text;
    for (const auto& [key, entry] : leftItems) {
        const auto found = rightItems.find(key);
        const auto other = found == rightItems.end() ? nullptr : found->second.doc;
        if (!SameValue(entry.doc, other)) text += " item " + std::to_string(static_cast<int>(key.kind)) + "/" + std::to_string(ItemStableId(key))
            + (entry.doc ? "" : " missing left") + (other ? "" : " missing right");
    }
    for (const auto& [key, entry] : rightItems) if (entry.doc && !leftItems.contains(key)) text += " only right " + std::to_string(static_cast<int>(key.kind));
    const auto list = [](const auto& rows) { std::string names; for (const auto& row : rows) names += row.name.text + ","; return names; };
    if (list(left.categories) != list(right.categories)) text += " categories " + list(left.categories) + " / " + list(right.categories);
    if (list(left.triggers) != list(right.triggers)) text += " triggers " + list(left.triggers) + " / " + list(right.triggers);
    if (list(left.variables) != list(right.variables)) text += " variables " + list(left.variables) + " / " + list(right.variables);
    const auto a = WtgWctCodec{}.EncodeForIdentity(left), b = WtgWctCodec{}.EncodeForIdentity(right);
    if (a.Succeeded() && b.Succeeded()) {
        const auto bytes = [&](const char* name, const std::vector<std::byte>& x, const std::vector<std::byte>& y) {
            if (x == y) return;
            const auto at = static_cast<std::size_t>(std::mismatch(x.begin(), x.end(), y.begin(), y.end()).first - x.begin());
            const auto around = [&](const std::vector<std::byte>& from) {
                const auto first = at < 40 ? 0 : at - 40;
                return Visible({reinterpret_cast<const char*>(from.data()) + first, (std::min)(from.size(), at + 24) - first});
            };
            text += std::string(" ") + name + " " + std::to_string(x.size()) + "/" + std::to_string(y.size()) + " at " + std::to_string(at) + "\n  " + around(x) + "\n  " + around(y);
        };
        bytes("wtg", a.value->wtg, b.value->wtg);
        bytes("wct", a.value->wct, b.value->wct);
    }
    return text;
}

// 他记着的和房间里不一样的条目；他还没收到的修改不算。
inline std::string Strays(const RoomLedger& room, const SharedState& state) {
    std::string text;
    const auto name = [](const ItemKey& key) { return "\n  item " + std::to_string(static_cast<int>(key.kind)) + "/" + std::to_string(ItemStableId(key)); };
    for (const auto& [key, entry] : room.Items()) {
        const auto found = state.Items().find(key);
        const auto known = found == state.Items().end() ? SharedState::Entry{} : found->second;
        if (entry.version > state.Sequence() || (!entry.value && !known.server)) continue;
        if (known.version != entry.version || !SameValue(known.server, entry.value))
            text += name(key) + " is at " + std::to_string(entry.version) + (entry.value ? "" : ", deleted") + ", he has " + std::to_string(known.version) + (known.server ? SameValue(known.server, entry.value) ? "" : ", other content" : ", nothing");
    }
    for (const auto& [key, entry] : state.Items()) if (entry.server && !room.Items().contains(key)) text += name(key) + " is unknown to the room, he has " + std::to_string(entry.version);
    return " at " + std::to_string(state.Sequence()) + " of " + std::to_string(room.Sequence()) + text;
}

struct Peer {
    TriggerDocument document;
    TriggerSource source;
    std::unique_ptr<ObjectData::LniObjectDocument> units = ParseUnits(kStartUnits);
    ObjectSource objects{[this](ObjectData::ObjectType type) { return type == ObjectData::ObjectType::Unit ? units.get() : nullptr; }};
    MapDataEditSession map{StartMap()};
    MapDataSource mapItems{{[this] { return &map; }, {}, [this](const auto& words) { return RenameScriptWords(document, words); }}};
    TerrainSource ground{{[this] { return &map; }, {}}};
    SharedWorkspace workspace{{&source, &objects, &mapItems, &ground}};
    std::mt19937 random;
    std::size_t edits = 0, notices = 0, renamed = 0, undone = 0;
    std::vector<std::vector<SharedState::LocalEdit>> steps; // 自己做过、还能撤销的

    Peer(TriggerDocument start, const UiCatalog& catalog, unsigned seed, const MapDocument& startMap = StartMap())
        : document(std::move(start)), source(document, catalog), map(startMap), random(seed) {
        AttachGround(map, StartGround());
        map.UseCreationNumbers({32, document.idSeat % 32});
        map.LockForRoom(true);
    }
    int Pick(int count) { return static_cast<int>(random() % static_cast<unsigned>(count)); }
    template <class Rows> auto* Any(Rows& rows) { return rows.empty() ? nullptr : &rows[random() % rows.size()]; }
    void EditUnits() {
        using namespace ObjectData;
        const auto rows = units->Objects();
        const auto* row = rows.empty() ? nullptr : &rows[random() % rows.size()];
        static const char* const fields[]{"unam", "uhpm", "uico", "uabi", "ugol"};
        const ModificationKey field{fields[Pick(5)], Pick(4) ? std::nullopt : std::optional(1u + random() % 3), std::nullopt, std::nullopt};
        objects.Touch(ObjectType::Unit);
        switch (Pick(8)) {
        case 0: { // 每个人用自己的编号段新建
            const std::string code{'n', static_cast<char>('a' + document.idSeat % 26), static_cast<char>('0' + Pick(10)), static_cast<char>('0' + Pick(4))};
            (void)units->AddObject(code, "hfoo");
            break;
        }
        case 1:
            if (row && row->parentRawcode) (void)units->CloneCustomObject(row->key, std::string{'c', static_cast<char>('a' + document.idSeat % 26), static_cast<char>('0' + Pick(10)), '0'});
            break;
        case 2:
            if (row && Pick(2)) (void)units->RemoveSharedObject(ObjectKey(row->key));
            break;
        case 3:
            if (row && !row->modifications.empty()) {
                const auto key = row->key;
                const auto gone = row->modifications[random() % row->modifications.size()].key;
                (void)units->RemoveModification(key, gone);
            }
            break;
        default:
            if (row) {
                const auto key = row->key;
                (void)units->SetModification(key, field, field.fieldId == "uhpm" || field.fieldId == "ugol" ? Value(std::int32_t(Pick(900))) : Value("text " + std::to_string(Pick(50))));
            }
        }
        ++edits;
    }
    // 当前文档里不违反编辑器规则的一次随机修改；做不成就跳过。
    void Edit(const UiCatalog& catalog) {
        if (const auto kind = Pick(10); kind < 2) return EditUnits();
        else if (kind < 5) { MapEditing(map, random).Edit(); ++edits; return; }
        static const char* const actions[]{"StoreInteger", "StoreString", "Block", "MoveUnit", "RunTrigger", "IfThenElseMultiple"};
        auto* trigger = Any(document.triggers);
        auto* node = Any(document.ecaNodes);
        auto* argument = Any(document.argumentNodes);
        auto* folder = Any(document.categories);
        switch (Pick(21)) {
        case 0: case 1: case 2:
            if (trigger) (void)Editor::AppendRootEca(document, catalog, trigger->id, UiDefinitionKind::Action, actions[Pick(6)], static_cast<std::size_t>(Pick(8)));
            break;
        case 3: case 4:
            if (node && Editor::LocateEcaPlacement(document, node->id).found) (void)Editor::RemoveEcaSubtree(document, node->id);
            break;
        case 5: case 6: case 7:
            if (argument && !argument->callEca) (void)Editor::SetScalarArgument(document, argument->id, 3, std::to_string(Pick(1000)));
            break;
        case 8:
            if (argument && !argument->callEca) (void)Editor::AppendArgumentCall(document, catalog, argument->id, "integer", Pick(2) ? "AddInteger" : "GetUnitLevel");
            break;
        case 9:
            if (argument && argument->callEca) (void)Editor::DetachArgumentCall(document, argument->id);
            break;
        case 10: case 11: { // 挪动
            if (!node) break;
            const auto owner = Editor::EcaOwnerTrigger(document, node->id);
            if (!owner) break;
            const auto* target = Any(document.ecaNodes);
            if (Pick(2) && target && target->name.text == "IfThenElseMultiple" && Editor::EcaOwnerTrigger(document, target->id) == owner)
                (void)Editor::MoveEca(document, node->id, 0, target->id, Pick(3));
            else (void)Editor::MoveEca(document, node->id, owner, 0, std::nullopt, 0);
            break;
        }
        case 12:
            if (node) (void)Editor::SetEcaEnabled(document, node->id, Pick(2) != 0);
            break;
        case 13:
            if (folder) (void)Editor::AddTrigger(document, folder->categoryId, "New" + std::to_string(Pick(12)));
            break;
        case 14:
            if (trigger && Pick(3) == 0) (void)Editor::RemoveTrigger(document, trigger->id);
            break;
        case 15: // 改名连同引用
            if (trigger) (void)Editor::RenameTriggerAtomic(document, catalog, trigger->id, "Renamed" + std::to_string(Pick(12)));
            break;
        case 16:
            if (Pick(2)) { if (auto* row = Any(document.variables)) (void)Editor::RenameVariableAtomic(document, catalog, row->id, "Var" + std::to_string(Pick(8))); }
            else (void)Editor::AddVariable(document, "Var" + std::to_string(Pick(8)), Pick(2) ? "integer" : "unit", Pick(2) != 0);
            break;
        case 17: // 变量引用
            if (argument && !argument->callEca && Pick(2)) (void)Editor::SetScalarArgument(document, argument->id, 1, MapEditing(map, random).AnyName());
            else if (argument && !argument->callEca) if (const auto* row = Any(document.variables)) (void)Editor::SetScalarArgument(document, argument->id, 1, row->name.text);
            break;
        case 18: // 整个触发器或类别换位置
            if (Pick(2)) {
                if (document.triggers.size() > 1) std::swap(document.triggers[random() % document.triggers.size()], document.triggers[random() % document.triggers.size()]);
                if (auto* moved = Any(document.triggers); moved && folder) moved->categoryId = folder->categoryId;
            } else if (Pick(3) == 0) (void)TriggerDirectoryEditor::AddCategory(document, "Folder" + std::to_string(Pick(40)));
            else if (folder) (void)TriggerDirectoryEditor::RemoveEmptyCategory(document, folder->categoryId);
            break;
        case 19:
            if (trigger) (void)Editor::SetTriggerComment(document, trigger->id, "note " + std::to_string(Pick(100)) + "\n" + trigger->description.text.substr(0, 200));
            break;
        default: { // 自定义代码换掉一行
            auto text = document.wct.customCode.text;
            const auto at = text.find('\n', text.empty() ? 0 : random() % text.size());
            if (at != std::string::npos && text.size() < 4000) text.insert(at + 1, "// line " + std::to_string(Pick(1000)) + "\n");
            (void)Editor::SetGlobalCustomCode(document, std::move(text));
        }
        }
        ++edits;
    }
    // 改一次并记下来；偶尔改为撤销自己的一步。
    void EditOrUndo(const UiCatalog& catalog) {
        if (!steps.empty() && Pick(8) == 0) {
            const auto step = std::move(steps.back());
            steps.pop_back();
            std::vector<SharedWorkspace::Revision> back;
            for (const auto& edit : step) {
                if (edit.key.kind == ItemKind::Variable && (!edit.before || !edit.after)) return; // 别人可能正在用它
                back.push_back({edit.key, edit.after, edit.before});
            }
            const auto result = workspace.Revise(back);
            renamed += result.renamed.size();
            ++undone; ++edits;
            return;
        }
        Edit(catalog);
        if (auto step = workspace.RecordLocal(); !step.empty()) steps.push_back(std::move(step));
    }
    // 两个人同时起了同名的变量时两个都留着，等人改；改好以前存不了盘。
    [[nodiscard]] bool MaySave(const UiCatalog& catalog) const { return WtgWctCodec{}.Validate(document, catalog).Succeeded(); }
    void RequireValid(const UiCatalog& catalog, const char* where) {
        const auto valid = WtgWctCodec{}.Validate(document, catalog);
        for (const auto& item : valid.diagnostics)
            if (item.code != "wtg.variable.duplicate-name") Require(false, std::string(where) + ": " + item.code + " " + item.message);
    }
};

// 每一条都应当写得进去；写不进去时说出是哪一条、内容是什么。
inline void RequireWritten(const Peer& peer, const SharedWorkspace::Outcome& outcome) {
    if (outcome.rejected.empty()) return;
    std::string text = "every item can be written:";
    for (const auto& key : outcome.rejected) {
        const auto& entry = peer.workspace.State().Items().at(key);
        text += "\n  kind " + std::to_string(static_cast<int>(key.kind)) + " id " + (key.kind == ItemKind::Object ? Visible(key.id) : std::to_string(ItemStableId(key)))
            + "\n  server " + (entry.server ? Visible(*entry.server) : "removed") + "\n  mine   " + (entry.doc ? Visible(*entry.doc) : "removed");
    }
    Require(false, text);
}

// 两个人各改一处，再互相收到：检查具体结果，而不只是“一样”。
struct Pair {
    const Library& library;
    TriggerDocument base;
    std::unique_ptr<Peer> a, b;
    RoomLedger ledger;
    explicit Pair(const Library& source, bool withCode = true) : Pair(source, StartDocument(source.catalog, withCode)) {}
    Pair(const Library& source, TriggerDocument start, const MapDocument& startMap = StartMap()) : library(source), base(std::move(start)) {
        for (auto* slot : {&a, &b}) {
            auto document = base;
            document.idSeat = slot == &a ? 1 : 2;
            *slot = std::make_unique<Peer>(std::move(document), library.catalog, 1, startMap);
            const auto items = (*slot)->workspace.Capture();
            Require(items.Succeeded(), "capture pair");
            if (slot == &a) ledger.Reset(*items.value);
            std::map<ItemKey, SharedWorkspace::RoomItem> room;
            for (const auto& [key, entry] : ledger.Items()) room[key] = {entry.value, entry.version};
            (*slot)->workspace.Enter(*items.value, room, ledger.Sequence(), slot == &a ? 1 : 2);
        }
        a->workspace.SetKeeper(true);
        a->ground.SetKeeper(true);
    }
    // 送到房间，再送到对方，对方先不并入。
    bool Post(Peer& from, SharedChange change) {
        auto& to = &from == a.get() ? *b : *a;
        const auto client = change.clientNumber;
        const auto outcome = ledger.Submit(std::move(change));
        if (!outcome.accepted) { from.workspace.State().OnStale(client); return false; }
        Require(from.workspace.State().OnAccepted(client, outcome.sequence), "receipt in order");
        Require(to.workspace.State().OnRemote(*ledger.Latest()), "ordered");
        return true;
    }
    // 没有可发的返回 false。
    bool Send(Peer& from) {
        auto change = from.workspace.TakeOutgoing("edit", 0);
        if (change) (void)Post(from, std::move(*change));
        return change.has_value();
    }
    // 别的来源（第三个人、新版本）写进房间的一条，两边都收到，还没并入。
    void Outside(const ItemKey& key, ItemValue value) {
        const auto found = ledger.Items().find(key);
        SharedChange change;
        change.member = 9; change.clientNumber = ++outside; change.writes.push_back({key, found == ledger.Items().end() ? 0 : found->second.version, std::move(value)});
        Require(ledger.Submit(std::move(change)).accepted, "outside write");
        for (auto* peer : {a.get(), b.get()}) Require(peer->workspace.State().OnRemote(*ledger.Latest()), "outside write arrives");
    }
    std::uint64_t outside = 0;
    void Take(Peer& peer) {
        auto outcome = peer.workspace.Integrate();
        RequireWritten(peer, outcome);
        std::ranges::move(outcome.notices, std::back_inserter(notices));
        std::ranges::move(outcome.renamed, std::back_inserter(renamed));
    }
    std::vector<SharedWorkspace::Notice> notices;
    std::vector<RenamedItem> renamed;
    // a 先到，b 后到并合并，直到两边都没有可发的；返回收到的冲突提示。
    std::vector<SharedWorkspace::Notice> Meet(std::source_location where = std::source_location::current()) {
        notices.clear(); renamed.clear();
        a->workspace.RecordLocal();
        b->workspace.RecordLocal();
        for (int round = 0, quiet = 0; quiet < 2; ++round) {
            Require(round < 50, "the pair settles, line " + std::to_string(where.line()));
            quiet = Send(*a) || Send(*b) ? 0 : quiet + 1;
            Take(*b);
            Take(*a);
        }
        Require(!a->workspace.HasUnsent() && !b->workspace.HasUnsent(), "nothing is left to send, line " + std::to_string(where.line()));
        if (Fingerprint(a->document, a->workspace.State().Items()) != Fingerprint(b->document, b->workspace.State().Items()))
            Require(false, "both ends agree, line " + std::to_string(where.line()) + ":" + Difference(a->document, a->workspace.State().Items(), b->document, b->workspace.State().Items()));
        const auto valid = WtgWctCodec{}.Validate(b->document, library.catalog);
        Require(valid.Succeeded(), "pair result valid: " + Reason(valid.diagnostics));
        return notices;
    }
};

inline const EcaNode& Root(const TriggerDocument& document, std::size_t trigger, std::size_t row) { return document.ecaNodes[document.triggers[trigger].ecas[row]]; }

// 变量和触发器的引用都要指向真的存在的东西，名称不重复。只用在没有删除过变量的文档上。
inline void RequireNamesResolve(const TriggerDocument& document, const std::string& where) {
    std::set<std::string> names;
    for (const auto& row : document.variables) Require(names.insert(row.name.text).second, where + ": two variables are called " + row.name.text);
    for (const auto& row : document.argumentNodes)
        if (row.type == 1 && !row.callEca && !row.value.text.starts_with("gg_")) Require(names.contains(row.value.text), where + ": a value refers to the missing variable " + row.value.text);
}

void TestNames(const Library& library);
void TestHardCases(const Library& library);
void TestManyObjects(const Library& library);
void TestMapItems();
void TestMapPairs(const Library& library);
void TestLargeMap();
void TestAssetItems();
void TestTerrainItems();
void TestTerrainPairs(const Library& library);
void TestLargeTerrain();
// 地图各成员的内容：编号排序的几种逐字节相同；镜头、声音和共用文字的先后次序不影响地图，按名称比较。
[[nodiscard]] std::string MapContent(const MapDataEditSession& session);
[[nodiscard]] std::string MapDifference(const MapDataEditSession& left, const MapDataEditSession& right); // 相同时为空
void RequireMapNames(const MapDataEditSession& session, const std::string& where);

} // namespace CollabTest
