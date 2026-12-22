#include "War3MapCore/Collab/TriggerItems.h"

#include "TriggerItemText.h"
#include "War3MapCore/Collab/ItemBytes.h"

#include <unordered_set>

namespace War3Map::Collab {
namespace {
constexpr std::uint8_t kFormat = 1;
constexpr std::size_t kMaximumDepth = 256;
constexpr std::size_t kMaximumNodes = 1u << 20;
constexpr std::size_t kSmallestNode = 15; // 节点和参数写出来最少的字节数，用来提前识破假的个数

void Put(ItemWriter& out, const TextItem& text) {
    out.U8(static_cast<std::uint8_t>(text.encoding));
    out.Text(text.bytes);
}
TextItem GetText(ItemReader& in) {
    TextItem text;
    const auto encoding = in.U8();
    if (encoding > static_cast<std::uint8_t>(Trigger::TextEncoding::Latin1)) in.Fail();
    text.encoding = static_cast<Trigger::TextEncoding>(encoding);
    const auto bytes = in.Text();
    if (bytes.find('\0') != std::string_view::npos) in.Fail(); // 触发器文件里的文字以零结尾，中间不能再有零
    text.bytes.assign(bytes);
    return text;
}

void Put(ItemWriter& out, const NodeItem& node);
void Put(ItemWriter& out, const ArgumentItem& argument) {
    out.Id(argument.id); out.Signed(argument.type); out.Signed(argument.insertCall); out.Signed(argument.insertIndex);
    Put(out, argument.value);
    out.Flag(!argument.call.empty());
    if (!argument.call.empty()) Put(out, argument.call.front());
    out.Flag(!argument.index.empty());
    if (!argument.index.empty()) Put(out, argument.index.front());
}
void Put(ItemWriter& out, const NodeItem& node) {
    out.Id(node.id); out.Signed(node.type); out.Signed(node.enabled);
    out.Flag(node.branch.has_value());
    if (node.branch) out.Signed(*node.branch);
    Put(out, node.name);
    out.Number(node.arguments.size());
    for (const auto& argument : node.arguments) Put(out, argument);
    out.Number(node.children.size());
    for (const auto& child : node.children) Put(out, child);
}

// 解码时一起核对：层数、节点总数、编号不为零且不重复。
struct NodeReader {
    ItemReader& in;
    std::unordered_set<StableId> ecas, arguments;
    std::size_t nodes = 0;

