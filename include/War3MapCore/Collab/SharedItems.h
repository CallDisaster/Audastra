#pragma once

#include "War3MapCore/Types.h"

#include <compare>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// 联机编辑的共享内容：地图拆成一条条带编号的条目（一个触发器、一个变量、一个物体……），
// 每次修改是“哪几条变成了什么”。房主只按先后排队，不需要懂内容；合并在提出修改的那台电脑上做。
namespace War3Map::Collab {

enum class ItemKind : std::uint8_t {
    TriggerGlobals = 1, // 地图头注释与自定义代码
    Category = 2,
    Variable = 3,
    Trigger = 4,
    Object = 5,
    Unit = 6,        // 单位、物品和起始位置
    Doodad = 7,      // 装饰物和可破坏物
    Region = 8,
    Camera = 9,
    Sound = 10,
    Text = 11,       // 共用文字表（TRIGSTR）
    MapOptions = 12, // 地图设置，只有一条
    Asset = 13,      // 导入文件，按归档路径
    TerrainBlock = 14,    // 地形，每 16×16 个顶点一块
    PathingBlock = 15,    // 通行限制，每 16×16 格地面一块
    TerrainTextures = 16, // 地形贴图表，只有一条
    TerrainPiece = 17,    // 地形自带的模型（悬崖、坡道上的装饰），水和悬崖笔刷会去掉它们
};

// 地图内容分成几块，房主可以按人决定让谁改哪几块。权限写成几块合在一起的一个数，0 就是只能看。
using RoomRights = std::uint8_t;
inline constexpr RoomRights kTriggerArea = 1, kObjectArea = 2, kWorldArea = 4, kFileArea = 8, kSettingsArea = 16, kEveryArea = 31;
// 改这类内容要有哪一块的权限，有其中一块就行：共用文字哪里都用得到。
[[nodiscard]] constexpr RoomRights AreasOf(ItemKind kind) noexcept {
    switch (kind) {
    case ItemKind::TriggerGlobals: case ItemKind::Category: case ItemKind::Variable: case ItemKind::Trigger: return kTriggerArea;
    case ItemKind::Object: return kObjectArea;
    case ItemKind::Asset: case ItemKind::Sound: return kFileArea;
    case ItemKind::MapOptions: return kSettingsArea;
    case ItemKind::Text: return kEveryArea;
    default: return kWorldArea;
    }
}

struct ItemKey {
    ItemKind kind = ItemKind::Trigger;
    std::string id; // 触发器类按 8 字节稳定编号，物体按“类别 + 编号”，地图资料见 MapRowId，导入文件是大写的归档路径，地形见 TerrainItems.h
    auto operator<=>(const ItemKey&) const = default;
};
[[nodiscard]] ItemKey MakeItemKey(ItemKind kind, StableId id);
[[nodiscard]] StableId ItemStableId(const ItemKey& key) noexcept;

// 条目内容不可变，多处共用；空指针表示这一条不存在（没建过或已删除）。
using ItemValue = std::shared_ptr<const std::string>;
[[nodiscard]] ItemValue MakeItemValue(std::string bytes);
[[nodiscard]] bool SameValue(const ItemValue& left, const ItemValue& right) noexcept;

// 一条内容最多这么大；更大的不联机，也不接受。一次修改大约到 kMaximumChangeBytes 就分成几份发。
inline constexpr std::size_t kMaximumItemBytes = 32u * 1024u * 1024u;
inline constexpr std::size_t kMaximumItemId = 1024; // 镜头和声音按名称分，名称可以很长
inline constexpr std::size_t kMaximumChangeBytes = 16u * 1024u * 1024u;

struct ItemWrite {
    ItemKey key;
    std::uint64_t baseVersion = 0; // 修改所依据的版本；0 表示依据“从来没有过”
    ItemValue value;
};
// 一次修改：要么整份生效，要么整份不生效。
struct SharedChange {
    std::uint64_t sequence = 0;     // 房主排的顺序，从 1 起
    std::uint32_t member = 0;
    std::uint64_t clientNumber = 0; // 提出者自己的编号，用来对上回执
    std::int64_t timeMs = 0;
    std::string label;              // 给人看的动作名，例如“修改参数”
    std::vector<ItemWrite> writes;
};

// 房主保存的那份：只比版本、排顺序。依据的版本已经旧了就整份退回，由提出者并入新内容后重发。
class RoomLedger final {
public:
    struct Entry { ItemValue value; std::uint64_t version = 0; std::uint32_t member = 0; };
    struct Outcome { bool accepted = false; std::uint64_t sequence = 0; };

