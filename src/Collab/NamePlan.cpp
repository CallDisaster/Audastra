#include "War3MapCore/Collab/TriggerItems.h"

#include "NameYield.h"
#include "TriggerItemText.h"
#include "War3MapCore/Trigger/TriggerDirectory.h"

#include <algorithm>
#include <unordered_map>
#include <unordered_set>

namespace War3Map::Collab {
namespace {
using namespace Trigger;
using Detail::kMine;
using Detail::kRestored;
using Detail::NameOf;
using Detail::RawOf;
using Detail::TextOf;
using Names = std::map<std::string, std::string, std::less<>>;

constexpr std::string_view kVariablePrefix = "udg_", kTriggerPrefix = "gg_trg_", kInitPrefix = "InitTrig_";

void SetText(RawText& text, std::string value) {
    text.text = std::move(value);
    text.originalBytes.clear();
}
// 判断重名、查找引用用的写法：变量就是名称本身；触发器是脚本里的变量名，中文按字节数换算，名称不同也可能相同。
std::string HandleOf(ItemKind kind, const RawText& name) { return kind == ItemKind::Variable ? name.text : TriggerDirectoryEditor::TriggerSymbol(name); }

// 参数里的 value 引用了 uses 中的哪一个；返回新写法。变量也认 udg_ 开头的写法，触发器也认本编辑器旧版本按 UTF-8 换算的写法。
const std::string* UseIn(ItemKind kind, const Names& uses, std::string_view value) {
    const auto find = [&](std::string_view name) { const auto found = uses.find(name); return found == uses.end() ? nullptr : &found->second; };
    if (const auto* exact = find(value)) return exact;
    if (kind == ItemKind::Variable) return value.starts_with(kVariablePrefix) ? find(value.substr(kVariablePrefix.size())) : nullptr;
    if (!value.starts_with(kTriggerPrefix)) return nullptr;
    return find(std::string(kTriggerPrefix) + TriggerDirectoryEditor::ScriptName(value.substr(kTriggerPrefix.size())));
}
// 代码里整个单词相同才换；几个名称一起换，互换名称时不会串。
bool ReplaceWords(std::string& text, const Names& words) {
    const auto letter = [](char byte) {
        const auto code = static_cast<unsigned char>(byte);
        return code >= 0x80 || code == '_' || (code >= '0' && code <= '9') || (code >= 'a' && code <= 'z') || (code >= 'A' && code <= 'Z');
    };
    std::string result;
    std::size_t copied = 0;
    for (std::size_t at = 0; at < text.size();) {
        if (!letter(text[at])) { ++at; continue; }
        auto end = at;
        while (end < text.size() && letter(text[end])) ++end;
        if (const auto found = words.find(std::string_view(text).substr(at, end - at)); found != words.end()) {
            result.append(text, copied, at - copied);
            result += found->second;
            copied = end;
        }
        at = end;
    }
    if (!copied) return false;
    result.append(text, copied);
    text = std::move(result);
    return true;
}
Names CodeWords(ItemKind kind, const Names& uses) {
    Names words;
    for (const auto& [from, to] : uses) {
        if (kind == ItemKind::Variable) { words.emplace(std::string(kVariablePrefix) + from, std::string(kVariablePrefix) + to); continue; }
        words.emplace(from, to);
        words.emplace(std::string(kInitPrefix) + from.substr(kTriggerPrefix.size()), std::string(kInitPrefix) + to.substr(kTriggerPrefix.size()));
    }
    return words;
}
bool ReplaceCode(TriggerDocument& document, const Names& words) {
    bool changed = false;
    const auto code = [&](RawText& text) {
        auto replaced = text.text;
        if (!ReplaceWords(replaced, words)) return;
        SetText(text, std::move(replaced));
        changed = true;
    };
    for (auto& trigger : document.triggers) code(trigger.customText);
    code(document.wct.customCode);
    return changed;
}
bool ReplaceUses(TriggerDocument& document, ItemKind kind, const Names& uses) {
    if (uses.empty()) return false;
    bool changed = false;
    for (auto& argument : document.argumentNodes) {
        if (argument.type != 1 || argument.callEca) continue;
        const auto* to = UseIn(kind, uses, argument.value.text);
        if (!to || *to == argument.value.text) continue;
        SetText(argument.value, *to);
        changed = true;
    }
    return ReplaceCode(document, CodeWords(kind, uses)) || changed;
}
} // namespace

bool RenameScriptWords(TriggerDocument& document, const std::map<std::string, std::string, std::less<>>& words) {
    if (words.empty()) return false;
    bool changed = false;
    for (auto& argument : document.argumentNodes) {
        if (argument.callEca) continue;
        const auto found = words.find(argument.value.text);
        if (found == words.end()) continue;
        SetText(argument.value, found->second);
        changed = true;
    }
    return ReplaceCode(document, words) || changed;
}

void Detail::YieldNames(std::vector<NameRow>& rows, bool keeper, const std::function<std::string(std::size_t, int)>& handleOf) {
    std::unordered_map<std::string, std::vector<std::size_t>> owners; // 写完以后每个名称归谁
    std::unordered_set<std::string> taken;                            // 现在文档里有的名称
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (rows[i].current) taken.insert(rows[i].before);
        if (!rows[i].gone) owners[rows[i].handle].push_back(i);
    }
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (!rows[i].arriving || rows[i].handle == rows[i].before || rows[i].gone) continue;
        const auto shared = rows[i].handle;
        if (owners[shared].size() < 2) continue;
        auto group = owners[shared];
        std::ranges::sort(group, {}, [&](std::size_t index) { return std::pair(rows[index].rank, rows[index].id); });
        auto arriving = UINT64_MAX;
        for (const auto index : group) if (rows[index].arriving) arriving = (std::min)(arriving, rows[index].rank);
        for (std::size_t k = 1; k < group.size(); ++k) {
            auto& row = rows[group[k]];
            if (row.fixed || (row.rank < kMine && !keeper && (row.arriving || row.rank <= arriving))) continue;
            int number = 2;
            auto handle = handleOf(group[k], number);
            while (owners.contains(handle) || taken.contains(handle)) handle = handleOf(group[k], ++number);
            row.number = number;
            std::erase(owners[shared], group[k]);
            owners[handle].push_back(group[k]);
            row.handle = std::move(handle);
        }
    }
}