    bool Enter(std::size_t depth) {
        if (depth > kMaximumDepth || ++nodes > kMaximumNodes) in.Fail();
        return in.Ok();
    }
    ArgumentItem Argument(std::size_t depth) {
        ArgumentItem result;
        if (!Enter(depth)) return result;
        result.id = in.Id(); result.type = in.Int32(); result.insertCall = in.Int32(); result.insertIndex = in.Int32();
        if (!result.id || !arguments.insert(result.id).second) in.Fail();
        result.value = GetText(in);
        if (in.Flag()) result.call.push_back(Node(depth + 1));
        if (in.Flag()) result.index.push_back(Argument(depth + 1));
        // 标志和内容必须一致，否则写出的文件读不回来。
        if ((result.insertCall == 1) != !result.call.empty() || (result.insertIndex == 1) != !result.index.empty()) in.Fail();
        return result;
    }
    NodeItem Node(std::size_t depth) {
        NodeItem result;
        if (!Enter(depth)) return result;
        result.id = in.Id(); result.type = in.Int32(); result.enabled = in.Int32();
        if (!result.id || !ecas.insert(result.id).second) in.Fail();
        if (in.Flag()) result.branch = in.Int32();
        result.name = GetText(in);
        for (std::size_t i = in.Count(kSmallestNode); i && in.Ok(); --i) result.arguments.push_back(Argument(depth + 1));
        for (std::size_t i = in.Count(kSmallestNode); i && in.Ok(); --i) {
            result.children.push_back(Node(depth + 1));
            if (!result.children.back().branch) in.Fail();
        }
        return result;
    }
};

std::string GetOrder(ItemReader& in) {
    auto order = std::string(in.Text(4096));
    if (order.empty()) in.Fail();
    return order;
}
bool Header(ItemReader& in, ItemKind kind) { return in.U8() == kFormat && in.U8() == static_cast<std::uint8_t>(kind) && in.Ok(); }
ItemWriter Start(ItemKind kind) { ItemWriter out; out.U8(kFormat); out.U8(static_cast<std::uint8_t>(kind)); return out; }

void PutOrder(ItemWriter& out, const std::vector<OrderedItem>& items) {
    out.Number(items.size());
    for (const auto& item : items) { out.Id(item.id); out.Text(item.key); }
}
std::vector<OrderedItem> GetOrdered(ItemReader& in) {
    std::vector<OrderedItem> result;
    for (std::size_t i = in.Count(9); i && in.Ok(); --i) {
        OrderedItem item;
        item.id = in.Id(); item.key = GetOrder(in);
        if (!item.id) in.Fail();
        result.push_back(std::move(item));
    }
    return result;
}
// 编号大多从前往后递增，只写差值。
void PutIds(ItemWriter& out, const std::vector<StableId>& ids) {
    out.Number(ids.size());
    StableId previous = 0;
    for (const auto id : ids) { out.Signed(static_cast<std::int64_t>(id - previous)); previous = id; }
}
std::vector<StableId> GetIds(ItemReader& in) {
    std::vector<StableId> result;
    const auto count = in.Count(1);
    result.reserve(count);
    StableId previous = 0;
    for (std::size_t i = 0; i < count && in.Ok(); ++i) {
        previous += static_cast<StableId>(in.Signed());
        if (!previous) in.Fail();
        result.push_back(previous);
    }
    return result;
}
} // namespace

bool ArgumentItem::operator==(const ArgumentItem& other) const {
    return id == other.id && type == other.type && insertCall == other.insertCall && insertIndex == other.insertIndex
        && value == other.value && call == other.call && index == other.index;
}
bool NodeItem::operator==(const NodeItem& other) const {
    return id == other.id && type == other.type && enabled == other.enabled && branch == other.branch && name == other.name
        && arguments == other.arguments && children == other.children;
}

std::string EncodeItem(const TriggerItem& item) {
    auto out = Start(ItemKind::Trigger);
    out.Text(item.order); out.Id(item.category); out.Signed(item.rawCategory);
    Put(out, item.name); Put(out, item.description); Put(out, item.customText);
    for (const auto value : {item.type, item.enabled, item.customTextFlag, item.initiallyClosed, item.runOnInit}) out.Signed(value);
    out.Number(item.ecas.size());
    for (const auto& node : item.ecas) Put(out, node);
    return out.Take();
}
std::optional<TriggerItem> DecodeTriggerItem(std::string_view bytes) {
    ItemReader in(bytes);
    TriggerItem item;
    if (!Header(in, ItemKind::Trigger)) return std::nullopt;
    item.order = GetOrder(in); item.category = in.Id(); item.rawCategory = in.Int32();
    item.name = GetText(in); item.description = GetText(in); item.customText = GetText(in);
    for (auto* value : {&item.type, &item.enabled, &item.customTextFlag, &item.initiallyClosed, &item.runOnInit}) *value = in.Int32();
    NodeReader nodes{in, {}, {}, 0};
    for (std::size_t i = in.Count(kSmallestNode); i && in.Ok(); --i) {
        item.ecas.push_back(nodes.Node(1));
        if (item.ecas.back().branch) in.Fail(); // 根节点没有分支号
    }
    if (!in.Finished()) return std::nullopt;
    return item;
}

std::string EncodeItem(const CategoryItem& item) {
    auto out = Start(ItemKind::Category);
    out.Text(item.order); out.Signed(item.number); out.Signed(item.comment); Put(out, item.name);
    return out.Take();
}
std::optional<CategoryItem> DecodeCategoryItem(std::string_view bytes) {
    ItemReader in(bytes);
    CategoryItem item;
    if (!Header(in, ItemKind::Category)) return std::nullopt;
    item.order = GetOrder(in); item.number = in.Int32(); item.comment = in.Int32(); item.name = GetText(in);
    if (!in.Finished()) return std::nullopt;
    return item;
}

std::string EncodeItem(const VariableItem& item) {
    auto out = Start(ItemKind::Variable);
    out.Text(item.order); Put(out, item.name); Put(out, item.typeName); Put(out, item.value);
    for (const auto value : {item.unknown, item.isArray, item.size, item.hasDefault}) out.Signed(value);
    return out.Take();
}
std::optional<VariableItem> DecodeVariableItem(std::string_view bytes) {
    ItemReader in(bytes);
    VariableItem item;
    if (!Header(in, ItemKind::Variable)) return std::nullopt;
    item.order = GetOrder(in); item.name = GetText(in); item.typeName = GetText(in); item.value = GetText(in);
    for (auto* value : {&item.unknown, &item.isArray, &item.size, &item.hasDefault}) *value = in.Int32();
    if (!in.Finished()) return std::nullopt;
    return item;
}

std::string EncodeItem(const TriggerGlobalsItem& item) {
    auto out = Start(ItemKind::TriggerGlobals);
    Put(out, item.comment); Put(out, item.code);
    return out.Take();
}
std::optional<TriggerGlobalsItem> DecodeTriggerGlobalsItem(std::string_view bytes) {
    ItemReader in(bytes);
    TriggerGlobalsItem item;
    if (!Header(in, ItemKind::TriggerGlobals)) return std::nullopt;
    item.comment = GetText(in); item.code = GetText(in);
    if (!in.Finished()) return std::nullopt;
    return item;
}

std::string TriggerIdentityTable::Encode() const {
    ItemWriter out;
    out.U8(kFormat);
    PutOrder(out, categories); PutOrder(out, variables); PutOrder(out, triggers);
    PutIds(out, ecas); PutIds(out, arguments);
    return out.Take();
}
std::optional<TriggerIdentityTable> TriggerIdentityTable::Decode(std::string_view bytes) {
    ItemReader in(bytes);
    if (in.U8() != kFormat) return std::nullopt;
    TriggerIdentityTable table;
    table.categories = GetOrdered(in); table.variables = GetOrdered(in); table.triggers = GetOrdered(in);
    table.ecas = GetIds(in); table.arguments = GetIds(in);
    if (!in.Finished()) return std::nullopt;
    return table;
}

namespace Detail {
std::optional<TextItem> TextOf(const Trigger::RawText& text) {
    const auto bytes = text.ToBytes();
    if (!bytes.Succeeded() || !bytes.value) return std::nullopt;
    TextItem item{std::string(reinterpret_cast<const char*>(bytes.value->data()), bytes.value->size()), text.encoding};
    if (item.bytes.find('\0') != std::string::npos) return std::nullopt;
    return item;
}
std::optional<Trigger::RawText> RawOf(const TextItem& item) {
    return Trigger::DecodeSourceText(std::as_bytes(std::span(item.bytes)), item.encoding);
}
std::string ShownText(const TextItem& item) {
    constexpr std::size_t kMaximum = 200;
    const auto raw = RawOf(item);
    auto text = raw ? raw->text : Trigger::DecodeSourceText(std::as_bytes(std::span(item.bytes))).text;
    if (text.size() <= kMaximum) return text;
    std::size_t end = kMaximum;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) --end;
    text.resize(end);
    return text + "…";
}
} // namespace Detail

} // namespace War3Map::Collab
