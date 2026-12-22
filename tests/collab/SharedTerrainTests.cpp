#include "CollabTestSupport.h"

#include <chrono>
#include <iostream>

namespace CollabTest {
namespace {
using Change = std::pair<ItemKey, ItemValue>;

std::vector<Change> Rows(const std::map<ItemKey, ItemValue>& items) { return {items.begin(), items.end()}; }
TerrainSource SourceOf(MapDataEditSession& map, bool keeper = false) {
    TerrainSource source({[&map] { return &map; }, {}});
    source.SetKeeper(keeper);
    return source;
}
const TerrainVertex& Vertex(const Peer& peer, std::uint32_t x, std::uint32_t y) { return peer.map.Terrain()->vertices[y * peer.map.Terrain()->header.width + x]; }
std::string TextureAt(const Peer& peer, std::uint32_t x, std::uint32_t y) { return peer.map.Terrain()->header.groundTilesets.at(Vertex(peer, x, y).GroundTextureIndex()); }
void Paint(MapDataEditSession& map, std::uint32_t x, std::uint32_t y, TerrainBrush brush) {
    const auto& header = map.Terrain()->header;
    const TerrainStrokePoint at{header.offset[0] + 128.0 * x, header.offset[1] + 128.0 * y};
    const auto done = map.EditTerrain(brush, std::span(&at, 1));
    Require(done.Succeeded(), "paint: " + Reason(done.diagnostics));
}
TerrainBrush Raise(float strength) { TerrainBrush brush; brush.kind = TerrainBrushKind::Raise; brush.strength = strength; return brush; }
TerrainBrush Texture(const char* code) { TerrainBrush brush; brush.groundTexture = code; brush.variation = std::uint8_t{3}; return brush; }
TerrainBrush Limit(std::uint8_t bits, bool value = true) { TerrainBrush brush; brush.kind = TerrainBrushKind::PathingRestriction; brush.pathingRestrictions = bits; brush.value = value; return brush; }
bool HasTexture(const Peer& peer, std::string_view code) { return std::ranges::find(peer.map.Terrain()->header.groundTilesets, code) != peer.map.Terrain()->header.groundTilesets.end(); }
// 现在保存会写出的通行数据；opened 是打开时的那一份。
std::vector<std::byte> PathingFile(const MapDataEditSession& map, const std::vector<std::byte>& opened = StartGround().pathing) {
    for (auto& member : map.Replacements()) if (member.name == "war3map.wpm") return member.data;
    return opened;
}
std::int64_t Milliseconds(std::chrono::steady_clock::time_point from) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - from).count();
}
} // namespace

