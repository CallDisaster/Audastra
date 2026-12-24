#include "CollabTestSupport.h"

#include <chrono>
#include <iostream>
#include <set>

namespace CollabTest {
namespace {
template <class Rows, class Key> const auto* Find(const Rows& rows, Key key) {
    const auto found = std::ranges::find_if(rows, key);
    return found == rows.end() ? nullptr : &*found;
}
const UnitPlacement* Unit(const Peer& peer, std::int32_t id) {
    static std::shared_ptr<const MapDocument> held;
    held = peer.map.SharedSnapshot();
    return Find(held->Units()->units, [&](const auto& row) { return row.creationId == id; });
}
template <class Change> void Units(Peer& peer, Change change) {
    auto file = *peer.map.SharedSnapshot()->Units();
    change(file.units);
    const auto done = peer.map.EditUnits(file);
    Require(done.Succeeded(), "edit units: " + Reason(done.diagnostics));
}
UnitPlacement& At(std::vector<UnitPlacement>& units, std::int32_t id) { return *std::ranges::find(units, id, &UnitPlacement::creationId); }
bool Mentions(const TriggerDocument& document, std::string_view text) {
    return std::ranges::any_of(document.argumentNodes, [&](const auto& row) { return row.value.text == text; });
}
std::int64_t Milliseconds(std::chrono::steady_clock::time_point from) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - from).count();
}
} // namespace

// 每种内容写成条目再读回来，与原来的地图一致；损坏的内容一律拒绝，不写进地图。
void TestMapItems() {
    MapDataEditSession map(StartMap());
    std::mt19937 random(7);
    for (int i = 0; i < 300; ++i) MapEditing(map, random).Edit();
    MapDataSource source({[&] { return &map; }, {}, {}});
    const auto items = *source.Reset().value;
    Require(source.Unreadable() == 0 && source.Skipped().empty() && items.size() > 40 && items.contains({ItemKind::MapOptions, {}}), "every row becomes an item");

    MapDataEditSession other(StartMap());
    MapDataSource target({[&] { return &other; }, {}, {}});
    auto changes = items;
    const auto before = target.Reset();
    for (const auto& [key, value] : *before.value) changes.try_emplace(key, nullptr); // 对方没有的就是删掉了
    std::vector<std::pair<ItemKey, ItemValue>> writes(changes.begin(), changes.end());
    const auto rejected = target.Apply(writes);
    if (!rejected.empty()) {
        const auto& value = changes.at(rejected.front());
        Require(false, "every item can be written: " + std::to_string(rejected.size()) + " refused, first kind " + std::to_string(static_cast<int>(rejected.front().kind)) + " "
            + Visible(rejected.front().id) + " " + (value ? Visible(*value) : "removed") + ": " + target.Problem());
    }
    Require(MapContent(other) == MapContent(map), "a map rebuilt from items is the same map");
    Require(target.Collect().empty(), "writing does not look like a local edit");

    std::size_t accepted = 0, tried = 0;
    for (const auto& [key, value] : items) {
        Require(ReadableItem(key, value), "own items are readable");
        for (int round = 0; round < 40; ++round) {
            auto bytes = *value;
            if (bytes.empty()) break;
            switch (random() % 3) {
            case 0: bytes[random() % bytes.size()] ^= static_cast<char>(1u << random() % 8); break;
            case 1: bytes.resize(random() % bytes.size()); break;
            default: bytes.insert(random() % bytes.size(), 1, static_cast<char>(random()));
            }
            ++tried;
            const auto damaged = MakeItemValue(std::move(bytes));
            if (!ReadableItem(key, damaged)) continue;
            ++accepted; // 碰巧仍是正常内容：必须真的写得进去，或者被明确拒绝，地图始终读得回来
            const std::vector<std::pair<ItemKey, ItemValue>> one{{key, damaged}};
            (void)target.Apply(one);
            const auto now = other.SharedSnapshot();
            Require(now->Units() && now->Doodads() && now->Regions() && now->Cameras() && now->Sounds() && now->Settings() && now->Strings(), "the map stays readable");
        }
    }
    Require(!ReadableItem({ItemKind::Unit, "abc"}, items.begin()->second) && !ReadableItem({ItemKind::MapOptions, "x"}, nullptr), "damaged keys are refused");
    std::cout << "  damaged map items: " << tried << " tried, " << accepted << " still sound\n";
}