    void Reset(std::map<ItemKey, ItemValue> items, std::uint64_t sequence = 1);
    void Continue(std::map<ItemKey, Entry> items, std::uint64_t sequence); // 接着别人的账往下记；以前的逐条记录没有
    [[nodiscard]] Outcome Submit(SharedChange change);
    [[nodiscard]] const std::map<ItemKey, Entry>& Items() const noexcept { return items_; }
    [[nodiscard]] std::uint64_t Sequence() const noexcept { return sequence_; }
    [[nodiscard]] std::shared_ptr<const SharedChange> Latest() const { return journal_.empty() ? nullptr : journal_.back(); }
    // sequence 之后的全部修改；记录已经不够长时为空，改用逐条对照补齐。
    [[nodiscard]] std::optional<std::vector<std::shared_ptr<const SharedChange>>> Since(std::uint64_t sequence) const;

    static constexpr std::size_t kMaximumJournalBytes = 64u * 1024u * 1024u;

private:
    std::map<ItemKey, Entry> items_;
    std::deque<std::shared_ptr<const SharedChange>> journal_;
    std::size_t journalBytes_ = 0;
    std::uint64_t sequence_ = 0, firstSequence_ = 0;
};

// 合并时两边改了同一处：先到的生效，这里记下没有生效的那一份，由界面交给作者挑。
struct MergeConflict {
    ItemKey key;
    StableId node = 0;        // 触发器里的条件/动作；0 表示这一条自己的属性
    std::string field;        // 稳定的字段名，界面据此写中文
    std::string mine, theirs; // 可读内容；太长或不是文字时为空
};
// 重名时换了名称的变量、触发器、区域、镜头、声音，或界面里的框架和数值。
struct RenamedItem { ItemKey key; std::string from, to; };
struct MergedItem {
    ItemValue value;
    std::vector<MergeConflict> conflicts;
    ItemValue mineWins; // 冲突处改以本机为准时的内容；“用我的”就是把 value 改成它
    std::vector<RenamedItem> renamed; // 和别人新建的重名，本机的已经换了编号
};
// base 是两边共同的起点，theirs 是房主认可的内容，mine 是本机内容。只有一边改过时直接取那一边。
[[nodiscard]] MergedItem MergeItems(const ItemKey& key, const ItemValue& base, const ItemValue& theirs, const ItemValue& mine);
// 编号与内容都合规、本版本读得懂，写进地图后能正常保存。房主收下修改前逐条检查，坏内容进不了账本；
// 本机的内容发出去之前也用它检查，不合规的留在本机。
[[nodiscard]] bool ReadableItem(const ItemKey& key, const ItemValue& value);

// 一台电脑上的共享状态。每条记三份内容：server 是房主认可的，base 是本机文档已经并入的，doc 是本机文档现在的。
// doc 与 base 不同就是还没发出去的本机修改；base 与 server 不同就是还没并进文档的别人的修改。
class SharedState final {
public:
    struct Entry {
        ItemValue server, base, doc;
        std::uint64_t version = 0;
        ItemValue origin; // 房间里从没提过、只有本机改过的条目：改之前的内容。导入文件动过才算条目，退回时要用
        [[nodiscard]] const ItemValue& Agreed() const noexcept { return server ? server : origin; }
    };
    struct LocalEdit { ItemKey key; ItemValue before, after; };
    struct Incoming { ItemKey key; ItemValue base, server, doc; };

    // 开始或加入：server 与 base 不同的条目之后按“别人的修改”并进文档。
    void Reset(std::map<ItemKey, Entry> items, std::uint64_t sequence, std::uint32_t member);
    [[nodiscard]] std::uint32_t Member() const noexcept { return member_; }
    [[nodiscard]] std::uint64_t Sequence() const noexcept { return sequence_; }
    [[nodiscard]] const std::map<ItemKey, Entry>& Items() const noexcept { return items_; }

    void RecordLocal(std::span<const LocalEdit> edits);
    using Held = std::function<bool(const ItemKey&)>;
    // 上一份没有回执前不发下一份，期间的修改自然并成一份；有别人的修改还没并进文档时也先不发。
    // held 为真的条目本机写不进去：对它们的修改留着，不挡住别的。
    [[nodiscard]] std::optional<SharedChange> TakeOutgoing(std::string label, std::int64_t timeMs, const Held& held = {});
    // 编号对不上或中间缺了别人的修改时返回 false，由会话重新对照。
    [[nodiscard]] bool OnAccepted(std::uint64_t clientNumber, std::uint64_t sequence);
    void OnStale(std::uint64_t clientNumber);
    // 本机的修改作废：之后当作别人的内容写回来。kept 为真的不动。返回作废了哪些。
    std::vector<ItemKey> Withdraw(const Held& kept = {});
    // 只接受紧接着的下一份；顺序断了返回 false，由会话重新对照。
    [[nodiscard]] bool OnRemote(const SharedChange& change);