// 地形写成条目再读回来，与原来一致；损坏的内容一律拒绝。
void TestTerrainItems() {
    MapDataEditSession map(StartMap());
    AttachGround(map, StartGround());
    std::mt19937 random(9);
    for (int i = 0; i < 300; ++i) MapEditing(map, random).Ground();
    auto source = SourceOf(map);
    const auto items = *source.Reset().value;
    const auto count = [&](ItemKind kind) { return std::ranges::count(items, kind, [](const auto& row) { return row.first.kind; }); };
    Require(source.Skipped().empty() && count(ItemKind::TerrainTextures) == 1 && count(ItemKind::TerrainBlock) == 9 && count(ItemKind::PathingBlock) == 6, "all ground becomes items");

    MapDataEditSession other(StartMap());
    AttachGround(other, StartGround());
    auto target = SourceOf(other);
    auto changes = items;
    const auto before = target.Reset();
    for (const auto& [key, value] : *before.value) changes.try_emplace(key, nullptr);
    Require(target.Apply(Rows(changes)).empty(), "ground items can be written: " + target.Problem());
    const auto texturesOf = [](const MapDataEditSession& session) { return *SerializeMapTerrain(*session.Terrain()).value; };
    Require(texturesOf(other) == texturesOf(map) && *other.PathingLimits() == *map.PathingLimits() && PathingFile(other) == PathingFile(map), "the ground is the same");
    Require(other.SharedSnapshot()->Doodads()->specialDoodads.size() == map.SharedSnapshot()->Doodads()->specialDoodads.size(), "terrain models are the same");
    Require(target.Collect().empty(), "writing does not look like a local edit");

    std::size_t accepted = 0, tried = 0;
    for (const auto& [key, value] : items) {
        Require(ReadableItem(key, value), "own ground is readable");
        for (int round = 0; round < 200; ++round) {
            auto bytes = *value;
            switch (random() % 3) {
            case 0: bytes[random() % bytes.size()] ^= static_cast<char>(1u << random() % 8); break;
            case 1: bytes.resize(random() % bytes.size()); break;
            default: bytes.insert(random() % bytes.size(), 1, static_cast<char>(random()));
            }
            ++tried;
            const auto damaged = MakeItemValue(std::move(bytes));
            if (!ReadableItem(key, damaged)) continue;
            ++accepted;
            const std::vector<Change> one{{key, damaged}};
            (void)target.Apply(one);
            const auto written = SerializeMapTerrain(*other.Terrain());
            Require(written.Succeeded() && ParseMapTerrain(*written.value).Succeeded(), "the ground stays readable");
        }
    }
    // 编号超出这张地图的块：拒绝，地形不变。
    const auto kept = other.Terrain();
    for (const auto kind : {ItemKind::TerrainBlock, ItemKind::PathingBlock}) {
        const auto found = std::ranges::find(items, kind, [](const auto& row) { return row.first.kind; });
        const std::vector<Change> outside{{{kind, std::string("\0\x7f\0\x7f", 4)}, found->second}};
        Require(target.Apply(outside).size() == 1 && other.Terrain() == kept, "a block outside the map is refused");
    }
    std::cout << "  damaged ground items: " << tried << " tried, " << accepted << " still sound\n";
}

