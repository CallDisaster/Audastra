#pragma once

#include "War3MapCore/Collab/ItemBytes.h"
#include "War3MapCore/MapData/MapDataEditSession.h"

#include <array>
#include <bit>
#include <cmath>
#include <concepts>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

// 地图资料里各种记录有哪些字段、每个字段怎么写成字节。写和读共用同一份清单，不会对不上。
namespace War3Map::Collab::Detail {
using namespace MapData;

template <class T, class Record> concept Is = std::same_as<std::remove_const_t<T>, Record>;

// 四字码与普通文字在内存里都是字符串，写法不同：四字码必须正好四个字节。
template <class Text> struct Code { Text& value; };
template <class Text> Code(Text&) -> Code<Text>;

// 组合字段：一起改、一起算一处。
template <class... Parts> struct Group { std::tuple<Parts&...> parts; };
template <class... Parts> Group<Parts...> Together(Parts&... parts) { return {std::tie(parts...)}; }

template <class F, Is<PlacementItemChoice> T> void Members(F&& f, T& item) { f(Code(item.rawcode)); f(item.chance); }
template <class F, Is<PlacementItemSet> T> void Members(F&& f, T& item) { f(item.items); }
template <class F, Is<PlacementInventoryItem> T> void Members(F&& f, T& item) { f(item.slot); f(Code(item.rawcode)); }
template <class F, Is<PlacementAbility> T> void Members(F&& f, T& item) { f(Code(item.rawcode)); f(item.autocast); f(item.level); }
template <class F, Is<RandomUnset> T> void Members(F&& f, T& item) { f(item.mode); }
template <class F, Is<RandomAnyUnit> T> void Members(F&& f, T& item) { f(item.level); f(item.itemClass); }
template <class F, Is<RandomGlobalTable> T> void Members(F&& f, T& item) { f(item.tableId); f(item.column); }
template <class F, Is<RandomCustomTable> T> void Members(F&& f, T& item) { f(item.choices); }
template <class F, Is<SettingsColor> T> void Members(F&& f, T& item) { f(item.blue); f(item.green); f(item.red); f(item.alpha); }
template <class F, Is<MapForceSettings> T> void Members(F&& f, T& item) { f(item.flags); f(item.playerMask); f(item.name); }
template <class F, Is<MapUpgradeAvailability> T> void Members(F&& f, T& item) { f(item.playerMask); f(item.id); f(item.level); f(item.availability); }
template <class F, Is<MapTechRestriction> T> void Members(F&& f, T& item) { f(item.playerMask); f(item.id); }
template <class F, Is<MapRandomUnitRow> T> void Members(F&& f, T& item) { f(item.chance); f(item.ids); }
template <class F, Is<MapRandomUnitTable> T> void Members(F&& f, T& item) { f(item.number); f(item.name); f(item.columnTypes); f(item.rows); }
template <class F, Is<MapRandomItem> T> void Members(F&& f, T& item) { f(item.chance); f(item.id); }
template <class F, Is<MapRandomItemTable> T> void Members(F&& f, T& item) { f(item.number); f(item.name); f(item.sets); }

struct PartWriter {
    ItemWriter& out;
    void operator()(bool value) const { out.Flag(value); }
    void operator()(std::uint8_t value) const { out.U8(value); }
    void operator()(std::byte value) const { out.U8(std::to_integer<std::uint8_t>(value)); }
    void operator()(std::int32_t value) const { out.Signed(value); }
    void operator()(std::uint32_t value) const { out.Number(value); }
    void operator()(float value) const {
        const auto bits = std::bit_cast<std::uint32_t>(value);
        for (int shift = 0; shift < 32; shift += 8) out.U8(static_cast<std::uint8_t>(bits >> shift));
    }
    void operator()(const std::string& value) const { out.Text(value); }
    template <class Text> void operator()(const Code<Text>& code) const { out.Text(code.value); }
    template <class T, std::size_t Size> void operator()(const std::array<T, Size>& list) const { for (const auto& item : list) (*this)(item); }
    template <class T> void operator()(const std::vector<T>& list) const { out.Number(list.size()); for (const auto& item : list) (*this)(item); }
    template <class... Parts> void operator()(const Group<Parts...>& group) const { std::apply([&](auto&... part) { ((*this)(part), ...); }, group.parts); }
    void operator()(const RandomUnitConfig& random) const {
        out.U8(static_cast<std::uint8_t>(random.index()));
        std::visit([&](const auto& part) { (*this)(part); }, random);
    }
    template <class T> requires requires(const PartWriter& self, const T& item) { Members(self, item); }
    void operator()(const T& item) const { Members(*this, item); }
};

// 内容来自别人的电脑：小数必须是有限值，四字码正好四个字节，文字里不能有 NUL，写进地图文件时才不会被拒绝。
struct PartReader {
    ItemReader& in;
    static constexpr std::size_t kText = 1024u * 1024u;
    void operator()(bool& value) const { value = in.Flag(); }
    void operator()(std::uint8_t& value) const { value = in.U8(); }
    void operator()(std::byte& value) const { value = static_cast<std::byte>(in.U8()); }
    void operator()(std::int32_t& value) const { value = in.Int32(); }
    void operator()(std::uint32_t& value) const {
        const auto number = in.Number();
        if (number > UINT32_MAX) in.Fail();
        value = static_cast<std::uint32_t>(number);
    }
    void operator()(float& value) const {
        std::uint32_t bits = 0;
        for (int shift = 0; shift < 32; shift += 8) bits |= static_cast<std::uint32_t>(in.U8()) << shift;
        value = std::bit_cast<float>(bits);
        if (!std::isfinite(value)) { in.Fail(); value = 0; }
    }
    void operator()(std::string& value) const {
        value = std::string(in.Text(kText));
        if (value.find('\0') != std::string::npos) in.Fail();
    }
    template <class Text> void operator()(const Code<Text>& code) const {
        code.value = std::string(in.Text(4));
        if (code.value.size() != 4) in.Fail();
    }
    template <class T, std::size_t Size> void operator()(std::array<T, Size>& list) const { for (auto& item : list) (*this)(item); }
    template <class T> void operator()(std::vector<T>& list) const {
        list.clear();
        for (auto count = in.Count(); count && in.Ok(); --count) (*this)(list.emplace_back());
    }
    template <class... Parts> void operator()(const Group<Parts...>& group) const { std::apply([&](auto&... part) { ((*this)(part), ...); }, group.parts); }
    void operator()(RandomUnitConfig& random) const {
        const auto read = [&]<class T>(T) { T part; (*this)(part); random = std::move(part); };
        switch (in.U8()) {
        case 0: read(RandomUnset{}); break;
        case 1: read(RandomAnyUnit{}); break;
        case 2: read(RandomGlobalTable{}); break;
        case 3: read(RandomCustomTable{}); break;
        default: in.Fail();
        }
    }
    template <class T> requires requires(const PartReader& self, T& item) { Members(self, item); }
    void operator()(T& item) const { Members(*this, item); }
};

// 各种记录的字段。f(编号, 内容)；编号写给别人的电脑看，定下以后不能改。创建编号、镜头和声音的名称、文字编号在键里，不算字段。
template <class F, class T> void TransformFields(F&& f, T& row) {
    f(1u, Code(row.rawcode)); f(2u, row.variation); f(3u, row.position); f(4u, row.rotation); f(5u, row.scale);
}
template <class F, Is<UnitPlacement> T> void Fields(F&& f, T& row) {
    TransformFields(f, row);
    f(7u, row.flags); f(8u, row.owner); f(9u, row.unknownOwnerBytes); f(10u, row.hitPoints); f(11u, row.mana);
    f(12u, Together(row.droppedItemTable, row.itemSets)); f(13u, row.gold); f(14u, row.targetAcquisition); f(15u, row.heroLevel);
    f(16u, Together(row.heroStrength, row.heroAgility, row.heroIntelligence)); f(17u, row.inventory); f(18u, row.abilities);
    f(19u, row.random); f(20u, row.teamColor); f(21u, row.waygateRegionId);
}
template <class F, Is<DoodadPlacement> T> void Fields(F&& f, T& row) {
    TransformFields(f, row);
    f(7u, row.flags); f(10u, row.lifePercent); f(12u, Together(row.droppedItemTable, row.itemSets));
}
template <class F, Is<RegionRecord> T> void Fields(F&& f, T& row) {
    f(1u, Together(row.left, row.bottom, row.right, row.top)); f(2u, row.name); f(3u, row.weatherId); f(4u, row.ambientSound); f(5u, row.colorBgra);
}
template <class F, Is<CameraRecord> T> void Fields(F&& f, T& row) {
    f(1u, Together(row.targetX, row.targetY)); f(2u, row.zOffset); f(3u, row.rotation); f(4u, row.angleOfAttack); f(5u, row.targetDistance);
    f(6u, row.roll); f(7u, row.fieldOfView); f(8u, row.farClippingPlane); f(9u, row.nearClippingPlane);
}
template <class F, Is<SoundRecord> T> void Fields(F&& f, T& row) {
    f(1u, row.filePath); f(2u, row.eaxSetting); f(3u, row.flags); f(4u, row.fadeInRate); f(5u, row.fadeOutRate); f(6u, row.volume);
    f(7u, row.pitch); f(8u, row.pitchVariance); f(9u, row.priority); f(10u, row.channel); f(11u, row.minDistance); f(12u, row.maxDistance);
    f(13u, row.distanceCutoff); f(14u, Together(row.coneAngleInside, row.coneAngleOutside, row.coneOutsideVolume)); f(15u, row.coneOrientation);
}
template <class F, Is<StringTableEntry> T> void Fields(F&& f, T& row) { f(1u, row.value); }

// 地图设置里两边一起改的部分。保存次数、编辑器版本各记各的；可玩范围和镜头边界跟着地形走，不在这里。
inline constexpr std::uint32_t kFlagField = 64, kPlayerListField = 31, kPlayerField = 256, kPlayerStride = 16;
inline constexpr std::int32_t kMaximumPlayer = 63;
template <class F, Is<MapSettings> T> void OptionFields(F&& f, T& map) {
    f(1u, map.mapName); f(2u, map.author); f(3u, map.description); f(4u, map.recommendedPlayers); f(5u, map.tileset);
    f(6u, map.loadingBackground); f(7u, map.loadingScreen.path); f(8u, map.loadingScreen.text); f(9u, map.loadingScreen.title); f(10u, map.loadingScreen.subtitle);
    f(11u, map.gameDataSet); f(12u, map.prologueScreen.path); f(13u, map.prologueScreen.text); f(14u, map.prologueScreen.title); f(15u, map.prologueScreen.subtitle);
    auto& weather = map.environment;
    f(16u, weather.fogStyle); f(17u, Together(weather.fogStart, weather.fogEnd)); f(18u, weather.fogDensity); f(19u, weather.fogColor); f(20u, weather.weather);
    f(21u, weather.soundEnvironment); f(22u, weather.lightEnvironment); f(23u, weather.waterColor);
    f(24u, map.scriptLanguage); f(25u, map.forces); f(30u, Together(map.graphicsModes, map.gameDataVersion));
}
template <class F, class T> void CustomFields(F&& f, T& custom) {
    f(26u, custom.upgrades); f(27u, custom.techRestrictions); f(28u, custom.randomUnits); f(29u, custom.randomItems);
}
template <class F, Is<MapPlayerSettings> T> void PlayerFields(F&& f, T& player) {
    f(0u, player.controller); f(1u, player.race); f(2u, player.flags); f(3u, player.name); f(4u, Together(player.startX, player.startY));
    f(5u, player.allyLowPriorityMask); f(6u, player.allyHighPriorityMask); f(7u, player.enemyLowPriorityMask); f(8u, player.enemyHighPriorityMask);
}

template <class Part> std::string PartBytes(const Part& part) {
    ItemWriter out;
    PartWriter{out}(part);
    return out.Take();
}
template <class Part> bool ReadPart(std::string_view bytes, Part&& part) {
    ItemReader in(bytes);
    PartReader{in}(part);
    return in.Finished();
}

} // namespace War3Map::Collab::Detail
