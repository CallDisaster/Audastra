#include "MapItemTable.h"

#include <algorithm>
#include <charconv>
#include <set>

namespace War3Map::Collab {
using namespace MapData;

namespace {
constexpr std::uint8_t kFormat = 1;
constexpr std::size_t kMaximumName = 512;

void PutNumber(std::string& id, std::uint32_t value) {
    for (int shift = 24; shift >= 0; shift -= 8) id.push_back(static_cast<char>(value >> shift));
}
std::uint32_t NumberAt(std::string_view id, std::size_t at) {
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < 4; ++i) value = value << 8 | static_cast<unsigned char>(id[at + i]);
    return value;
}
bool Named(ItemKind kind) { return kind == ItemKind::Camera || kind == ItemKind::Sound; }

// 两边都改过的字段给人看的内容：文字原样，单个整数写成数字，其余不显示。
std::string Shown(std::string_view bytes) {
    constexpr std::size_t kMaximum = 200;
    if (ItemReader in(bytes); bytes.size() > 1) {
        auto text = std::string(in.Text());
        if (in.Finished() && std::ranges::none_of(text, [](unsigned char code) { return code < 32 && code != '\r' && code != '\n' && code != '\t'; })) {
            if (text.size() <= kMaximum) return text;
            std::size_t end = kMaximum;
            while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) --end;
            return text.substr(0, end) + "…";
        }
    }
    ItemReader in(bytes);
    const auto number = in.Int32();
    return in.Finished() ? std::to_string(number) : std::string{};
}

// 地图设置里逐个玩家的字段只在玩家名单里有这个玩家时才算数；两边一起改名单以后，去掉没有主人的。
void DropStrayPlayers(MapFieldList& fields) {
    std::set<std::uint32_t> players;
    for (const auto& [id, bytes] : fields) {
        std::vector<std::int32_t> numbers;
        if (id == Detail::kPlayerListField && Detail::ReadPart(bytes, numbers))
            for (const auto number : numbers) players.insert(static_cast<std::uint32_t>(number));
    }
    std::erase_if(fields, [&](const auto& field) {
        return field.first >= Detail::kPlayerField && !players.contains((field.first - Detail::kPlayerField) / Detail::kPlayerStride);
    });
}
} // namespace

std::string EncodeMapFields(const MapFieldList& fields) {
    ItemWriter out;
    out.U8(kFormat);
    for (const auto& [id, bytes] : fields) { out.Number(id); out.Text(bytes); }
    return out.Take();
}
std::optional<MapFieldList> DecodeMapFields(std::string_view bytes) {
    ItemReader in(bytes);
    if (in.U8() != kFormat) return std::nullopt;
    MapFieldList fields;
    while (in.Ok() && !in.Finished()) {
        const auto id = in.Number();
        if (id > UINT32_MAX || (!fields.empty() && id <= fields.back().first)) return std::nullopt;
        fields.emplace_back(static_cast<std::uint32_t>(id), std::string(in.Text()));
    }
    if (!in.Finished()) return std::nullopt;
    return fields;
}

ItemKey MakeMapItemKey(ItemKind kind, const MapRowId& row) {
    ItemKey key{kind, {}};
    if (kind == ItemKind::MapOptions) return key;
    if (Named(kind)) {
        key.id = row.name;
        if (row.repeat) key.id.push_back('\0');
    } else PutNumber(key.id, static_cast<std::uint32_t>(row.number));
    if (row.repeat) PutNumber(key.id, row.repeat);
    return key;
}
std::optional<MapRowId> ItemMapRow(const ItemKey& key) {
    MapRowId row;
    if (!IsMapItem(key.kind)) return std::nullopt;
    if (key.kind == ItemKind::MapOptions) return key.id.empty() ? std::optional(row) : std::nullopt;
    if (Named(key.kind)) {
        const auto end = key.id.find('\0');
        row.name = key.id.substr(0, end);
        if (row.name.size() > kMaximumName) return std::nullopt;
        if (end == std::string::npos) return row;
        if (key.id.size() != end + 5) return std::nullopt;
        row.repeat = NumberAt(key.id, end + 1);
    } else {
        if (key.id.size() != 4 && key.id.size() != 8) return std::nullopt;
        row.number = static_cast<std::int32_t>(NumberAt(key.id, 0));
        if (key.id.size() == 4) return row;
        row.repeat = NumberAt(key.id, 4);
    }
    return row.repeat ? std::optional(row) : std::nullopt;
}

std::string MapItemTitle(const ItemKey& key, const ItemValue& value) {
    const auto row = ItemMapRow(key);
    if (!row) return {};
    if (Named(key.kind)) return row->name;
    if (!value) return {};
    if (key.kind == ItemKind::Region) { const auto region = Detail::DecodeRow<RegionRecord>(*value); return region ? region->name : std::string{}; }
    if (key.kind == ItemKind::Unit) { const auto unit = Detail::DecodeRow<UnitPlacement>(*value); return unit ? unit->rawcode : std::string{}; }
    if (key.kind == ItemKind::Doodad) { const auto doodad = Detail::DecodeRow<DoodadPlacement>(*value); return doodad ? doodad->rawcode : std::string{}; }
    return {};
}

