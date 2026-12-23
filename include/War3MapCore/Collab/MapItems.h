#pragma once

#include "War3MapCore/Collab/SharedWorkspace.h"
#include "War3MapCore/MapData/MapDataEditSession.h"

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <unordered_map>

// 地图资料与联机条目的互换：一个单位、装饰物、区域、镜头、声音、一段共用文字各是一条，地图设置整体是一条。
// 每条都按字段合并。地形不在这里。
namespace War3Map::Collab {

// 字段编号 → 内容，按编号从小到大。编号是写给别人的电脑看的，定下以后只能加新的，不能改旧的。
using MapFieldList = std::vector<std::pair<std::uint32_t, std::string>>;
[[nodiscard]] std::string EncodeMapFields(const MapFieldList& fields);
[[nodiscard]] std::optional<MapFieldList> DecodeMapFields(std::string_view bytes);

[[nodiscard]] constexpr bool IsMapItem(ItemKind kind) noexcept { return kind >= ItemKind::Unit && kind <= ItemKind::MapOptions; }
// 条目是地图里的哪一行：单位、装饰物、区域按创建编号，共用文字按 TRIGSTR 编号，镜头和声音按名称。
// 同一份文件里有几行编号或名称相同时，repeat 是第几个（从 0 起）。
struct MapRowId {
    std::int32_t number = 0;
    std::string name;
    std::uint32_t repeat = 0;
    bool operator==(const MapRowId&) const = default;
};
[[nodiscard]] ItemKey MakeMapItemKey(ItemKind kind, const MapRowId& row);
[[nodiscard]] std::optional<MapRowId> ItemMapRow(const ItemKey& key);
// 给人看的内容：单位和装饰物是四字码，区域是名称，镜头和声音的名称在键里。读不懂时为空。
[[nodiscard]] std::string MapItemTitle(const ItemKey& key, const ItemValue& value);
// 这一条现在是所在文件里的第几行；没有时返回空。
[[nodiscard]] std::optional<std::size_t> FindMapRow(const MapDocument& map, const ItemKey& key);

// 设置页里还没应用的草稿，遇上别处刚改过的设置：各改各的项就合在一起；同一项两边都改了，或者草稿动了条目里没有的内容时为空。
[[nodiscard]] std::optional<MapData::MapSettings> RebaseSettings(const MapData::MapSettings& base, const MapData::MapSettings& theirs, const MapData::MapSettings& mine);

// 供 MergeItems 与 ReadableItem 调用。
[[nodiscard]] MergedItem MergeMapSide(const ItemKey& key, const std::string& base, const std::string& theirs, const std::string& mine);
[[nodiscard]] bool ReadableMapItem(const ItemKey& key, const ItemValue& value);

class MapDataSource final : public SharedSource {
public:
    struct Hooks {
        // 当前的编辑会话；没有地图数据时为空。
        std::function<MapData::MapDataEditSession*()> session;
        // 每写成一次就调用一次。世界页按“上一次之后的那一次修改”增量刷新，几次并在一起通知会让它整张重建。
        std::function<void(MapDataKind)> written;
        // 触发器和代码里整个单词相同的都换掉，返回换过没有。
        std::function<bool(const std::map<std::string, std::string, std::less<>>&)> renameWords;
    };
    explicit MapDataSource(Hooks hooks) : hooks_(std::move(hooks)) {}

    [[nodiscard]] bool Owns(ItemKind kind) const noexcept override { return IsMapItem(kind); }
    [[nodiscard]] Result<std::map<ItemKey, ItemValue>> Reset() override;
    [[nodiscard]] std::vector<SharedState::LocalEdit> Collect() override;
    [[nodiscard]] std::vector<ItemKey> Skipped() const override;
    [[nodiscard]] bool ArrangeNames(std::span<const NamePlan::Arriving> items, const NamePlan::Lookup& entries, bool keeper) override;
    [[nodiscard]] ItemValue Named(const ItemKey& key, const ItemValue& value, const ItemValue& current) const override;
    [[nodiscard]] std::span<const RenamedItem> Renamed() const noexcept override { return renamed_; }
    [[nodiscard]] std::vector<ItemKey> Apply(Items items) override;
    // 本机撤销时退掉、房间里还留着的共用文字：放回来，几台电脑才一样。写入前也会自己做。
    [[nodiscard]] bool HasLostTexts() const noexcept { return !lostTexts_.empty(); }
    void RestoreTexts();
    [[nodiscard]] const std::string& Problem() const noexcept { return problem_; } // 最近一条写不进去的原因
    [[nodiscard]] std::size_t Unreadable() const noexcept { return unreadable_; }   // 打开时就读不懂、没有拿来同步的条数

private:
    struct Rows {
        std::unordered_map<std::string, ItemValue> known; // 文档里现在的内容；读不懂的为空
        std::vector<std::string> keys;                    // 上次收集时每一行是谁、内容的指纹
        std::vector<std::uint64_t> hashes;
    };
    [[nodiscard]] Rows& Shelf(ItemKind kind) { return shelves_[static_cast<std::size_t>(kind) - static_cast<std::size_t>(ItemKind::Unit)]; }
    template <class Table> void CollectRows(const MapDocument& document, std::vector<SharedState::LocalEdit>& edits);
    void CollectOptions(const MapDocument& document, std::vector<SharedState::LocalEdit>& edits);
    template <class Table> void ApplyRows(MapData::MapDataEditSession& session, Items items, std::vector<ItemKey>& rejected);
    void ApplyOptions(MapData::MapDataEditSession& session, Items items, std::vector<ItemKey>& rejected);
    template <class Table> [[nodiscard]] bool ArrangeTable(MapData::MapDataEditSession& session,
        std::span<const NamePlan::Arriving> items, const NamePlan::Lookup& entries, bool keeper);
    void Written(MapData::MapDataEditSession& session, MapDataKind kind);
    void Refuse(const ItemKey& key, const Status& status, std::vector<ItemKey>& rejected);

    Hooks hooks_;
    std::array<Rows, 7> shelves_; // 按 ItemKind::Unit 到 ItemKind::MapOptions
    std::shared_ptr<const MapDocument> last_;
    std::set<ItemKey> skipped_;
    std::set<std::string> lostTexts_;
    std::string problem_;
    std::size_t unreadable_ = 0;
    std::map<ItemKey, std::string> names_; // 将要写的内容里，哪几条换名称
    std::vector<RenamedItem> renamed_;
};

} // namespace War3Map::Collab
