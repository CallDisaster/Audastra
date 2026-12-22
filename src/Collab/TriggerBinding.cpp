#include "War3MapCore/Collab/TriggerItems.h"

#include "ItemHash.h"
#include "TriggerItemText.h"
#include "War3MapCore/Parallel.h"
#include "War3MapCore/Trigger/TriggerNodeReplacement.h"

#include <algorithm>
#include <unordered_set>
#include <utility>

namespace War3Map::Collab {
namespace {
using namespace Trigger;
using Detail::RawOf;
using Detail::TextOf;

constexpr std::size_t kMaximumDepth = 250; // 比条目的上限略小，参数里的下标还要占层数
constexpr std::size_t kParallelNodes = 20'000;

// ---- 文档 → 条目 ----
struct Capture {
    const TriggerDocument& document;
    bool ok = true;

    TextItem Text(const RawText& text) {
        auto item = TextOf(text);
        if (!item) { ok = false; return {}; }
        return std::move(*item);
    }
    NodeItem Node(std::uint32_t index, std::size_t depth) {
        NodeItem item;
        if (index >= document.ecaNodes.size() || depth > kMaximumDepth) { ok = false; return item; }
        const auto& node = document.ecaNodes[index];
        item.id = node.id; item.type = node.type; item.enabled = node.enabled; item.branch = node.childId; item.name = Text(node.name);
        item.arguments.reserve(node.arguments.size());
        item.children.reserve(node.children.size());
        for (const auto argument : node.arguments) item.arguments.push_back(Argument(argument, depth + 1));
        for (const auto child : node.children) item.children.push_back(Node(child, depth + 1));
        return item;
    }
    ArgumentItem Argument(std::uint32_t index, std::size_t depth) {
        ArgumentItem item;
        if (index >= document.argumentNodes.size() || depth > kMaximumDepth) { ok = false; return item; }
        const auto& argument = document.argumentNodes[index];
        item.id = argument.id; item.type = argument.type; item.insertCall = argument.insertCall; item.insertIndex = argument.insertIndex;
        item.value = Text(argument.value);
        if (argument.callEca) item.call.push_back(Node(*argument.callEca, depth + 1));
        if (argument.indexArgument) item.index.push_back(Argument(*argument.indexArgument, depth + 1));
        return item;
    }
    ItemValue Value(const TriggerRecord& trigger, const std::string& order, StableId category) {
        TriggerItem item;
        item.order = order; item.category = category; item.rawCategory = category ? 0 : trigger.categoryId;
        item.name = Text(trigger.name); item.description = Text(trigger.description); item.customText = Text(trigger.customText);
        item.type = trigger.type; item.enabled = trigger.enabled; item.customTextFlag = trigger.customTextFlag;
        item.initiallyClosed = trigger.initiallyClosed; item.runOnInit = trigger.runOnInit;
        for (const auto root : trigger.ecas) item.ecas.push_back(Node(root, 1));
        return ok ? MakeItemValue(EncodeItem(item)) : nullptr;
    }
    ItemValue Value(const CategoryRecord& row, const std::string& order) {
        CategoryItem item{order, row.categoryId, row.comment, Text(row.name)};
        return ok ? MakeItemValue(EncodeItem(item)) : nullptr;
    }
    ItemValue Value(const VariableRecord& row, const std::string& order) {
        VariableItem item{order, Text(row.name), Text(row.typeName), Text(row.value), row.unknown, row.isArray, row.size, row.hasDefault};
        return ok ? MakeItemValue(EncodeItem(item)) : nullptr;
    }
    ItemValue Value(const WctHeader& header) {
        TriggerGlobalsItem item{Text(header.customComment), Text(header.customCode)};
        return ok ? MakeItemValue(EncodeItem(item)) : nullptr;
    }
};

struct Hash : Detail::ItemHash {
    void Text(const RawText& text) {
        Word((text.originalBytes.size() << 8) | static_cast<std::uint8_t>(text.encoding));
        Bytes(text.text);
    }
    void Node(const TriggerDocument& document, std::uint32_t index, std::size_t depth) {
        if (index >= document.ecaNodes.size() || depth > kMaximumDepth) return Word(index);
        const auto& node = document.ecaNodes[index];
        Word(node.id); Pair(node.type, node.enabled); Pair(node.childId.value_or(-1), node.childId.has_value()); Text(node.name);
        Word((node.arguments.size() << 32) | node.children.size());
        for (const auto argument : node.arguments) Argument(document, argument, depth + 1);
        for (const auto child : node.children) Node(document, child, depth + 1);
    }
    void Argument(const TriggerDocument& document, std::uint32_t index, std::size_t depth) {
        if (index >= document.argumentNodes.size() || depth > kMaximumDepth) return Word(index);
        const auto& argument = document.argumentNodes[index];
        Word(argument.id); Pair(argument.type, argument.insertCall); Pair(argument.insertIndex, argument.callEca.has_value()); Text(argument.value);
        if (argument.callEca) Node(document, *argument.callEca, depth + 1);
        if (argument.indexArgument) Argument(document, *argument.indexArgument, depth + 1);
    }
};
std::uint64_t HashOf(const TriggerDocument& document, const TriggerRecord& row, const std::string& order, StableId category) {
    Hash hash;
    hash.Bytes(order); hash.Word(category); if (!category) hash.Word(static_cast<std::uint32_t>(row.categoryId));
    hash.Text(row.name); hash.Text(row.description); hash.Text(row.customText);
    hash.Pair(row.type, row.enabled); hash.Pair(row.customTextFlag, row.initiallyClosed); hash.Word(static_cast<std::uint32_t>(row.runOnInit));
    for (const auto root : row.ecas) hash.Node(document, root, 1);
    return hash.value | 1; // 0 留给“还没算过”
}
std::uint64_t HashOf(const CategoryRecord& row, const std::string& order) {
    Hash hash;
    hash.Bytes(order); hash.Text(row.name); hash.Pair(row.categoryId, row.comment);
    return hash.value | 1;
}
std::uint64_t HashOf(const VariableRecord& row, const std::string& order) {
    Hash hash;
    hash.Bytes(order); hash.Text(row.name); hash.Text(row.typeName); hash.Text(row.value);
    hash.Pair(row.unknown, row.isArray); hash.Pair(row.size, row.hasDefault);
    return hash.value | 1;
}
std::uint64_t HashOf(const WctHeader& header) {
    Hash hash;
    hash.Text(header.customComment); hash.Text(header.customCode);
    return hash.value | 1;
}

std::unordered_map<std::int32_t, StableId> FoldersByNumber(const TriggerDocument& document) {
    std::unordered_map<std::int32_t, StableId> folders;
    for (const auto& row : document.categories) folders.try_emplace(row.categoryId, row.id);
    return folders;
}
template <class Rows>
auto* FindRow(Rows& rows, StableId id) {
    const auto found = std::find_if(rows.begin(), rows.end(), [id](const auto& row) { return row.id == id; });
    return found == rows.end() ? nullptr : &*found;
}

// ---- 条目 → 文档节点 ----
struct Import {
    const UiCatalog& catalog;
    TriggerNodes& out;
    std::vector<std::string>& missing;
    bool ok = true;

