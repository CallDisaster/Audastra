// 比较两台电脑上的地图资料，单人测试与走网络的测试共用。
#include "CollabTestSupport.h"

#include <algorithm>
#include <bit>
#include <set>
#include <tuple>

namespace CollabTest {
namespace {
std::string Bytes(const MapMemberState& member) {
    std::string text = std::to_string(static_cast<int>(member.state)) + ":";
    for (const auto& source : member.sources) text.append(reinterpret_cast<const char*>(source.data.data()), source.data.size());
    return text;
}
// 悬崖上的配件在文件里的先后没有意义：中途加入的人拿到的文件里少了哪件，它放回来时只能排在后面。
std::string DoodadBytes(const MapDocument& map) {
    if (!map.Doodads()) return Bytes(map.Member(MapDataKind::Doodads));
    auto doodads = *map.Doodads();
    std::ranges::sort(doodads.specialDoodads, {}, [](const auto& piece) { return std::tuple(piece.position, piece.rawcode, piece.variation); });
    const auto bytes = doodads.Serialize();
    Require(bytes.Succeeded(), "write doodads");
    return {reinterpret_cast<const char*>(bytes.value->data()), bytes.value->size()};
}
std::string_view Text(const std::vector<std::byte>& bytes) { return {reinterpret_cast<const char*>(bytes.data()), bytes.size()}; }
struct Ground { std::string terrain, own, source, pathing; };
Ground GroundOf(const MapDataEditSession& session) {
    Ground ground;
    if (!session.Terrain()) return ground;
    const auto bytes = SerializeMapTerrain(*session.Terrain());
    Require(bytes.Succeeded(), "write terrain");
    ground.terrain = Text(*bytes.value);
    if (session.PathingLimits()) ground.own = Text(*session.PathingLimits());
    if (const auto source = session.SourcePathingLimits()) ground.source = Text(*source);
    for (const auto& member : session.Replacements()) if (member.name == "war3map.wpm") ground.pathing = Text(member.data);
    return ground;
}
} // namespace

std::string MapContent(const MapDataEditSession& session) {
    const auto map = session.SharedSnapshot();
    std::string text;
    text += Bytes(map->Member(MapDataKind::Units)) + "|" + DoodadBytes(*map) + "|" + Bytes(map->Member(MapDataKind::Regions)) + "|";
    std::map<std::string, std::string> byName;
    MapDataSource source({[&] { return const_cast<MapDataEditSession*>(&session); }, {}, {}});
    const auto items = source.Reset();
    for (const auto& [key, value] : *items.value)
        if (key.kind == ItemKind::Camera || key.kind == ItemKind::Sound || key.kind == ItemKind::Text || key.kind == ItemKind::MapOptions)
            byName.emplace(static_cast<char>(key.kind) + key.id, *value);
    for (const auto& [name, value] : byName) text += name + "=" + value + "|";
    const auto ground = GroundOf(session);
    return text + ground.terrain + "|" + ground.own + "|" + ground.source;
}

std::string MapDifference(const MapDataEditSession& left, const MapDataEditSession& right) {
    if (MapContent(left) == MapContent(right)) return {};
    const auto a = left.SharedSnapshot(), b = right.SharedSnapshot();
    std::string text;
    const auto rows = [](const auto& list, auto number) {
        std::string line;
        for (const auto& row : list) line += std::to_string(number(row)) + ":" + std::to_string(static_cast<int>(row.position[0])) + "/" + std::to_string(static_cast<int>(row.position[1])) + "/" + row.rawcode + " ";
        return line;
    };
    const auto id = [](const auto& row) { return row.creationId; };
    if (Bytes(a->Member(MapDataKind::Units)) != Bytes(b->Member(MapDataKind::Units))) text += "\n units " + rows(a->Units()->units, id) + "\n   and " + rows(b->Units()->units, id);
    if (DoodadBytes(*a) != DoodadBytes(*b)) text += "\n doodads " + rows(a->Doodads()->doodads, id) + "\n     and " + rows(b->Doodads()->doodads, id);
    if (Bytes(a->Member(MapDataKind::Regions)) != Bytes(b->Member(MapDataKind::Regions))) {
        text += "\n regions";
        for (const auto& map : {a, b}) { text += "\n  "; for (const auto& row : map->Regions()->entries) text += " " + std::to_string(row.creationNumber) + ":" + row.name; }
    }
    // 逐条比较：哪一条、哪个字段。
    const auto items = [](const MapDataEditSession& session) {
        MapDataSource source({[&] { return const_cast<MapDataEditSession*>(&session); }, {}, {}});
        return *source.Reset().value;
    };
    const auto mine = items(left), theirs = items(right);
    std::set<ItemKey> keys;
    for (const auto* side : {&mine, &theirs}) for (const auto& [key, value] : *side) keys.insert(key);
    for (const auto& key : keys) {
        const auto x = mine.find(key), y = theirs.find(key);
        const bool has = x != mine.end(), also = y != theirs.end();
        if (has && also && *x->second == *y->second) continue;
        text += "\n kind " + std::to_string(static_cast<int>(key.kind)) + " " + Visible(key.id) + (has ? "" : " missing on the first") + (also ? "" : " missing on the second");
        if (!has || !also) continue;
        const auto first = DecodeMapFields(*x->second), second = DecodeMapFields(*y->second);
        if (!first || !second) continue;
        for (const auto& [field, value] : *first) {
            const auto other = std::ranges::find(*second, field, [](const auto& row) { return row.first; });
            if (other == second->end() || other->second != value) text += "\n   field " + std::to_string(field) + ": " + Visible(value) + " / " + (other == second->end() ? "-" : Visible(other->second));
        }
        for (const auto& [field, value] : *second)
            if (std::ranges::find(*first, field, [](const auto& row) { return row.first; }) == first->end()) text += "\n   field " + std::to_string(field) + ": - / " + Visible(value);
    }
    const auto here = GroundOf(left), there = GroundOf(right);
    const auto part = [&](const char* name, const std::string& x, const std::string& y) {
        std::size_t count = 0, first = 0;
        for (std::size_t i = 0; i < (std::min)(x.size(), y.size()); ++i) if (x[i] != y[i] && count++ == 0) first = i;
        if (count || x.size() != y.size()) text += std::string("\n ") + name + " " + std::to_string(x.size()) + "/" + std::to_string(y.size()) + ", " + std::to_string(count)
            + " bytes differ from " + std::to_string(first) + ": " + std::to_string(static_cast<unsigned char>(x[first])) + "/" + std::to_string(static_cast<unsigned char>(y[first]));
    };
    part("terrain", here.terrain, there.terrain);
    part("own limits", here.own, there.own);
    part("source limits", here.source, there.source);
    return text.empty() ? " unknown difference" : text;
}

void RequireMapNames(const MapDataEditSession& session, const std::string& where) {
    const auto map = session.SharedSnapshot();
    std::set<std::string> names;
    const auto check = [&](const auto& rows, const char* prefix) {
        for (const auto& row : rows) Require(names.insert(prefix + War3Map::Text::ObjectScriptName(row.name)).second, where + ": two map items are called " + prefix + row.name);
    };
    check(map->Regions()->entries, "gg_rct_"); check(map->Cameras()->entries, "gg_cam_"); check(map->Sounds()->entries, "gg_snd_");
    std::set<std::int32_t> numbers;
    for (const auto& row : map->Units()->units) Require(numbers.insert(row.creationId).second, where + ": two units share a number");
    // 起始位置与玩家设置里的坐标保持一致。
    for (const auto& row : map->Units()->units) if (row.rawcode == "sloc")
        for (const auto& player : map->Settings()->players) if (player.number == row.owner)
            Require(player.startX == row.position[0] && player.startY == row.position[1], where + ": a start location moved away from its player");
}

} // namespace CollabTest
