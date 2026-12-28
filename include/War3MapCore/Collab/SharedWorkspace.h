#pragma once

#include "War3MapCore/Collab/SharedItems.h"
#include "War3MapCore/Collab/TriggerItems.h"

#include <functional>

namespace War3Map::Collab {

// 一类资料（触发器、物编……）与条目的互换。全部在文档所在线程调用。
class SharedSource {
public:
    using Items = std::span<const std::pair<ItemKey, ItemValue>>;
    virtual ~SharedSource() = default;
    [[nodiscard]] virtual bool Owns(ItemKind kind) const noexcept = 0;
    [[nodiscard]] virtual Result<std::map<ItemKey, ItemValue>> Reset() = 0;
    [[nodiscard]] virtual std::vector<SharedState::LocalEdit> Collect() = 0;
    // 本机有、但写不成条目的内容：只留在本机，改好以后 Collect 照常报出。
    [[nodiscard]] virtual std::vector<ItemKey> Skipped() const = 0;
    // 写入前把名称安排好，见 NamePlan。返回 true 时改过文档；之后每条内容经 Named 再写，Renamed 是换过名称的。
    [[nodiscard]] virtual bool ArrangeNames(std::span<const NamePlan::Arriving>, const NamePlan::Lookup&, bool) { return false; }
    [[nodiscard]] virtual ItemValue Named(const ItemKey&, const ItemValue& value, const ItemValue&) const { return value; }
    [[nodiscard]] virtual std::span<const RenamedItem> Renamed() const noexcept { return {}; }
    virtual void Remember(std::span<const SharedState::LocalEdit>) {} // 同时生效的一批
    // 返回写不进本机文档的条目。
    [[nodiscard]] virtual std::vector<ItemKey> Apply(Items items) = 0;
};

class TriggerSource final : public SharedSource {
public:
    // 文档与函数库必须比本对象活得久；房间进行期间不换文档对象。
    TriggerSource(Trigger::TriggerDocument& document, const Trigger::UiCatalog& catalog) : document_(document), catalog_(catalog) {}
    [[nodiscard]] bool Owns(ItemKind kind) const noexcept override { return kind <= ItemKind::Trigger; }
    [[nodiscard]] Result<std::map<ItemKey, ItemValue>> Reset() override;
    [[nodiscard]] std::vector<SharedState::LocalEdit> Collect() override;
    [[nodiscard]] std::vector<ItemKey> Skipped() const override { return binding_.Skipped(); }
    [[nodiscard]] bool ArrangeNames(std::span<const NamePlan::Arriving> items, const NamePlan::Lookup& entries, bool keeper) override {
        return names_.Arrange(document_, items, entries, keeper);
    }
    [[nodiscard]] ItemValue Named(const ItemKey& key, const ItemValue& value, const ItemValue& current) const override { return names_.Named(key, value, current); }
    [[nodiscard]] std::span<const RenamedItem> Renamed() const noexcept override { return names_.Renamed(); }
    void Remember(std::span<const SharedState::LocalEdit> edits) override { names_.Remember(edits); }
    [[nodiscard]] std::vector<ItemKey> Apply(Items items) override;

    // 本机新建的编号用哪一段；进房间时给出，之后换位子时再给。
    void UseSeat(std::uint16_t seat) { document_.idSeat = seat_ = seat; }
    // Reset 之前给出：沿用房间里的先后键。
    void UseOrders(TriggerIdentityTable table) { orders_ = std::move(table); }
    [[nodiscard]] const TriggerBinding& Binding() const noexcept { return binding_; }
    // 上次取走以来写入文档造成的变化，界面据此刷新。
    [[nodiscard]] TriggerBinding::ApplyReport TakeReport() { return std::exchange(report_, {}); }

private:
    Trigger::TriggerDocument& document_;
    const Trigger::UiCatalog& catalog_;
    TriggerBinding binding_;
    NamePlan names_;
    std::optional<TriggerIdentityTable> orders_;
    TriggerBinding::ApplyReport report_;
    std::uint16_t seat_ = 0;
    std::uint64_t floor_ = 0;
};

// 一台电脑上的全部共享内容：收集本机修改、并入别人的修改、给出要发送的下一份。不碰网络和界面。
class SharedWorkspace final {
public:
    explicit SharedWorkspace(std::vector<SharedSource*> sources) : sources_(std::move(sources)) {}
    // 房主的那台电脑：别人造成的重名没有人来改时由它改。
    void SetKeeper(bool keeper) noexcept { keeper_ = keeper; }