void TestMapPairs(const Library& library) {
    { // 同一个单位改了不同的地方，两边都留下
        Pair pair(library);
        Units(*pair.a, [](auto& units) { At(units, 5).position = {640, 320, 0}; });
        Units(*pair.b, [](auto& units) { At(units, 5).hitPoints = 40; });
        Require(pair.Meet().empty() && Unit(*pair.a, 5)->hitPoints == 40 && Unit(*pair.b, 5)->position[0] == 640, "different fields of one unit both survive");
    }
    { // 同一处撞上：先到的生效，并告诉后到的人
        Pair pair(library);
        Units(*pair.a, [](auto& units) { At(units, 6).hitPoints = 10; });
        Units(*pair.b, [](auto& units) { At(units, 6).hitPoints = 90; });
        const auto notices = pair.Meet();
        Require(notices.size() == 1 && notices[0].key.kind == ItemKind::Unit && Unit(*pair.b, 6)->hitPoints == 10, "the first change of one field wins");
        Require(notices[0].conflicts[0].mine == "90" && notices[0].conflicts[0].theirs == "10" && notices[0].mineWins, "both values are shown");
    }
    { // 同时各放一个单位：编号不同，两边文件的先后次序也一样
        Pair pair(library);
        for (auto* peer : {pair.a.get(), pair.b.get()}) Units(*peer, [&](auto& units) {
            auto copy = At(units, 7);
            copy.creationId = *peer->map.SharedSnapshot()->Numbers().After(15);
            units.push_back(std::move(copy));
        });
        pair.Meet();
        Require(pair.a->map.SharedSnapshot()->Units()->units.size() == 18 && MapContent(pair.a->map) == MapContent(pair.b->map), "both new units exist once");
    }
    { // 一人删除、另一人改过：改过的留下
        Pair pair(library);
        Units(*pair.a, [](auto& units) { std::erase_if(units, [](const auto& row) { return row.creationId == 8; }); });
        Units(*pair.b, [](auto& units) { At(units, 8).mana = 33; });
        pair.Meet();
        Require(Unit(*pair.a, 8) && Unit(*pair.a, 8)->mana == 33, "an edited unit is not lost to a deletion");
    }
    { // 两人各新建同名镜头，并在各自的触发器里用上
        Pair pair(library);
        const auto add = [&](Peer& peer, float x, std::size_t trigger) {
            auto file = *peer.map.SharedSnapshot()->Cameras();
            auto camera = file.entries.front();
            camera.name = "Opening"; camera.targetX = x;
            file.entries.push_back(camera);
            Require(peer.map.EditCameras(file).Succeeded(), "add camera");
            const auto& node = Root(peer.document, trigger, 0);
            Require(Editor::SetScalarArgument(peer.document, peer.document.argumentNodes[node.arguments[0]].id, 1, "gg_cam_Opening").Succeeded(), "use camera");
        };
        add(*pair.a, 100, 0);
        add(*pair.b, 200, 5);
        pair.Meet();
        for (const auto* peer : {pair.a.get(), pair.b.get()}) {
            const auto map = peer->map.SharedSnapshot();
            const auto* first = Find(map->Cameras()->entries, [](const auto& row) { return row.name == "Opening"; });
            const auto* second = Find(map->Cameras()->entries, [](const auto& row) { return row.name == "Opening_2"; });
            Require(first && second && first->targetX == 100 && second->targetX == 200, "cameras with one name become two");
            Require(peer->document.argumentNodes[Root(peer->document, 0, 0).arguments[0]].value.text == "gg_cam_Opening"
                && peer->document.argumentNodes[Root(peer->document, 5, 0).arguments[0]].value.text == "gg_cam_Opening_2", "each trigger keeps its own camera");
        }
        Require(pair.renamed.size() == 1 && pair.renamed[0].to == "Opening_2", "the later author is told");
    }
    { // 两人各新建同名区域；同名声音的改名也带上区域里的环境音
        Pair pair(library);
        for (auto* peer : {pair.a.get(), pair.b.get()}) {
            auto sounds = *peer->map.SharedSnapshot()->Sounds();
            auto sound = sounds.entries.front();
            sound.name = "Wind"; sound.volume = peer == pair.a.get() ? 11 : 22;
            sounds.entries.push_back(sound);
            Require(peer->map.EditSounds(sounds).Succeeded(), "add sound");
            auto regions = *peer->map.SharedSnapshot()->Regions();
            auto region = regions.entries.front();
            region.name = "Gate"; region.ambientSound = "gg_snd_Wind"; region.creationNumber = *NextRegionNumber(*peer->map.SharedSnapshot());
            regions.entries.push_back(region);
            Require(peer->map.EditRegions(regions).Succeeded(), "add region");
        }
        pair.Meet();
        const auto map = pair.a->map.SharedSnapshot();
        const auto* gate = Find(map->Regions()->entries, [](const auto& row) { return row.name == "Gate"; });
        const auto* other = Find(map->Regions()->entries, [](const auto& row) { return row.name == "Gate_2"; });
        Require(gate && other && gate->ambientSound == "gg_snd_Wind" && other->ambientSound == "gg_snd_Wind_2", "regions keep their own ambient sound");
        Require(MapContent(pair.a->map) == MapContent(pair.b->map) && !Mentions(pair.a->document, "gg_snd_Wind_2"), "both maps agree");
        RequireMapNames(pair.b->map, "after renaming");
    }
    { // 起始位置和玩家设置一起动；另一人同时改地图说明
        Pair pair(library);
        Units(*pair.a, [](auto& units) { At(units, 1).position = {96, -160, 0}; });
        auto settings = *pair.b->map.SharedSnapshot()->Settings();
        settings.description = "New text"; settings.flags |= 0x2000;
        Require(pair.b->map.EditSettings(settings).Succeeded(), "edit settings");
        Require(pair.Meet().empty(), "nothing clashes");
        for (const auto* peer : {pair.a.get(), pair.b.get()}) {
            const auto now = *peer->map.SharedSnapshot()->Settings();
            Require(now.players[1].startX == 96 && now.players[1].startY == -160 && now.description == "New text" && now.flags == 0x2080, "settings merge field by field: "
                + std::to_string(now.players[1].startX) + " " + std::to_string(now.players[1].startY) + " " + now.description + " " + std::to_string(now.flags) + (peer == pair.a.get() ? " a" : " b"));
        }
    }
    { // 加一个玩家连同他的起始位置；对方同时挪了别人的起始位置
        Pair pair(library);
        auto settings = *pair.b->map.SharedSnapshot()->Settings();
        auto player = settings.players[1];
        player.number = 3; player.name = "Player 4"; player.startX = 320; player.startY = 64;
        settings.players.push_back(player);
        Require(pair.b->map.EditSettings(settings).Succeeded(), "add player");
        Units(*pair.b, [&](auto& units) {
            auto start = At(units, 1);
            start.creationId = 70; start.owner = 3; start.position = {player.startX, player.startY, 0};
            units.push_back(start);
        });
        Units(*pair.a, [](auto& units) { At(units, 0).position = {-96, 32, 0}; });
        Require(pair.Meet().empty(), "a new player and a moved start do not clash");
        Require(pair.a->map.SharedSnapshot()->Settings()->players.size() == 4 && Unit(*pair.a, 70) && pair.b->map.SharedSnapshot()->Settings()->players[0].startX == -96, "both changes are there");
        RequireMapNames(pair.a->map, "players");
        RequireMapNames(pair.b->map, "players");
    }
    { // 有几件共用编号的旧地图：谁都不能在这时换编号，别的修改照常送到
        Pair pair(library, StartDocument(library.catalog), RepeatedMap());
        for (auto* peer : {pair.a.get(), pair.b.get()}) {
            const auto changed = RenumberRepeatedPlacements(peer->map);
            Require(!changed.Succeeded() && changed.diagnostics.front().code == "MAP_PLACEMENT_NUMBERS_SHARED", "nobody replaces numbers in a room");
        }
        auto settings = *pair.b->map.SharedSnapshot()->Settings();
        settings.description = "Old map";
        Require(pair.b->map.EditSettings(settings).Succeeded() && pair.Meet().empty(), "other edits go on");
        Require(pair.a->map.SharedSnapshot()->Settings()->description == "Old map" && MapContent(pair.a->map) == MapContent(pair.b->map), "both maps stay the same");
    }
    { // 撤销只撤自己的：我挪了单位，别人改了它的生命，撤销后生命还在
        Pair pair(library);
        Units(*pair.a, [](auto& units) { At(units, 9).position = {1, 2, 0}; });
        const auto step = pair.a->workspace.RecordLocal();
        pair.Meet();
        Units(*pair.b, [](auto& units) { At(units, 9).hitPoints = 55; });
        pair.Meet();
        std::vector<SharedWorkspace::Revision> back;
        for (const auto& edit : step) back.push_back({edit.key, edit.after, edit.before});
        Require(pair.a->workspace.Revise(back).blocked.empty(), "the move can be undone");
        pair.Meet();
        Require(Unit(*pair.b, 9)->position[0] == Unit(*pair.a, 9)->position[0] && Unit(*pair.b, 9)->position[0] != 1 && Unit(*pair.b, 9)->hitPoints == 55, "undo keeps the other change");
    }
    { // 给触发器用的共用文字：两人同时新加，编号不同，内容都在
        Pair pair(library);
        std::array<std::uint32_t, 2> ids{};
        for (int i = 0; i < 2; ++i) {
            auto& peer = i ? *pair.b : *pair.a;
            auto file = *peer.map.SharedSnapshot()->Strings();
            ids[static_cast<std::size_t>(i)] = *file.AddString("Written by " + std::to_string(i)).value;
            Require(peer.map.EditStrings(file).Succeeded(), "add text");
        }
        pair.Meet();
        const auto map = pair.a->map.SharedSnapshot();
        for (std::size_t i = 0; i < 2; ++i)
            Require(ids[0] != ids[1] && *map->ResolveString("TRIGSTR_" + std::to_string(ids[i])).value == "Written by " + std::to_string(i), "both texts can be read");
    }
}