void NamePlan::Remember(std::span<const SharedState::LocalEdit> edits) {
    std::vector<std::pair<Former*, std::string>> owned;
    for (const auto& edit : edits) {
        if (edit.key.kind != ItemKind::Variable && edit.key.kind != ItemKind::Trigger) continue;
        const auto handle = [&](const ItemValue& value) {
            const auto peeked = value ? NameOf(edit.key, *value) : std::nullopt;
            const auto name = peeked && peeked->type == 0 ? RawOf(peeked->name) : std::nullopt;
            return name ? HandleOf(edit.key.kind, *name) : std::string{};
        };
        auto from = handle(edit.before), to = handle(edit.after);
        if (from == to || to.empty()) continue;
        auto& former = edit.key.kind == ItemKind::Variable ? formerVariables_ : formerTriggers_;
        if (!from.empty()) former.insert_or_assign(std::move(from), ItemStableId(edit.key));
        owned.emplace_back(&former, std::move(to));
    }
    // 旧名称都记完再擦：让出来的名称可能在同一批里就有了新主人，以后写着它的引用指的是新主人。
    for (const auto& [former, name] : owned) former->erase(name);
}

bool NamePlan::Arrange(TriggerDocument& document, std::span<const Arriving> items, const Lookup& entries, bool keeper) {
    names_.clear(); variableUses_.clear(); triggerUses_.clear(); renamed_.clear();
    const bool variables = ArrangeKind(document, ItemKind::Variable, items, entries, keeper);
    const bool triggers = ArrangeKind(document, ItemKind::Trigger, items, entries, keeper);
    // 撤销找回来的内容可能还写着旧名称；别人写完就断线、没来得及跟着改名的，由房主的电脑补上。
    if (keeper || std::ranges::any_of(items, &Arriving::restored)) {
        const auto follow = [&](ItemKind kind, const auto& rows, Former& former, Names& uses) {
            if (former.empty()) return;
            // 写完以后每一行的写法。这一批里正要写进来的也算：旧名称可能刚给了另一个新建的，写着它的引用指的是那一个。
            std::unordered_map<StableId, std::string> now;
            for (const auto& row : rows) {
                if constexpr (requires { row.type; }) if (kind == ItemKind::Trigger && row.type != 0) continue; // 注释条目在脚本里没有名称
                now.emplace(row.id, HandleOf(kind, row.name));
            }
            for (const auto& item : items) {
                if (item.key.kind != kind) continue;
                const auto id = ItemStableId(item.key);
                const auto peeked = item.value ? NameOf(item.key, *item.value) : std::nullopt;
                if (!item.value || (peeked && peeked->type != 0)) { now.erase(id); continue; }
                auto name = peeked ? RawOf(peeked->name) : std::nullopt;
                if (!name) continue;
                if (const auto renamed = names_.find(item.key); renamed != names_.end()) SetText(*name, renamed->second);
                now.insert_or_assign(id, HandleOf(kind, *name));
            }
            for (const auto& [id, name] : now) former.erase(name);
            for (const auto& [name, id] : former) if (const auto found = now.find(id); found != now.end()) uses.emplace(name, found->second);
        };
        follow(ItemKind::Variable, document.variables, formerVariables_, variableUses_);
        follow(ItemKind::Trigger, document.triggers, formerTriggers_, triggerUses_);
    }
    return variables || triggers;
}