    // 本机全部内容。房主拿它开账本；加入者拿它与房间内容对照。
    [[nodiscard]] Result<std::map<ItemKey, ItemValue>> Capture();
    struct RoomItem { ItemValue value; std::uint64_t version = 0; };
    // local 是刚 Capture 的结果，room 是房间里的全部条目（包括已删除的）。两边不同的条目随后由 Integrate 写进文档。
    void Enter(const std::map<ItemKey, ItemValue>& local, const std::map<ItemKey, RoomItem>& room, std::uint64_t sequence, std::uint32_t member);

    struct Notice {
        ItemKey key;
        std::vector<MergeConflict> conflicts;
        ItemValue merged, mineWins; // “用我的”：Revise({key, merged, mineWins})；为空时没有可换的内容
    };
    struct Outcome {
        bool changed = false; // 写过文档
        std::vector<Notice> notices;
        std::vector<ItemKey> rejected; // 写不进本机的条目，本机这一条停在旧内容
        std::vector<RenamedItem> renamed; // 和别人重名，已经换了名称
    };
    // 返回这次收集到的本机修改，界面据此记录可撤销的步骤。
    std::vector<SharedState::LocalEdit> RecordLocal();
    [[nodiscard]] Outcome Integrate();

    // 把“从 before 改成 after”用在现在的内容上（撤销、重做、用我的）：别人之后改过的其他部分保留。
    struct Revision { ItemKey key; ItemValue before, after; };
    struct RevisionResult {
        bool changed = false;
        std::vector<MergeConflict> blocked; // 这几处后来又被改过，没有动
        std::vector<RenamedItem> renamed;   // 找回来的内容，原来的名称已经被占
        std::vector<ItemKey> refused;       // 写不进文档，还是原来的样子
    };
    [[nodiscard]] RevisionResult Revise(std::span<const Revision> revisions);

    // 换了一次开房，版本号从头算起：以前写不进来的条目按新内容再试。
    void RetryRefused() { refused_.clear(); }

    // 下一份要发的修改；本机写不进去的条目不发，不挡住别的。
    [[nodiscard]] std::optional<SharedChange> TakeOutgoing(std::string label, std::int64_t timeMs);
    // 房主让这台电脑改哪几块。别的块里改了的不发，等 Withdraw。
    void UseRights(RoomRights rights) noexcept { rights_ = rights; }
    [[nodiscard]] bool Allowed(const ItemKey& key) const noexcept { return (AreasOf(key.kind) & rights_) != 0; }
    [[nodiscard]] bool HasForbidden() const; // 改了不让改的
    // 房间里的人是不是都收得下中文名的文件；有人收不下时，这样的文件算只留在本机。
    void UseNames(bool any) noexcept { names_ = any; }
    // 不让改的那些修改作废，之后由 Integrate 换回房间里的内容。返回作废了哪些。
    std::vector<ItemKey> Withdraw() { return state_.Withdraw([this](const ItemKey& key) { return Allowed(key) || Held(key); }); }
    // 这一条目前只留在本机：别人的内容写不进来，或者本机的内容发不出去。
    [[nodiscard]] bool Held(const ItemKey& key) const;
    [[nodiscard]] std::vector<ItemKey> HeldItems() const;
    // 还有没发出去、没收到回执的修改；还有没写进文档的别人的修改。都不算只留在本机的和不让改的那些。
    [[nodiscard]] bool HasUnsent() const;
    [[nodiscard]] bool HasIncoming() const;
    [[nodiscard]] std::size_t UnsentCount() const; // 各有几处，给作者看
    [[nodiscard]] std::size_t IncomingCount() const;

    [[nodiscard]] SharedState& State() noexcept { return state_; }
    [[nodiscard]] const SharedState& State() const noexcept { return state_; }

private:
    [[nodiscard]] SharedSource* SourceOf(ItemKind kind) const;
    // 分给各自的资料写入，返回写不进去的。
    [[nodiscard]] std::set<ItemKey> Write(const std::vector<std::pair<ItemKey, ItemValue>>& items);
    // 让各类资料先安排好名称；改过文档时返回 true。
    [[nodiscard]] bool ArrangeNames(const std::vector<NamePlan::Arriving>& items, std::vector<RenamedItem>& renamed);
    [[nodiscard]] ItemValue Named(const ItemKey& key, const ItemValue& value) const;
    std::vector<SharedSource*> sources_;
    SharedState state_;
    std::map<ItemKey, std::uint64_t> refused_; // 写不进本机的条目与当时的版本；版本没变就不再试
    std::set<ItemKey> skipped_;                // 本机有、但写不成条目的内容
    bool keeper_ = false;
    RoomRights rights_ = kEveryArea;
    bool names_ = true;
};

} // namespace War3Map::Collab