// 大地图上的耗时：十万个装饰物、五千个单位。
void TestLargeMap() {
    const auto start = MakeMap(5000, 100000);
    MapDataEditSession here(start), there(start);
    here.UseCreationNumbers({32, 1}); there.UseCreationNumbers({32, 2});
    std::size_t commits = 0;
    MapDataSource mine({[&] { return &here; }, {}, {}}), theirs({[&] { return &there; }, [&](MapDataKind) { ++commits; }, {}});
    auto clock = std::chrono::steady_clock::now();
    const auto lap = [&](const char* name) {
        std::cout << "  " << name << " " << Milliseconds(clock) << " ms\n";
        clock = std::chrono::steady_clock::now();
    };
    Require(mine.Reset().value->size() > 105000, "read all rows");
    lap("read 105000 rows");
    (void)theirs.Reset();
    clock = std::chrono::steady_clock::now();
    Require(mine.Collect().empty(), "nothing changed");
    lap("look for changes, none");
    const auto change = [&](std::size_t from, std::size_t count) {
        auto file = *here.SharedSnapshot()->Doodads();
        for (std::size_t i = 0; i < count; ++i) file.doodads[from + i * 7].position[0] += 32;
        Require(here.EditPlacements(nullptr, &file).Succeeded(), "move doodads");
        (void)here.SharedSnapshot();
        clock = std::chrono::steady_clock::now();
    };
    const auto pass = [&](std::size_t expected, const char* found, const char* written) {
        const auto edits = mine.Collect();
        lap(found);
        Require(edits.size() == expected, "exactly the moved rows are reported");
        std::vector<std::pair<ItemKey, ItemValue>> items;
        for (const auto& edit : edits) items.emplace_back(edit.key, edit.after);
        clock = std::chrono::steady_clock::now();
        Require(theirs.Apply(items).empty(), "write rows");
        lap(written);
        Require(theirs.Collect().empty(), "no echo");
        lap("look again after writing");
    };
    change(50000, 1); pass(1, "find one moved doodad", "write one doodad");
    change(1000, 5000); pass(5000, "find 5000 moved doodads", "write 5000 doodads");
    Require(commits == 2 && here.SharedSnapshot()->Member(MapDataKind::Doodads).sources.front().data == there.SharedSnapshot()->Member(MapDataKind::Doodads).sources.front().data, "both files are identical");
}

} // namespace CollabTest