std::optional<std::size_t> FindMapRow(const MapDocument& map, const ItemKey& key) {
    const auto id = ItemMapRow(key);
    if (!id) return std::nullopt;
    const auto find = [&]<class T>(T) -> std::optional<std::size_t> {
        const auto* file = Detail::Table<T>::Of(map);
        if (!file) return std::nullopt;
        const auto& rows = Detail::Table<T>::Rows(*file);
        auto skip = id->repeat;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const auto row = Detail::Table<T>::Id(rows[i]);
            if (row.number == id->number && row.name == id->name && skip-- == 0) return i;
        }
        return std::nullopt;
    };
    switch (key.kind) {
    case ItemKind::Unit: return find(UnitPlacement{});
    case ItemKind::Doodad: return find(DoodadPlacement{});
    case ItemKind::Region: return find(RegionRecord{});
    case ItemKind::Camera: return find(CameraRecord{});
    case ItemKind::Sound: return find(SoundRecord{});
    case ItemKind::Text: return find(StringTableEntry{});
    default: return std::nullopt;
    }
}

MergedItem MergeMapSide(const ItemKey& key, const std::string& baseBytes, const std::string& theirsBytes, const std::string& mineBytes) {
    const auto base = DecodeMapFields(baseBytes), theirs = DecodeMapFields(theirsBytes), mine = DecodeMapFields(mineBytes);
    if (!base || !theirs || !mine) return {MakeItemValue(theirsBytes), {{key, 0, "content", {}, {}}}, {}};
    MergedItem result;
    MapFieldList merged;
    auto b = base->begin(), t = theirs->begin(), m = mine->begin();
    const auto take = [](auto& at, const auto& list, std::uint32_t id) -> const std::string* {
        return at != list->end() && at->first == id ? &(at++)->second : nullptr;
    };
    const auto same = [](const std::string* a, const std::string* c) { return a == c || (a && c && *a == *c); };
    while (t != theirs->end() || m != mine->end()) {
        const auto id = (std::min)(t == theirs->end() ? UINT32_MAX : t->first, m == mine->end() ? UINT32_MAX : m->first);
        while (b != base->end() && b->first < id) ++b;
        const auto *old = take(b, base, id), *their = take(t, theirs, id), *own = take(m, mine, id);
        const auto* chosen = same(their, old) ? own : their;
        if (!same(their, old) && !same(own, old) && !same(their, own))
            result.conflicts.push_back({key, 0, "field/" + std::to_string(id), own ? Shown(*own) : std::string{}, their ? Shown(*their) : std::string{}});
        if (chosen) merged.emplace_back(id, *chosen);
    }
    if (key.kind == ItemKind::MapOptions) DropStrayPlayers(merged);
    result.value = MakeItemValue(EncodeMapFields(merged));
    return result;
}

std::optional<MapSettings> RebaseSettings(const MapSettings& base, const MapSettings& theirs, const MapSettings& mine) {
    const auto own = Detail::EncodeOptions(mine);
    auto reached = base;
    if (own.empty() || !Detail::ReadOptions(own, reached)) return std::nullopt;
    const auto wanted = mine.Serialize(), covered = reached.Serialize();
    if (!wanted.Succeeded() || !covered.Succeeded() || *wanted.value != *covered.value) return std::nullopt;
    const auto merged = MergeItems({ItemKind::MapOptions, {}}, MakeItemValue(Detail::EncodeOptions(base)), MakeItemValue(Detail::EncodeOptions(theirs)), MakeItemValue(own));
    auto result = theirs;
    if (!merged.value || !merged.conflicts.empty() || !Detail::ReadOptions(*merged.value, result)) return std::nullopt;
    return result;
}

bool ReadableMapItem(const ItemKey& key, const ItemValue& value) {
    // 新内容接着最大的编号往后排：收下一个特别大的，之后谁都新建不了。
    constexpr std::int32_t kLargestNumber = 1 << 30;
    const auto row = ItemMapRow(key);
    if (!row) return false;
    if (!value) return key.kind != ItemKind::MapOptions;
    if (row->number < 0 || row->number > kLargestNumber) return false;
    switch (key.kind) {
    case ItemKind::Unit: return Detail::SoundRow<UnitPlacement>(key, *value);
    case ItemKind::Doodad: return Detail::SoundRow<DoodadPlacement>(key, *value);
    case ItemKind::Region: return Detail::SoundRow<RegionRecord>(key, *value);
    case ItemKind::Camera: return Detail::SoundRow<CameraRecord>(key, *value);
    case ItemKind::Sound: return Detail::SoundRow<SoundRecord>(key, *value);
    case ItemKind::Text: return Detail::SoundRow<StringTableEntry>(key, *value);
    case ItemKind::MapOptions: {
        MapSettings settings;
        if (!Detail::ReadOptions(*value, settings) || Detail::EncodeOptions(settings) != *value) return false;
        settings.formatVersion = 31; // 字段最全的一种；是否适合本机这张地图，写入时再看
        if (!settings.custom) settings.custom.emplace();
        return settings.Serialize().Succeeded();
    }
    default: return false;
    }
}