    RawText Text(const TextItem& item) {
        auto raw = RawOf(item);
        if (!raw) { ok = false; return {}; }
        return std::move(*raw);
    }
    std::uint32_t Node(const NodeItem& item) {
        const auto index = static_cast<std::uint32_t>(out.ecas.size());
        out.ecas.emplace_back();
        EcaNode node;
        node.id = item.id; node.sourceTriggerId = out.triggerId; node.type = item.type; node.enabled = item.enabled; node.childId = item.branch;
        node.name = Text(item.name);
        const auto* definition = catalog.Find(item.type, node.name.text);
        // 参数个数以本机函数库为准读写文件；个数不同说明两边函数库不一样，写进来会存出读不回的文件。
        if (!definition || definition->ArgumentCount() != item.arguments.size()) { missing.push_back(node.name.text); ok = false; return index; }
        node.uiSource = definition->Active().source; node.uiLayer = definition->Active().layer; node.uiSignature = definition->Signature();
        for (const auto& argument : item.arguments) node.arguments.push_back(Argument(argument));
        for (const auto& child : item.children) node.children.push_back(Node(child));
        out.ecas[index] = std::move(node);
        return index;
    }
    std::uint32_t Argument(const ArgumentItem& item) {
        const auto index = static_cast<std::uint32_t>(out.arguments.size());
        out.arguments.emplace_back();
        ArgumentNode argument;
        argument.id = item.id; argument.type = item.type; argument.insertCall = item.insertCall; argument.insertIndex = item.insertIndex;
        argument.value = Text(item.value);
        if (!item.call.empty()) argument.callEca = Node(item.call.front());
        if (!item.index.empty()) argument.indexArgument = Argument(item.index.front());
        out.arguments[index] = std::move(argument);
        return index;
    }
};

template <class Rows, class Known>
void SortRows(Rows& rows, const Known& known) {
    const auto before = [&](const auto& left, const auto& right) {
        const auto a = known.find(left.id), b = known.find(right.id);
        if (a == known.end() || b == known.end()) return a != known.end() && b == known.end();
        return a->second.order != b->second.order ? a->second.order < b->second.order : left.id < right.id;
    };
    if (!std::is_sorted(rows.begin(), rows.end(), before)) std::stable_sort(rows.begin(), rows.end(), before);
}

// 按同一顺序走遍一个触发器（或整份文档）的节点；两份同源文档走出来的位置一一对应。下标损坏或太深时返回 false。
template <class Document, class Eca, class Argument>
struct NodeWalk {
    Document& document;
    Eca eca;
    Argument argument;
    bool Node(std::uint32_t index, StableId trigger, std::size_t depth) {
        if (index >= document.ecaNodes.size() || depth > kMaximumDepth) return false;
        auto& node = document.ecaNodes[index];
        if (!eca(node, trigger)) return false;
        for (const auto child : node.arguments) if (!Value(child, trigger, depth + 1)) return false;
        for (const auto child : node.children) if (!Node(child, trigger, depth + 1)) return false;
        return true;
    }
    bool Value(std::uint32_t index, StableId trigger, std::size_t depth) {
        if (index >= document.argumentNodes.size() || depth > kMaximumDepth) return false;
        auto& node = document.argumentNodes[index];
        if (!argument(node)) return false;
        if (node.callEca && !Node(*node.callEca, trigger, depth + 1)) return false;
        return !node.indexArgument || Value(*node.indexArgument, trigger, depth + 1);
    }
    bool Trigger(const TriggerRecord& trigger) {
        for (const auto root : trigger.ecas) if (!Node(root, trigger.id, 1)) return false;
        return true;
    }
};
template <class Document, class Eca, class Argument>
bool VisitNodeIds(Document& document, Eca&& eca, Argument&& argument) {
    NodeWalk<Document, Eca&, Argument&> walk{document, eca, argument};
    for (const auto& trigger : document.triggers) if (!walk.Trigger(trigger)) return false;
    return true;
}
} // namespace

Status ApplyIdentityTable(TriggerDocument& document, const TriggerIdentityTable& table) {
    const auto mismatch = [] {
        return Status::Failure("Collab", "COLLAB_IDENTITY_MISMATCH", "本机读出的触发器结构与房间里的不一致，可能是两边的函数库不同。");
    };
    if (document.categories.size() != table.categories.size() || document.variables.size() != table.variables.size()
        || document.triggers.size() != table.triggers.size() || document.ecaNodes.size() != table.ecas.size()
        || document.argumentNodes.size() != table.arguments.size()) return mismatch();
    // 先只数一遍：走到的节点必须正好用完两张表，否则一个编号都不改。
    std::size_t ecas = 0, arguments = 0;
    const auto& source = document;
    if (!VisitNodeIds(source, [&](const EcaNode&, StableId) { return ++ecas <= table.ecas.size(); },
            [&](const ArgumentNode&) { return ++arguments <= table.arguments.size(); })
        || ecas != table.ecas.size() || arguments != table.arguments.size()) return mismatch();
    for (std::size_t i = 0; i < table.categories.size(); ++i) document.categories[i].id = table.categories[i].id;
    for (std::size_t i = 0; i < table.variables.size(); ++i) document.variables[i].id = table.variables[i].id;
    std::vector<StableId> triggers;
    for (const auto& item : table.triggers) triggers.push_back(item.id);
    document.AssignTriggerIds(triggers);
    ecas = arguments = 0;
    (void)VisitNodeIds(document,
        [&](EcaNode& node, StableId trigger) { node.id = table.ecas[ecas++]; node.sourceTriggerId = trigger; return true; },
        [&](ArgumentNode& node) { node.id = table.arguments[arguments++]; return true; });
    return Status::Ok();
}

TriggerIdentityTable TriggerBinding::IdentityTable(const TriggerDocument& document) const {
    TriggerIdentityTable table;
    const auto list = [](const auto& rows, const KnownMap& known, std::vector<OrderedItem>& out) {
        for (const auto& row : rows) {
            const auto found = known.find(row.id);
            out.push_back({row.id, found == known.end() ? std::string{} : found->second.order});
        }
        AssignOrder(out);
    };
    list(document.categories, categories_, table.categories);
    list(document.variables, variables_, table.variables);
    list(document.triggers, triggers_, table.triggers);
    (void)VisitNodeIds(document, [&](const EcaNode& node, StableId) { table.ecas.push_back(node.id); return true; },
        [&](const ArgumentNode& node) { table.arguments.push_back(node.id); return true; });
    return table;
}

Result<std::map<ItemKey, ItemValue>> TriggerBinding::Reset(const TriggerDocument& document, const TriggerIdentityTable* orders) {
    using Output = Result<std::map<ItemKey, ItemValue>>;
    *this = {};
    if (orders) {
        for (const auto& item : orders->categories) categories_[item.id].order = item.key;
        for (const auto& item : orders->variables) variables_[item.id].order = item.key;
        for (const auto& item : orders->triggers) triggers_[item.id].order = item.key;
    }
    auto edits = Collect(document);
    if (!skipped_.empty()) {
        const auto& key = skipped_.front();
        const auto* trigger = key.kind == ItemKind::Trigger ? FindRow(document.triggers, ItemStableId(key)) : nullptr;
        const auto* variable = key.kind == ItemKind::Variable ? FindRow(document.variables, ItemStableId(key)) : nullptr;
        return Output::Failure("Collab", "COLLAB_TRIGGER_UNREADABLE",
            trigger ? "触发器“" + trigger->name.text + "”里有写不出的内容，不能联机。"
            : variable ? "变量“" + variable->name.text + "”里有写不出的内容，不能联机。" : std::string("触发器资料里有写不出的内容，不能联机。"));
    }
    std::map<ItemKey, ItemValue> items;
    for (auto& edit : edits) if (edit.after) items.emplace(std::move(edit.key), std::move(edit.after));
    return Output::Success(std::move(items));
}

std::vector<SharedState::LocalEdit> TriggerBinding::Collect(const TriggerDocument& document) {
    std::vector<SharedState::LocalEdit> edits;
    skipped_.clear();
    // 编号重复或为零的记录没法对应到条目，跳过（正常的文档不会有）。
    const auto ordered = [&](ItemKind kind, const auto& rows, KnownMap& known) {
        std::vector<OrderedItem> items;
        std::unordered_set<StableId> seen;
        for (const auto& row : rows) {
            if (!row.id || !seen.insert(row.id).second) { skipped_.push_back(MakeItemKey(kind, row.id)); continue; }
            const auto found = known.find(row.id);
            items.push_back({row.id, found == known.end() ? std::string{} : found->second.order});
        }
        AssignOrder(items);
        for (auto item = known.begin(); item != known.end();) item = seen.contains(item->first) ? std::next(item) : known.erase(item);
        return items;
    };
    const auto removed = [&](ItemKind kind, const auto& rows, const KnownMap& known) {
        std::unordered_set<StableId> present;
        for (const auto& row : rows) present.insert(row.id);
        for (const auto& [id, item] : known)
            if (!present.contains(id) && item.value) edits.push_back({MakeItemKey(kind, id), item.value, nullptr});
    };
    // readable：已经核对过，房间收得下。
    const auto update = [&](ItemKind kind, StableId id, Known& known, std::string order, std::uint64_t hash, ItemValue value, bool readable) {
        known.unwritable = value && readable ? 0 : hash;
        if (known.unwritable) { skipped_.push_back(MakeItemKey(kind, id)); return; }
        known.hash = hash; known.order = std::move(order);
        if (SameValue(known.value, value)) return;
        edits.push_back({MakeItemKey(kind, id), known.value, value});
        known.value = std::move(value);
    };
    const auto unchanged = [&](ItemKind kind, StableId id, const Known& known, std::uint64_t hash) {
        if (known.unwritable == hash) { skipped_.push_back(MakeItemKey(kind, id)); return true; }
        return known.value && known.hash == hash;
    };
    const auto simple = [&](ItemKind kind, const auto& rows, KnownMap& known) {
        removed(kind, rows, known);
        if (kind == ItemKind::Category)
            for (const auto& [id, item] : known)
                if (item.value && !FindRow(rows, id))
                    if (auto old = DecodeCategoryItem(*item.value)) retired_[id] = std::move(*old);
        auto items = ordered(kind, rows, known);
        std::size_t next = 0;
        for (const auto& row : rows) {
            if (next >= items.size() || items[next].id != row.id) continue;
            auto& item = items[next++];
            auto& entry = known[row.id];
            const auto hash = HashOf(row, item.key);
            if (unchanged(kind, row.id, entry, hash)) continue;
            Capture capture{document};
            auto value = capture.Value(row, item.key);
            const bool readable = value && ReadableItem(MakeItemKey(kind, row.id), value);
            update(kind, row.id, entry, std::move(item.key), hash, std::move(value), readable);
        }
    };
    simple(ItemKind::Category, document.categories, categories_);
    simple(ItemKind::Variable, document.variables, variables_);

    removed(ItemKind::Trigger, document.triggers, triggers_);
    auto items = ordered(ItemKind::Trigger, document.triggers, triggers_);
    const auto folders = FoldersByNumber(document);
    struct Row {
        const TriggerRecord* record = nullptr;
        OrderedItem* item = nullptr;
        Known* known = nullptr;
        StableId folder = 0;
        std::uint64_t hash = 0;
        ItemValue value;
        bool changed = false, readable = false;
    };
    std::vector<Row> rows;
    rows.reserve(items.size());
    for (const auto& record : document.triggers) {
        if (rows.size() >= items.size() || items[rows.size()].id != record.id) continue;
        const auto folder = folders.find(record.categoryId);
        rows.push_back({&record, &items[rows.size()], &triggers_[record.id], folder == folders.end() ? 0 : folder->second});
    }
    ParallelForIndex(rows.size(), [&](std::size_t index) {
        auto& row = rows[index];
        row.hash = HashOf(document, *row.record, row.item->key, row.folder);
        if (row.known->unwritable == row.hash || (row.known->value && row.known->hash == row.hash)) return;
        Capture capture{document};
        row.value = capture.Value(*row.record, row.item->key, row.folder);
        row.readable = row.value && ReadableItem(MakeItemKey(ItemKind::Trigger, row.record->id), row.value);
        row.changed = true;
    }, document.ecaNodes.size() < kParallelNodes ? 1 : 0);
    for (auto& row : rows) {
        if (row.changed) update(ItemKind::Trigger, row.record->id, *row.known, std::move(row.item->key), row.hash, std::move(row.value), row.readable);
        else (void)unchanged(ItemKind::Trigger, row.record->id, *row.known, row.hash);
    }

    if (const auto hash = HashOf(document.wct); !unchanged(ItemKind::TriggerGlobals, 0, globals_, hash)) {
        Capture capture{document};
        auto value = capture.Value(document.wct);
        const bool readable = value && ReadableItem(MakeItemKey(ItemKind::TriggerGlobals, 0), value);
        update(ItemKind::TriggerGlobals, 0, globals_, {}, hash, std::move(value), readable);
    }
    return edits;
}

namespace {
// 收到的一条，已经解开、转成文档里的样子，还没写。
struct Arrival {
    const ItemKey* key = nullptr;
    const ItemValue* value = nullptr;
    StableId id = 0;
    bool ok = true, fresh = false; // fresh：文档里还没有
    CategoryItem category;
    VariableItem variable;
    TriggerItem trigger;
    RawText name, second, third; // 变量：类型、初始值；触发器：注释、自定义代码
    TriggerNodes nodes;
};

// 新来的编号要是已经被别处用着，写进去以后整张地图都存不了，拒收那一条。正常的编辑器发不出这样的内容。
void RejectReusedIds(const TriggerDocument& document, std::vector<Arrival>& arrivals, const std::unordered_set<StableId>& dropped) {
    std::unordered_map<StableId, std::size_t> brought; // 编号 → 第几条带来的
    std::unordered_set<StableId> replaced = dropped;
    for (std::size_t i = 0; i < arrivals.size(); ++i) {
        auto& arrival = arrivals[i];
        if (!arrival.ok) continue;
        std::unordered_set<StableId> before;
        if (arrival.key->kind == ItemKind::Trigger) {
            replaced.insert(arrival.id);
            if (const auto* row = FindRow(document.triggers, arrival.id)) {
                const auto note = [&](const auto& node, auto...) { before.insert(node.id); return true; };
                (void)NodeWalk<const TriggerDocument, decltype(note), decltype(note)>{document, note, note}.Trigger(*row);
            }
        }
        const auto bring = [&](StableId id) { if (!before.contains(id) && !brought.emplace(id, i).second) arrival.ok = false; };
        if (arrival.fresh) bring(arrival.id);
        for (const auto& node : arrival.nodes.ecas) bring(node.id);
        for (const auto& node : arrival.nodes.arguments) bring(node.id);
    }
    if (brought.empty()) return;
    const auto taken = [&](StableId id) { if (const auto found = brought.find(id); found != brought.end()) arrivals[found->second].ok = false; };
    const auto note = [&](const auto& node, auto...) { taken(node.id); return true; };
    NodeWalk<const TriggerDocument, decltype(note), decltype(note)> walk{document, note, note};
    for (const auto& row : document.triggers) { taken(row.id); if (!replaced.contains(row.id)) (void)walk.Trigger(row); }
    for (const auto& row : document.categories) taken(row.id);
    for (const auto& row : document.variables) taken(row.id);
}
} // namespace

TriggerBinding::ApplyReport TriggerBinding::Apply(TriggerDocument& document, const UiCatalog& catalog, Items items) {
    ApplyReport report;
    std::unordered_map<StableId, StableId> folderOf; // 触发器 → 类别。类别号随时可能重排，先记下归属
    {
        const auto folders = FoldersByNumber(document);
        for (const auto& row : document.triggers)
            if (const auto found = folders.find(row.categoryId); found != folders.end()) folderOf.emplace(row.id, found->second);
    }
    std::unordered_set<StableId> droppedCategories, droppedVariables, droppedTriggers;
    std::vector<Arrival> arrivals;
    for (const auto& [key, value] : items) {
        const auto id = ItemStableId(key);
        if (key.kind == ItemKind::TriggerGlobals) {
            const auto item = value ? DecodeTriggerGlobalsItem(*value) : std::nullopt;
            auto comment = item ? RawOf(item->comment) : std::nullopt, code = item ? RawOf(item->code) : std::nullopt;
            if (!comment || !code) { report.rejected.push_back(key); continue; }
            document.wct.customComment = std::move(*comment);
            document.wct.customCode = std::move(*code);
            globals_ = {0, {}, value};
            report.globalsChanged = true;
            continue;
        }
        if (!id || key.kind > ItemKind::Trigger) { report.rejected.push_back(key); continue; }
        if (!value) {
            (key.kind == ItemKind::Category ? droppedCategories : key.kind == ItemKind::Variable ? droppedVariables : droppedTriggers).insert(id);
            continue;
        }
        auto& arrival = arrivals.emplace_back(Arrival{&key, &value, id});
        const auto text = [&](RawText& into, const TextItem& from) {
            auto raw = RawOf(from);
            if (raw) into = std::move(*raw); else arrival.ok = false;
        };
        const auto decoded = [&](auto& into, auto item) {
            if (item) into = std::move(*item); else arrival.ok = false;
            return arrival.ok;
        };
        if (key.kind == ItemKind::Category) {
            if (decoded(arrival.category, DecodeCategoryItem(*value))) text(arrival.name, arrival.category.name);
            arrival.fresh = !FindRow(document.categories, id);
        } else if (key.kind == ItemKind::Variable) {
            if (decoded(arrival.variable, DecodeVariableItem(*value))) {
                text(arrival.name, arrival.variable.name); text(arrival.second, arrival.variable.typeName); text(arrival.third, arrival.variable.value);
            }
            arrival.fresh = !FindRow(document.variables, id);
        } else {
            arrival.nodes.triggerId = id;
            if (decoded(arrival.trigger, DecodeTriggerItem(*value))) {
                const auto& item = arrival.trigger;
                text(arrival.name, item.name); text(arrival.second, item.description); text(arrival.third, item.customText);
                Import import{catalog, arrival.nodes, report.missingFunctions};
                for (const auto& root : item.ecas) arrival.nodes.roots.push_back(import.Node(root));
                arrival.ok &= import.ok;
            }
            arrival.fresh = !FindRow(document.triggers, id);
        }
    }
    RejectReusedIds(document, arrivals, droppedTriggers);

    std::vector<StableId> placedCategories;
    std::vector<TriggerNodes> nodes;
    for (auto& arrival : arrivals) {
        if (!arrival.ok) { report.rejected.push_back(*arrival.key); continue; }
        const auto id = arrival.id;
        if (arrival.key->kind == ItemKind::Category) {
            const auto& item = arrival.category;
            if (arrival.fresh) document.categories.emplace_back().id = id;
            auto& row = *FindRow(document.categories, id);
            row.categoryId = item.number; row.comment = item.comment; row.name = std::move(arrival.name);
            categories_[id] = {0, item.order, *arrival.value};
            placedCategories.push_back(id);
            report.directoryChanged = true;
        } else if (arrival.key->kind == ItemKind::Variable) {
            const auto& item = arrival.variable;
            if (arrival.fresh) document.variables.emplace_back().id = id;
            auto& row = *FindRow(document.variables, id);
            row.name = std::move(arrival.name); row.typeName = std::move(arrival.second); row.value = std::move(arrival.third);
            row.unknown = item.unknown; row.isArray = item.isArray; row.size = item.size; row.hasDefault = item.hasDefault;
            variables_[id] = {0, item.order, *arrival.value};
            report.variablesChanged = true;
        } else {
            const auto& item = arrival.trigger;
            const auto known = triggers_.find(id);
            const auto folder = folderOf.find(id);
            if (arrival.fresh) document.triggers.emplace_back().id = id;
            auto& row = *FindRow(document.triggers, id);
            if (arrival.fresh || known == triggers_.end() || known->second.order != item.order || row.name.text != arrival.name.text || row.type != item.type
                || row.enabled != item.enabled || row.customTextFlag != item.customTextFlag || row.initiallyClosed != item.initiallyClosed
                || row.runOnInit != item.runOnInit || (folder == folderOf.end() ? 0 : folder->second) != item.category) report.directoryChanged = true;
            row.name = std::move(arrival.name); row.description = std::move(arrival.second); row.customText = std::move(arrival.third);
            row.type = item.type; row.enabled = item.enabled; row.customTextFlag = item.customTextFlag;
            row.initiallyClosed = item.initiallyClosed; row.runOnInit = item.runOnInit;
            if (item.category) folderOf[id] = item.category;
            else { folderOf.erase(id); row.categoryId = item.rawCategory; }
            triggers_[id] = {0, item.order, *arrival.value};
            nodes.push_back(std::move(arrival.nodes));
            report.changedTriggers.push_back(id);
        }
    }
    for (const auto id : droppedTriggers) {
        triggers_.erase(id);
        nodes.push_back({id, {}, {}, {}});
        report.removedTriggers.push_back(id);
        report.directoryChanged = true;
    }
    for (const auto id : droppedVariables) { variables_.erase(id); report.variablesChanged = true; }

    if (!nodes.empty()) ReplaceTriggerNodes(document, std::move(nodes));
    if (!droppedTriggers.empty()) std::erase_if(document.triggers, [&](const auto& row) { return droppedTriggers.contains(row.id); });
    if (!droppedVariables.empty()) std::erase_if(document.variables, [&](const auto& row) { return droppedVariables.contains(row.id); });

    // 类别删掉时里面又有了触发器：类别留着。留下与找回的类别没有房间内容，下一次 Collect 会当作本机新建报出来，各台电脑结果一致。
    std::unordered_set<StableId> used;
    for (const auto& row : document.triggers) if (const auto found = folderOf.find(row.id); found != folderOf.end()) used.insert(found->second);
    for (const auto id : droppedCategories) {
        const auto known = categories_.find(id);
        if (known != categories_.end() && known->second.value)
            if (auto old = DecodeCategoryItem(*known->second.value)) retired_[id] = std::move(*old);
        if (used.contains(id) && FindRow(document.categories, id)) {
            if (known != categories_.end()) { known->second.hash = 0; known->second.value = nullptr; }
            continue;
        }
        std::erase_if(document.categories, [id](const auto& row) { return row.id == id; });
        categories_.erase(id);
        report.directoryChanged = true;
    }
    std::vector<StableId> restored;
    for (const auto id : used) if (!FindRow(document.categories, id)) restored.push_back(id);
    std::ranges::sort(restored);
    if (!restored.empty() || !placedCategories.empty()) {
        // 类别号只在文件里用。撞号、找回来的类别从没用过的最小号里取；写着旧号、类别却已经不在的触发器也算用过，免得被收进去。
        std::unordered_map<std::int32_t, std::size_t> owner;
        std::unordered_set<std::int32_t> taken;
        for (const auto& row : document.categories) taken.insert(row.categoryId);
        for (const auto& row : document.triggers) if (!folderOf.contains(row.id)) taken.insert(row.categoryId);
        std::int32_t next = 1;
        const auto freeNumber = [&] {
            while (!taken.insert(next).second) ++next;
            return next;
        };
        for (const auto id : restored) {
            CategoryRecord row;
            row.id = id;
            const auto old = retired_.find(id);
            auto name = old == retired_.end() ? std::nullopt : RawOf(old->second.name);
            row.name = name ? std::move(*name) : RawText{"找回的类别", document.categories.empty() ? TextEncoding::Gb18030 : document.categories.front().name.encoding, {}};
            row.comment = old == retired_.end() ? 0 : old->second.comment;
            row.categoryId = old == retired_.end() ? freeNumber() : old->second.number;
            document.categories.push_back(std::move(row));
            categories_[id] = {0, old == retired_.end() ? std::string{} : old->second.order, nullptr};
            report.directoryChanged = true;
        }
        for (std::size_t i = 0; i < document.categories.size(); ++i) { // 两边各建一个撞号时，编号大的那个换号
            const auto [found, first] = owner.emplace(document.categories[i].categoryId, i);
            if (first) continue;
            const auto later = document.categories[found->second].id > document.categories[i].id ? std::exchange(found->second, i) : i;
            auto& row = document.categories[later];
            row.categoryId = freeNumber();
            owner.emplace(row.categoryId, later);
            categories_[row.id].hash = 0;
        }
    }
    if (report.directoryChanged) {
        std::unordered_map<StableId, std::int32_t> numbers;
        for (const auto& row : document.categories) numbers.emplace(row.id, row.categoryId);
        for (auto& row : document.triggers)
            if (const auto folder = folderOf.find(row.id); folder != folderOf.end()) row.categoryId = numbers.at(folder->second);
        SortRows(document.categories, categories_);
        SortRows(document.triggers, triggers_);
    }
    if (report.variablesChanged) SortRows(document.variables, variables_);
    return report;
}

} // namespace War3Map::Collab
