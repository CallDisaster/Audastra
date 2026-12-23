#pragma once

#include "War3MapCore/Collab/SharedItems.h"
#include "War3MapCore/Trigger/TriggerDocument.h"

#include <functional>
#include <span>
#include <unordered_map>

// 触发器文档与联机条目的互换：一个触发器（连同全部条件、动作和参数）是一条，类别、变量各一条，地图头代码一条。
// 条目里的节点编号就是文档的稳定编号，两台电脑从同一份文件开始时天然一致；房间内新建的节点按成员分段编号。
namespace War3Map::Collab {

struct TextItem {
    std::string bytes; // 写进文件的原字节
    Trigger::TextEncoding encoding = Trigger::TextEncoding::Utf8;
    bool operator==(const TextItem&) const = default;
};
struct NodeItem;
struct ArgumentItem {
    StableId id = 0;
    std::int32_t type = 0, insertCall = 0, insertIndex = 0;
    TextItem value;
    std::vector<NodeItem> call;      // 0 或 1 个：参数由函数提供
    std::vector<ArgumentItem> index; // 0 或 1 个：数组下标
    bool operator==(const ArgumentItem&) const;
};
struct NodeItem {
    StableId id = 0;
    std::int32_t type = 0, enabled = 1;
    std::optional<std::int32_t> branch;
    TextItem name;
    std::vector<ArgumentItem> arguments;
    std::vector<NodeItem> children;
    bool operator==(const NodeItem&) const;
};
struct TriggerItem {
    std::string order;
    StableId category = 0; // 类别的稳定编号；0 表示原文件里就找不到所属类别
    std::int32_t rawCategory = 0; // 只在 category 为 0 时有意义
    TextItem name, description, customText;
    std::int32_t type = 0, enabled = 1, customTextFlag = 0, initiallyClosed = 0, runOnInit = 0;
    std::vector<NodeItem> ecas;
    bool operator==(const TriggerItem&) const = default;
};
struct CategoryItem {
    std::string order;
    std::int32_t number = 0, comment = 0;
    TextItem name;
    bool operator==(const CategoryItem&) const = default;
};
struct VariableItem {
    std::string order;
    TextItem name, typeName, value;
    std::int32_t unknown = 1, isArray = 0, size = 1, hasDefault = 0;
    bool operator==(const VariableItem&) const = default;
};
struct TriggerGlobalsItem {
    TextItem comment, code;
    bool operator==(const TriggerGlobalsItem&) const = default;
};

[[nodiscard]] std::string EncodeItem(const TriggerItem& item);
[[nodiscard]] std::string EncodeItem(const CategoryItem& item);
[[nodiscard]] std::string EncodeItem(const VariableItem& item);
[[nodiscard]] std::string EncodeItem(const TriggerGlobalsItem& item);
// 内容来自别人的电脑：结构、长度、层数和节点总数都有上限，不合规时为空。
[[nodiscard]] std::optional<TriggerItem> DecodeTriggerItem(std::string_view bytes);
[[nodiscard]] std::optional<CategoryItem> DecodeCategoryItem(std::string_view bytes);
[[nodiscard]] std::optional<VariableItem> DecodeVariableItem(std::string_view bytes);
[[nodiscard]] std::optional<TriggerGlobalsItem> DecodeTriggerGlobalsItem(std::string_view bytes);
// 写进地图后能正常保存：标志、参数种类和编号都在范围内，文字符合注明的编码。
[[nodiscard]] bool Sound(const TriggerItem& item);
[[nodiscard]] bool Sound(const CategoryItem& item);
[[nodiscard]] bool Sound(const VariableItem& item);
[[nodiscard]] bool Sound(const TriggerGlobalsItem& item);

// 供 MergeItems 调用：三份都存在而且互不相同。theirs 在冲突处优先。
[[nodiscard]] MergedItem MergeTriggerSide(const ItemKey& key, const std::string& base, const std::string& theirs, const std::string& mine);

// 稳定编号与先后顺序的对照表：收到同一份地图文件的人用它把自己解析出来的编号换成房间里的编号。
struct TriggerIdentityTable {
    std::vector<OrderedItem> categories, variables, triggers; // 按文件里的先后
    std::vector<StableId> ecas, arguments;                    // 按解析器的读取顺序
    [[nodiscard]] std::string Encode() const;
    [[nodiscard]] static std::optional<TriggerIdentityTable> Decode(std::string_view bytes);
};
// 文档必须刚从文件解析出来、没有改过；数量对不上说明两边的函数库或文件不同，返回失败且不改文档。
[[nodiscard]] Status ApplyIdentityTable(Trigger::TriggerDocument& document, const TriggerIdentityTable& table);

// 一份触发器文档与条目的对照。只在文档所在线程使用。
class TriggerBinding final {
public:
    // 整份文档转成条目并记住；orders 给出时沿用房间里的先后键。
    // 有触发器写不成条目（文字超出原编码、结构损坏）时失败，诊断里写出是哪一个。
    [[nodiscard]] Result<std::map<ItemKey, ItemValue>> Reset(const Trigger::TriggerDocument& document,
        const TriggerIdentityTable* orders = nullptr);
    // 从上次对照以来改了哪些条目；没有改动时为空。写不成条目的内容（文字超出原编码、结构损坏、太大）留在本机，列在 Skipped()，改好以后照常报出。
    [[nodiscard]] std::vector<SharedState::LocalEdit> Collect(const Trigger::TriggerDocument& document);
    [[nodiscard]] const std::vector<ItemKey>& Skipped() const noexcept { return skipped_; }

