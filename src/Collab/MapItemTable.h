#pragma once

#include "ItemHash.h"
#include "MapItemParts.h"
#include "War3MapCore/Collab/MapItems.h"

#include <map>

// 每种地图资料的一张表：在哪个成员里、有哪些行、怎样写回，以及一行与条目内容的互换。
namespace War3Map::Collab::Detail {

struct PartHasher {
    ItemHash& hash;
    template <class T> requires std::is_integral_v<T> || std::is_enum_v<T> void operator()(T value) const { hash.Word(static_cast<std::uint64_t>(value)); }
    void operator()(float value) const { hash.Word(std::bit_cast<std::uint32_t>(value)); }
    void operator()(const std::string& value) const { hash.Bytes(value); }
    template <class Text> void operator()(const Code<Text>& code) const { hash.Bytes(code.value); }
    template <class T, std::size_t Size> void operator()(const std::array<T, Size>& list) const { for (const auto& item : list) (*this)(item); }
    template <class T> void operator()(const std::vector<T>& list) const { hash.Word(list.size()); for (const auto& item : list) (*this)(item); }
    template <class... Parts> void operator()(const Group<Parts...>& group) const { std::apply([&](auto&... part) { ((*this)(part), ...); }, group.parts); }
    void operator()(const RandomUnitConfig& random) const {
        hash.Word(random.index());
        std::visit([&](const auto& part) { if constexpr (!std::is_same_v<std::decay_t<decltype(part)>, std::monostate>) (*this)(part); }, random);
    }
    template <class T> requires requires(const PartHasher& self, const T& item) { Members(self, item); }
    void operator()(const T& item) const { Members(*this, item); }
};

template <class T> const std::map<std::uint32_t, std::string>& Defaults() {
    static const auto defaults = [] {
        std::map<std::uint32_t, std::string> values;
        const T blank{};
        Fields([&](std::uint32_t id, const auto& part) { values.emplace(id, PartBytes(part)); }, blank);
        return values;
    }();
    return defaults;
}
// 与默认值相同的字段不写，内容相同的两行写出来就一定逐字节相同。
template <class T> std::string EncodeRow(const T& row) {
    MapFieldList fields;
    const auto& defaults = Defaults<T>();
    Fields([&](std::uint32_t id, const auto& part) {
        if (auto bytes = PartBytes(part); bytes != defaults.at(id)) fields.emplace_back(id, std::move(bytes));
    }, row);
    return EncodeMapFields(fields);
}
template <class T> std::optional<T> DecodeRow(std::string_view bytes) {
    const auto fields = DecodeMapFields(bytes);
    if (!fields) return std::nullopt;
    T row{};
    bool ok = true;
    auto at = fields->begin();
    Fields([&](std::uint32_t id, auto&& part) {
        if (at == fields->end() || at->first != id) return;
        ok = ReadPart(at->second, part) && ok;
        ++at;
    }, row);
    if (!ok || at != fields->end()) return std::nullopt; // 剩下的是新版本才有的字段
    return row;
}
template <class T> std::uint64_t HashRow(const T& row) {
    ItemHash hash;
    Fields([&](std::uint32_t, const auto& part) { PartHasher{hash}(part); }, row);
    return hash.value;
}

template <class T> struct Table;
template <class Row, class Document, ItemKind Item, MapDataKind Member> struct TableBase {
    using File = Document;
    static constexpr ItemKind kItem = Item;
    static constexpr MapDataKind kMember = Member;
};

template <> struct Table<UnitPlacement> : TableBase<UnitPlacement, UnitPlacements, ItemKind::Unit, MapDataKind::Units> {
    static const File* Of(const MapDocument& map) {
        const auto& file = map.Units();
        return file && IsClassicPlacementVersion(file->version, file->subversion) && file->recordLayout == PlacementRecordLayout::Classic ? &*file : nullptr;
    }
    static auto& Rows(auto& file) { return file.units; }
    static MapRowId Id(const UnitPlacement& row) { return {row.creationId, {}, 0}; }
    static void SetId(UnitPlacement& row, const MapRowId& id) { row.creationId = id.number; }
    static bool Sound(const UnitPlacement& row) { return row.rawcode.size() == 4 && MeasureClassicPlacementAppend(UnitPlacements{}, std::span(&row, 1)).Succeeded(); }
};
template <> struct Table<DoodadPlacement> : TableBase<DoodadPlacement, DoodadPlacements, ItemKind::Doodad, MapDataKind::Doodads> {
    static const File* Of(const MapDocument& map) {
        const auto& file = map.Doodads();
        return file && IsClassicPlacementVersion(file->version, file->subversion) && file->recordLayout == PlacementRecordLayout::Classic && file->specialVersion == 0 ? &*file : nullptr;
    }
    static auto& Rows(auto& file) { return file.doodads; }
    static MapRowId Id(const DoodadPlacement& row) { return {row.creationId, {}, 0}; }
    static void SetId(DoodadPlacement& row, const MapRowId& id) { row.creationId = id.number; }
    static bool Sound(const DoodadPlacement& row) { return row.rawcode.size() == 4 && MeasureClassicPlacementAppend(DoodadPlacements{}, std::span(&row, 1)).Succeeded(); }
};
template <class T> bool Serializable(T file) { return file.Serialize().Succeeded(); }
template <> struct Table<RegionRecord> : TableBase<RegionRecord, RegionsDocument, ItemKind::Region, MapDataKind::Regions> {
    static const File* Of(const MapDocument& map) { return map.Regions() && map.Regions()->version == 5 ? &*map.Regions() : nullptr; }
    static auto& Rows(auto& file) { return file.entries; }
    static MapRowId Id(const RegionRecord& row) { return {row.creationNumber, {}, 0}; }
    static void SetId(RegionRecord& row, const MapRowId& id) { row.creationNumber = id.number; }
    static bool Sound(const RegionRecord& row) { return Serializable(File{5, {row}, {}}); }
    static Status Write(MapDataEditSession& session, const File& file) { return session.EditRegions(file); }
    static constexpr std::string_view kPrefix = "gg_rct_";
    static std::string& Name(RegionRecord& row) { return row.name; }
};
template <> struct Table<CameraRecord> : TableBase<CameraRecord, CamerasDocument, ItemKind::Camera, MapDataKind::Cameras> {
    static const File* Of(const MapDocument& map) {
        return map.Cameras() && map.Cameras()->version == 0 && map.Cameras()->layout == CameraLayout::Classic ? &*map.Cameras() : nullptr;
    }
    static auto& Rows(auto& file) { return file.entries; }
    static MapRowId Id(const CameraRecord& row) { return {0, row.name, 0}; }
    static void SetId(CameraRecord& row, const MapRowId& id) { row.name = id.name; }
    static bool Sound(const CameraRecord& row) { return Serializable(File{0, {row}, {}, CameraLayout::Classic}); }
    static Status Write(MapDataEditSession& session, const File& file) { return session.EditCameras(file); }
    static constexpr std::string_view kPrefix = "gg_cam_";
    static std::string& Name(CameraRecord& row) { return row.name; }
};
template <> struct Table<SoundRecord> : TableBase<SoundRecord, SoundsDocument, ItemKind::Sound, MapDataKind::Sounds> {
    static const File* Of(const MapDocument& map) { return map.Sounds() && map.Sounds()->version == 1 ? &*map.Sounds() : nullptr; }
    static auto& Rows(auto& file) { return file.entries; }
    static MapRowId Id(const SoundRecord& row) { return {0, row.name, 0}; }
    static void SetId(SoundRecord& row, const MapRowId& id) { row.name = id.name; }
    static bool Sound(const SoundRecord& row) { return Serializable(File{1, {row}, {}}); }
    static Status Write(MapDataEditSession& session, const File& file) { return session.EditSounds(file); }
    static constexpr std::string_view kPrefix = "gg_snd_";
    static std::string& Name(SoundRecord& row) { return row.name; }
};
template <> struct Table<StringTableEntry> : TableBase<StringTableEntry, StringTableDocument, ItemKind::Text, MapDataKind::Strings> {
    static const File* Of(const MapDocument& map) { return map.Strings() ? &*map.Strings() : nullptr; }
    static auto& Rows(auto& file) { return file.entries; }
    static MapRowId Id(const StringTableEntry& row) { return {static_cast<std::int32_t>(row.id), {}, 0}; }
    static void SetId(StringTableEntry& row, const MapRowId& id) { row.id = static_cast<std::uint32_t>(id.number); }
    static bool Sound(const StringTableEntry& row) { File file; file.entries.push_back(row); return Serializable(std::move(file)); }
    static Status Write(MapDataEditSession& session, const File& file) { return session.EditStrings(file); }
};

// 内容来自别人的电脑：除了读得懂，还要能写进地图文件。
template <class T> bool SoundRow(const ItemKey& key, std::string_view bytes) {
    auto row = DecodeRow<T>(bytes);
    if (!row || EncodeRow(*row) != bytes) return false;
    Table<T>::SetId(*row, *ItemMapRow(key));
    return Table<T>::Sound(*row);
}

[[nodiscard]] std::string EncodeOptions(const MapSettings& map); // 玩家编号重复或超出范围时为空
[[nodiscard]] bool ReadOptions(std::string_view bytes, MapSettings& map);

} // namespace War3Map::Collab::Detail
