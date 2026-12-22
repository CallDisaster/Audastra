#include "War3MapCore/Collab/TriggerItems.h"

#include "LineMerge.h"
#include "TriggerItemText.h"

#include <algorithm>
#include <unordered_map>
#include <unordered_set>

namespace War3Map::Collab {
namespace {
using Detail::ShownText;

// ---- 内容相同：不看编号。编辑器重设一个参数时可能换编号，内容一样就不算改过。 ----
bool SameContent(const NodeItem& a, const NodeItem& b);
bool SameContent(const ArgumentItem& a, const ArgumentItem& b) {
    const auto same = [](const auto& x, const auto& y) {
        return std::equal(x.begin(), x.end(), y.begin(), y.end(), [](const auto& p, const auto& q) { return SameContent(p, q); });
    };
    return a.type == b.type && a.value.bytes == b.value.bytes && a.insertCall == b.insertCall && a.insertIndex == b.insertIndex
        && same(a.call, b.call) && same(a.index, b.index);
}
bool SameArguments(const NodeItem& a, const NodeItem& b) {
    return std::equal(a.arguments.begin(), a.arguments.end(), b.arguments.begin(), b.arguments.end(),
        [](const auto& p, const auto& q) { return SameContent(p, q); });
}
bool SameFunction(const NodeItem& a, const NodeItem& b) { return a.type == b.type && a.name.bytes == b.name.bytes; }
bool SameContent(const NodeItem& a, const NodeItem& b) {
    return SameFunction(a, b) && a.enabled == b.enabled && a.branch == b.branch && SameArguments(a, b)
        && std::equal(a.children.begin(), a.children.end(), b.children.begin(), b.children.end(),
            [](const auto& p, const auto& q) { return SameContent(p, q); });
}

void Describe(const ArgumentItem& argument, std::string& out);
void Describe(const NodeItem& node, std::string& out) {
    out += ShownText(node.name);
    out += '(';
    for (std::size_t i = 0; i < node.arguments.size() && out.size() < 200; ++i) {
        if (i) out += ", ";
        Describe(node.arguments[i], out);
    }
    out += ')';
}
void Describe(const ArgumentItem& argument, std::string& out) {
    if (!argument.call.empty()) Describe(argument.call.front(), out);
    else out += ShownText(argument.value);
    if (!argument.index.empty()) { out += '['; Describe(argument.index.front(), out); out += ']'; }
}
template <class Item> std::string Described(const Item& item) { std::string out; Describe(item, out); return out; }

struct Merger {
    const ItemKey& key;
    std::vector<MergeConflict> conflicts{};

    void Conflict(StableId node, std::string field, std::string mine, std::string theirs) {
        conflicts.push_back({key, node, std::move(field), std::move(mine), std::move(theirs)});
    }
    // 只有一边改过就取那一边；都改了而且不同时以对方为准。
    template <class T>
    T Quiet(const T& base, const T& theirs, const T& mine) const { return theirs == base ? mine : theirs; }
    std::int32_t Number(std::int32_t base, std::int32_t theirs, std::int32_t mine, StableId node, const char* field) {
        if (theirs != base && mine != base && theirs != mine) Conflict(node, field, std::to_string(mine), std::to_string(theirs));
        return Quiet(base, theirs, mine);
    }
    TextItem Text(const TextItem& base, const TextItem& theirs, const TextItem& mine, const char* field) {
        if (theirs.bytes == base.bytes) return mine;
        if (mine.bytes == base.bytes || mine.bytes == theirs.bytes) return theirs;
        Conflict(0, field, ShownText(mine), ShownText(theirs));
        return theirs;
    }
    TextItem Lines(const TextItem& base, const TextItem& theirs, const TextItem& mine, const char* field) {
        if (theirs.bytes == base.bytes) return mine;
        if (mine.bytes == base.bytes || mine.bytes == theirs.bytes) return theirs;
        if (theirs.encoding == mine.encoding) {
            if (auto merged = Detail::MergeLines(base.bytes, theirs.bytes, mine.bytes)) {
                if (merged->conflict)
                    Conflict(0, field, ShownText({merged->mineLost, mine.encoding}), ShownText({merged->theirsKept, theirs.encoding}));
                return {std::move(merged->text), theirs.encoding};
            }
        }
        Conflict(0, field, ShownText(mine), ShownText(theirs));
        return theirs;
    }