bool NamePlan::ArrangeKind(TriggerDocument& document, ItemKind kind, std::span<const Arriving> items, const Lookup& entries, bool keeper) {
    struct Row {
        StableId id = 0;
        RawText name;                       // 写完以后的名称
        std::string handle, before;         // before：现在的写法，不在文档里时为空
        RawText* current = nullptr;         // 文档里的名称
        const Arriving* arriving = nullptr; // 这一批里有它
    };
    if (std::ranges::none_of(items, [kind](const auto& item) { return item.key.kind == kind; })) return false;

    std::vector<Row> rows;
    std::unordered_map<StableId, std::size_t> at;
    const auto present = [&](StableId id, RawText& name) {
        if (!at.emplace(id, rows.size()).second) return;
        rows.push_back({id, name, {}, {}, &name, nullptr});
    };
    if (kind == ItemKind::Variable) for (auto& row : document.variables) present(row.id, row.name);
    else for (auto& row : document.triggers) if (row.type == 0) present(row.id, row.name); // 注释条目在脚本里没有名称

    bool affected = false;
    std::unordered_set<StableId> gone;
    for (const auto& item : items) {
        if (item.key.kind != kind) continue;
        const auto id = ItemStableId(item.key);
        const auto peeked = item.value ? NameOf(item.key, *item.value) : std::nullopt;
        if (!item.value || (peeked && peeked->type != 0)) { gone.insert(id); continue; }
        auto name = peeked ? RawOf(peeked->name) : std::nullopt;
        if (!name) continue; // 写不进去的内容，文档里保持原样
        const auto [found, fresh] = at.emplace(id, rows.size());
        if (fresh) rows.push_back({id, {}, {}, {}, nullptr, nullptr});
        auto& row = rows[found->second];
        affected |= fresh || row.name.text != name->text;
        row.name = std::move(*name);
        row.arriving = &item;
    }
    if (!affected) return false;

    std::unordered_map<std::string, int> inDocument; // 现在文档里每个名称有几个
    for (auto& row : rows) {
        if (row.current) { row.before = HandleOf(kind, *row.current); ++inDocument[row.before]; }
        row.handle = HandleOf(kind, row.name);
    }
    const auto rank = [&](const Row& row) -> std::uint64_t {
        if (row.arriving && row.arriving->restored) return kRestored;
        const auto key = MakeItemKey(kind, row.id);
        const auto* entry = entries(key);
        const auto agreed = !entry ? nullptr : row.arriving ? entry->server : entry->base;
        const auto known = agreed ? NameOf(key, *agreed) : std::nullopt;
        const auto name = known ? RawOf(known->name) : std::nullopt;
        return name && name->text == row.name.text ? entry->version : kMine; // 名称和房间里的不同，就是本机起的
    };
    std::vector<Detail::NameRow> yielding;
    for (const auto& row : rows)
        yielding.push_back({row.id, row.handle, row.before, rank(row), row.current != nullptr, row.arriving != nullptr,
            row.arriving && row.arriving->restored, gone.contains(row.id)});
    const auto numbered = [&](std::size_t index, int number) {
        RawText name = rows[index].name;
        SetText(name, name.text + "_" + std::to_string(number));
        return name;
    };
    Detail::YieldNames(yielding, keeper, [&](std::size_t index, int number) { return HandleOf(kind, numbered(index, number)); });
    auto& restoredUses = kind == ItemKind::Variable ? variableUses_ : triggerUses_;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (!yielding[i].number) continue;
        auto& row = rows[i];
        auto name = numbered(i, yielding[i].number);
        renamed_.push_back({MakeItemKey(kind, row.id), row.name.text, name.text});
        if (row.arriving) names_[row.arriving->key] = name.text;
        if (row.arriving && row.arriving->restored) restoredUses.emplace(row.handle, yielding[i].handle);
        row.name = std::move(name);
        row.handle = std::move(yielding[i].handle);
    }

    Names uses;
    for (const auto& row : rows) {
        if (!row.current || gone.contains(row.id) || row.handle == row.before) continue;
        if (inDocument[row.before] == 1) { // 现在就有两个同名的时，分不清引用属于谁：等造成重名的那台电脑连同引用一起改
            uses.emplace(row.before, row.handle);
            if (kind == ItemKind::Trigger)
                if (auto old = std::string(kTriggerPrefix) + TriggerDirectoryEditor::ScriptName(row.current->text); !inDocument.contains(old)) uses.emplace(std::move(old), row.handle);
        }
    }
    bool changed = ReplaceUses(document, kind, uses);
    for (auto& row : rows) {
        if (!row.current || row.arriving || row.current->text == row.name.text) continue;
        *row.current = std::move(row.name);
        changed = true;
    }
    return changed;
}