namespace Detail {
namespace {
const std::map<std::uint32_t, std::string>& OptionDefaults() { // 玩家的字段记在 kPlayerField + 字段号
    static const auto defaults = [] {
        std::map<std::uint32_t, std::string> values;
        const MapSettings blank;
        const MapCustomSettings custom;
        const MapPlayerSettings player;
        OptionFields([&](std::uint32_t id, const auto& part) { values.emplace(id, PartBytes(part)); }, blank);
        CustomFields([&](std::uint32_t id, const auto& part) { values.emplace(id, PartBytes(part)); }, custom);
        PlayerFields([&](std::uint32_t id, const auto& part) { values.emplace(kPlayerField + id, PartBytes(part)); }, player);
        return values;
    }();
    return defaults;
}
} // namespace

std::string EncodeOptions(const MapSettings& map) {
    MapFieldList fields;
    const auto put = [&](std::uint32_t id, std::uint32_t like, const auto& part) {
        if (auto bytes = PartBytes(part); bytes != OptionDefaults().at(like)) fields.emplace_back(id, std::move(bytes));
    };
    OptionFields([&](std::uint32_t id, const auto& part) { put(id, id, part); }, map);
    if (map.custom) CustomFields([&](std::uint32_t id, const auto& part) { put(id, id, part); }, *map.custom);
    std::vector<std::int32_t> numbers;
    std::set<std::int32_t> seen;
    for (const auto& player : map.players) {
        numbers.push_back(player.number);
        if (player.number < 0 || player.number > kMaximumPlayer || !seen.insert(player.number).second) return {};
        const auto first = kPlayerField + static_cast<std::uint32_t>(player.number) * kPlayerStride;
        PlayerFields([&](std::uint32_t id, const auto& part) { put(first + id, kPlayerField + id, part); }, player);
    }
    if (!numbers.empty()) fields.emplace_back(kPlayerListField, PartBytes(numbers));
    for (std::uint32_t bit = 0; bit < 32; ++bit) if (map.flags >> bit & 1u) fields.emplace_back(kFlagField + bit, PartBytes(true));
    std::ranges::sort(fields, {}, &MapFieldList::value_type::first);
    return EncodeMapFields(fields);
}

bool ReadOptions(std::string_view bytes, MapSettings& map) {
    const auto fields = DecodeMapFields(bytes);
    if (!fields) return false;
    std::map<std::uint32_t, std::string_view> incoming;
    for (const auto& [id, value] : *fields) incoming.emplace(id, value);
    bool ok = true;
    const auto take = [&](std::uint32_t id, std::string_view missing, auto&& part) {
        const auto found = incoming.find(id);
        ok = ReadPart(found == incoming.end() ? missing : found->second, part) && ok;
        if (found != incoming.end()) incoming.erase(found);
    };
    const auto option = [&](std::uint32_t id, auto&& part) { take(id, OptionDefaults().at(id), part); };
    OptionFields(option, map);
    const bool custom = std::ranges::any_of(incoming, [](const auto& field) { return field.first >= 26 && field.first <= 29; });
    if (custom && !map.custom && !map.AdoptEmptyCustomTables()) {
        if (!map.UnknownTail().empty()) return false;
        map.custom.emplace();
    }
    if (map.custom) CustomFields(option, *map.custom);
    std::vector<std::int32_t> numbers;
    take(kPlayerListField, PartBytes(numbers), numbers);
    std::set<std::int32_t> seen;
    std::vector<MapPlayerSettings> players;
    for (const auto number : numbers) {
        if (number < 0 || number > kMaximumPlayer || !seen.insert(number).second) return false;
        auto& player = players.emplace_back();
        player.number = number;
        const auto first = kPlayerField + static_cast<std::uint32_t>(number) * kPlayerStride;
        PlayerFields([&](std::uint32_t id, auto&& part) { take(first + id, OptionDefaults().at(kPlayerField + id), part); }, player);
    }
    map.players = std::move(players);
    map.flags = 0;
    for (std::uint32_t bit = 0; bit < 32; ++bit) {
        bool set = false;
        take(kFlagField + bit, PartBytes(false), set);
        if (set) map.flags |= 1u << bit;
    }
    return ok && incoming.empty();
}
} // namespace Detail

} // namespace War3Map::Collab