    [[nodiscard]] const std::set<ItemKey>& Unmerged() const noexcept { return incoming_; }
    [[nodiscard]] bool HasIncoming() const noexcept { return !incoming_.empty(); }
    [[nodiscard]] std::vector<Incoming> IncomingItems() const;
    // 这一条已经按 server 合并并写进文档，文档里现在是 doc。
    void CommitIncoming(const ItemKey& key, const ItemValue& server, ItemValue doc);

    [[nodiscard]] const std::set<ItemKey>& Unsent() const noexcept { return dirty_; }
    [[nodiscard]] bool HasUnsent() const noexcept { return !dirty_.empty() || inflight_.has_value(); }
    [[nodiscard]] bool Waiting() const noexcept { return inflight_.has_value(); }
    [[nodiscard]] std::uint64_t WaitingNumber() const noexcept { return inflight_ ? inflight_->clientNumber : 0; }
    [[nodiscard]] const SharedChange* WaitingChange() const noexcept { return inflight_ ? &*inflight_ : nullptr; }
    // 断线太久、修改记录补不齐时，直接告知这一条在房间里的现状；全部告知后用 Rejoin 接上顺序。
    // sequence 是房间走到了第几次修改；related 为 false 时房间的号数和以前的没有关系，以后退不回这之前。
    // 接上以后就没有在等的回执了：没有确认的内容仍算本机修改，之后再发。
    void CatchUp(const ItemKey& key, ItemValue server, std::uint64_t version, std::uint64_t sequence);
    void Rejoin(std::uint32_t member, std::uint64_t sequence, bool related);
    // 房间换过房主，从第 sequence 次修改起两边各走各的：那以后收下的都不作数，文档里已经有的重新算作本机的修改，
    // 之后照常并入、发送。返回实际退到了哪里：当中有一段是整份对照补齐的，就退到那一段之前；早先的内容没有留着
    // （分开以后才进来的），就停在还留着的最早一处，比要的晚。本机还没走到那里时为空，什么也不变。
    [[nodiscard]] std::optional<std::uint64_t> Rewind(std::uint64_t sequence);
    // 退不到分开的那一步、改为逐条对照时用：房间那边从分开起没动过这一条，common 就是分开时的样子，本机后来的样子算本机的修改。
    void StartFrom(const ItemKey& key, const ItemValue& common);
    static constexpr std::size_t kMaximumTrailBytes = 64u * 1024u * 1024u;

private:
    void UpdateDirty(const ItemKey& key, const Entry& entry);
    void Trace(const ItemKey& key, const Entry& entry, std::uint64_t sequence); // 走到第 sequence 次修改时要换掉它了，记下原来的
    struct Past { std::uint64_t from = 0, sequence = 0; ItemKey key; ItemValue server, origin; std::uint64_t version = 0; }; // 从第几次一步走到第几次
    [[nodiscard]] static std::size_t BytesOf(const Past& past) noexcept { return 160 + past.key.id.size() + (past.server ? past.server->size() : 0); }
    std::map<ItemKey, Entry> items_;
    std::set<ItemKey> dirty_, incoming_;
    std::optional<SharedChange> inflight_;
    std::deque<Past> trail_; // 旧的在前
    std::size_t trailBytes_ = 0;
    std::uint64_t trailFrom_ = 0; // 最多退到这里
    std::uint64_t sequence_ = 0, nextClientNumber_ = 1;
    std::uint32_t member_ = 0;
};

// 先后顺序用可以无限插入的文本键表示：两台电脑各自插入时不需要重排别的条目。空的 low/high 表示最前/最后。
// low 必须小于 high，两边都是合规的键。
[[nodiscard]] std::string OrderBetween(std::string_view low, std::string_view high);
// 不为空、不太长、不以零结尾：以零结尾的键前面插不进东西。
[[nodiscard]] bool ValidOrder(std::string_view key) noexcept;
// 按当前顺序给每一项配键：已有键而且顺序没变的保持不动，新来的和挪动过的配新键。
struct OrderedItem { StableId id = 0; std::string key; };
void AssignOrder(std::vector<OrderedItem>& items);

} // namespace War3Map::Collab
