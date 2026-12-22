#include "CollabTestSupport.h"
#include "../../src/Collab/LineMerge.h"

#include <chrono>
#include <deque>
#include <iostream>
#include <source_location>

namespace {
using namespace CollabTest;

struct Message {
    enum class Kind { Change, Accepted, Stale } kind = Kind::Change;
    std::shared_ptr<const SharedChange> change;
    std::uint64_t clientNumber = 0, sequence = 0;
};

// 若干人连着同一个房主，每条连接各自有先后、互相之间快慢随机。
void Simulate(const Library& library, unsigned seed, std::size_t members, std::size_t editsEach, bool checkEveryStep) {
    const auto start = StartDocument(library.catalog);
    std::vector<std::unique_ptr<Peer>> peers;
    std::vector<std::deque<Message>> toPeer(members);
    std::vector<std::deque<SharedChange>> toHost(members);
    RoomLedger ledger;
    std::mt19937 random(seed);
    for (std::size_t i = 0; i < members; ++i) {
        auto document = start;
        document.idSeat = static_cast<std::uint16_t>(i + 1);
        peers.push_back(std::make_unique<Peer>(std::move(document), library.catalog, seed * 1000 + static_cast<unsigned>(i)));
        const auto items = peers.back()->workspace.Capture();
        Require(items.Succeeded(), "capture");
        if (i == 0) ledger.Reset(*items.value);
        std::map<ItemKey, SharedWorkspace::RoomItem> room;
        for (const auto& [key, entry] : ledger.Items()) room[key] = {entry.value, entry.version};
        peers.back()->workspace.Enter(*items.value, room, ledger.Sequence(), static_cast<std::uint32_t>(i + 1));
        Require(!peers.back()->workspace.State().HasIncoming(), "same file starts in sync");
    }
    std::uint64_t accepted = 0, stale = 0;
    const auto send = [&](std::size_t i) {
        auto& peer = *peers[i];
        if (auto change = peer.workspace.State().TakeOutgoing("edit", 0)) toHost[i].push_back(std::move(*change));
    };
    std::size_t quiet = 0;
    for (std::size_t step = 0; quiet < members * 40; ++step) {
        Require(step < members * editsEach * 200 + 200'000, "the room settles");
        const auto i = random() % members;
        auto& peer = *peers[i];
        const auto action = random() % 10;
        bool moved = false;
        if (action < 3 && peer.edits < editsEach) {
            peer.Edit(library.catalog);
            peer.workspace.RecordLocal();
            if (checkEveryStep) peer.RequireValid(library.catalog, "after a local edit");
            moved = true;
        } else if (action < 6 && !toHost[i].empty()) {
            auto change = std::move(toHost[i].front());
            toHost[i].pop_front();
            const auto client = change.clientNumber;
            const auto outcome = ledger.Submit(std::move(change));
            if (outcome.accepted) {
                ++accepted;
                for (std::size_t k = 0; k < members; ++k)
                    toPeer[k].push_back(k == i ? Message{Message::Kind::Accepted, nullptr, client, outcome.sequence} : Message{Message::Kind::Change, ledger.Latest(), 0, 0});
            } else {
                ++stale;
                toPeer[i].push_back({Message::Kind::Stale, nullptr, client, 0});
            }
            moved = true;
        } else if (!toPeer[i].empty()) {
            const auto message = std::move(toPeer[i].front());
            toPeer[i].pop_front();
            auto& state = peer.workspace.State();
            if (message.kind == Message::Kind::Accepted) state.OnAccepted(message.clientNumber, message.sequence);
            else if (message.kind == Message::Kind::Stale) state.OnStale(message.clientNumber);
            else Require(state.OnRemote(*message.change), "changes arrive in order");
            moved = true;
        }
        if (random() % 3 == 0 && peer.workspace.State().HasIncoming()) {
            const auto outcome = peer.workspace.Integrate();
            RequireWritten(peer, outcome);
            peer.notices += outcome.notices.size();
            if (checkEveryStep) peer.RequireValid(library.catalog, "after a remote change");
            moved = true;
        }
        if (random() % 2 == 0) send(i);
        if (moved || peer.workspace.State().HasUnsent() || peer.workspace.State().HasIncoming() || !toHost[i].empty() || !toPeer[i].empty()) quiet = 0;
        else ++quiet;
    }
    const auto expected = Fingerprint(peers.front()->document, peers.front()->workspace.State().Items());
    std::size_t notices = 0;
    for (auto& peer : peers) {
        if (Fingerprint(peer->document, peer->workspace.State().Items()) != expected)
            Require(false, "all documents end identical, seed " + std::to_string(seed) + ":" + Difference(peers.front()->document,
                peers.front()->workspace.State().Items(), peer->document, peer->workspace.State().Items()));
        const auto valid = WtgWctCodec{}.Validate(peer->document, library.catalog);
        Require(valid.Succeeded(), "final document is valid: " + Reason(valid.diagnostics));
        notices += peer->notices;
    }
    // 本机内容、房间内容、文档重新取出的内容三者一致。
    auto& first = *peers.front();
    TriggerSource triggers(first.document, library.catalog);
    triggers.UseOrders(first.source.Binding().IdentityTable(first.document));
    ObjectSource objects([&](ObjectData::ObjectType type) { return type == ObjectData::ObjectType::Unit ? first.units.get() : nullptr; });
    SharedWorkspace fresh({&triggers, &objects});
    const auto again = fresh.Capture();
    Require(again.Succeeded(), "capture again");
    for (const auto& [key, entry] : ledger.Items()) {
        const auto found = again.value->find(key);
        Require(entry.value ? found != again.value->end() && SameValue(found->second, entry.value) : found == again.value->end(), "document matches the room");
    }
    std::cout << "seed " << seed << ": members " << members << " edits " << members * editsEach << " accepted " << accepted << " stale " << stale
              << " notices " << notices << " triggers " << peers.front()->document.triggers.size() << " nodes " << peers.front()->document.ecaNodes.size() << '\n';
}

void TestOrderKeys() {
    std::string low = OrderBetween({}, {});
    for (int i = 0; i < 1000; ++i) { const auto next = OrderBetween(low, {}); Require(low < next, "append grows"); low = next; }
    Require(low.size() <= 4, "appending keeps keys short");
    std::string high = OrderBetween({}, {});
    for (int i = 0; i < 200; ++i) { const auto next = OrderBetween({}, high); Require(next < high && !next.empty(), "insert at front"); high = next; }
    std::string a = OrderBetween({}, {}), b = OrderBetween(a, {});
    for (int i = 0; i < 200; ++i) { const auto middle = OrderBetween(a, b); Require(a < middle && middle < b, "insert between"); if (i % 2) a = middle; else b = middle; }
    std::mt19937 random(5);
    std::vector<OrderedItem> items;
    for (int round = 0; round < 3000; ++round) {
        const auto at = items.empty() ? 0 : random() % (items.size() + 1);
        if (random() % 4 && items.size() < 200) items.insert(items.begin() + static_cast<std::ptrdiff_t>(at), OrderedItem{static_cast<StableId>(round + 1), random() % 5 ? "" : "same"});
        else if (items.size() > 1) std::swap(items[random() % items.size()], items[random() % items.size()]);
        AssignOrder(items);
        for (std::size_t i = 1; i < items.size(); ++i)
            Require(!items[i].key.empty() && (items[i - 1].key < items[i].key || (items[i - 1].key == items[i].key && items[i - 1].id < items[i].id)), "keys follow the list");
        const auto before = items;
        AssignOrder(items);
        for (std::size_t i = 0; i < items.size(); ++i) Require(before[i].key == items[i].key, "a second pass changes nothing");
    }
}

void TestLineMerge() {
    const auto merge = [](std::string_view base, std::string_view theirs, std::string_view mine) {
        auto result = Detail::MergeLines(base, theirs, mine);
        Require(result.has_value(), "line merge");
        return *result;
    };
    const std::string base = "a\nb\nc\nd\ne\nf\n";
    auto result = merge(base, "a\nB\nc\nd\ne\nf\n", "a\nb\nc\nd\nE\nf\ng\n");
    Require(result.text == "a\nB\nc\nd\nE\nf\ng\n" && !result.conflict, "separate lines keep both: " + result.text);
    result = merge(base, "a\nX\nc\nd\ne\nf\n", "a\nY\nc\nd\ne\nf\n");
    Require(result.text == "a\nX\nc\nd\ne\nf\n" && result.conflict && result.mineLost == "Y\n" && result.theirsKept == "X\n", "same line keeps the first");
    result = merge("a\nb", "a\nb\nc", "z\na\nb");
    Require(result.text == "z\na\nb\nc", "missing final newline: " + result.text);
    result = merge("", "x\n", "");
    Require(result.text == "x\n", "empty base");
    std::mt19937 random(9);
    for (int round = 0; round < 3000; ++round) { // 不相交的修改总能都保留
        std::vector<std::string> lines;
        for (int i = 0; i < 30; ++i) lines.push_back("line " + std::to_string(random() % 12) + "\n");
        auto theirs = lines, mine = lines, both = lines;
        const auto cut = 4 + random() % 20;
        const auto change = [&](std::vector<std::string>& target, std::size_t at, const std::string& text) { target[at] = text; };
        for (int k = 0; k < 3; ++k) {
            const auto low = random() % (cut - 2), high = cut + 2 + random() % (30 - cut - 2);
            const std::string t = "theirs " + std::to_string(round * 10 + k) + "\n", m = "mine " + std::to_string(round * 10 + k) + "\n";
            change(theirs, low, t); change(both, low, t); change(mine, high, m); change(both, high, m);
        }
        const auto join = [](const std::vector<std::string>& parts) { std::string text; for (const auto& part : parts) text += part; return text; };
        const auto merged = merge(join(lines), join(theirs), join(mine));
        Require(merged.text == join(both) && !merged.conflict, "disjoint edits are both kept");
    }
}

// 两个人各改一处，再互相收到：检查具体结果，而不只是“一样”。
struct Pair {
    const Library& library;
    TriggerDocument base;
    std::unique_ptr<Peer> a, b;
    RoomLedger ledger;
    explicit Pair(const Library& source, bool withCode = true) : library(source), base(StartDocument(source.catalog, withCode)) {
        for (auto* slot : {&a, &b}) {
            auto document = base;
            document.idSeat = slot == &a ? 1 : 2;
            *slot = std::make_unique<Peer>(std::move(document), library.catalog, 1);
            const auto items = (*slot)->workspace.Capture();
            Require(items.Succeeded(), "capture pair");
            if (slot == &a) ledger.Reset(*items.value);
            std::map<ItemKey, SharedWorkspace::RoomItem> room;
            for (const auto& [key, entry] : ledger.Items()) room[key] = {entry.value, entry.version};
            (*slot)->workspace.Enter(*items.value, room, ledger.Sequence(), slot == &a ? 1 : 2);
        }
    }
    // a 先到，b 后到并合并；返回 b 收到的冲突提示。
    std::vector<SharedWorkspace::Notice> Meet(std::source_location where = std::source_location::current()) {
        std::vector<SharedWorkspace::Notice> notices;
        a->workspace.RecordLocal();
        b->workspace.RecordLocal();
        for (int round = 0; round < 6; ++round) {
            for (auto* from : {a.get(), b.get()}) {
                auto* to = from == a.get() ? b.get() : a.get();
                auto change = from->workspace.State().TakeOutgoing("edit", 0);
                if (!change) continue;
                const auto client = change->clientNumber;
                const auto outcome = ledger.Submit(std::move(*change));
                if (!outcome.accepted) { from->workspace.State().OnStale(client); continue; }
                from->workspace.State().OnAccepted(client, outcome.sequence);
                Require(to->workspace.State().OnRemote(*ledger.Latest()), "ordered");
                auto integrated = to->workspace.Integrate();
                notices.insert(notices.end(), integrated.notices.begin(), integrated.notices.end());
            }
        }
        if (Fingerprint(a->document, a->workspace.State().Items()) != Fingerprint(b->document, b->workspace.State().Items()))
            Require(false, "both ends agree, line " + std::to_string(where.line()) + ":" + Difference(a->document, a->workspace.State().Items(), b->document, b->workspace.State().Items()));
        const auto valid = WtgWctCodec{}.Validate(b->document, library.catalog);
        Require(valid.Succeeded(), "pair result valid: " + Reason(valid.diagnostics));
        return notices;
    }
};

const EcaNode& Root(const TriggerDocument& document, std::size_t trigger, std::size_t row) { return document.ecaNodes[document.triggers[trigger].ecas[row]]; }

void TestPairs(const Library& library) {
    { // 同一个触发器的不同动作
        Pair pair(library);
        const auto first = Root(pair.base, 0, 0), second = Root(pair.base, 0, 2);
        Require(Editor::SetScalarArgument(pair.a->document, pair.base.argumentNodes[first.arguments[0]].id, 3, "11").Succeeded(), "a edits");
        Require(Editor::SetScalarArgument(pair.b->document, pair.base.argumentNodes[second.arguments[1]].id, 3, "22").Succeeded(), "b edits");
        Require(pair.Meet().empty(), "different actions do not conflict");
        const auto& document = pair.a->document;
        Require(document.argumentNodes[Root(document, 0, 0).arguments[0]].value.text == "11"
            && document.argumentNodes[Root(document, 0, 2).arguments[1]].value.text == "22", "both edits survive");
    }
    { // 同一个参数：先到的生效，后到的收到提示，并能换成自己的
        Pair pair(library);
        const auto id = pair.base.argumentNodes[Root(pair.base, 0, 0).arguments[0]].id;
        Require(Editor::SetScalarArgument(pair.a->document, id, 3, "11").Succeeded() && Editor::SetScalarArgument(pair.b->document, id, 3, "22").Succeeded(), "same argument");
        const auto notices = pair.Meet();
        Require(notices.size() == 1 && notices[0].conflicts.size() == 1 && notices[0].conflicts[0].field == "argument/0"
            && notices[0].conflicts[0].mine == "22" && notices[0].conflicts[0].theirs == "11" && notices[0].mineWins, "one conflict is reported");
        Require(Editor::FindArgument(pair.b->document, id)->value.text == "11", "the first edit wins");
        const SharedWorkspace::Revision mine{notices[0].key, notices[0].merged, notices[0].mineWins};
        Require(pair.b->workspace.Revise({&mine, 1}).changed, "take mine");
        Require(pair.Meet().empty() && Editor::FindArgument(pair.a->document, id)->value.text == "22", "taking mine reaches the other side");
    }
    { // 一人改名变量，另一人同时新增对旧名的引用
        Pair pair(library, false); // 有自定义代码时改名要先由作者确认，与这里无关
        const auto id = pair.base.argumentNodes[Root(pair.base, 1, 0).arguments[0]].id;
        const auto renamed = Editor::RenameVariableAtomic(pair.a->document, library.catalog, pair.base.variables[0].id, "Total");
        Require(renamed.Succeeded(), "rename: " + Reason(renamed.diagnostics));
        Require(Editor::SetScalarArgument(pair.b->document, id, 1, "Count").Succeeded(), "use old name");
        (void)pair.Meet();
        Require(Editor::FindArgument(pair.a->document, id)->value.text == "Total", "new use follows the rename");
    }
    { // 各建一个同名变量并使用
        Pair pair(library);
        const auto id = pair.base.argumentNodes[Root(pair.base, 1, 0).arguments[0]].id;
        Require(Editor::AddVariable(pair.a->document, "Same", "integer").Succeeded() && Editor::AddVariable(pair.b->document, "Same", "integer").Succeeded(), "same name");
        Require(Editor::SetScalarArgument(pair.b->document, id, 1, "Same").Succeeded(), "b uses its own");
        (void)pair.Meet();
        Require(pair.a->document.variables.size() == 4 && Editor::FindArgument(pair.a->document, id)->value.text == "Same_2", "the later one is renamed with its uses");
    }
    { // 一人删掉触发器，另一人正在改它
        Pair pair(library);
        const auto id = pair.base.triggers[2].id;
        const auto argument = pair.base.argumentNodes[Root(pair.base, 2, 0).arguments[0]].id;
        Require(Editor::RemoveTrigger(pair.a->document, id).Succeeded() && Editor::SetScalarArgument(pair.b->document, argument, 3, "5").Succeeded(), "delete against edit");
        const auto notices = pair.Meet();
        Require(notices.size() == 1 && notices[0].conflicts[0].field == "deletedByOther" && Editor::FindTrigger(pair.a->document, id), "the edited trigger stays");
    }
    { // 一人删掉空类别，另一人刚往里放了触发器
        Pair pair(library);
        const auto number = TriggerDirectoryEditor::AddCategory(pair.a->document, "Shared");
        Require(number.Succeeded(), "folder");
        (void)pair.Meet();
        const auto id = CategoryId(pair.b->document, *number.value);
        Require(id && TriggerDirectoryEditor::RemoveEmptyCategory(pair.a->document, *number.value).Succeeded(), "remove folder");
        const auto trigger = Editor::AddTrigger(pair.b->document, *number.value, "Inside");
        Require(trigger.Succeeded(), "trigger inside");
        (void)pair.Meet();
        const auto* row = Editor::FindTrigger(pair.a->document, *trigger.value);
        Require(row && CategoryId(pair.a->document, row->categoryId) == id, "the folder comes back with its trigger");
    }
    { // 两人各加一条动作在末尾，先到的在前
        Pair pair(library);
        Require(Editor::AppendRootEca(pair.a->document, library.catalog, pair.base.triggers[0].id, UiDefinitionKind::Action, "StoreString").Succeeded()
            && Editor::AppendRootEca(pair.b->document, library.catalog, pair.base.triggers[0].id, UiDefinitionKind::Action, "Block").Succeeded(), "append both");
        Require(pair.Meet().empty() && pair.a->document.triggers[0].ecas.size() == 6 && Root(pair.a->document, 0, 4).name.text == "StoreString"
            && Root(pair.a->document, 0, 5).name.text == "Block", "both appended actions are kept in arrival order");
    }
    { // 撤销自己的一步，不动别人后来改的地方
        Pair pair(library);
        const auto mine = pair.base.argumentNodes[Root(pair.base, 0, 0).arguments[0]].id, other = pair.base.argumentNodes[Root(pair.base, 0, 2).arguments[1]].id;
        const auto key = MakeItemKey(ItemKind::Trigger, pair.base.triggers[0].id);
        const auto before = pair.a->workspace.State().Items().at(key).doc;
        Require(Editor::SetScalarArgument(pair.a->document, mine, 3, "77").Succeeded(), "own edit");
        pair.a->workspace.RecordLocal();
        const auto after = pair.a->workspace.State().Items().at(key).doc;
        Require(Editor::SetScalarArgument(pair.b->document, other, 3, "88").Succeeded(), "other edit");
        (void)pair.Meet();
        const SharedWorkspace::Revision undo{key, after, before};
        const auto result = pair.a->workspace.Revise({&undo, 1});
        Require(result.changed && result.blocked.empty(), "undo applies");
        (void)pair.Meet();
        Require(Editor::FindArgument(pair.b->document, mine)->value.text != "77" && Editor::FindArgument(pair.b->document, other)->value.text == "88", "undo keeps the other edit");
        // 之后被别人改过的地方不会被我的撤销覆盖。
        Require(Editor::SetScalarArgument(pair.b->document, mine, 3, "99").Succeeded(), "other changes the same place");
        (void)pair.Meet();
        const SharedWorkspace::Revision redo{key, before, after};
        const auto blocked = pair.a->workspace.Revise({&redo, 1});
        Require(!blocked.changed && blocked.blocked.size() == 1, "redo over a later change is reported");
    }
}

// 文件相同、编号不同的两份文档靠编号表对上；中途加入的人补齐差异。
void TestJoin(const Library& library) {
    Peer host(StartDocument(library.catalog), library.catalog, 3);
    host.document.idSeat = 1;
    for (int i = 0; i < 40; ++i) host.Edit(library.catalog);
    const auto file = WtgWctCodec{}.Serialize(host.document, library.catalog);
    Require(file.Succeeded(), "save the room file: " + Reason(file.diagnostics));
    const auto items = host.workspace.Capture();
    Require(items.Succeeded(), "host capture");
    RoomLedger ledger;
    ledger.Reset(*items.value);
    std::map<ItemKey, SharedWorkspace::RoomItem> room;
    const auto refresh = [&] { room.clear(); for (const auto& [key, entry] : ledger.Items()) room[key] = {entry.value, entry.version}; };
    refresh();
    host.workspace.Enter(*items.value, room, ledger.Sequence(), 1);
    const auto table = TriggerIdentityTable::Decode(host.source.Binding().IdentityTable(host.document).Encode());
    Require(table.has_value(), "identity table round trip");
    for (int i = 0; i < 60; ++i) { // 存盘之后房主又改了一些
        host.Edit(library.catalog);
        host.workspace.RecordLocal();
        if (auto change = host.workspace.State().TakeOutgoing("edit", 0)) {
            const auto client = change->clientNumber;
            const auto outcome = ledger.Submit(std::move(*change));
            Require(outcome.accepted, "host edits are never stale");
            host.workspace.State().OnAccepted(client, outcome.sequence);
        }
    }
    auto parsed = WtgWctCodec{}.Parse(file.value->wtg, file.value->wct, library.catalog);
    Require(parsed.Succeeded(), "joiner reads the file");
    Peer joiner(std::move(*parsed.value), library.catalog, 4);
    joiner.document.idSeat = 2;
    Require(ApplyIdentityTable(joiner.document, *table).Succeeded(), "identities line up");
    joiner.source.UseOrders(*table);
    const auto local = joiner.workspace.Capture();
    Require(local.Succeeded(), "joiner capture");
    refresh();
    joiner.workspace.Enter(*local.value, room, ledger.Sequence(), 2);
    std::size_t same = 0;
    for (const auto& [key, value] : *local.value) if (const auto found = room.find(key); found != room.end() && SameValue(found->second.value, value)) ++same;
    Require(same > local.value->size() / 3, "most items match without transfer");
    const auto outcome = joiner.workspace.Integrate();
    Require(outcome.rejected.empty() && outcome.notices.empty() && !joiner.workspace.State().HasUnsent(), "joining is not an edit");
    Require(Fingerprint(host.document, host.workspace.State().Items()) == Fingerprint(joiner.document, joiner.workspace.State().Items()), "joiner ends identical");
    auto wrong = *table;
    wrong.ecas.pop_back();
    const auto before = joiner.document.triggers.front().id;
    Require(!ApplyIdentityTable(joiner.document, wrong).Succeeded() && joiner.document.triggers.front().id == before, "a table that does not fit changes nothing");
}

// 来自网络的损坏数据：不崩溃、不越界、不接受。
void TestDamagedItems(const Library& library) {
    const auto document = StartDocument(library.catalog);
    TriggerBinding binding;
    const auto items = binding.Reset(document);
    Require(items.Succeeded(), "capture");
    std::mt19937 random(21);
    std::size_t accepted = 0;
    for (int round = 0; round < 20'000; ++round) {
        for (const auto& [key, value] : *items.value) {
            if (random() % 8) continue;
            auto bytes = *value;
            for (int k = 0; k < 1 + static_cast<int>(random() % 3); ++k) {
                const auto at = random() % bytes.size();
                if (random() % 4 == 0) bytes.resize(at);
                else bytes[at] = static_cast<char>(random());
                if (bytes.empty()) break;
            }
            auto target = document;
            TriggerBinding other;
            if (round % 50 == 0) {
                Require(other.Reset(target).Succeeded(), "reset");
                const std::pair<ItemKey, ItemValue> write{key, MakeItemValue(bytes)};
                const auto report = other.Apply(target, library.catalog, {&write, 1});
                if (report.rejected.empty()) {
                    ++accepted;
                    const auto valid = WtgWctCodec{}.EncodeForIdentity(target);
                    Require(valid.Succeeded(), "an accepted item can be written to a file");
                }
            } else {
                (void)DecodeTriggerItem(bytes); (void)DecodeVariableItem(bytes); (void)DecodeCategoryItem(bytes); (void)DecodeTriggerGlobalsItem(bytes);
                (void)TriggerIdentityTable::Decode(bytes);
            }
            break;
        }
    }
    std::cout << "damaged items accepted as valid content: " << accepted << '\n';
}
} // namespace

int main(int argc, char** argv) {
    try {
        const Library library;
        const auto begin = std::chrono::steady_clock::now();
        const auto lap = [&](const char* name) {
            std::cout << name << " ok at " << std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin).count() << " ms\n";
        };
        if (argc > 3) { // <人数> <每人修改次数> <随机种子…>
            for (int i = 3; i < argc; ++i) Simulate(library, static_cast<unsigned>(std::stoul(argv[i])), std::stoul(argv[1]), std::stoul(argv[2]), false);
            lap("long simulation");
            return 0;
        }
        TestOrderKeys(); lap("order keys");
        TestLineMerge(); lap("line merge");
        TestPairs(library); lap("pairs");
        TestJoin(library); lap("join");
        TestDamagedItems(library); lap("damaged items");
        for (unsigned seed = 1; seed <= 12; ++seed) Simulate(library, seed, 2 + seed % 4, 60, true);
        lap("checked simulations");
        for (unsigned seed = 101; seed <= 104; ++seed) Simulate(library, seed, 8, 300, false);
        lap("simulations");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
}
