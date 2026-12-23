#include "War3MapCore/Collab/TerrainItems.h"

#include "War3MapCore/Collab/ItemBytes.h"
#include "War3MapCore/MapData/PathingRestrictionEditing.h"

#include <algorithm>
#include <iterator>

namespace War3Map::Collab {
using namespace MapData;

namespace {
constexpr std::uint8_t kFormat = 1;
constexpr std::size_t kHead = 3;                  // 格式、列数、行数
constexpr std::uint8_t kOwnLimits = kPathingRestrictionBits, kSourceLimits = kPathingRestrictionBits << 4;
constexpr std::uint8_t kBareSlot = 0x80;          // 贴图编号在表里没有对应的贴图时，原样记编号

// 一块地形按“平面”排：先是全部顶点的第一个字节，再是第二个……同一平面里的数值接近，压缩得更小。
// 一起变的几个平面合成一组，合并时整组取一边。
enum Plane : std::size_t { Height, Water = Height + 2, HasWater = Water + 2, Ground, GroundVariation = Ground + 4, Layer, Cliff, CliffVariation = Cliff + 4, Ramp, Blight, Edges, Planes };
struct Group { Plane first; std::size_t count; const char* field; };
constexpr Group kGroups[]{{Height, 2, "height"}, {Water, 3, "water"}, {Ground, 5, "texture"}, {Layer, 7, "cliff"}, {Blight, 1, "blight"}, {Edges, 1, "edge"}};

std::uint8_t ByteAt(std::string_view bytes, std::size_t at) { return static_cast<std::uint8_t>(bytes[at]); }

ItemKey BlockKey(ItemKind kind, std::uint32_t x, std::uint32_t y) {
    return {kind, {static_cast<char>(x >> 8), static_cast<char>(x), static_cast<char>(y >> 8), static_cast<char>(y)}};
}
struct Block { std::uint32_t x = 0, y = 0; };
std::optional<Block> BlockOf(const ItemKey& key) {
    if ((key.kind != ItemKind::TerrainBlock && key.kind != ItemKind::PathingBlock) || key.id.size() != 4) return std::nullopt;
    const Block block{static_cast<std::uint32_t>(ByteAt(key.id, 0) << 8 | ByteAt(key.id, 1)), static_cast<std::uint32_t>(ByteAt(key.id, 2) << 8 | ByteAt(key.id, 3))};
    return block.x <= 128 && block.y <= 128 ? std::optional(block) : std::nullopt;
}
struct Size { std::uint32_t columns = 0, rows = 0; };
std::optional<Size> SizeOf(std::string_view value) {
    if (value.size() < kHead || ByteAt(value, 0) != kFormat) return std::nullopt;
    const Size size{ByteAt(value, 1), ByteAt(value, 2)};
    return size.columns && size.rows && size.columns <= kTerrainBlock && size.rows <= kTerrainBlock ? std::optional(size) : std::nullopt;
}
std::string Head(std::uint32_t columns, std::uint32_t rows) { return {static_cast<char>(kFormat), static_cast<char>(columns), static_cast<char>(rows)}; }

void PutCode(std::string& out, std::size_t at, std::size_t step, const std::vector<std::string>& table, std::uint8_t slot) {
    for (std::size_t i = 0; i < 4; ++i)
        out[at + i * step] = slot < table.size() ? table[slot][i] : i == 3 ? static_cast<char>(kBareSlot | slot) : '\0';
}
std::uint8_t SlotAt(std::string_view value, std::size_t at, std::size_t step, const std::vector<std::string>& table) {
    if (!value[at]) return ByteAt(value, at + 3 * step) & 0x0f;
    const char code[4]{value[at], value[at + step], value[at + 2 * step], value[at + 3 * step]};
    const auto found = std::ranges::find(table, std::string_view(code, 4));
    // 有人刚把这张贴图换掉，另一个人同时还在用它：归到第一张。
    return found == table.end() ? std::uint8_t{0} : static_cast<std::uint8_t>(found - table.begin());
}

std::string EncodeBlock(const TerrainGridSnapshot& terrain, std::uint32_t x0, std::uint32_t y0, std::uint32_t columns, std::uint32_t rows) {
    const std::size_t count = static_cast<std::size_t>(columns) * rows;
    auto out = Head(columns, rows);
    out.resize(kHead + Planes * count);
    std::size_t at = kHead;
    for (std::uint32_t y = y0; y < y0 + rows; ++y) for (std::uint32_t x = x0; x < x0 + columns; ++x, ++at) {
        const auto& vertex = terrain.vertices[static_cast<std::size_t>(y) * terrain.header.width + x];
        const auto put = [&](std::size_t plane, unsigned value) { out[at + plane * count] = static_cast<char>(value); };
        put(Height, vertex.groundHeightRaw & 0xff); put(Height + 1, vertex.groundHeightRaw >> 8);
        put(Water, vertex.waterHeightAndFlagsRaw & 0xff); put(Water + 1, vertex.waterHeightAndFlagsRaw >> 8 & 0x3f);
        put(HasWater, vertex.HasWater());
        PutCode(out, at + Ground * count, count, terrain.header.groundTilesets, vertex.GroundTextureIndex());
        put(GroundVariation, vertex.GroundVariation());
        put(Layer, vertex.CliffLevel());
        PutCode(out, at + Cliff * count, count, terrain.header.cliffTilesets, vertex.CliffTextureIndex());
        put(CliffVariation, vertex.CliffVariation());
        put(Ramp, vertex.IsRamp());
        put(Blight, vertex.IsBlight());
        put(Edges, vertex.waterHeightAndFlagsRaw >> 14 | (vertex.IsBoundary() ? 4 : 0));
    }
    return out;
}
bool SoundBlock(std::string_view value) {
    const auto size = SizeOf(value);
    const auto count = size ? static_cast<std::size_t>(size->columns) * size->rows : 0;
    if (!size || value.size() != kHead + Planes * count) return false;
    const auto most = [&](std::size_t plane, std::uint8_t limit) {
        return std::ranges::all_of(value.substr(kHead + plane * count, count), [&](char byte) { return static_cast<std::uint8_t>(byte) <= limit; });
    };
    const auto codes = [&](std::size_t plane) {
        for (std::size_t i = 0; i < count; ++i) {
            const auto at = kHead + plane * count + i;
            if (!value[at] && (value[at + count] || value[at + 2 * count] || (ByteAt(value, at + 3 * count) & 0xf0) != kBareSlot)) return false;
        }
        return true;
    };
    return most(Height + 1, 0x7f) && most(Water + 1, 0x3f) && most(HasWater, 1) && most(GroundVariation, 31) && most(Layer, 15)
        && most(CliffVariation, 7) && most(Ramp, 1) && most(Blight, 1) && most(Edges, 7) && codes(Ground) && codes(Cliff);
}
// 换成这张地图的贴图编号，得到每顶点 7 字节的原始字段。
std::vector<std::uint8_t> RawVertices(std::string_view value, const TerrainHeader& header) {
    const auto size = *SizeOf(value);
    const std::size_t count = static_cast<std::size_t>(size.columns) * size.rows;
    std::vector<std::uint8_t> raw;
    raw.reserve(count * 7);
    for (std::size_t at = kHead; at < kHead + count; ++at) {
        const auto get = [&](std::size_t plane) { return ByteAt(value, at + plane * count); };
        const auto edges = get(Edges);
        const auto flags = get(Ramp) << 4 | get(Blight) << 5 | get(HasWater) << 6 | (edges & 4) << 5;
        raw.insert(raw.end(), {get(Height), get(Height + 1), get(Water), static_cast<std::uint8_t>(get(Water + 1) | (edges & 3) << 6),
            static_cast<std::uint8_t>(flags | SlotAt(value, at + Ground * count, count, header.groundTilesets)),
            static_cast<std::uint8_t>(get(GroundVariation) | get(CliffVariation) << 5),
            static_cast<std::uint8_t>(get(Layer) | SlotAt(value, at + Cliff * count, count, header.cliffTilesets) << 4)});
    }
    return raw;
}

MergedItem MergeBlock(const ItemKey& key, const std::string& base, const std::string& theirs, const std::string& mine) {
    const auto size = SizeOf(base);
    if (!size || base.size() != theirs.size() || base.size() != mine.size()) return {MakeItemValue(theirs), {{key, 0, "content", {}, {}}}, {}};
    const std::size_t count = static_cast<std::size_t>(size->columns) * size->rows;
    MergedItem result;
    auto out = theirs;
    for (const auto& group : kGroups) {
        bool lost = false;
        for (std::size_t i = 0; i < count; ++i) {
            const auto same = [&](const std::string& a, const std::string& b) {
                for (std::size_t plane = group.first; plane < group.first + group.count; ++plane)
                    if (a[kHead + plane * count + i] != b[kHead + plane * count + i]) return false;
                return true;
            };
            if (same(mine, base) || same(mine, theirs)) continue;
            if (!same(theirs, base)) { lost = true; continue; }
            for (std::size_t plane = group.first; plane < group.first + group.count; ++plane) out[kHead + plane * count + i] = mine[kHead + plane * count + i];
        }
        if (lost) result.conflicts.push_back({key, 0, group.field, {}, {}});
    }
    result.value = MakeItemValue(std::move(out));
    return result;
}
MergedItem MergeLimits(const ItemKey& key, const std::string& base, const std::string& theirs, const std::string& mine) {
    if (base.size() != theirs.size() || base.size() != mine.size()) return {MakeItemValue(theirs), {{key, 0, "content", {}, {}}}, {}};
    MergedItem result;
    auto out = theirs;
    bool lost = false;
    for (std::size_t i = kHead; i < out.size(); ++i) for (const std::uint8_t part : {kOwnLimits, kSourceLimits}) {
        const auto from = ByteAt(base, i) & part, other = ByteAt(theirs, i) & part, own = ByteAt(mine, i) & part;
        if (own == from || own == other) continue;
        if (other != from) { lost |= part == kOwnLimits; continue; }
        out[i] = static_cast<char>((ByteAt(out, i) & ~part) | own);
    }
    if (lost) result.conflicts.push_back({key, 0, "limits", {}, {}});
    result.value = MakeItemValue(std::move(out));
    return result;
}

std::string EncodeTextures(const TerrainHeader& header) {
    ItemWriter out;
    out.U8(kFormat);
    out.U8(header.mainTileset);
    out.Flag(header.usesCustomTileset);
    for (const auto* table : {&header.groundTilesets, &header.cliffTilesets}) {
        out.Number(table->size());
        for (const auto& code : *table) out.Raw(code);
    }
    return out.Take();
}
std::optional<TerrainHeader> DecodeTextures(std::string_view value) {
    ItemReader in(value);
    TerrainHeader header;
    if (in.U8() != kFormat) return std::nullopt;
    header.mainTileset = in.U8();
    header.usesCustomTileset = in.Flag();
    for (auto* table : {&header.groundTilesets, &header.cliffTilesets}) {
        const auto count = in.Count(4);
        if (count > (table == &header.groundTilesets ? 16u : 15u)) return std::nullopt;
        for (std::size_t i = 0; i < count; ++i) {
            std::string code;
            for (int part = 0; part < 4; ++part) code.push_back(static_cast<char>(in.U8()));
            if (!code[0]) return std::nullopt;
            table->push_back(std::move(code));
        }
    }
    return in.Finished() && !header.groundTilesets.empty() ? std::optional(std::move(header)) : std::nullopt;
}
// 表只增不减：撤销时去掉一张贴图，别人可能已经用它铺了地。
MergedItem MergeTextures(const ItemKey& key, const std::string& base, const std::string& theirs, const std::string& mine) {
    const auto from = DecodeTextures(base), other = DecodeTextures(theirs), own = DecodeTextures(mine);
    if (!from || !other || !own) return {MakeItemValue(theirs), {{key, 0, "content", {}, {}}}, {}};
    MergedItem result;
    auto out = *other;
    if (own->mainTileset != from->mainTileset && other->mainTileset == from->mainTileset) out.mainTileset = own->mainTileset;
    out.usesCustomTileset |= own->usesCustomTileset;
    bool lost = false;
    for (const auto table : {&TerrainHeader::groundTilesets, &TerrainHeader::cliffTilesets}) {
        auto& merged = out.*table;
        const auto &before = (*from).*table, &now = (*own).*table;
        const std::size_t maximum = table == &TerrainHeader::groundTilesets ? 16 : 15;
        const auto has = [&](const std::string& code) { return std::ranges::find(merged, code) != merged.end(); };
        for (std::size_t slot = 0; slot < now.size(); ++slot) {
            const bool added = slot >= before.size();
            if ((!added && now[slot] == before[slot]) || (slot < merged.size() && merged[slot] == now[slot]) || (added && has(now[slot]))) continue;
            if (added && merged.size() < maximum) merged.push_back(now[slot]);
            else if (!added && slot < merged.size() && merged[slot] == before[slot] && !has(now[slot])) merged[slot] = now[slot];
            else lost = true;
        }
    }
    if (lost) result.conflicts.push_back({key, 0, "textures", {}, {}});
    result.value = MakeItemValue(EncodeTextures(out));
    return result;
}

bool SamePiece(const SpecialDoodadPlacement& a, const SpecialDoodadPlacement& b) {
    return a.rawcode == b.rawcode && a.variation == b.variation && a.position == b.position;
}
ItemKey PieceKey(const SpecialDoodadPlacement& piece, std::uint8_t repeat) {
    ItemKey key{ItemKind::TerrainPiece, piece.rawcode};
    for (const auto value : {piece.variation, piece.position[0], piece.position[1]})
        for (int shift = 24; shift >= 0; shift -= 8) key.id.push_back(static_cast<char>(static_cast<std::uint32_t>(value) >> shift));
    if (repeat) key.id.push_back(static_cast<char>(repeat));
    return key;
}
std::optional<SpecialDoodadPlacement> PieceOf(const ItemKey& key) {
    if (key.kind != ItemKind::TerrainPiece || (key.id.size() != 16 && (key.id.size() != 17 || !key.id[16]))) return std::nullopt;
    SpecialDoodadPlacement piece;
    piece.rawcode = key.id.substr(0, 4);
    const auto number = [&](std::size_t at) {
        std::uint32_t value = 0;
        for (std::size_t i = 0; i < 4; ++i) value = value << 8 | ByteAt(key.id, at + i);
        return static_cast<std::int32_t>(value);
    };
    piece.variation = number(4);
    piece.position = {number(8), number(12)};
    return piece;
}
// 一模一样的几份按先后另外编号；一处叠放超过 255 份的不管。
std::vector<ItemKey> PieceKeys(const std::vector<SpecialDoodadPlacement>& pieces) {
    std::vector<ItemKey> keys;
    std::map<ItemKey, unsigned> seen;
    for (const auto& piece : pieces) {
        auto key = PieceKey(piece, 0);
        const auto repeat = seen[key]++;
        if (piece.rawcode.size() == 4 && repeat < 256) keys.push_back(repeat ? PieceKey(piece, static_cast<std::uint8_t>(repeat)) : std::move(key));
    }
    return keys;
}
const ItemValue& Present() {
    static const auto value = MakeItemValue(std::string(1, '\1'));
    return value;
}
} // namespace

bool ReadableTerrainItem(const ItemKey& key, const ItemValue& value) {
    if (key.kind == ItemKind::TerrainPiece) return PieceOf(key) && (!value || SameValue(value, Present()));
    if (!value) return false;
    if (key.kind == ItemKind::TerrainTextures) return key.id.empty() && DecodeTextures(*value);
    if (!BlockOf(key)) return false;
    if (key.kind == ItemKind::TerrainBlock) return SoundBlock(*value);
    const auto size = SizeOf(*value);
    return size && value->size() == kHead + static_cast<std::size_t>(size->columns) * size->rows * 16
        && std::ranges::none_of(std::string_view(*value).substr(kHead), [](char cell) { return (static_cast<std::uint8_t>(cell) & ~(kOwnLimits | kSourceLimits)) != 0; });
}

MergedItem MergeTerrainSide(const ItemKey& key, const std::string& base, const std::string& theirs, const std::string& mine) {
    switch (key.kind) {
    case ItemKind::TerrainBlock: return MergeBlock(key, base, theirs, mine);
    case ItemKind::PathingBlock: return MergeLimits(key, base, theirs, mine);
    case ItemKind::TerrainTextures: return MergeTextures(key, base, theirs, mine);
    default: return {MakeItemValue(theirs), {}, {}};
    }
}

std::optional<std::array<std::uint32_t, 2>> TerrainItemCorner(const ItemKey& key) {
    const auto block = BlockOf(key);
    return block ? std::optional(std::array{block->x * kTerrainBlock, block->y * kTerrainBlock}) : std::nullopt;
}

void TerrainSource::Note(std::vector<SharedState::LocalEdit>& edits, ItemKey key, ItemValue value) {
    if (!ReadableTerrainItem(key, value)) { skipped_.insert(std::move(key)); return; }
    skipped_.erase(key);
    auto& known = known_[key];
    if (SameValue(known, value)) return;
    edits.push_back({std::move(key), known, value});
    known = std::move(value);
}

void TerrainSource::CollectGround(const TerrainGridSnapshot& terrain, std::vector<SharedState::LocalEdit>& edits) {
    const auto& header = terrain.header;
    const ItemKey tables{ItemKind::TerrainTextures, {}};
    if (const auto known = known_.find(tables); known != known_.end()) {
        const auto before = DecodeTextures(*known->second);
        lostTextures_ = header.groundTilesets.size() < before->groundTilesets.size() || header.cliffTilesets.size() < before->cliffTilesets.size();
    }
    if (!lostTextures_) Note(edits, tables, MakeItemValue(EncodeTextures(header)));
    const bool all = !terrain_ || terrain_->header.groundTilesets != header.groundTilesets || terrain_->header.cliffTilesets != header.cliffTilesets;
    const auto same = [&](std::uint32_t x0, std::uint32_t y0, std::uint32_t x1, std::uint32_t y1) {
        for (auto y = y0; y < y1; ++y) for (auto x = x0; x < x1; ++x) {
            const auto at = static_cast<std::size_t>(y) * header.width + x;
            const auto &a = terrain_->vertices[at], &b = terrain.vertices[at];
            if (a.groundHeightRaw != b.groundHeightRaw || a.waterHeightAndFlagsRaw != b.waterHeightAndFlagsRaw || a.textureAndFlagsRaw != b.textureAndFlagsRaw
                || a.variationRaw != b.variationRaw || a.cliffAndLayerRaw != b.cliffAndLayerRaw) return false;
        }
        return true;
    };
    for (std::uint32_t y = 0; y < header.height; y += kTerrainBlock) for (std::uint32_t x = 0; x < header.width; x += kTerrainBlock) {
        const auto x1 = (std::min)(x + kTerrainBlock, header.width), y1 = (std::min)(y + kTerrainBlock, header.height);
        if (all || !same(x, y, x1, y1))
            Note(edits, BlockKey(ItemKind::TerrainBlock, x / kTerrainBlock, y / kTerrainBlock), MakeItemValue(EncodeBlock(terrain, x, y, x1 - x, y1 - y)));
    }
}

void TerrainSource::CollectLimits(const TerrainGridSnapshot& terrain, const Bytes& own, const Bytes& source, std::vector<SharedState::LocalEdit>& edits) {
    const auto width = terrain.header.width - 1, height = terrain.header.height - 1;
    const std::size_t stride = static_cast<std::size_t>(width) * 4;
    if (own->size() != stride * height * 4 || source->size() != own->size()) return;
    const bool all = !own_ || !source_;
    for (std::uint32_t y = 0; y < height; y += kTerrainBlock) for (std::uint32_t x = 0; x < width; x += kTerrainBlock) {
        const auto columns = (std::min)(kTerrainBlock, width - x), rows = (std::min)(kTerrainBlock, height - y);
        const auto same = [&](const Bytes& now, const Bytes& before) {
            for (std::uint32_t row = 0; row < rows * 4; ++row) {
                const auto at = (static_cast<std::size_t>(y) * 4 + row) * stride + x * 4;
                if (!std::equal(now->begin() + at, now->begin() + at + columns * 4, before->begin() + at)) return false;
            }
            return true;
        };
        if (!all && same(own, own_) && same(source, source_)) continue;
        auto value = Head(columns, rows);
        value.reserve(kHead + static_cast<std::size_t>(columns) * rows * 16);
        for (std::uint32_t row = 0; row < rows * 4; ++row) for (std::uint32_t column = 0; column < columns * 4; ++column) {
            const auto at = (static_cast<std::size_t>(y) * 4 + row) * stride + x * 4 + column;
            value.push_back(static_cast<char>((*own)[at] | (*source)[at] << 4));
        }
        auto key = BlockKey(ItemKind::PathingBlock, x / kTerrainBlock, y / kTerrainBlock);
        if (const auto known = known_.find(key); !keeper_ && known != known_.end() && known->second && known->second->size() == value.size())
            for (auto at = kHead; at < value.size(); ++at) value[at] = static_cast<char>((ByteAt(value, at) & kOwnLimits) | (ByteAt(*known->second, at) & kSourceLimits));
        Note(edits, std::move(key), MakeItemValue(std::move(value)));
    }
}

void TerrainSource::CollectPieces(const MapDocument& map, std::vector<SharedState::LocalEdit>& edits) {
    if (!map.Doodads()) return;
    const auto& now = map.Doodads()->specialDoodads;
    if (map_ && map_->Doodads() && std::ranges::equal(now, map_->Doodads()->specialDoodads, SamePiece)) return;
    if (!map_) pieces_ = now;
    else {
        std::set<ItemKey> seen;
        for (const auto& piece : pieces_) seen.insert(PieceKey(piece, 0));
        for (const auto& piece : now) if (seen.insert(PieceKey(piece, 0)).second) pieces_.push_back(piece);
    }
    std::set<ItemKey> present;
    for (auto& key : PieceKeys(now)) { present.insert(key); Note(edits, std::move(key), Present()); }
    for (auto& [key, value] : known_) {
        if (key.kind != ItemKind::TerrainPiece || !value || present.contains(key)) continue;
        edits.push_back({key, value, nullptr});
        value = nullptr;
    }
}

std::vector<SharedState::LocalEdit> TerrainSource::Collect() {
    std::vector<SharedState::LocalEdit> edits;
    auto* session = hooks_.session ? hooks_.session() : nullptr;
    const auto terrain = session ? session->Terrain() : nullptr;
    if (!terrain || terrain->header.version != 11) return edits;
    if (terrain_ && (terrain_->header.width != terrain->header.width || terrain_->header.height != terrain->header.height)) return edits;
    if (terrain != terrain_) CollectGround(*terrain, edits);
    const auto own = session->PathingLimits(), source = session->SourcePathingLimits();
    if (own && source && (own != own_ || source != source_)) CollectLimits(*terrain, own, source, edits);
    terrain_ = terrain;
    own_ = own;
    source_ = source;
    if (const auto map = session->SharedSnapshot(); map != map_) { CollectPieces(*map, edits); map_ = map; }
    return edits;
}

Result<std::map<ItemKey, ItemValue>> TerrainSource::Reset() {
    known_.clear();
    skipped_.clear();
    pieces_.clear();
    terrain_.reset();
    own_.reset();
    source_.reset();
    map_.reset();
    lostTextures_ = false;
    std::map<ItemKey, ItemValue> items;
    for (auto& edit : Collect()) items.emplace(std::move(edit.key), std::move(edit.after));
    takesSource_ = true;
    return Result<std::map<ItemKey, ItemValue>>::Success(std::move(items));
}

void TerrainSource::RestoreTextures() {
    auto* session = hooks_.session ? hooks_.session() : nullptr;
    const auto known = known_.find({ItemKind::TerrainTextures, {}});
    if (!std::exchange(lostTextures_, false) || !session || known == known_.end()) return;
    const std::pair<ItemKey, ItemValue> item(known->first, known->second);
    (void)Write(*session, {&item, 1});
}

bool TerrainSource::Write(MapDataEditSession& session, Items items) {
    const auto terrain = session.Terrain();
    const auto refuse = [&](std::string reason) { problem_ = std::move(reason); return false; };
    if (!terrain) return refuse("没有可以编辑的地形");
    TerrainContentPatch patch;
    for (const auto& [key, value] : items)
        if (key.kind == ItemKind::TerrainTextures && value && !(patch.textures = DecodeTextures(*value))) return refuse("贴图表读不懂");
    const auto& header = patch.textures ? *patch.textures : terrain->header;
    std::set<ItemKey> gone, back;
    for (const auto& [key, value] : items) {
        if (key.kind == ItemKind::TerrainPiece) { (value ? back : gone).insert(key); continue; }
        if (!value || key.kind == ItemKind::TerrainTextures) continue; // 房间重开以后没人再提起它：内容不动
        const auto block = BlockOf(key);
        const auto size = SizeOf(*value);
        if (!block || !size || !ReadableTerrainItem(key, value)) return refuse("地形条目读不懂");
        const auto x = block->x * kTerrainBlock, y = block->y * kTerrainBlock;
        if (key.kind == ItemKind::TerrainBlock) patch.vertices.push_back({x, y, x + size->columns, y + size->rows, RawVertices(*value, header)});
        else {
            auto& part = patch.limits.emplace_back(MapData::TerrainContentPatch::Limits{x * 4, y * 4, (x + size->columns) * 4, (y + size->rows) * 4, {}, {}});
            for (const auto cell : std::string_view(*value).substr(kHead)) {
                part.own.push_back(static_cast<std::uint8_t>(cell) & kOwnLimits);
                if (takesSource_ && !keeper_) part.source.push_back(static_cast<std::uint8_t>(cell) >> 4);
            }
        }
    }
    if (!gone.empty() || !back.empty()) {
        const auto map = session.SharedSnapshot();
        if (!map->Doodads()) return refuse("装饰物文件读不出来");
        for (auto& key : PieceKeys(map->Doodads()->specialDoodads)) if (!gone.contains(key)) back.insert(std::move(key));
        // 按原来文件里的先后放回去，几台电脑写出来的文件才一样。
        std::vector<SpecialDoodadPlacement> pieces;
        for (const auto& key : PieceKeys(pieces_)) if (back.erase(key)) pieces.push_back(*PieceOf(key));
        for (const auto& key : back) if (auto piece = PieceOf(key)) pieces.push_back(std::move(*piece));
        patch.specialDoodads = std::move(pieces);
    }
    const auto revision = session.Revision();
    if (const auto status = session.ApplyTerrainContent(patch); !status.Succeeded())
        return refuse(status.diagnostics.empty() ? std::string{} : status.diagnostics.front().code + " " + status.diagnostics.front().message);
    if (session.Revision() == revision) return true;
    // 与 MapDataSource::Written 相同：别人的修改不进本机的撤销步骤，也不留着前后内容。
    const auto edit = session.LastEdit();
    (void)session.DetachEditLane(edit);
    if (hooks_.written) hooks_.written();
    session.ForgetEdit(edit);
    return true;
}

std::vector<ItemKey> TerrainSource::Apply(Items items) {
    std::vector<ItemKey> rejected;
    RestoreTextures();
    auto* session = hooks_.session ? hooks_.session() : nullptr;
    if (!session) {
        for (const auto& [key, value] : items) rejected.push_back(key);
        return rejected;
    }
    // 一次写完，世界页只重画一遍；写不进去时贴图表先写，其余对半分开，直到找出是哪几条。
    const auto write = [&](auto&& self, Items part) -> void {
        if (part.empty()) return;
        if (Write(*session, part)) {
            for (const auto& [key, value] : part) if (value || key.kind == ItemKind::TerrainPiece) { known_[key] = value; skipped_.erase(key); }
        } else if (part.size() == 1) rejected.push_back(part.front().first);
        else {
            self(self, part.first(part.size() / 2));
            self(self, part.subspan(part.size() / 2));
        }
    };
    std::vector<std::pair<ItemKey, ItemValue>> ordered(items.begin(), items.end());
    std::ranges::stable_partition(ordered, [](const auto& item) { return item.first.kind == ItemKind::TerrainTextures; });
    write(write, ordered);
    takesSource_ = false;
    return rejected;
}

} // namespace War3Map::Collab
