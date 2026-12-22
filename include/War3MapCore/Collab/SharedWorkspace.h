#pragma once

#include "War3MapCore/Collab/SharedItems.h"
#include "War3MapCore/Collab/TriggerItems.h"

#include <functional>

namespace War3Map::Collab {

// 一类资料（触发器、物编……）与条目的互换。全部在文档所在线程调用。
class SharedSource {
public:
    using Items = std::span<const std::pair<ItemKey, ItemValue>>;
    using Pending = std::function<bool(const ItemKey&)>;
    virtual ~SharedSource() = default;
    [[nodiscard]] virtual bool Owns(ItemKind kind) const noexcept = 0;
    [[nodiscard]] virtual Result<std::map<ItemKey, ItemValue>> Reset() = 0;
    [[nodiscard]] virtual std::vector<SharedState::LocalEdit> Collect() = 0;
    // 写入前让本机还没确认的内容让路，见 TriggerBinding::MakeRoom。
    [[nodiscard]] virtual bool MakeRoom(Items, const Pending&) { return false; }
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
    [[nodiscard]] bool MakeRoom(Items items, const Pending& pending) override { return binding_.MakeRoom(document_, items, pending); }
    [[nodiscard]] std::vector<ItemKey> Apply(Items items) override;

    // Reset 之前给出：沿用房间里的先后键。
    void UseOrders(TriggerIdentityTable table) { orders_ = std::move(table); }
    [[nodiscard]] const TriggerBinding& Binding() const noexcept { return binding_; }
    // 上次取走以来写入文档造成的变化，界面据此刷新。
    [[nodiscard]] TriggerBinding::ApplyReport TakeReport() { return std::exchange(report_, {}); }

private:
    Trigger::TriggerDocument& document_;
    const Trigger::UiCatalog& catalog_;
    TriggerBinding binding_;
    std::optional<TriggerIdentityTable> orders_;
    TriggerBinding::ApplyReport report_;
    std::uint16_t seat_ = 0;
    std::uint64_t floor_ = 0;
};

// 一台电脑上的全部共享内容：收集本机修改、并入别人的修改、给出要发送的下一份。不碰网络和界面。
class SharedWorkspace final {
public:
    explicit SharedWorkspace(std::vector<SharedSource*> sources) : sources_(std::move(sources)) {}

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
    };
    // 返回这次收集到的本机修改，界面据此记录可撤销的步骤。
    std::vector<SharedState::LocalEdit> RecordLocal();
    [[nodiscard]] Outcome Integrate();

    // 把“从 before 改成 after”用在现在的内容上（撤销、重做、用我的）：别人之后改过的其他部分保留。
    struct Revision { ItemKey key; ItemValue before, after; };
    struct RevisionResult { bool changed = false; std::vector<MergeConflict> blocked; }; // blocked：这几处后来又被改过，没有动
    [[nodiscard]] RevisionResult Revise(std::span<const Revision> revisions);

    [[nodiscard]] SharedState& State() noexcept { return state_; }
    [[nodiscard]] const SharedState& State() const noexcept { return state_; }

private:
    [[nodiscard]] SharedSource* SourceOf(ItemKind kind) const;
    // 分给各自的资料写入，返回写不进去的。
    [[nodiscard]] std::set<ItemKey> Write(const std::vector<std::pair<ItemKey, ItemValue>>& items);
    std::vector<SharedSource*> sources_;
    SharedState state_;
    std::map<ItemKey, std::uint64_t> refused_; // 写不进本机的条目与当时的版本；版本没变就不再试
};

} // namespace War3Map::Collab