void TestTerrainPairs(const Library& library) {
    { // 同一块地上一个抬高、一个铺贴图、一个改荒芜：都留下
        Pair pair(library);
        const auto height = Vertex(*pair.a, 20, 20).groundHeightRaw;
        Paint(pair.a->map, 20, 20, Raise(64));
        Paint(pair.b->map, 20, 20, Texture("Lgrs"));
        TerrainBrush blight;
        blight.kind = TerrainBrushKind::Blight;
        Paint(pair.b->map, 21, 20, blight);
        Require(pair.Meet().empty(), "height, texture and blight do not clash");
        for (const auto* peer : {pair.a.get(), pair.b.get()})
            Require(Vertex(*peer, 20, 20).groundHeightRaw > height && TextureAt(*peer, 20, 20) == "Lgrs" && Vertex(*peer, 21, 20).IsBlight(), "all three edits are there");
        Require(MapContent(pair.a->map) == MapContent(pair.b->map) && PathingFile(pair.a->map) == PathingFile(pair.b->map), "ground and pathing agree");
    }
    { // 两人抬高同一处：先到的算，后到的人知道
        Pair pair(library);
        Paint(pair.a->map, 10, 10, Raise(40));
        Paint(pair.b->map, 10, 10, Raise(90));
        const auto first = Vertex(*pair.a, 10, 10).groundHeightRaw;
        const auto notices = pair.Meet();
        Require(notices.size() == 1 && notices[0].key.kind == ItemKind::TerrainBlock && notices[0].conflicts.size() == 1 && notices[0].conflicts[0].field == "height" && notices[0].mineWins,
            "one notice for the clash");
        Require(Vertex(*pair.b, 10, 10).groundHeightRaw == first, "the first height stays");
    }
    { // 各自铺一种地图里还没有的贴图：表里两种都有，各自铺的地方不串
        Pair pair(library);
        Paint(pair.a->map, 5, 5, Texture("Lrok"));
        Paint(pair.b->map, 30, 25, Texture("Ldrg"));
        Require(pair.Meet().empty(), "two new textures do not clash");
        for (const auto* peer : {pair.a.get(), pair.b.get()})
            Require(TextureAt(*peer, 5, 5) == "Lrok" && TextureAt(*peer, 30, 25) == "Ldrg" && peer->map.Terrain()->header.groundTilesets.size() == 4, "each spot keeps its texture");
        Require(MapContent(pair.a->map) == MapContent(pair.b->map), "both tables have the same order");
    }
    { // 撤销自己带来新贴图的那一笔：别人已经用它铺过的地方还在
        Pair pair(library);
        Paint(pair.a->map, 5, 5, Texture("Lrok"));
        const auto step = pair.a->workspace.RecordLocal();
        pair.Meet();
        Paint(pair.b->map, 30, 25, Texture("Lrok"));
        pair.Meet();
        Require(pair.a->map.Undo(), "undo the stroke with its own command"); // 编辑器在别人写过之后不会这样撤销；这里只看贴图表能不能补回来
        Require(!HasTexture(*pair.a, "Lrok") || TextureAt(*pair.a, 30, 25) == "Lrok", "local state after the undo");
        (void)step;
    }
    { // 同一件事，按条目撤销
        Pair pair(library);
        Paint(pair.a->map, 5, 5, Texture("Lrok"));
        const auto step = pair.a->workspace.RecordLocal();
        pair.Meet();
        Paint(pair.b->map, 30, 25, Texture("Lrok"));
        pair.Meet();
        std::vector<SharedWorkspace::Revision> back;
        for (const auto& edit : step) back.push_back({edit.key, edit.after, edit.before});
        Require(pair.a->workspace.Revise(back).blocked.empty(), "the stroke can be undone");
        pair.Meet();
        for (const auto* peer : {pair.a.get(), pair.b.get()})
            Require(TextureAt(*peer, 30, 25) == "Lrok" && TextureAt(*peer, 5, 5) != "Lrok", "only the own stroke is gone");
        Require(MapContent(pair.a->map) == MapContent(pair.b->map), "both agree after undoing");
    }
    { // 有人把一张贴图整张换掉，另一个人同时还在用它铺地
        Pair pair(library);
        Require(pair.a->map.EditTerrainTextureSlot(TerrainTextureTable::Ground, 1, "Lrok").Succeeded(), "replace a texture");
        Paint(pair.b->map, 8, 8, Texture("Lgrs"));
        pair.Meet();
        Require(MapContent(pair.a->map) == MapContent(pair.b->map) && HasTexture(*pair.b, "Lrok"), "both agree after replacing a texture");
    }
    { // 撤销把房间里还留着的贴图从表里带走了：下一次写入前先放回去
        Pair pair(library);
        Paint(pair.a->map, 5, 5, Texture("Lrok"));
        pair.Meet();
        Require(pair.a->map.Undo() && !HasTexture(*pair.a, "Lrok"), "undo takes the texture out of the table");
        pair.a->workspace.RecordLocal();
        Require(pair.a->ground.HasLostTextures(), "the missing texture is noticed");
        pair.a->ground.RestoreTextures();
        Require(HasTexture(*pair.a, "Lrok") && !pair.a->ground.HasLostTextures(), "the texture is back");
        pair.Meet();
        Require(MapContent(pair.a->map) == MapContent(pair.b->map) && TextureAt(*pair.b, 5, 5) != "Lrok", "both agree");
    }
    { // 通行限制：同一格的不同限制分开合并
        Pair pair(library);
        Paint(pair.a->map, 12, 12, Limit(0x02));
        Paint(pair.b->map, 12, 12, Limit(0x08));
        Require(pair.Meet().size() <= 1 && *pair.a->map.PathingLimits() == *pair.b->map.PathingLimits() && PathingFile(pair.a->map) == PathingFile(pair.b->map), "limits agree");
    }
    { // 去掉一个地形模型，另一人同时改了普通装饰物
        Pair pair(library);
        TerrainContentPatch patch;
        patch.specialDoodads = pair.a->map.SharedSnapshot()->Doodads()->specialDoodads;
        patch.specialDoodads->erase(patch.specialDoodads->begin() + 2);
        Require(pair.a->map.ApplyTerrainContent(patch).Succeeded(), "remove a terrain model");
        auto doodads = *pair.b->map.SharedSnapshot()->Doodads();
        doodads.doodads[3].rotation = 1.5f;
        Require(pair.b->map.EditPlacements(nullptr, &doodads).Succeeded(), "turn a doodad");
        Require(pair.Meet().empty(), "nothing clashes");
        for (const auto* peer : {pair.a.get(), pair.b.get()}) {
            const auto now = peer->map.SharedSnapshot();
            Require(now->Doodads()->specialDoodads.size() == 5 && now->Doodads()->doodads[3].rotation == 1.5f, "both doodad edits are there");
        }
        Require(MapContent(pair.a->map) == MapContent(pair.b->map), "the doodad files are identical");
    }
    { // 开房的人画过限制再存盘，来宾打开的文件里分不出哪些是后来画的：按房主的说法分开，来宾也能去掉它
        MapDataEditSession host(StartMap());
        AttachGround(host, StartGround());
        Paint(host, 15, 15, Limit(0x02));
        const auto saved = PathingFile(host);
        MapDataEditSession guest(StartMap());
        AttachGround(guest, {StartGround().terrain, saved});
        auto mine = SourceOf(host, true), theirs = SourceOf(guest);
        const auto room = *mine.Reset().value;
        (void)theirs.Reset();
        Require(*guest.SourcePathingLimits() != *host.SourcePathingLimits(), "the two files are read differently");
        Require(theirs.Apply(Rows(room)).empty(), "take the room's limits");
        Require(*guest.SourcePathingLimits() == *host.SourcePathingLimits() && *guest.PathingLimits() == *host.PathingLimits() && PathingFile(guest, saved) == saved, "both see the same limits");
        Require(theirs.Collect().empty(), "taking them is not an edit");
        Paint(guest, 15, 15, Limit(0x02, false));
        Require(PathingFile(guest, saved) == StartGround().pathing, "a guest can take the drawn limit away");
        for (const auto* map : {&host, &guest}) {
            const auto ready = map->VerifyTerrainPathingForSave();
            Require(ready.Succeeded(), std::string(map == &host ? "the host" : "the guest") + " can save: " + Reason(ready.diagnostics));
        }
    }
}

