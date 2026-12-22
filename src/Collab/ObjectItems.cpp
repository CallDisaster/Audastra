#include "War3MapCore/Collab/ObjectItems.h"

#include "ItemHash.h"
#include "War3MapCore/Collab/ItemBytes.h"
#include "War3MapCore/Parallel.h"

#include <algorithm>
#include <bit>
#include <tuple>

namespace War3Map::Collab {
namespace {
using namespace ObjectData;
constexpr std::uint8_t kFormat = 1;

auto Address(const ModificationKey& key) { return std::tie(key.fieldId, key.level, key.dataIndex, key.variation); }

void Put(ItemWriter& out, const Value& value) {
    out.U8(static_cast<std::uint8_t>(value.index()));
    std::visit([&](const auto& part) {
        using T = std::decay_t<decltype(part)>;
        if constexpr (std::is_same_v<T, std::int32_t>) out.Signed(part);
        else if constexpr (std::is_same_v<T, float>) out.Number(std::bit_cast<std::uint32_t>(part));
        else if constexpr (std::is_same_v<T, std::string>) out.Text(part);
        else if constexpr (std::is_same_v<T, bool>) out.Flag(part);
        else if constexpr (std::is_same_v<T, RawcodeListValue>) {
            out.Number(part.values.size());
            for (const auto& item : part.values) out.Text(item);
        } else if constexpr (std::is_same_v<T, UnknownBytesValue>) {
            out.Text({reinterpret_cast<const char*>(part.bytes.data()), part.bytes.size()});
        } else out.Text(part.value);
    }, value);
}
Value GetValue(ItemReader& in) {
    const auto text = [&] { return std::string(in.Text()); };
    switch (in.U8()) {
    case 0: return in.Int32();
    case 1: {
        const auto bits = in.Number();
        if (bits > UINT32_MAX) in.Fail();
        return std::bit_cast<float>(static_cast<std::uint32_t>(bits));
    }
    case 2: return text();
    case 3: return in.Flag();
    case 4: return RawcodeValue{text()};
    case 5: {
        RawcodeListValue list;
        for (auto count = in.Count(); count && in.Ok(); --count) list.values.push_back(text());
        return list;
    }
    case 6: return EnumValue{text()};
    case 7: return AssetPathValue{text()};
    case 8: return LocalizedStringValue{text()};
    case 9: {
        const auto bytes = in.Text();
        const auto* first = reinterpret_cast<const std::byte*>(bytes.data());
        return UnknownBytesValue{std::vector<std::byte>(first, first + bytes.size())};
    }
    default: in.Fail(); return std::int32_t{0};
    }
}
void Put(ItemWriter& out, const std::optional<std::uint32_t>& value) { out.Number(value ? std::uint64_t{*value} + 1 : 0); }
std::optional<std::uint32_t> GetIndex(ItemReader& in) {
    const auto value = in.Number();
    if (value > std::uint64_t{UINT32_MAX} + 1) in.Fail();
    return value ? std::optional(static_cast<std::uint32_t>(value - 1)) : std::nullopt;
}

// 文字类的值在文件里都是同一种写法，读回来只剩普通文字；刚改过的和刚读进来的要比得出相同。
Value Plain(const Value& value) {
    return std::visit([&](const auto& part) -> Value {
        using T = std::decay_t<decltype(part)>;
        if constexpr (std::is_same_v<T, RawcodeValue> || std::is_same_v<T, EnumValue> || std::is_same_v<T, AssetPathValue> || std::is_same_v<T, LocalizedStringValue>)
            return part.value;
        else return part;
    }, value);
}
ItemValue Capture(const ObjectRecord& record) {
    ObjectItem item;
    item.parent = record.parentRawcode;
    for (const auto& field : record.modifications) item.fields.push_back({field.key, Plain(field.value), field.valueWasOpaque});
    std::stable_sort(item.fields.begin(), item.fields.end(), [](const auto& a, const auto& b) { return Address(a.key) < Address(b.key); });
    return MakeItemValue(EncodeItem(item));
}
std::uint64_t HashOf(const ObjectRecord& record) {
    Detail::ItemHash hash;
    hash.Bytes(record.parentRawcode.value_or(std::string{}));
    for (const auto& field : record.modifications) {
        hash.Bytes(field.key.fieldId);
        hash.Pair(static_cast<std::int32_t>(field.key.level.value_or(UINT32_MAX)), static_cast<std::int32_t>(field.key.dataIndex.value_or(UINT32_MAX)));
        hash.Pair(static_cast<std::int32_t>(field.key.variation.value_or(UINT32_MAX)), static_cast<std::int32_t>(field.value.index() * 2 + field.valueWasOpaque));
        std::visit([&](const auto& part) {
            using T = std::decay_t<decltype(part)>;
            if constexpr (std::is_same_v<T, std::int32_t>) hash.Word(static_cast<std::uint32_t>(part));
            else if constexpr (std::is_same_v<T, float>) hash.Word(std::bit_cast<std::uint32_t>(part));
            else if constexpr (std::is_same_v<T, std::string>) hash.Bytes(part);
            else if constexpr (std::is_same_v<T, bool>) hash.Word(part);
            else if constexpr (std::is_same_v<T, RawcodeListValue>) { hash.Word(part.values.size()); for (const auto& item : part.values) hash.Bytes(item); }
            else if constexpr (std::is_same_v<T, UnknownBytesValue>) hash.Bytes({reinterpret_cast<const char*>(part.bytes.data()), part.bytes.size()});
            else hash.Bytes(part.value);
        }, field.value);
    }
    return hash.value | 1;
}
const ObjectFieldItem* Find(const ObjectItem& item, const ModificationKey& key) {
    const auto found = std::find_if(item.fields.begin(), item.fields.end(), [&](const auto& field) { return field.key == key; });
    return found == item.fields.end() ? nullptr : &*found;
}

// 把一个物体改成条目的内容；只动不同的字段。
bool Write(LniObjectDocument& document, const ObjectKey& key, const ObjectItem& item) {
    const auto* record = document.FindObject(key);
    if (record && record->parentRawcode != item.parent) { // 删掉后用同一编号重建过，底子不同
        if (!document.RemoveSharedObject(key).Succeeded()) return false;
        record = nullptr;
    }
    if (!record) {
        if (std::any_of(item.fields.begin(), item.fields.end(), [](const auto& field) { return field.opaque; })) return false;
        const auto added = item.parent ? document.AddObject(key.rawcode, *item.parent) : document.AddOriginalObject(key.rawcode);
        if (!added.Succeeded()) return false;
        if (item.parent) document.MarkCreated(key.rawcode);
        record = document.FindObject(key);
    }
    std::vector<ModificationKey> removed;
    for (const auto& field : record->modifications) {
        const auto* wanted = Find(item, field.key);
        if (!wanted) {
            if (field.valueWasOpaque) return false;
            removed.push_back(field.key);
        }
    }
    std::vector<const ObjectFieldItem*> changed;
    for (const auto& field : item.fields) {
        const auto existing = std::find_if(record->modifications.begin(), record->modifications.end(), [&](const auto& row) { return row.key == field.key; });
        const bool present = existing != record->modifications.end();
        if (field.opaque || (present && existing->valueWasOpaque)) {
            if (!present || existing->valueWasOpaque != field.opaque || !(Plain(existing->value) == field.value)) return false;
            continue;
        }
        if (!present || !(Plain(existing->value) == field.value)) changed.push_back(&field);
    }
    for (const auto& field : removed) {
        if (!document.RemoveModification(key, field).Succeeded()) return false;
        document.MarkAppearanceFieldEdited(key.rawcode, field);
    }
    for (const auto* field : changed) {
        if (!document.SetModification(key, field->key, field->value).Succeeded()) return false;
        document.MarkAppearanceFieldEdited(key.rawcode, field->key);
    }
    return true;
}
} // namespace

ItemKey MakeObjectItemKey(const ObjectKey& key) { return {ItemKind::Object, std::string(1, static_cast<char>(key.type)) + key.rawcode}; }
std::optional<ObjectKey> ItemObjectKey(const ItemKey& key) {
    if (key.kind != ItemKind::Object || key.id.size() != 5 || static_cast<unsigned char>(key.id[0]) >= ObjectSource::kTypes) return std::nullopt;
    return ObjectKey{static_cast<ObjectType>(key.id[0]), key.id.substr(1)};
}

std::string EncodeItem(const ObjectItem& item) {
    ItemWriter out;
    out.U8(kFormat);
    out.Flag(item.parent.has_value());
    if (item.parent) out.Text(*item.parent);
    out.Number(item.fields.size());
    for (const auto& field : item.fields) {
        out.Text(field.key.fieldId); Put(out, field.key.level); Put(out, field.key.dataIndex); Put(out, field.key.variation);
        out.Flag(field.opaque); Put(out, field.value);
    }
    return out.Take();
}
std::optional<ObjectItem> DecodeObjectItem(std::string_view bytes) {
    ItemReader in(bytes);
    ObjectItem item;
    if (in.U8() != kFormat) return std::nullopt;
    if (in.Flag()) item.parent = std::string(in.Text(4));
    for (auto count = in.Count(7); count && in.Ok(); --count) {
        ObjectFieldItem field;
        field.key.fieldId = std::string(in.Text(64)); field.key.level = GetIndex(in); field.key.dataIndex = GetIndex(in); field.key.variation = GetIndex(in);
        field.opaque = in.Flag(); field.value = GetValue(in);
        item.fields.push_back(std::move(field));
    }
    if (!in.Finished()) return std::nullopt;
    return item;
}

MergedItem MergeObjectSide(const ItemKey& key, const std::string& baseBytes, const std::string& theirsBytes, const std::string& mineBytes) {
    const auto base = DecodeObjectItem(baseBytes), theirs = DecodeObjectItem(theirsBytes), mine = DecodeObjectItem(mineBytes);
    if (!base || !theirs || !mine || base->parent != theirs->parent || base->parent != mine->parent)
        return {MakeItemValue(theirsBytes), {{key, 0, "content", {}, {}}}, {}};
    MergedItem result;
    ObjectItem merged;
    merged.parent = theirs->parent;
    std::vector<ModificationKey> keys;
    for (const auto* side : {&*theirs, &*mine}) for (const auto& field : side->fields) keys.push_back(field.key);
    std::sort(keys.begin(), keys.end(), [](const auto& a, const auto& b) { return Address(a) < Address(b); });
    keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
    const auto same = [](const ObjectFieldItem* a, const ObjectFieldItem* b) { return a == b || (a && b && a->value == b->value); };
    for (const auto& field : keys) {
        const auto *old = Find(*base, field), *their = Find(*theirs, field), *own = Find(*mine, field);
        const auto* chosen = same(their, old) ? own : their;
        if (!same(their, old) && !same(own, old) && !same(their, own))
            result.conflicts.push_back({key, 0, "field/" + field.fieldId + "/" + std::to_string(field.level.value_or(0)),
                own ? ValueToDisplayString(own->value) : std::string{}, their ? ValueToDisplayString(their->value) : std::string{}});
        if (chosen) merged.fields.push_back(*chosen);
    }
    result.value = MakeItemValue(EncodeItem(merged));
    return result;
}

Result<std::map<ItemKey, ItemValue>> ObjectSource::Reset() {
    for (auto& known : known_) known.clear();
    touched_.fill(true);
    written_ = {};
    std::map<ItemKey, ItemValue> items;
    for (auto& edit : Collect()) if (edit.after) items.emplace(std::move(edit.key), std::move(edit.after));
    return Result<std::map<ItemKey, ItemValue>>::Success(std::move(items));
}

std::vector<SharedState::LocalEdit> ObjectSource::Collect() {
    std::vector<SharedState::LocalEdit> edits;
    for (std::size_t index = 0; index < kTypes; ++index) {
        if (!std::exchange(touched_[index], false)) continue;
        const auto* document = document_(static_cast<ObjectType>(index));
        if (!document) continue;
        auto& known = known_[index];
        const auto objects = document->Objects();
        struct Row { std::uint64_t hash = 0; ItemValue value; Known* known = nullptr; };
        std::vector<Row> rows(objects.size());
        std::set<std::string_view> present;
        for (std::size_t i = 0; i < objects.size(); ++i) {
            present.insert(objects[i].key.rawcode);
            rows[i].known = &known[objects[i].key.rawcode];
        }
        ParallelForIndex(objects.size(), [&](std::size_t i) {
            rows[i].hash = HashOf(objects[i]);
            if (!rows[i].known->value || rows[i].known->hash != rows[i].hash) rows[i].value = Capture(objects[i]);
        }, objects.size() < 500 ? 1 : 0);
        for (std::size_t i = 0; i < objects.size(); ++i) {
            if (!rows[i].value) continue;
            auto& entry = *rows[i].known;
            entry.hash = rows[i].hash;
            if (!SameValue(entry.value, rows[i].value)) edits.push_back({MakeObjectItemKey(objects[i].key), entry.value, rows[i].value});
            entry.value = std::move(rows[i].value);
        }
        for (auto entry = known.begin(); entry != known.end();) {
            if (present.contains(entry->first)) { ++entry; continue; }
            if (entry->second.value) edits.push_back({MakeObjectItemKey({static_cast<ObjectType>(index), entry->first}), entry->second.value, nullptr});
            entry = known.erase(entry);
        }
    }
    return edits;
}

std::vector<ItemKey> ObjectSource::Apply(Items items) {
    std::vector<ItemKey> rejected;
    std::array<std::vector<std::pair<ObjectKey, const ItemValue*>>, kTypes> perType;
    for (const auto& [key, value] : items) {
        const auto object = ItemObjectKey(key);
        if (object && document_(object->type)) perType[static_cast<std::size_t>(object->type)].emplace_back(*object, &value);
        else rejected.push_back(key);
    }
    for (std::size_t index = 0; index < kTypes; ++index) {
        auto& writes = perType[index];
        if (writes.empty()) continue;
        auto& document = *document_(static_cast<ObjectType>(index));
        const auto before = document;
        const auto write = [&](const ObjectKey& key, const ItemValue& value) {
            if (!value) return !document.FindObject(key) || document.RemoveSharedObject(key).Succeeded();
            const auto item = DecodeObjectItem(*value);
            return item && Write(document, key, *item);
        };
        // 有一个物体写到一半失败时，从头重来并跳过它：别的照常生效，它保持原样。
        for (bool again = true; again;) {
            again = false;
            for (auto entry = writes.begin(); entry != writes.end(); ++entry) {
                if (write(entry->first, *entry->second)) continue;
                rejected.push_back(MakeObjectItemKey(entry->first));
                writes.erase(entry);
                document = before;
                again = !writes.empty();
                break;
            }
        }
        for (const auto& [key, value] : writes) {
            if (*value) known_[index][key.rawcode] = {0, *value}; else known_[index].erase(key.rawcode);
        }
        if (!writes.empty()) touched_[index] = written_[index] = true;
    }
    return rejected;
}

} // namespace War3Map::Collab