    // ---- 参数：按位置合并，同一个函数里再往下合并，直到两边改的是同一个值。 ----
    ArgumentItem Argument(const ArgumentItem& base, const ArgumentItem& theirs, const ArgumentItem& mine, StableId node, const std::string& place) {
        if (SameContent(mine, base) || SameContent(mine, theirs)) return theirs;
        if (SameContent(theirs, base)) return mine;
        const auto sameHead = [](const ArgumentItem& a, const ArgumentItem& b) {
            return a.type == b.type && a.value.bytes == b.value.bytes && a.call.size() == b.call.size() && a.index.size() == b.index.size()
                && (a.call.empty() || SameFunction(a.call.front(), b.call.front()));
        };
        if (!sameHead(base, theirs) || !sameHead(base, mine)) {
            Conflict(node, "argument" + place, Described(mine), Described(theirs));
            return theirs;
        }
        ArgumentItem result = theirs;
        if (!base.call.empty()) result.call.front() = Call(base.call.front(), theirs.call.front(), mine.call.front(), node, place);
        if (!base.index.empty())
            result.index.front() = Argument(base.index.front(), theirs.index.front(), mine.index.front(), node, place + "/index");
        return result;
    }
    void Arguments(NodeItem& result, const NodeItem& base, const NodeItem& theirs, const NodeItem& mine, StableId node, const std::string& place) {
        if (base.arguments.size() != theirs.arguments.size() || base.arguments.size() != mine.arguments.size()) {
            if (SameArguments(theirs, base)) result.arguments = mine.arguments;
            else {
                if (!SameArguments(mine, base) && !SameArguments(mine, theirs)) Conflict(node, "arguments" + place, Described(mine), Described(theirs));
                result.arguments = theirs.arguments;
            }
            return;
        }
        result.arguments.clear();
        for (std::size_t i = 0; i < base.arguments.size(); ++i)
            result.arguments.push_back(Argument(base.arguments[i], theirs.arguments[i], mine.arguments[i], node, place + "/" + std::to_string(i)));
    }
    // 参数里的函数调用，三边是同一个函数。
    NodeItem Call(const NodeItem& base, const NodeItem& theirs, const NodeItem& mine, StableId node, const std::string& place) {
        NodeItem result = theirs;
        result.enabled = Quiet(base.enabled, theirs.enabled, mine.enabled);
        Arguments(result, base, theirs, mine, node, place);
        return result;
    }
    // 条件/动作自己的内容，不含下级条目与所在位置。
    NodeItem Node(const NodeItem& base, const NodeItem& theirs, const NodeItem& mine) {
        NodeItem result = Bare(theirs);
        result.enabled = Number(base.enabled, theirs.enabled, mine.enabled, theirs.id, "enabled");
        const bool theirsReplaced = !SameFunction(base, theirs), mineReplaced = !SameFunction(base, mine);
        if (!theirsReplaced && !mineReplaced) {
            Arguments(result, base, theirs, mine, theirs.id, "");
        } else if (!theirsReplaced && SameArguments(theirs, base)) {
            result.type = mine.type; result.name = mine.name; result.arguments = mine.arguments;
        } else if ((mineReplaced || !SameArguments(mine, base)) && !(SameFunction(theirs, mine) && SameArguments(theirs, mine))) {
            Conflict(theirs.id, "function", Described(mine), Described(theirs)); // 函数换了，参数对不上位置，整条以对方为准
        }
        return result;
    }
    static NodeItem Bare(const NodeItem& node) { return {node.id, node.type, node.enabled, node.branch, node.name, node.arguments, {}}; }
};

// ---- 条件/动作树：按编号认条目，新增、删除、挪动和内容分别合并。 ----
struct Flat {
    struct Row { const NodeItem* node = nullptr; StableId parent = 0; };
    const std::vector<NodeItem>& roots;
    std::unordered_map<StableId, Row> rows{};
    std::vector<StableId> order{};