    using Items = std::span<const std::pair<ItemKey, ItemValue>>;

    struct ApplyReport {
        std::vector<StableId> changedTriggers; // 内容变过的触发器（含新增）
        std::vector<StableId> removedTriggers;
        bool directoryChanged = false;         // 类别、触发器名称/标志/先后变过，左侧列表要刷新
        bool variablesChanged = false, globalsChanged = false;
        std::vector<std::string> missingFunctions; // 本机函数库没有的函数；相应触发器没有写进文档
        std::vector<ItemKey> rejected;
    };
    // 把条目写进文档；空值表示删除。写不进去的条目列在 rejected，其余照常生效。调用前必须刚 Collect 过。
    // 为了让文档始终成立，个别内容可能与条目不同（例如类别编号相撞时换号），下一次 Collect 会把它们当作本机修改报出来。
    [[nodiscard]] ApplyReport Apply(Trigger::TriggerDocument& document, const Trigger::UiCatalog& catalog, Items items);

    // 当前文档的编号表，用来配合“这份文档存成的那个文件”。
    [[nodiscard]] TriggerIdentityTable IdentityTable(const Trigger::TriggerDocument& document) const;

private:
    struct Known {
        std::uint64_t hash = 0;
        std::string order;
        ItemValue value;
        std::uint64_t unwritable = 0; // 这个样子写不成条目，内容没变就不用再试
    };
    using KnownMap = std::unordered_map<StableId, Known>;
    KnownMap categories_, variables_, triggers_;
    Known globals_;
    std::unordered_map<StableId, CategoryItem> retired_; // 已删除的类别：之后又有触发器放进来时原样找回
    std::vector<ItemKey> skipped_;
};

// 条件、动作的参数整个等于某个名称，或代码里整个单词相同，都换成新的。返回换过没有。
[[nodiscard]] bool RenameScriptWords(Trigger::TriggerDocument& document, const std::map<std::string, std::string, std::less<>>& words);

// 变量和触发器在条件、动作和代码里按名称引用，名称相同或中途改名都会接错。写入一批内容之前先安排好：
// 1. 这一批给某个变量或触发器改了名：本机文档里对旧名的引用跟着改。
// 2. 两个变量（或两个触发器）要用同一个名称：晚到的那个换一个，连同它自己的引用。由造成重名的那台电脑来改；
//    它已经不在时由房主的电脑代改（keeper），那时分不清引用属于谁，只改名称。
class NamePlan final {
public:
    struct Arriving { ItemKey key; ItemValue value; bool restored = false; }; // 将要写成的内容；restored：撤销找回来的，名称被占时自己换
    using Lookup = std::function<const SharedState::Entry*(const ItemKey&)>;
    // 会改文档里已有的名称和引用。返回 true 时改过，调用方要重新收集、合并，再经 Named 得到最后要写的内容。
    [[nodiscard]] bool Arrange(Trigger::TriggerDocument& document, std::span<const Arriving> items, const Lookup& entries, bool keeper);
    // current 是文档里现在的内容：撤销找回的引用要跟着换名称，别人后来写的同名引用不动。
    [[nodiscard]] ItemValue Named(const ItemKey& key, const ItemValue& value, const ItemValue& current) const;
    [[nodiscard]] const std::vector<RenamedItem>& Renamed() const noexcept { return renamed_; }
    // 每次有变量或触发器改名时记下原来的写法：之后找回来的、别人断线前写的旧引用，据此换成现在的名称。
    // 名称后来给了别的一行就不再记：写着它的引用指的是新的那一行。
    void Remember(const ItemKey& key, const ItemValue& before, const ItemValue& after);

private:
    using Names = std::map<std::string, std::string, std::less<>>;
    using Former = std::map<std::string, StableId, std::less<>>;
    [[nodiscard]] bool ArrangeKind(Trigger::TriggerDocument& document, ItemKind kind, std::span<const Arriving> items, const Lookup& entries, bool keeper);
    std::map<ItemKey, std::string> names_;
    Names variableUses_, triggerUses_; // 将要写的内容里，引用从哪个写法换成哪个
    Former formerVariables_, formerTriggers_; // 以前的写法 → 最后一个用过它的
    std::vector<RenamedItem> renamed_;
};

} // namespace War3Map::Collab