ItemValue NamePlan::Named(const ItemKey& key, const ItemValue& value, const ItemValue& current) const {
    if (!value) return value;
    const auto renamed = names_.find(key);
    const auto rename = [&](TextItem& name) {
        if (renamed == names_.end()) return;
        if (auto text = TextOf({renamed->second, name.encoding, {}})) name = std::move(*text);
    };
    if (key.kind == ItemKind::Variable) {
        auto item = renamed == names_.end() ? std::nullopt : DecodeVariableItem(*value);
        if (!item) return value;
        rename(item->name);
        return MakeItemValue(EncodeItem(*item));
    }
    const bool uses = !variableUses_.empty() || !triggerUses_.empty();
    if (key.kind != ItemKind::Trigger || (renamed == names_.end() && !uses)) return value;
    auto item = DecodeTriggerItem(*value);
    if (!item) return value;
    rename(item->name);
    if (uses) {
        // 文档里现在就有的同名引用，指的是占着这个名称的那一个，不动。
        std::unordered_map<StableId, std::string> kept;
        const auto walk = [](auto&& self, auto& nodes, auto&& visit) -> void {
            const auto argument = [&](auto&& again, auto& row) -> void {
                visit(row);
                self(self, row.call, visit);
                for (auto& index : row.index) again(again, index);
            };
            for (auto& node : nodes) {
                for (auto& row : node.arguments) argument(argument, row);
                self(self, node.children, visit);
            }
        };
        const auto now = current ? DecodeTriggerItem(*current) : std::nullopt;
        if (now) walk(walk, now->ecas, [&](const ArgumentItem& row) { if (row.type == 1 && row.call.empty()) kept.emplace(row.id, row.value.bytes); });
        walk(walk, item->ecas, [&](ArgumentItem& row) {
            if (row.type != 1 || !row.call.empty()) return;
            if (const auto old = kept.find(row.id); old != kept.end() && old->second == row.value.bytes) return;
            const auto raw = RawOf(row.value);
            if (!raw) return;
            const auto* to = UseIn(ItemKind::Variable, variableUses_, raw->text);
            if (!to) to = UseIn(ItemKind::Trigger, triggerUses_, raw->text);
            if (auto text = to ? TextOf({*to, row.value.encoding, {}}) : std::nullopt) row.value = std::move(*text);
        });
        if (auto code = now ? std::nullopt : RawOf(item->customText)) { // 整个触发器都是找回来的，里面的代码也是
            const bool variables = ReplaceWords(code->text, CodeWords(ItemKind::Variable, variableUses_));
            const bool triggers = ReplaceWords(code->text, CodeWords(ItemKind::Trigger, triggerUses_));
            if (auto text = variables || triggers ? TextOf({code->text, code->encoding, {}}) : std::nullopt) item->customText = std::move(*text);
        }
    }
    return MakeItemValue(EncodeItem(*item));
}

} // namespace War3Map::Collab