    explicit Flat(const std::vector<NodeItem>& nodes) : roots(nodes) { Add(nodes, 0); }
    void Add(const std::vector<NodeItem>& nodes, StableId parent) {
        for (const auto& node : nodes) {
            if (rows.emplace(node.id, Row{&node, parent}).second) order.push_back(node.id);
            Add(node.children, node.id);
        }
    }
    [[nodiscard]] const Row* Find(StableId id) const {
        const auto found = rows.find(id);
        return found == rows.end() ? nullptr : &found->second;
    }
    [[nodiscard]] const std::vector<NodeItem>* Children(StableId parent) const {
        if (!parent) return &roots;
        const auto* row = Find(parent);
        return row ? &row->node->children : nullptr;
    }
};

class TreeMerge {
public:
    TreeMerge(Merger& merger, const std::vector<NodeItem>& base, const std::vector<NodeItem>& theirs, const std::vector<NodeItem>& mine)
        : merger_(merger), base_(base), theirs_(theirs), mine_(mine) {}

    std::vector<NodeItem> Run() {
        for (const auto id : theirs_.order) if (mine_.Find(id) || !base_.Find(id)) Keep(id);
        for (const auto id : mine_.order) if (!theirs_.Find(id) && !base_.Find(id)) Keep(id);
        KeepChanged(theirs_, mine_, "removedByMe");
        KeepChanged(mine_, theirs_, "removedByOther");
        for (const auto id : kept_) places_.emplace(id, Place(id));
        Untangle();
        for (const auto id : kept_) members_[places_.at(id).parent].push_back(id);
        return Children(0);
    }

private:
    struct At { StableId parent = 0; std::optional<std::int32_t> branch; bool operator==(const At&) const = default; };

    void Keep(StableId id) { if (keptSet_.insert(id).second) kept_.push_back(id); }

    // holder 里还有、另一边删掉的条目：整块删除时看最外面那条，holder 动过这一块就整块留下。
    void KeepChanged(const Flat& holder, const Flat& other, const char* field) {
        std::unordered_map<StableId, bool> changed;
        for (const auto id : holder.order) {
            if (other.Find(id) || !base_.Find(id)) continue;
            StableId top = id;
            while (true) {
                const auto parent = base_.Find(top)->parent;
                if (!parent || other.Find(parent) || !holder.Find(parent)) break;
                top = parent;
            }
            const auto [found, first] = changed.try_emplace(top, false);
            if (first) {
                const auto *now = holder.Find(top), *before = base_.Find(top);
                found->second = now->parent != before->parent || !(*now->node == *before->node);
                if (found->second) merger_.Conflict(top, field, Described(*holder.Find(top)->node), {});
            }
            if (found->second) Keep(id);
        }
    }
    At Place(StableId id) {
        const auto at = [](const Flat::Row* row) { return At{row->parent, row->node->branch}; };
        const auto *base = base_.Find(id), *theirs = theirs_.Find(id), *mine = mine_.Find(id);
        if (!theirs) return at(mine);
        if (!mine || !base || at(mine) == at(base) || at(mine) == at(theirs)) return at(theirs);
        if (at(theirs) == at(base)) return at(mine);
        merger_.Conflict(id, "position", Described(*mine->node), Described(*theirs->node));
        return at(theirs);
    }
    // 两边把两个块互相拖进对方时会围成一圈：圈里由我挪过的那些回到对方的位置，别的挪动照样保留。
    void Untangle() {
        while (true) {
            for (auto& [id, place] : places_)
                if (place.parent && !places_.contains(place.parent)) place = {}; // 上级已经不在，放到最外层也不丢
            const auto circle = Circle();
            if (circle.empty()) return;
            bool moved = false;
            for (const auto id : circle) {
                const auto* row = theirs_.Find(id);
                auto& place = places_.at(id);
                if (!row || At{row->parent, row->node->branch} == place) continue;
                merger_.Conflict(id, "position", Described(*mine_.Find(id)->node), Described(*row->node));
                place = {row->parent, row->node->branch};
                moved = true;
            }
            if (!moved) for (const auto id : circle) places_.at(id) = {}; // 对方的树本身没有圈，走不到这里
        }
    }
    [[nodiscard]] std::vector<StableId> Circle() const {
        std::unordered_map<StableId, int> state; // 1 正在走，2 已确认通到最外层
        for (const auto start : kept_) {
            std::vector<StableId> path;
            for (StableId id = start; id; id = places_.at(id).parent) {
                auto& mark = state[id];
                if (mark == 2) break;
                if (mark == 1) return {std::ranges::find(path, id), path.end()};
                mark = 1;
                path.push_back(id);
            }
            for (const auto id : path) state[id] = 2;
        }
        return {};
    }
    // 同一父级下的先后。对方没有动过共有条目的先后时以我的顺序为主，否则以对方为主，另一边新来的插在它原来的前一条后面。
    std::vector<StableId> Order(StableId parent) {
        const auto listed = [&](const Flat& tree) {
            std::vector<StableId> ids;
            if (const auto* children = tree.Children(parent))
                for (const auto& node : *children)
                    if (const auto found = places_.find(node.id); found != places_.end() && found->second.parent == parent) ids.push_back(node.id);
            return ids;
        };
        const auto base = listed(base_), theirs = listed(theirs_), mine = listed(mine_);
        const bool byTheirs = Reordered(base, theirs);
        auto result = byTheirs ? theirs : mine;
        const auto& others = byTheirs ? mine : theirs;
        std::unordered_set<StableId> present(result.begin(), result.end());
        const std::unordered_set<StableId> known(others.begin(), others.end());
        std::size_t after = 0;
        for (const auto id : others) {
            if (present.contains(id)) {
                after = static_cast<std::size_t>(std::find(result.begin(), result.end(), id) - result.begin()) + 1;
                continue;
            }
            if (byTheirs) while (after < result.size() && !known.contains(result[after])) ++after; // 同一处都有新增时先到的在前
            result.insert(result.begin() + static_cast<std::ptrdiff_t>(after), id);
            present.insert(id);
            ++after;
        }
        if (const auto found = members_.find(parent); found != members_.end())
            for (const auto id : found->second) if (!present.contains(id)) result.push_back(id);
        return result;
    }
    static bool Reordered(const std::vector<StableId>& before, const std::vector<StableId>& after) {
        const std::unordered_set<StableId> old(before.begin(), before.end()), now(after.begin(), after.end());
        std::vector<StableId> a, b;
        for (const auto id : before) if (now.contains(id)) a.push_back(id);
        for (const auto id : after) if (old.contains(id)) b.push_back(id);
        return a != b;
    }
    std::vector<NodeItem> Children(StableId parent) {
        std::vector<NodeItem> result;
        for (const auto id : Order(parent)) {
            const auto *base = base_.Find(id), *theirs = theirs_.Find(id), *mine = mine_.Find(id);
            NodeItem node = !theirs ? Merger::Bare(*mine->node) : !mine || !base ? Merger::Bare(*theirs->node)
                : merger_.Node(*base->node, *theirs->node, *mine->node);
            node.branch = places_.at(id).branch;
            node.children = Children(id);
            result.push_back(std::move(node));
        }
        return result;
    }

