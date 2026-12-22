#pragma once

#include "War3MapCore/Collab/SharedWorkspace.h"
#include "War3MapCore/MapData/MapDataEditSession.h"

#include <array>

// 地形的条目。每个顶点的高度、水、贴图、悬崖、荒芜分开合并：两个人在同一块地上一个抬高、一个铺贴图，两边都保留。
namespace War3Map::Collab {

inline constexpr std::uint32_t kTerrainBlock = 16; // 一块多少个顶点见方

[[nodiscard]] constexpr bool IsTerrainItem(ItemKind kind) noexcept { return kind >= ItemKind::TerrainBlock && kind <= ItemKind::TerrainPiece; }
[[nodiscard]] bool ReadableTerrainItem(const ItemKey& key, const ItemValue& value);
[[nodiscard]] MergedItem MergeTerrainSide(const ItemKey& key, const std::string& base, const std::string& theirs, const std::string& mine);
// 这一条在哪里：以顶点计的西南角；贴图表没有位置。
[[nodiscard]] std::optional<std::array<std::uint32_t, 2>> TerrainItemCorner(const ItemKey& key);

// 打开着的地图的地形。地图大小在联机期间不变，见 MapDataEditSession::LockTerrainShape。
class TerrainSource final : public SharedSource {
public:
    struct Hooks {
        std::function<MapData::MapDataEditSession*()> session;
        std::function<void()> written; // 每写成一次就调用一次
    };
    explicit TerrainSource(Hooks hooks) : hooks_(std::move(hooks)) {}
    // 房间里的地图文件是不是本机的（房主）。通行限制里“文件原来就有”的那一层以房主的为准，来宾只在加入时照着分一次：
    // 每台电脑保存时这一层都会按自己的地形重新算。
    void SetKeeper(bool keeper) noexcept { keeper_ = keeper; }

    [[nodiscard]] bool Owns(ItemKind kind) const noexcept override { return IsTerrainItem(kind); }
    [[nodiscard]] Result<std::map<ItemKey, ItemValue>> Reset() override;
    [[nodiscard]] std::vector<SharedState::LocalEdit> Collect() override;
    [[nodiscard]] std::vector<ItemKey> Skipped() const override { return {skipped_.begin(), skipped_.end()}; }
    [[nodiscard]] std::vector<ItemKey> Apply(Items items) override;
    // 本机撤销时退掉、房间里还留着的贴图：放回表里。写入前也会自己做。
    [[nodiscard]] bool HasLostTextures() const noexcept { return lostTextures_; }
    void RestoreTextures();
    [[nodiscard]] const std::string& Problem() const noexcept { return problem_; } // 最近一次写不进去的原因

private:
    using Bytes = std::shared_ptr<const std::vector<std::byte>>;
    void Note(std::vector<SharedState::LocalEdit>& edits, ItemKey key, ItemValue value);
    void CollectGround(const MapData::TerrainGridSnapshot& terrain, std::vector<SharedState::LocalEdit>& edits);
    void CollectLimits(const MapData::TerrainGridSnapshot& terrain, const Bytes& own, const Bytes& source, std::vector<SharedState::LocalEdit>& edits);
    void CollectPieces(const MapDocument& map, std::vector<SharedState::LocalEdit>& edits);
    [[nodiscard]] bool Write(MapData::MapDataEditSession& session, Items items);

    Hooks hooks_;
    std::map<ItemKey, ItemValue> known_; // 文档里现在的内容
    std::set<ItemKey> skipped_;
    std::shared_ptr<const MapData::TerrainGridSnapshot> terrain_; // 上次收集时的样子
    Bytes own_, source_;
    std::shared_ptr<const MapDocument> map_;
    std::vector<MapData::SpecialDoodadPlacement> pieces_; // 见过的地形模型，按文件里的先后；撤销放回去时用
    std::string problem_;
    bool lostTextures_ = false, keeper_ = false, takesSource_ = false;
};

} // namespace War3Map::Collab