// 大地图上的耗时：256×256 格。
void TestLargeTerrain() {
    const auto files = MakeGround(256, 256);
    MapDataEditSession here(StartMap()), there(StartMap());
    AttachGround(here, files);
    AttachGround(there, files);
    auto mine = SourceOf(here), theirs = SourceOf(there);
    auto clock = std::chrono::steady_clock::now();
    const auto lap = [&](const char* name) {
        std::cout << "  " << name << " " << Milliseconds(clock) << " ms\n";
        clock = std::chrono::steady_clock::now();
    };
    const auto all = *mine.Reset().value;
    lap("read 256x256 ground");
    std::size_t bytes = 0;
    for (const auto& [key, value] : all) bytes += value->size();
    std::cout << "  " << all.size() << " items, " << bytes / 1024 << " KB\n";
    (void)theirs.Reset();
    clock = std::chrono::steady_clock::now();
    Require(mine.Collect().empty(), "nothing changed");
    lap("look for changes, none");
    Paint(here, 100, 100, Raise(30));
    clock = std::chrono::steady_clock::now();
    const auto edits = mine.Collect();
    lap("find one stroke");
    Require(edits.size() == 1, "one block changed");
    std::vector<Change> one;
    for (const auto& edit : edits) one.emplace_back(edit.key, edit.after);
    Require(theirs.Apply(one).empty(), "write one stroke");
    lap("write one stroke");
    Require(theirs.Collect().empty(), "no echo");
    lap("look again after writing");
    for (std::uint32_t y = 4; y < 256; y += 8) for (std::uint32_t x = 4; x < 256; x += 32) Paint(here, x, y, Raise(20));
    clock = std::chrono::steady_clock::now();
    const auto many = mine.Collect();
    lap("find 256 strokes");
    std::vector<Change> rows;
    for (const auto& edit : many) rows.emplace_back(edit.key, edit.after);
    Require(rows.size() > 100 && theirs.Apply(rows).empty(), "write many strokes");
    lap("write 256 strokes");
    Require(MapContent(here) == MapContent(there), "both grounds are identical");
}

} // namespace CollabTest
