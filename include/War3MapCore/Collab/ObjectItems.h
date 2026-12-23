#pragma once

#include "War3MapCore/Collab/SharedWorkspace.h"
#include "War3MapCore/ObjectData/LniObjectCodec.h"

#include <array>

// 物编与联机条目的互换：一个物体（原版物体的修改或自定义物体）是一条，按字段合并。
namespace War3Map::Collab {

struct ObjectFieldItem {
    ObjectData::ModificationKey key;
    ObjectData::Value value;
    bool opaque = false; // 本机读不懂、只能原样保留的字段
    bool operator==(const ObjectFieldItem&) const = default;
};
struct ObjectItem {
    std::optional<std::string> parent;
    std::vector<ObjectFieldItem> fields; // 按字段地址排序
    bool operator==(const ObjectItem&) const = default;
};
[[nodiscard]] ItemKey MakeObjectItemKey(const ObjectData::ObjectKey& key);
[[nodiscard]] std::optional<ObjectData::ObjectKey> ItemObjectKey(const ItemKey& key);
[[nodiscard]] std::string EncodeItem(const ObjectItem& item);
[[nodiscard]] std::optional<ObjectItem> DecodeObjectItem(std::string_view bytes);
// 写得进物编文档、保存时也写得进地图。
[[nodiscard]] bool Sound(const ObjectData::ObjectKey& key, const ObjectItem& item);
// 供 MergeItems 调用：三份都存在而且互不相同。
[[nodiscard]] MergedItem MergeObjectSide(const ItemKey& key, const std::string& base, const std::string& theirs, const std::string& mine);

class ObjectSource final : public SharedSource {
public:
    static constexpr std::size_t kTypes = 7;
    // 返回某一类的文档；没有载入时为空。每次使用都重新取，撤销会换掉文档对象。
    using Document = std::function<ObjectData::LniObjectDocument*(ObjectData::ObjectType)>;
    explicit ObjectSource(Document document) : document_(std::move(document)) { touched_.fill(true); }

    [[nodiscard]] bool Owns(ItemKind kind) const noexcept override { return kind == ItemKind::Object; }
    [[nodiscard]] Result<std::map<ItemKey, ItemValue>> Reset() override;
    [[nodiscard]] std::vector<SharedState::LocalEdit> Collect() override;
    [[nodiscard]] std::vector<ItemKey> Skipped() const override;
    [[nodiscard]] std::vector<ItemKey> Apply(Items items) override;

    // 这一类刚被本机改过；没有标记的类别 Collect 时不重新比较。
    void Touch(ObjectData::ObjectType type) noexcept { touched_[static_cast<std::size_t>(type)] = true; }
    // 上次取走以来写过哪几类，界面据此刷新。
    [[nodiscard]] std::array<bool, kTypes> TakeWritten() noexcept { return std::exchange(written_, {}); }

private:
    struct Known {
        std::uint64_t hash = 0;
        ItemValue value;
        bool unwritable = false; // 写不成条目
        bool same = false;       // 打开地图时就是这样，两边的文件里都一样
    };
    Document document_;
    std::array<std::unordered_map<std::string, Known>, kTypes> known_;
    std::array<bool, kTypes> touched_{}, written_{};
    bool opening_ = false;
};

} // namespace War3Map::Collab
