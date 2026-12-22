#include "MapDataEditSessionTerrainInternal.h"
#include "War3MapCore/MapData/MapDataEditSession.h"
#include "War3MapCore/MapData/PathingRestrictionEditing.h"

#include <algorithm>

// 几个人一起编辑时写入商定好的地形内容，见 TerrainContentPatch。
namespace War3Map::MapData {
namespace {
constexpr std::size_t kPathingHeader = 16;

bool SameTextures(const TerrainHeader& a, const TerrainHeader& b) {
    return a.mainTileset == b.mainTileset && a.usesCustomTileset == b.usesCustomTileset
        && a.groundTilesets == b.groundTilesets && a.cliffTilesets == b.cliffTilesets;
}
bool SamePieces(const std::vector<SpecialDoodadPlacement>& a, const std::vector<SpecialDoodadPlacement>& b) {
    return std::ranges::equal(a, b, [](const auto& x, const auto& y) { return x.rawcode == y.rawcode && x.variation == y.variation && x.position == y.position; });
}
bool ValidTable(const std::vector<std::string>& table, std::size_t maximum) {
    return table.size() <= maximum && std::ranges::all_of(table, [](const std::string& code) { return code.size() == 4; });
}
// 贴图表换了以后，顶点仍指着原来那张贴图；那张贴图不在新表里时（被别的贴图替换）沿用原来的槽位。
std::array<std::uint8_t, 16> SlotMoves(const std::vector<std::string>& before, const std::vector<std::string>& after) {
    std::array<std::uint8_t, 16> moves{};
    for (std::uint8_t slot = 0; slot < 16; ++slot) {
        moves[slot] = slot;
        if (slot >= before.size()) continue;
        const auto found = std::ranges::find(after, before[slot]);
        if (found != after.end()) moves[slot] = static_cast<std::uint8_t>(found - after.begin());
        else if (slot >= after.size()) moves[slot] = 0;
    }
    return moves;
}
} // namespace

Status MapDataEditSession::ApplyTerrainContent(const TerrainContentPatch& patch) {
    const auto fail = [](const char* code, const char* message) { return Status::Failure("MapData.Edit", code, message); };
    if (!terrain_ || terrain_->header.version != 11) return fail("MAP_TERRAIN_UNAVAILABLE", "这张地图的地形不能编辑。");
    const auto width = terrain_->header.width, height = terrain_->header.height;
    auto next = std::make_shared<TerrainGridSnapshot>(*terrain_);
    TerrainStrokeResult changed;
    if (patch.textures && !SameTextures(*patch.textures, terrain_->header)) {
        if (patch.textures->groundTilesets.empty() || !ValidTable(patch.textures->groundTilesets, 16) || !ValidTable(patch.textures->cliffTilesets, 15))
            return fail("TERRAIN_CONTENT_INVALID", "地形贴图表不合规。");
        const auto ground = SlotMoves(terrain_->header.groundTilesets, patch.textures->groundTilesets);
        const auto cliff = SlotMoves(terrain_->header.cliffTilesets, patch.textures->cliffTilesets);
        next->header.mainTileset = patch.textures->mainTileset;
        next->header.usesCustomTileset = patch.textures->usesCustomTileset;
        next->header.groundTilesets = patch.textures->groundTilesets;
        next->header.cliffTilesets = patch.textures->cliffTilesets;
        for (auto& vertex : next->vertices) {
            vertex.textureAndFlagsRaw = static_cast<std::uint8_t>((vertex.textureAndFlagsRaw & 0xf0) | ground[vertex.textureAndFlagsRaw & 0x0f]);
            vertex.cliffAndLayerRaw = static_cast<std::uint8_t>((vertex.cliffAndLayerRaw & 0x0f) | cliff[vertex.cliffAndLayerRaw >> 4] << 4);
        }
        changed = {0, 0, width, height, true};
    }
    for (const auto& part : patch.vertices) {
        if (part.x0 >= part.x1 || part.y0 >= part.y1 || part.x1 > width || part.y1 > height
            || part.raw.size() != static_cast<std::size_t>(part.x1 - part.x0) * (part.y1 - part.y0) * 7)
            return fail("TERRAIN_CONTENT_INVALID", "地形内容超出这张地图的范围。");
        detail::WriteChunk(*next, part.x0, part.y0, part.x1, part.y1, part.raw);
        changed = changed.Empty() ? TerrainStrokeResult{part.x0, part.y0, part.x1, part.y1, changed.headerChanged}
            : TerrainStrokeResult{(std::min)(changed.x0, part.x0), (std::min)(changed.y0, part.y0), (std::max)(changed.x1, part.x1),
                (std::max)(changed.y1, part.y1), changed.headerChanged};
    }
    std::optional<DoodadPlacements> doodads;
    if (patch.specialDoodads && !(specialDoodads_ && SamePieces(*patch.specialDoodads, *specialDoodads_))) {
        const auto& bytes = current_[Index(MapDataKind::Doodads)];
        if (!bytes || !specialDoodads_) return fail("MAP_DOODADS_UNSAFE", "装饰物文件无法解析，不能改其中的地形模型。");
        auto parsed = ParseDoodadPlacements(*bytes);
        if (!parsed.Succeeded() || !parsed.value) return {std::move(parsed.diagnostics)};
        doodads = std::move(*parsed.value);
        doodads->specialDoodads = *patch.specialDoodads;
    }
    auto prepared = PrepareTerrainCandidate(std::move(next), changed, {}, false, false, true, false, doodads ? &*doodads : nullptr, doodads.has_value());
    if (!prepared.Succeeded() || !prepared.value) return {std::move(prepared.diagnostics)};
    Command command = *prepared.value->command_;
    // 又变回保存时的样子：保存检查按是不是同一份来判断有没有改过。
    if (doodads && savedSpecialDoodads_ && SamePieces(doodads->specialDoodads, *savedSpecialDoodads_)) command.specialAfter = savedSpecialDoodads_;

    if (!patch.limits.empty()) {
        const auto protectedNow = TerrainHistoryProtected();
        if (!pathing_ || !pathingRestrictions_ || !protectedNow || pathing_->size() != kPathingHeader + pathingRestrictions_->size())
            return fail("MAP_PATHING_UNAVAILABLE", "这张地图没有可以编辑的通行数据。");
        constexpr auto mask = std::byte{kPathingRestrictionBits};
        const auto columns = (width - 1) * 4, rows = (height - 1) * 4;
        auto cells = command.pathingAfter ? *command.pathingAfter : *pathing_;
        auto own = *pathingRestrictions_;
        auto source = *protectedNow;
        for (const auto& part : patch.limits) {
            const auto count = static_cast<std::size_t>(part.x1 - part.x0) * (part.y1 - part.y0);
            if (part.x0 >= part.x1 || part.y0 >= part.y1 || part.x1 > columns || part.y1 > rows
                || part.own.size() != count || (!part.source.empty() && part.source.size() != count))
                return fail("TERRAIN_CONTENT_INVALID", "通行限制超出这张地图的范围。");
            std::size_t at = 0;
            for (auto y = part.y0; y < part.y1; ++y) for (auto x = part.x0; x < part.x1; ++x, ++at) {
                const auto index = static_cast<std::size_t>(y) * columns + x;
                own[index] = std::byte{part.own[at]} & mask;
                if (!part.source.empty()) source[index] = std::byte{part.source[at]} & mask;
            }
        }
        // 开房的人先画限制再存盘，别人打开那份文件时会把它们全当成原有的。这里按房间里的说法重新分，文件里的字节不变。
        if (!resizeState_ && !resizeDraftState_ && pathingOriginal_ && originalPathingRestrictions_ && source != *protectedNow) {
            auto saved = source;
            for (std::size_t i = 0; i < source.size(); ++i) {
                const auto file = (*pathingOriginal_)[kPathingHeader + i] & mask;
                source[i] &= file;
                saved[i] = file & ~source[i];
            }
            pathingProtected_ = std::make_shared<const std::vector<std::byte>>(source);
            originalPathingRestrictions_ = std::make_shared<const std::vector<std::byte>>(std::move(saved));
        } else source = *protectedNow;
        for (std::size_t i = 0; i < own.size(); ++i) cells[kPathingHeader + i] = (cells[kPathingHeader + i] & ~mask) | source[i] | own[i];
        if (own != *pathingRestrictions_) {
            command.restrictionBefore = pathingRestrictions_;
            command.restrictionAfter = std::make_shared<const std::vector<std::byte>>(std::move(own));
        }
        if (command.pathingAfter || cells != *pathing_) {
            command.pathingBefore = *pathing_;
            command.pathingAfter = std::move(cells);
        }
    }
    return CommitCommand(std::move(command));
}

} // namespace War3Map::MapData
