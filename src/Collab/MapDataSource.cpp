#include "MapItemTable.h"
#include "NameYield.h"
#include "War3MapCore/MapData/PlacementEditing.h"
#include "War3MapCore/Parallel.h"
#include "War3MapCore/Text/TextUtil.h"

#include <algorithm>
#include <set>
#include <unordered_set>

namespace War3Map::Collab {
using namespace Detail;

namespace {
template <class T> constexpr bool kNumbered = Table<T>::kItem != ItemKind::Camera && Table<T>::kItem != ItemKind::Sound;
template <class T> constexpr bool kPlacement = Table<T>::kItem == ItemKind::Unit || Table<T>::kItem == ItemKind::Doodad;

// 每行的活很小，一段一段地分给各个线程。
template <class Function> void ForRows(std::size_t count, Function&& each) {
    constexpr std::size_t kPart = 512;
    ParallelForIndex((count + kPart - 1) / kPart, [&](std::size_t part) {
        for (auto i = part * kPart; i < (std::min)(count, (part + 1) * kPart); ++i) each(i);
    }, count < 2000 ? 1 : 0);
}

template <class T> std::vector<std::string> KeysOf(const std::vector<T>& rows) {
    std::vector<std::string> keys;
    keys.reserve(rows.size());
    for (const auto& row : rows) keys.push_back(MakeMapItemKey(Table<T>::kItem, Table<T>::Id(row)).id);
    // 同一份文件里编号或名称相同的行，按先后另外编号。
    std::unordered_map<std::string_view, std::uint32_t> seen;
    seen.reserve(keys.size());
    std::vector<std::pair<std::size_t, std::uint32_t>> repeated;
    for (std::size_t i = 0; i < keys.size(); ++i) if (const auto repeat = seen[keys[i]]++) repeated.emplace_back(i, repeat);
    seen.clear();
    for (const auto& [i, repeat] : repeated) {
        auto id = Table<T>::Id(rows[i]);
        id.repeat = repeat;
        keys[i] = MakeMapItemKey(Table<T>::kItem, id).id;
    }
    return keys;
}
bool SameMember(const MapDocument& left, const MapDocument& right, MapDataKind kind) {
    const auto &a = left.Member(kind), &b = right.Member(kind);
    return a.state == b.state && std::ranges::equal(a.sources, b.sources, [](const auto& x, const auto& y) { return x.data == y.data; });
}

template <class T> struct RowChange { const ItemKey* key; const ItemValue* value; MapRowId id; std::optional<T> row; };

// 在会话当前的内容上增删改几行。内容本来就是这样时 changed 为 false。
template <class T> Status WriteRows(MapDataEditSession& session, std::span<const RowChange<T>> changes, bool& changed) {
    changed = false;
    const auto map = session.SharedSnapshot();
    const auto* now = Table<T>::Of(*map);
    if (!now && map->Member(Table<T>::kMember).state != MapDataState::Missing)
        return Status::Failure("Collab", "COLLAB_MAP_MEMBER_READ_ONLY", map->Member(Table<T>::kMember).memberName + " 是只能读取的格式。");
    auto file = now ? *now : typename Table<T>::File{};
    auto& rows = Table<T>::Rows(file);
    const auto keys = KeysOf(rows);
    std::unordered_map<std::string_view, std::size_t> index;
    if (changes.size() > 4) for (std::size_t i = 0; i < keys.size(); ++i) index.emplace(keys[i], i);
    const auto find = [&](std::string_view id) {
        if (changes.size() <= 4) return static_cast<std::size_t>(std::ranges::find(keys, id) - keys.begin());
        const auto found = index.find(id);
        return found == index.end() ? keys.size() : found->second;
    };
    const auto before = rows.size();
    std::vector<std::optional<std::uint32_t>> target(before);
    std::vector<char> gone(before), rebuilt(before);
    std::vector<T> added;
    for (const auto& change : changes) {
        const auto at = find(change.key->id);
        if (!change.row) { if (at < before) { gone[at] = 1; changed = true; } continue; }
        changed = true;
        if (at == before) { added.push_back(*change.row); continue; }
        if constexpr (Table<T>::kItem == ItemKind::Text) rows[at].value = change.row->value;
        else {
            if constexpr (kPlacement<T>) rebuilt[at] = rows[at].rawcode != change.row->rawcode; // 换了种类的，对各页面来说是另一个
            rows[at] = *change.row;
        }
    }
    if (!changed) return Status::Ok();
    // 新的一行放在编号比它小的最后一行后面，几台电脑先后收到时排出来的次序相同。按名称分的、共用文字接在末尾。
    std::vector<std::size_t> place(added.size(), before);
    if constexpr (kNumbered<T> && Table<T>::kItem != ItemKind::Text) {
        std::ranges::stable_sort(added, {}, [](const T& row) { return Table<T>::Id(row).number; });
        auto end = before;
        for (auto i = added.size(); i-- > 0;) {
            while (end > 0 && Table<T>::Id(rows[end - 1]).number > Table<T>::Id(added[i]).number) --end;
            place[i] = end;
        }
    }
    std::vector<T> result;
    result.reserve(before + added.size());
    std::size_t next = 0;
    for (std::size_t i = 0; i <= before; ++i) {
        while (next < added.size() && place[next] == i) result.push_back(std::move(added[next++]));
        if (i == before || gone[i]) continue;
        if (!rebuilt[i]) target[i] = static_cast<std::uint32_t>(result.size());
        result.push_back(std::move(rows[i]));
    }
    rows = std::move(result);
    if constexpr (kPlacement<T>) {
        const UnitPlacements* units = nullptr;
        const DoodadPlacements* doodads = nullptr;
        if constexpr (Table<T>::kItem == ItemKind::Unit) units = &file; else doodads = &file;
        if (!now) return session.EditPlacements(units, doodads);
        std::vector<PlacementRowLineage> lineage{{Table<T>::kMember, static_cast<std::uint32_t>(before), static_cast<std::uint32_t>(rows.size()), std::move(target)}};
        return ReplacePlacementRows(session, *map, units, doodads, std::move(lineage));
    } else return Table<T>::Write(session, file);
}
} // namespace

void MapDataSource::Written(MapDataEditSession& session, MapDataKind kind) {
    // 别人的修改不进本机的撤销步骤，也不留着整份前后内容：连着改几个小时会占掉很多内存。
    const auto edit = session.LastEdit();
    (void)session.DetachEditLane(edit);
    if (hooks_.written) hooks_.written(kind);
    session.ForgetEdit(edit);
}

template <class T> void MapDataSource::CollectRows(const MapDocument& map, std::vector<SharedState::LocalEdit>& edits) {
    constexpr auto kind = Table<T>::kItem;
    static const std::vector<T> none;
    const auto* file = Table<T>::Of(map);
    const auto& rows = file ? Table<T>::Rows(*file) : none;
    auto& shelf = Shelf(kind);
    auto keys = KeysOf(rows);
    std::vector<std::uint64_t> hashes(rows.size());
    ForRows(rows.size(), [&](std::size_t i) { hashes[i] = HashRow(rows[i]); });
    // 平时只动几行：前后没变的整段跳过。
    const auto same = [&](std::size_t now, std::size_t old) { return hashes[now] == shelf.hashes[old] && keys[now] == shelf.keys[old]; };
    std::size_t first = 0, last = rows.size(), oldLast = shelf.keys.size();
    while (first < last && first < oldLast && same(first, first)) ++first;
    while (last > first && oldLast > first && same(last - 1, oldLast - 1)) { --last; --oldLast; }

    std::vector<ItemValue> values(last - first);
    std::vector<char> readable(last - first);
    ForRows(values.size(), [&](std::size_t i) {
        values[i] = MakeItemValue(EncodeRow(rows[first + i]));
        readable[i] = ReadableMapItem({kind, keys[first + i]}, values[i]);
    });
    std::unordered_set<std::string_view> present;
    for (std::size_t i = 0; i < values.size(); ++i) {
        const auto& id = keys[first + i];
        present.insert(id);
        const ItemKey key{kind, id};
        if (!readable[i]) { // 打开地图时就读不懂的，两边的文件里都一样；之后又改过的才只留在本机
            if (last_) skipped_.insert(key); else ++unreadable_;
            shelf.known.try_emplace(id);
            continue;
        }
        skipped_.erase(key);
        if (kind == ItemKind::Text) lostTexts_.erase(id);
        auto& known = shelf.known[id];
        if (!SameValue(known, values[i])) edits.push_back({key, known, values[i]});
        known = std::move(values[i]);
    }
    for (auto i = first; i < oldLast; ++i) {
        const auto& id = shelf.keys[i];
        if (present.contains(id)) continue;
        if (kind == ItemKind::Text) { // 共用文字只增不减：别处可能还在用。撤销时退掉的随后放回来，见 RestoreTexts
            if (const auto known = shelf.known.find(id); known != shelf.known.end() && known->second) lostTexts_.insert(id);
            continue;
        }
        const auto known = shelf.known.find(id);
        if (known == shelf.known.end()) continue;
        skipped_.erase({kind, id});
        if (known->second) edits.push_back({{kind, id}, known->second, nullptr});
        shelf.known.erase(known);
    }
    shelf.keys = std::move(keys);
    shelf.hashes = std::move(hashes);
}

void MapDataSource::CollectOptions(const MapDocument& map, std::vector<SharedState::LocalEdit>& edits) {
    const auto& settings = map.Settings();
    if (!settings || !settings->HasClassicLayout()) return;
    const ItemKey key = MakeMapItemKey(ItemKind::MapOptions, {});
    auto& known = Shelf(ItemKind::MapOptions).known[key.id];
    auto value = MakeItemValue(EncodeOptions(*settings));
    if (!ReadableMapItem(key, value)) { if (last_) skipped_.insert(key); else ++unreadable_; return; }
    skipped_.erase(key);
    if (!SameValue(known, value)) edits.push_back({key, known, value});
    known = std::move(value);
}

std::vector<SharedState::LocalEdit> MapDataSource::Collect() {
    std::vector<SharedState::LocalEdit> edits;
    auto* session = hooks_.session ? hooks_.session() : nullptr;
    if (!session) return edits;
    const auto map = session->SharedSnapshot();
    if (map == last_) return edits;
    const auto collect = [&]<class T>(T) { if (!last_ || !SameMember(*map, *last_, Table<T>::kMember)) CollectRows<T>(*map, edits); };
    collect(UnitPlacement{}); collect(DoodadPlacement{}); collect(RegionRecord{}); collect(CameraRecord{}); collect(SoundRecord{}); collect(StringTableEntry{});
    if (!last_ || !SameMember(*map, *last_, MapDataKind::Settings)) CollectOptions(*map, edits);
    last_ = map;
    return edits;
}

Result<std::map<ItemKey, ItemValue>> MapDataSource::Reset() {
    for (auto& shelf : shelves_) shelf = {};
    last_.reset();
    skipped_.clear();
    lostTexts_.clear();
    unreadable_ = 0;
    std::map<ItemKey, ItemValue> items;
    for (auto& edit : Collect()) if (edit.after) items.emplace(std::move(edit.key), std::move(edit.after));
    return Result<std::map<ItemKey, ItemValue>>::Success(std::move(items));
}

template <class T> void MapDataSource::ApplyRows(MapDataEditSession& session, Items items, std::vector<ItemKey>& rejected) {
    std::vector<RowChange<T>> changes;
    for (const auto& [key, value] : items) {
        if (key.kind != Table<T>::kItem) continue;
        const auto id = ItemMapRow(key);
        RowChange<T> change{&key, &value, id.value_or(MapRowId{}), {}};
        if (id && value) change.row = DecodeRow<T>(*value);
        if (!id || (value && !change.row)) { rejected.push_back(key); continue; }
        if (change.row) Table<T>::SetId(*change.row, *id);
        if (value || Table<T>::kItem != ItemKind::Text) changes.push_back(std::move(change));
    }
    // 整批一起写；写不进去时对半分开，直到找出是哪几条。
    const auto write = [&](auto&& self, std::span<const RowChange<T>> part) -> void {
        if (part.empty()) return;
        bool changed = false;
        if (const auto status = WriteRows<T>(session, part, changed); status.Succeeded()) {
            auto& known = Shelf(Table<T>::kItem).known;
            for (const auto& change : part) if (*change.value) known[change.key->id] = *change.value; else known.erase(change.key->id);
            if (changed) Written(session, Table<T>::kMember);
        } else if (part.size() == 1) Refuse(*part.front().key, status, rejected);
        else {
            self(self, part.first(part.size() / 2));
            self(self, part.subspan(part.size() / 2));
        }
    };
    write(write, std::span<const RowChange<T>>(changes));
}

void MapDataSource::Refuse(const ItemKey& key, const Status& status, std::vector<ItemKey>& rejected) {
    problem_ = status.diagnostics.empty() ? std::string{} : status.diagnostics.front().code + " " + status.diagnostics.front().message;
    rejected.push_back(key);
}

void MapDataSource::ApplyOptions(MapDataEditSession& session, Items items, std::vector<ItemKey>& rejected) {
    for (const auto& [key, value] : items) {
        if (key.kind != ItemKind::MapOptions) continue;
        const auto map = session.SharedSnapshot();
        auto settings = map->Settings() && map->Settings()->HasClassicLayout() ? std::optional(*map->Settings()) : std::nullopt;
        if (!value || !settings || !ReadOptions(*value, *settings)) { rejected.push_back(key); continue; }
        const auto revision = session.Revision();
        if (const auto status = session.EditSettings(*settings); !status.Succeeded()) { Refuse(key, status, rejected); continue; }
        Shelf(ItemKind::MapOptions).known[key.id] = value;
        if (session.Revision() != revision) Written(session, MapDataKind::Settings);
    }
}

void MapDataSource::RestoreTexts() {
    auto* session = hooks_.session ? hooks_.session() : nullptr;
    const auto& known = Shelf(ItemKind::Text).known;
    std::vector<std::pair<ItemKey, ItemValue>> items;
    for (const auto& id : std::exchange(lostTexts_, {}))
        if (const auto text = known.find(id); text != known.end() && text->second) items.push_back({{ItemKind::Text, id}, text->second});
    std::vector<ItemKey> rejected;
    if (session && !items.empty()) ApplyRows<StringTableEntry>(*session, items, rejected);
}

std::vector<ItemKey> MapDataSource::Apply(Items items) {
    RestoreTexts();
    std::vector<ItemKey> rejected;
    auto* session = hooks_.session ? hooks_.session() : nullptr;
    if (!session) {
        for (const auto& [key, value] : items) rejected.push_back(key);
        return rejected;
    }
    ApplyOptions(*session, items, rejected);
    ApplyRows<StringTableEntry>(*session, items, rejected);
    ApplyRows<SoundRecord>(*session, items, rejected);
    ApplyRows<RegionRecord>(*session, items, rejected);
    ApplyRows<CameraRecord>(*session, items, rejected);
    ApplyRows<UnitPlacement>(*session, items, rejected);
    ApplyRows<DoodadPlacement>(*session, items, rejected);
    // 玩家与起始位置互相牵着：先删起始位置才能删玩家，先有玩家才能放起始位置。单位写完以后再试一次。
    std::vector<std::pair<ItemKey, ItemValue>> again;
    if (std::ranges::any_of(rejected, [](const auto& key) { return key.kind == ItemKind::MapOptions; }))
        for (const auto& item : items) if ((item.first.kind == ItemKind::MapOptions || item.first.kind == ItemKind::Unit) && std::ranges::find(rejected, item.first) != rejected.end()) again.push_back(item);
    if (!again.empty()) {
        std::erase_if(rejected, [](const auto& key) { return key.kind == ItemKind::MapOptions || key.kind == ItemKind::Unit; });
        ApplyOptions(*session, again, rejected);
        ApplyRows<UnitPlacement>(*session, again, rejected);
    }
    return rejected;
}

template <class T> bool MapDataSource::ArrangeTable(MapDataEditSession& session, std::span<const NamePlan::Arriving> items,
    const NamePlan::Lookup& entries, bool keeper) {
    constexpr auto kind = Table<T>::kItem;
    constexpr bool byName = !kNumbered<T>;
    if (std::ranges::none_of(items, [](const auto& item) { return item.key.kind == kind; })) return false;
    const auto map = session.SharedSnapshot();
    const auto* now = Table<T>::Of(*map);
    if (!now) return false;
    auto file = *now;
    auto& rows = Table<T>::Rows(file);
    const auto keys = KeysOf(rows);
    const auto handle = [](std::string_view name) { return std::string(Table<T>::kPrefix) + Text::ObjectScriptName(name); };

    struct Owner { std::string id, name; T* current = nullptr; const NamePlan::Arriving* arriving = nullptr; bool mine = false, gone = false; };
    std::vector<Owner> named;
    std::unordered_map<std::string_view, std::size_t> at;
    for (std::size_t i = 0; i < rows.size(); ++i) { at.emplace(keys[i], named.size()); named.push_back({keys[i], Table<T>::Name(rows[i]), &rows[i]}); }
    for (const auto& item : items) {
        if (item.key.kind != kind) continue;
        const auto id = ItemMapRow(item.key);
        if (!id) continue;
        const auto found = at.find(item.key.id);
        auto row = item.value ? DecodeRow<T>(*item.value) : std::nullopt;
        if (!row) { if (found != at.end() && !item.value) named[found->second].gone = true; continue; }
        if constexpr (byName) Table<T>::SetId(*row, *id);
        if (found != at.end()) {
            // 两边各自新建了同名的镜头或声音：是两个东西，本机那个换名称。
            const auto* entry = byName ? entries(item.key) : nullptr;
            if (entry && !item.restored && !entry->base && entry->doc && entry->server) named[found->second].mine = true;
            else { named[found->second].name = Table<T>::Name(*row); named[found->second].arriving = &item; continue; }
        }
        named.push_back({item.key.id, Table<T>::Name(*row), nullptr, &item});
    }

    std::vector<NameRow> yielding;
    std::unordered_map<std::string, int> inDocument;
    for (const auto& row : named) {
        std::uint64_t rank = kMine;
        const ItemKey key{kind, row.id};
        if (row.arriving && row.arriving->restored) rank = kRestored;
        else if (const auto* entry = row.mine ? nullptr : entries(key)) {
            const auto& agreed = row.arriving ? entry->server : entry->base;
            if constexpr (byName) { if (agreed) rank = entry->version; }
            else if (const auto known = agreed ? DecodeRow<T>(*agreed) : std::nullopt; known && known->name == row.name) rank = entry->version;
        }
        ItemHash id;
        id.Bytes(row.id);
        auto before = row.current ? handle(Table<T>::Name(*row.current)) : std::string{};
        if (row.current) ++inDocument[before];
        yielding.push_back({id.value, handle(row.name), std::move(before), rank, row.current != nullptr, row.arriving != nullptr,
            row.arriving && row.arriving->restored, row.gone, byName && row.arriving != nullptr});
    }
    const auto numbered = [&](std::size_t index, int number) { return named[index].name + "_" + std::to_string(number); };
    YieldNames(yielding, keeper, [&](std::size_t index, int number) { return handle(numbered(index, number)); });

    bool changed = false;
    std::map<std::string, std::string, std::less<>> words;
    for (std::size_t i = 0; i < named.size(); ++i) {
        auto& row = named[i];
        if (yielding[i].number) {
            auto name = numbered(i, yielding[i].number);
            renamed_.push_back({{kind, row.id}, row.name, name});
            if (row.arriving) names_[row.arriving->key] = name;
            else { Table<T>::Name(*row.current) = name; changed = true; }
        }
        if (row.current && !row.gone && yielding[i].handle != yielding[i].before && inDocument[yielding[i].before] == 1) words.emplace(yielding[i].before, yielding[i].handle);
    }
    if (changed) {
        if (!Table<T>::Write(session, file).Succeeded()) return false;
        Written(session, Table<T>::kMember);
    }
    if (words.empty()) return changed;
    if constexpr (kind == ItemKind::Sound) if (const auto current = session.SharedSnapshot(); const auto* regions = Table<RegionRecord>::Of(*current)) {
        auto following = *regions;
        bool moved = false;
        for (auto& region : following.entries)
            if (const auto to = words.find(region.ambientSound); to != words.end()) { region.ambientSound = to->second; moved = true; }
        if (moved && session.EditRegions(following).Succeeded()) Written(session, MapDataKind::Regions);
    }
    return (hooks_.renameWords && hooks_.renameWords(words)) || changed;
}

bool MapDataSource::ArrangeNames(std::span<const NamePlan::Arriving> items, const NamePlan::Lookup& entries, bool keeper) {
    names_.clear();
    renamed_.clear();
    auto* session = hooks_.session ? hooks_.session() : nullptr;
    if (!session) return false;
    const bool sounds = ArrangeTable<SoundRecord>(*session, items, entries, keeper);
    const bool regions = ArrangeTable<RegionRecord>(*session, items, entries, keeper);
    const bool cameras = ArrangeTable<CameraRecord>(*session, items, entries, keeper);
    return sounds || regions || cameras;
}

ItemValue MapDataSource::Named(const ItemKey& key, const ItemValue& value, const ItemValue&) const {
    const auto renamed = value && key.kind == ItemKind::Region ? names_.find(key) : names_.end();
    if (renamed == names_.end()) return value;
    auto region = DecodeRow<RegionRecord>(*value);
    if (!region) return value;
    region->name = renamed->second;
    return MakeItemValue(EncodeRow(*region));
}

std::vector<ItemKey> MapDataSource::Skipped() const { return {skipped_.begin(), skipped_.end()}; }

} // namespace War3Map::Collab