    Merger& merger_;
    Flat base_, theirs_, mine_;
    std::vector<StableId> kept_;
    std::unordered_set<StableId> keptSet_;
    std::unordered_map<StableId, At> places_;
    std::unordered_map<StableId, std::vector<StableId>> members_;
};

TriggerItem Merge(Merger& merger, const TriggerItem& base, const TriggerItem& theirs, const TriggerItem& mine) {
    TriggerItem result = theirs;
    result.order = merger.Quiet(base.order, theirs.order, mine.order);
    const auto folder = [](const TriggerItem& item) { return std::pair(item.category, item.rawCategory); };
    if (folder(theirs) == folder(base)) { result.category = mine.category; result.rawCategory = mine.rawCategory; }
    else if (folder(mine) != folder(base) && folder(mine) != folder(theirs)) merger.Conflict(0, "category", {}, {});
    result.name = merger.Text(base.name, theirs.name, mine.name, "name");
    result.description = merger.Lines(base.description, theirs.description, mine.description, "description");
    result.type = merger.Number(base.type, theirs.type, mine.type, 0, "type");
    result.enabled = merger.Number(base.enabled, theirs.enabled, mine.enabled, 0, "enabled");
    result.initiallyClosed = merger.Number(base.initiallyClosed, theirs.initiallyClosed, mine.initiallyClosed, 0, "initiallyClosed");
    result.runOnInit = merger.Number(base.runOnInit, theirs.runOnInit, mine.runOnInit, 0, "runOnInit");
    if (base.customTextFlag == theirs.customTextFlag && base.customTextFlag == mine.customTextFlag) {
        result.customText = merger.Lines(base.customText, theirs.customText, mine.customText, "customText");
        if (theirs.ecas == base.ecas) result.ecas = mine.ecas;
        else if (!(mine.ecas == base.ecas)) result.ecas = TreeMerge(merger, base.ecas, theirs.ecas, mine.ecas).Run();
        return result;
    }
    // 有一边在条件动作与自定义代码之间转换过：内容只能整份取一边。
    const auto same = [](const TriggerItem& a, const TriggerItem& b) {
        return a.customTextFlag == b.customTextFlag && a.customText.bytes == b.customText.bytes && a.ecas == b.ecas;
    };
    if (same(theirs, base)) {
        result.customTextFlag = mine.customTextFlag; result.customText = mine.customText; result.ecas = mine.ecas;
    } else if (!same(mine, base) && !same(mine, theirs)) {
        merger.Conflict(0, "content", {}, {});
    }
    return result;
}
CategoryItem Merge(Merger& merger, const CategoryItem& base, const CategoryItem& theirs, const CategoryItem& mine) {
    CategoryItem result = theirs;
    result.order = merger.Quiet(base.order, theirs.order, mine.order);
    result.number = merger.Quiet(base.number, theirs.number, mine.number);
    result.comment = merger.Quiet(base.comment, theirs.comment, mine.comment);
    result.name = merger.Text(base.name, theirs.name, mine.name, "name");
    return result;
}
VariableItem Merge(Merger& merger, const VariableItem& base, const VariableItem& theirs, const VariableItem& mine) {
    VariableItem result = theirs;
    result.order = merger.Quiet(base.order, theirs.order, mine.order);
    result.unknown = merger.Quiet(base.unknown, theirs.unknown, mine.unknown);
    result.name = merger.Text(base.name, theirs.name, mine.name, "name");
    // 类型、数组、默认值互相制约，一起取一边。
    const auto same = [](const VariableItem& a, const VariableItem& b) {
        return a.typeName.bytes == b.typeName.bytes && a.isArray == b.isArray && a.size == b.size
            && a.hasDefault == b.hasDefault && a.value.bytes == b.value.bytes;
    };
    if (same(theirs, base)) {
        result.typeName = mine.typeName; result.isArray = mine.isArray; result.size = mine.size;
        result.hasDefault = mine.hasDefault; result.value = mine.value;
    } else if (!same(mine, base) && !same(mine, theirs)) {
        merger.Conflict(0, "definition", ShownText(mine.typeName) + " " + ShownText(mine.value), ShownText(theirs.typeName) + " " + ShownText(theirs.value));
    }
    return result;
}
TriggerGlobalsItem Merge(Merger& merger, const TriggerGlobalsItem& base, const TriggerGlobalsItem& theirs, const TriggerGlobalsItem& mine) {
    return {merger.Lines(base.comment, theirs.comment, mine.comment, "comment"), merger.Lines(base.code, theirs.code, mine.code, "code")};
}

template <class Item>
MergedItem MergeDecoded(const ItemKey& key, std::optional<Item> (*decode)(std::string_view),
    const std::string& baseBytes, const std::string& theirsBytes, const std::string& mineBytes) {
    const auto base = decode(baseBytes), theirs = decode(theirsBytes), mine = decode(mineBytes);
    Merger merger{key};
    if (!base || !theirs || !mine) {
        merger.Conflict(0, "content", {}, {});
        return {MakeItemValue(theirsBytes), std::move(merger.conflicts), {}};
    }
    auto merged = Merge(merger, *base, *theirs, *mine);
    return {MakeItemValue(EncodeItem(merged)), std::move(merger.conflicts), {}};
}
} // namespace

MergedItem MergeTriggerSide(const ItemKey& key, const std::string& base, const std::string& theirs, const std::string& mine) {
    switch (key.kind) {
    case ItemKind::Category: return MergeDecoded(key, &DecodeCategoryItem, base, theirs, mine);
    case ItemKind::Variable: return MergeDecoded(key, &DecodeVariableItem, base, theirs, mine);
    case ItemKind::TriggerGlobals: return MergeDecoded(key, &DecodeTriggerGlobalsItem, base, theirs, mine);
    default: return MergeDecoded(key, &DecodeTriggerItem, base, theirs, mine);
    }
}

} // namespace War3Map::Collab
