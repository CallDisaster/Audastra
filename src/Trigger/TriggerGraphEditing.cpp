#include "War3MapCore/Trigger/TriggerGraphEditing.h"
#include "War3MapCore/Trigger/TriggerRemovalAudit.h"

#include "War3MapCore/Hash.h"
#include "War3MapCore/Jass/ByteLexical.h"
#include "War3MapCore/Runtime/LuaModuleNames.h"
#include "War3MapCore/Text/TextUtil.h"
#include "War3MapCore/Trigger/TriggerCodec.h"
#include "War3MapCore/Trigger/TriggerCodeEditing.h"
#include "War3MapCore/Trigger/TriggerCodeIdentityChange.h"
#include "War3MapCore/Trigger/TriggerDataText.h"
#include "War3MapCore/Trigger/TriggerDirectory.h"
#include "War3MapCore/Trigger/TriggerFeatureText.h"
#include "War3MapCore/Trigger/TriggerTextNotation.h"
#include "War3MapCore/Trigger/TriggerTypes.h"
#include "War3MapCore/Trigger/TriggerReal.h"
#include "War3MapCore/Trigger/TriggerValueSafety.h"
#include "War3MapCore/Trigger/TriggerVariableReference.h"
#include "TriggerArgumentReplacement.h"
#include "TriggerIdAllocation.h"
#include "TriggerCodecDefinitionLookupMemo.h"

#include <algorithm>
#include <cctype>
#include <limits>
#include <new>
#include <set>
#include <tuple>
#include <type_traits>
#include <unordered_set>

namespace War3Map::Trigger {
namespace {
constexpr const char* kDomain = "Trigger.GraphEdit";
Status Fail(std::string code, std::string message) { return Status::Failure(kDomain, std::move(code), std::move(message)); }
template<class T> Result<T> Failed(const Status& status) { Result<T> out; out.diagnostics = status.diagnostics; return out; }
template<class T, class U> Result<T> Failed(const Result<U>& result) { Result<T> out; out.diagnostics = result.diagnostics; return out; }
bool SameBinding(const TriggerGraphBinding& a, const TriggerGraphBinding& b) {
    return a.sourceWtgSha256 == b.sourceWtgSha256 && a.sourceWctSha256 == b.sourceWctSha256
        && a.uiCatalogSha256 == b.uiCatalogSha256 && a.currentWtgSha256 == b.currentWtgSha256
        && a.currentWctSha256 == b.currentWctSha256 && a.mapObjectReferencesSha256 == b.mapObjectReferencesSha256;
}
template<class T> T* Find(std::vector<T>& values, StableId id) {
    const auto at = std::find_if(values.begin(), values.end(), [id](const auto& value) { return value.id == id; });
    return at == values.end() ? nullptr : &*at;
}
Status SetText(RawText& text, const std::string& value) {
    RawText replacement{value, text.encoding, {}};
    const auto encoded = replacement.ToBytes();
    if (!encoded.Succeeded()) return {encoded.diagnostics};
    text = std::move(replacement); return Status::Ok();
}
bool SameRaw(const RawText& left, const RawText& right) {
    const auto a = left.ToBytes(), b = right.ToBytes();
    return a.Succeeded() && b.Succeeded() && left.text == right.text && left.encoding == right.encoding && *a.value == *b.value;
}
std::size_t RecordCount(const TriggerDocument& doc) {
    return doc.categories.size() + doc.variables.size() + doc.triggers.size() + doc.ecaNodes.size() + doc.argumentNodes.size();
}
std::optional<std::string_view> UiField(const UiDefinitionRevision& revision, std::string_view name) {
    const auto found = std::find_if(revision.fields.begin(), revision.fields.end(),
        [name](const auto& field) { return field.first == name; });
    return found == revision.fields.end() ? std::nullopt : std::optional<std::string_view>(found->second);
}
// 与 TriggerDocumentEditor::MoveEca 相同的挂载行规则：指定 before 时插在其前；否则按分支或 ECA 种类追加在同类末尾。
void InsertEcaIndex(const TriggerDocument& doc, std::vector<std::uint32_t>& target, std::uint32_t nodeIndex,
    std::optional<std::int32_t> childId, StableId beforeId) {
    std::size_t row = target.size();
    if (beforeId != 0) {
        const auto found = std::find_if(target.begin(), target.end(),
            [&](std::uint32_t existing) { return existing < doc.ecaNodes.size() && doc.ecaNodes[existing].id == beforeId; });
        if (found != target.end()) row = static_cast<std::size_t>(found - target.begin());
    } else if (childId.has_value()) {
        for (std::size_t index = target.size(); index > 0; --index) {
            if (doc.ecaNodes[target[index - 1]].childId == childId) { row = index; break; }
        }
    } else {
        const std::int32_t type = doc.ecaNodes[nodeIndex].type;
        for (std::size_t index = target.size(); index > 0; --index) {
            if (doc.ecaNodes[target[index - 1]].type == type) { row = index; break; }
        }
    }
    target.insert(target.begin() + static_cast<std::ptrdiff_t>(row), nodeIndex);
}

// 预算约束请求及新增工作，不限制既有地图总节点数。
struct RequestBudget {
    const TriggerGraphEditLimits& limits;
    std::size_t text = 0, records = 0;
    bool AddText(std::string_view value) {
        if (value.size() > limits.maxRequestTextBytes - text || value.find('\0') != std::string_view::npos) return false;
        text += value.size(); return true;
    }
    bool Ref(const GraphRecordRef& ref) { return AddText(ref.clientKey); }
    bool Parent(const GraphParentExpectation& parent) {
        if (parent.orderedChildren.size() > limits.maxRequestTextBytes / sizeof(GraphRecordRef) || !Ref(parent.owner)) return false;
        for (const auto& ref : parent.orderedChildren) if (!Ref(ref)) return false;
        return true;
    }
    bool Arg(const GraphArgumentValue& argument, std::size_t depth, bool existingRoot = false) {
        if (depth > limits.maxDepth || (!existingRoot && records++ >= limits.maxAddedRecords)
            || !AddText(argument.clientKey) || !AddText(argument.scalar.value) || !AddText(argument.origin)) return false;
        return (!argument.call || Eca(*argument.call, depth + 1)) && (!argument.index || Arg(*argument.index, depth + 1));
    }
    bool Eca(const GraphEcaValue& eca, std::size_t depth) {
        if (depth > limits.maxDepth || records++ >= limits.maxAddedRecords
            || !AddText(eca.clientKey) || !AddText(eca.function) || !AddText(eca.origin)) return false;
        for (const auto& arg : eca.arguments) if (!Arg(arg, depth + 1)) return false;
        for (const auto& child : eca.children) if (!child || !Eca(*child, depth + 1)) return false;
        return true;
    }
    bool Field(const GraphFieldValue& value) {
        return std::visit([&](const auto& item) {
            using T = std::decay_t<decltype(item)>;
            if constexpr (std::is_same_v<T, std::string>) return AddText(item);
            else if constexpr (std::is_same_v<T, GraphScalarValue>) return AddText(item.value);
            else return true;
        }, value);
    }
    bool Operation(const GraphEditOperation& op) {
        return std::visit([&](const auto& item) {
            using T = std::decay_t<decltype(item)>;
            if constexpr (std::is_same_v<T, GraphCreate>) {
                if (records++ >= limits.maxAddedRecords || !AddText(item.clientKey) || !Parent(item.parent)
                    || (item.before && !Ref(*item.before))) return false;
                return std::visit([&](const auto& value) {
                    using V = std::decay_t<decltype(value)>;
                    if (!AddText(value.name)) return false;
                    if constexpr (std::is_same_v<V, GraphVariableValue>) return AddText(value.typeName) && AddText(value.initialValue);
                    else if constexpr (std::is_same_v<V, GraphTriggerValue>) return AddText(value.description);
                    else return true;
                }, item.value);
            } else if constexpr (std::is_same_v<T, GraphSet>) {
                return Ref(item.target) && Field(item.expected) && Field(item.value);
            } else if constexpr (std::is_same_v<T, GraphRename>) {
                if (!Ref(item.target) || !AddText(item.expectedName.text) || !AddText(item.name)
                    || item.expectedName.originalBytes.size() > limits.maxRequestTextBytes - text) return false;
                text += item.expectedName.originalBytes.size();
                for (const auto& audit : item.codeAudits) {
                    for (const auto* value : {&audit.sourceSha256, &audit.uiCatalogSha256, &audit.oldName,
                             &audit.newName, &audit.oldSymbol, &audit.newSymbol, &audit.reason})
                        if (!AddText(*value)) return false;
                }
                return true;
            } else if constexpr (std::is_same_v<T, GraphMove>) {
                return Ref(item.target) && Parent(item.from) && Parent(item.to) && (!item.before || Ref(*item.before));
            } else if constexpr (std::is_same_v<T, GraphRemove>) {
                if (!Ref(item.target) || !AddText(item.expectedName) || !Parent(item.parent) || item.codeAudits.size() > 16384) return false;
                std::size_t blocks = 0;
                for (const auto& audit : item.codeAudits) {
                    if (!AddText(audit.reviewSha256) || !AddText(audit.decision) || !AddText(audit.reason)) return false;
                    if (audit.blocks.size() > 16384 - blocks) return false;
                    blocks += audit.blocks.size();
                    for (const auto& block : audit.blocks)
                        if (!AddText(block.sourceSha256) || !AddText(block.evidenceSha256)) return false;
                }
                return true;
            } else if constexpr (std::is_same_v<T, GraphBatchRemove>) {
                if ((item.targets.empty() && item.categoryIds.empty()) || item.targets.size() > 512 || item.categoryIds.size() > 128
                    || item.codeAudits.size() > 16385) return false;
                for (const auto& target : item.targets) {
                    if (!Ref(target.target) || !AddText(target.expectedName)) return false;
                }
                std::size_t blocks = 0;
                for (const auto& audit : item.codeAudits) {
                    if (!AddText(audit.reviewSha256) || !AddText(audit.decision) || !AddText(audit.reason)) return false;
                    if (audit.blocks.size() > 16384 - blocks) return false;
                    blocks += audit.blocks.size();
                    for (const auto& block : audit.blocks)
                        if (!AddText(block.sourceSha256) || !AddText(block.evidenceSha256)) return false;
                }
                return true;
            } else if constexpr (std::is_same_v<T, GraphReplaceArgument>) {
                return Ref(item.target) && AddText(item.expected.uiSignature) && AddText(item.expected.expectedType)
                    && AddText(item.expected.subtreeSha256) && Arg(item.value, 0, true);
            } else if constexpr (std::is_same_v<T, GraphInsertText>) {
                return Parent(item.parent) && (!item.before || Ref(*item.before)) && AddText(item.text);
            } else if constexpr (std::is_same_v<T, GraphReplaceTriggerText>) {
                return Ref(item.trigger) && AddText(item.text);
            } else if constexpr (std::is_same_v<T, GraphApplyFeatureText>) {
                return AddText(item.category) && AddText(item.text) && AddText(item.clientKey) && (!item.after || Ref(*item.after));
            } else if constexpr (std::is_same_v<T, GraphPatchTriggerText>) {
                return Ref(item.trigger) && AddText(item.expected) && AddText(item.text);
            } else if constexpr (std::is_same_v<T, GraphPatchCode>) {
                return (!item.trigger || Ref(*item.trigger)) && AddText(item.expected) && AddText(item.text);
            } else if constexpr (std::is_same_v<T, GraphReplaceTriggerCode>) {
                return Ref(item.trigger) && (!item.text || AddText(*item.text));
            } else if constexpr (std::is_same_v<T, GraphPlace>) {
                return Ref(item.target) && Ref(item.anchor);
            } else if constexpr (std::is_same_v<T, GraphCodeIdentityChange>) {
                return static_cast<bool>(item.prepared);
            } else {
                return Parent(item.parent) && (!item.before || Ref(*item.before)) && item.root && Eca(*item.root, 0);
            }
        }, op);
    }
};

// 把第 from..to 行换成 text（to = from - 1 表示插在 from 之前）；expected 须与现文这几行相同，换行写法不计。
// 没动的行逐字节不变，新写的行用 newline 收尾。source 是报错里请调用者重新读取的那份导出。
Result<std::string> PatchLines(std::string_view current, std::size_t from, std::size_t to,
    std::string_view expected, std::string_view text, std::string_view newline, const std::string& source) {
    const auto lines = Text::LineSpans(current);
    if (from < 1 || from > lines.size() + 1 || to + 1 < from || to > lines.size())
        return Failed<std::string>(Fail("TRIGGER_TEXT_PATCH_RANGE", "行号范围无效：当前导出共 " + std::to_string(lines.size()) + " 行。"));
    const auto wanted = Text::LineSpans(expected);
    bool same = wanted.size() == to + 1 - from;
    std::string actual;
    for (std::size_t line = from; line <= to; ++line) {
        const auto& at = lines[line - 1];
        const auto now = current.substr(at.begin, at.end - at.begin);
        if (same) same = now == expected.substr(wanted[line - from].begin, wanted[line - from].end - wanted[line - from].begin);
        if (actual.size() < 4096) actual.append(now) += '\n';
    }
    if (!same)
        return Failed<std::string>(Fail("TRIGGER_TEXT_PATCH_STALE", "第 " + std::to_string(from) + "–" + std::to_string(to)
            + " 行与 expected 不同，未修改；请重新读取 " + source + "。当前内容：\n" + std::string(Text::HeadUtf8(actual, 4096))));
    const auto begin = from <= lines.size() ? lines[from - 1].begin : current.size();
    const auto rest = to ? lines[to - 1].next : 0;
    const auto added = Text::LineSpans(text);
    std::string result(current.substr(0, begin));
    // 接在没有换行的最后一行后面：先把那一行收尾。
    if (!added.empty() && from == lines.size() + 1 && !lines.empty() && lines.back().next == lines.back().end) result += newline;
    for (std::size_t index = 0; index < added.size(); ++index) {
        result.append(text.substr(added[index].begin, added[index].end - added[index].begin));
        // 原文最后一行没有换行时，写到末尾的内容也不多出一行。
        const bool unended = rest == current.size() && !lines.empty() && lines.back().next == lines.back().end;
        if (index + 1 < added.size() || !unended) result += newline;
    }
    result.append(current.substr(rest));
    return Result<std::string>::Success(std::move(result));
}

// 代码里有没有 function name；注释和字符串里的不算。
bool DefinesFunction(std::string_view code, std::string_view name) {
    const auto word = [](char c) { return c == '_' || (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z'); };
    bool declared = false;
    for (std::size_t at = 0; at < code.size();) {
        if (const auto opaque = Jass::ScanByteOpaque(code, at)) { at = opaque->end; continue; }
        if (!word(code[at])) { ++at; continue; }
        const auto begin = at;
        while (at < code.size() && word(code[at])) ++at;
        const auto token = code.substr(begin, at - begin);
        if (declared && token == name) return true;
        declared = token == "function";
    }
    return false;
}

struct Editor {
    TriggerDocument& doc;
    const UiCatalog& catalog;
    TriggerTypeSystem types;
    const TriggerGraphEditLimits& limits;
    const MapObjectReferenceSnapshot* mapObjects;
    TriggerGraphEditReceipt receipt;
    std::unordered_set<StableId> typedEcas, typedArguments;
    std::set<StableId> typedVariables;
    std::uint64_t nextId;
    std::set<StableId> changedVariableTypes;
    std::set<StableId> newArrays; // 这一批里从普通变量改成数组的
    std::map<StableId, std::string> origins; // 紧凑写法节点的行列，诊断定位用
    // 整体替换时目标触发器原有的值，按所属触发器记录，只能留在原触发器里。
    std::set<std::pair<StableId, std::string>> preservedCode; // (触发器, 代码类参数值)
    std::set<std::tuple<StableId, std::string, std::string>> preservedLiterals; // (触发器, 期望类型, 固定值)
    bool allowNewCode = false; // 见 TriggerGraphEditBatch
    std::set<StableId> writtenCode; // 这一批整个写成代码的触发器

    void TouchEcaTree(std::uint32_t index, std::size_t depth = 0) {
        if (index >= doc.ecaNodes.size() || depth > limits.maxDepth) return;
        const auto& node = doc.ecaNodes[index]; typedEcas.insert(node.id);
        for (const auto arg : node.arguments) if (arg < doc.argumentNodes.size() && doc.argumentNodes[arg].callEca)
            TouchEcaTree(*doc.argumentNodes[arg].callEca, depth + 1);
        for (const auto arg : node.arguments) if (arg < doc.argumentNodes.size()) {
            auto index = doc.argumentNodes[arg].indexArgument;
            for (std::size_t indexDepth = depth; index && *index < doc.argumentNodes.size() && indexDepth <= limits.maxDepth; ++indexDepth) {
                const auto& nested = doc.argumentNodes[*index];
                if (nested.callEca) TouchEcaTree(*nested.callEca, indexDepth + 1);
                index = nested.indexArgument;
            }
        }
        for (const auto child : node.children) TouchEcaTree(child, depth + 1);
    }

    Result<StableId> NewId() {
        const auto id = detail::AllocateId(nextId);
        return id ? Result<StableId>::Success(id) : Result<StableId>::Failure(kDomain, "TRIGGER_GRAPH_ID_EXHAUSTED", "批次稳定 ID 空间已耗尽。");
    }

    bool Exists(GraphRecordKind kind, StableId id) {
        switch (kind) {
        case GraphRecordKind::Category: return Find(doc.categories, id) != nullptr;
        case GraphRecordKind::Variable: return Find(doc.variables, id) != nullptr;
        case GraphRecordKind::Trigger: return Find(doc.triggers, id) != nullptr;
        case GraphRecordKind::Eca: return Find(doc.ecaNodes, id) != nullptr;
        case GraphRecordKind::Argument: return Find(doc.argumentNodes, id) != nullptr;
        }
        return false;
    }
    // 引用须用查询结果各行 ref 里的稳定编号；分类行另有 WTG 分类号 category_id，常被误用，单独指出。
    std::string MissingMessage(GraphRecordKind kind, StableId id) const {
        static constexpr const char* names[] = {"category", "variable", "trigger", "eca", "argument"};
        const auto index = static_cast<std::size_t>(kind);
        std::string message = std::string("目标对象不在当前文档中：") + (index < std::size(names) ? names[index] : "unknown") +
            " " + std::to_string(id) + "。引用请用查询结果中该行 ref 的 id。";
        const auto category = std::find_if(doc.categories.begin(), doc.categories.end(),
            [&](const auto& row) { return static_cast<StableId>(row.categoryId) == id; });
        if (kind == GraphRecordKind::Category && category != doc.categories.end())
            message += "该数字是分类“" + category->name.text + "”的 WTG 分类号 category_id，它的 ref.id 是 " +
                std::to_string(category->id) + "。";
        return message;
    }
    Result<StableId> Resolve(const GraphRecordRef& ref) {
        if ((ref.id != 0) == !ref.clientKey.empty())
            return Result<StableId>::Failure(kDomain, "TRIGGER_GRAPH_REF_INVALID", "对象引用须恰有 stableId 或批内 clientKey。");
        StableId id = ref.id;
        if (!ref.clientKey.empty()) {
            const auto found = receipt.created.find(ref.clientKey);
            if (found == receipt.created.end() || found->second.kind != ref.kind)
                return Result<StableId>::Failure(kDomain, "TRIGGER_GRAPH_LOCAL_KEY_MISSING", "批内对象尚未创建或记录种类不符：" + ref.clientKey);
            id = found->second.id;
        }
        if (!Exists(ref.kind, id)) return Result<StableId>::Failure(kDomain, "TRIGGER_GRAPH_RECORD_MISSING", MissingMessage(ref.kind, id));
        return Result<StableId>::Success(id);
    }
    Status Bind(std::string_view key, GraphRecordKind kind, StableId id, bool required = false) {
        if (key.empty()) return required ? Fail("TRIGGER_GRAPH_LOCAL_KEY_INVALID", "创建记录必须有非空 clientKey。") : Status::Ok();
        if (key.size() > 128 || !receipt.created.emplace(std::string(key), GraphRecordRef{kind, id, {}}).second)
            return Fail("TRIGGER_GRAPH_LOCAL_KEY_DUPLICATE", "批内 clientKey 重复或超长：" + std::string(key));
        return Status::Ok();
    }
    Result<std::vector<StableId>> Children(const GraphParentExpectation& parent) {
        std::vector<StableId> ids;
        if (parent.kind == GraphParentKind::Categories || parent.kind == GraphParentKind::Variables) {
            if (parent.owner.id != 0 || !parent.owner.clientKey.empty() || parent.childBranch)
                return Result<std::vector<StableId>>::Failure(kDomain, "TRIGGER_GRAPH_PARENT_INVALID", "文档根不能带 owner 或分支。");
            if (parent.kind == GraphParentKind::Categories) for (const auto& row : doc.categories) ids.push_back(row.id);
            else for (const auto& row : doc.variables) ids.push_back(row.id);
        } else {
            const auto owner = Resolve(parent.owner); if (!owner.Succeeded()) return Failed<std::vector<StableId>>(owner);
            const auto append = [&](const std::vector<std::uint32_t>& indices) {
                for (const auto index : indices) { if (index >= doc.ecaNodes.size()) return false; ids.push_back(doc.ecaNodes[index].id); }
                return true;
            };
            if (parent.kind == GraphParentKind::CategoryTriggers && parent.owner.kind == GraphRecordKind::Category && !parent.childBranch) {
                const auto category = Find(doc.categories, *owner.value)->categoryId;
                for (const auto& row : doc.triggers) if (row.categoryId == category) ids.push_back(row.id);
            } else if (parent.kind == GraphParentKind::TriggerEcas && parent.owner.kind == GraphRecordKind::Trigger && !parent.childBranch) {
                if (!append(Find(doc.triggers, *owner.value)->ecas)) return Result<std::vector<StableId>>::Failure(kDomain, "TRIGGER_GRAPH_PARENT_INVALID", "根节点索引无效。");
            } else if (parent.kind == GraphParentKind::EcaChildren && parent.owner.kind == GraphRecordKind::Eca && parent.childBranch && *parent.childBranch >= 0) {
                // guard 包含全部分支顺序，childBranch 只决定新节点的挂载分支。
                if (!append(Find(doc.ecaNodes, *owner.value)->children)) return Result<std::vector<StableId>>::Failure(kDomain, "TRIGGER_GRAPH_PARENT_INVALID", "子节点索引无效。");
            } else return Result<std::vector<StableId>>::Failure(kDomain, "TRIGGER_GRAPH_PARENT_INVALID", "父种类、owner 和分支不匹配。");
        }
        return Result<std::vector<StableId>>::Success(std::move(ids));
    }
    GraphRecordKind ChildKind(GraphParentKind kind) const {
        switch (kind) {
        case GraphParentKind::Categories: return GraphRecordKind::Category;
        case GraphParentKind::Variables: return GraphRecordKind::Variable;
        case GraphParentKind::CategoryTriggers: return GraphRecordKind::Trigger;
        default: return GraphRecordKind::Eca;
        }
    }
    Status Guard(const GraphParentExpectation& parent, std::optional<StableId> member = {}) {
        const auto children = Children(parent); if (!children.Succeeded()) return {children.diagnostics};
        if (children.value->size() != parent.orderedChildren.size()) return Fail("TRIGGER_GRAPH_ORDER_STALE", "父列表数量已变化。");
        for (std::size_t i = 0; i < children.value->size(); ++i) {
            if (parent.orderedChildren[i].kind != ChildKind(parent.kind)) return Fail("TRIGGER_GRAPH_PARENT_INVALID", "顺序 guard 的记录种类不符。");
            const auto id = Resolve(parent.orderedChildren[i]); if (!id.Succeeded()) return {id.diagnostics};
            if (*id.value != (*children.value)[i]) return Fail("TRIGGER_GRAPH_ORDER_STALE", "父列表顺序已变化。");
        }
        if (member && std::find(children.value->begin(), children.value->end(), *member) == children.value->end())
            return Fail("TRIGGER_GRAPH_MOUNT_STALE", "目标不属于声明的父列表。");
        if (member && parent.kind == GraphParentKind::EcaChildren && Find(doc.ecaNodes, *member)->childId != parent.childBranch)
            return Fail("TRIGGER_GRAPH_BRANCH_MISMATCH", "目标的原分支号已变化。");
        return Status::Ok();
    }
    Result<StableId> Before(const GraphParentExpectation& parent, const std::optional<GraphRecordRef>& before) {
        if (!before) return Result<StableId>::Success(0);
        if (before->kind != ChildKind(parent.kind)) return Result<StableId>::Failure(kDomain, "TRIGGER_GRAPH_PARENT_INVALID", "before 对象种类不符。");
        const auto id = Resolve(*before); if (!id.Succeeded()) return id;
        const auto children = Children(parent); if (!children.Succeeded()) return Failed<StableId>(children);
        if (std::find(children.value->begin(), children.value->end(), *id.value) == children.value->end())
            return Result<StableId>::Failure(kDomain, "TRIGGER_GRAPH_BEFORE_MISSING", "before 对象不在目标父列表中，拒绝静默追加。");
        if (parent.kind == GraphParentKind::EcaChildren && Find(doc.ecaNodes, *id.value)->childId != parent.childBranch)
            return Result<StableId>::Failure(kDomain, "TRIGGER_GRAPH_BRANCH_MISMATCH", "before 对象属于其他分支。");
        return id;
    }
    Status Position(GraphRecordKind kind, StableId id, const GraphParentExpectation& parent, StableId before) {
        if (kind != ChildKind(parent.kind)) return Fail("TRIGGER_GRAPH_PARENT_INVALID", "记录不能放入该父列表。");
        if (kind == GraphRecordKind::Category) return TriggerDirectoryEditor::MoveCategory(doc, Find(doc.categories, id)->categoryId,
            before ? std::optional(Find(doc.categories, before)->categoryId) : std::nullopt);
        if (kind == GraphRecordKind::Trigger) {
            const auto owner = Resolve(parent.owner); if (!owner.Succeeded()) return {owner.diagnostics};
            return TriggerDirectoryEditor::MoveTrigger(doc, id, Find(doc.categories, *owner.value)->categoryId, before);
        }
        if (kind == GraphRecordKind::Eca) {
            const auto owner = Resolve(parent.owner); if (!owner.Succeeded()) return {owner.diagnostics};
            auto moved = TriggerDocumentEditor::MoveEca(doc, id,
                parent.kind == GraphParentKind::TriggerEcas ? *owner.value : 0,
                parent.kind == GraphParentKind::EcaChildren ? *owner.value : 0, parent.childBranch, before);
            return {std::move(moved.diagnostics)};
        }
        return Fail("TRIGGER_GRAPH_MOVE_UNSUPPORTED", "变量顺序不影响此批次；尚未开放变量重排。");
    }
    // 类型可以写编辑器里显示的名字；认不出的照原样往下走，由 ValidateVariable 说明。
    std::string VariableType(const std::string& written) const { return types.GlobalTypeNamed(written).value_or(written); }
    Status ValidateVariable(const VariableRecord& variable) {
        const auto* type = types.Find(variable.typeName.text);
        if (!type || !type->canBeGlobal) return Fail("TRIGGER_GRAPH_VARIABLE_TYPE", "没有可以做变量的类型“" + variable.typeName.text
            + "”。写类型名（integer、real、string、boolean、unit…），或编辑器里显示的名字（整数、实数…）。");
        if (variable.size <= 0 || variable.size > 8192 || (variable.isArray == 0 && variable.size != 1))
            return Fail("TRIGGER_GRAPH_VARIABLE_ARRAY", "数组长度须为 1..8192；标量长度须为 1。");
        if (variable.hasDefault != 0) {
            if (types.LiteralKind(variable.typeName.text) == TriggerTypeSystem::Literal::Script)
                return Fail("TRIGGER_GRAPH_CODE_UNSUPPORTED", "通用 T 批次不接受代码初值。");
            if (const auto preset = FindPreset(catalog, variable.value.text)) {
                if (!types.Accepts(variable.typeName.text, preset->type)) return Fail("TRIGGER_GRAPH_TYPE_MISMATCH", "变量初值预设类型不符。");
            } else {
                if (types.LiteralKind(variable.typeName.text) == TriggerTypeSystem::Literal::Other && variable.value.text != "null")
                    return Fail("TRIGGER_GRAPH_INITIAL_VALUE_UNSUPPORTED", "该变量初值须为真实预设或明确 null，不能注入表达式。");
                return types.ValidateLiteral(variable.typeName.text, variable.value.text);
            }
        }
        return Status::Ok();
    }
    Status Apply(const GraphCreate& op) {
        if (auto status = Guard(op.parent); !status.Succeeded()) return status;
        const auto before = Before(op.parent, op.before); if (!before.Succeeded()) return {before.diagnostics};
        return std::visit([&](const auto& value) -> Status {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, GraphCategoryValue>) {
                if (op.parent.kind != GraphParentKind::Categories) return Fail("TRIGGER_GRAPH_PARENT_INVALID", "类别须位于文档类别列表。");
                if (auto valid = TriggerDirectoryEditor::ValidateCategoryName(doc, value.name); !valid.Succeeded()) return valid;
                const auto added = TriggerDirectoryEditor::AddCategory(doc, value.name); if (!added.Succeeded()) return {added.diagnostics};
                auto* row = &doc.categories.back(); row->comment = value.comment ? 1 : 0;
                const auto identity = NewId(); if (!identity.Succeeded()) return {identity.diagnostics}; row->id = *identity.value;
                if (auto status = Bind(op.clientKey, GraphRecordKind::Category, row->id, true); !status.Succeeded()) return status;
                return Position(GraphRecordKind::Category, row->id, op.parent, *before.value);
            } else if constexpr (std::is_same_v<T, GraphVariableValue>) {
                if (op.parent.kind != GraphParentKind::Variables || op.before) return Fail("TRIGGER_GRAPH_PARENT_INVALID", "变量创建仅按完整原列表追加。");
                if (auto status = TriggerDocumentEditor::AddVariable(doc, value.name, VariableType(value.typeName), value.isArray); !status.Succeeded()) return status;
                auto& row = doc.variables.back(); row.size = value.arraySize; row.hasDefault = value.initialized ? 1 : 0;
                const auto identity = NewId(); if (!identity.Succeeded()) return {identity.diagnostics}; row.id = *identity.value;
                if (auto status = SetText(row.value, value.initialValue); !status.Succeeded()) return status;
                // 同名 no-op 调用复用原子编辑器的标识符规则；不修改已有代码。
                const auto checked = TriggerDocumentEditor::RenameVariableAtomic(doc, catalog, row.id, value.name);
                if (!checked.Succeeded()) return {checked.diagnostics};
                if (auto valid = ValidateVariable(row); !valid.Succeeded()) return valid;
                typedVariables.insert(row.id); return Bind(op.clientKey, GraphRecordKind::Variable, row.id, true);
            } else {
                if (op.parent.kind != GraphParentKind::CategoryTriggers) return Fail("TRIGGER_GRAPH_PARENT_INVALID", "触发器须位于真实类别。");
                const auto owner = Resolve(op.parent.owner); if (!owner.Succeeded()) return {owner.diagnostics};
                if (auto status = TriggerDirectoryEditor::ValidateTriggerName(doc, value.name); !status.Succeeded()) return status;
                const auto added = TriggerDocumentEditor::AddTrigger(doc, Find(doc.categories, *owner.value)->categoryId, value.name);
                if (!added.Succeeded()) return {added.diagnostics};
                auto* row = Find(doc.triggers, *added.value);
                const auto identity = NewId(); if (!identity.Succeeded()) return {identity.diagnostics}; row->id = *identity.value;
                row->enabled = value.enabled ? 1 : 0; row->initiallyClosed = value.initiallyOn ? 0 : 1;
                row->runOnInit = value.runOnInit ? 1 : 0; row->type = value.comment ? 1 : 0;
                if (auto status = TriggerDocumentEditor::SetTriggerComment(doc, row->id, Text::WithLineBreaks(value.description, Text::kEditorLineBreak));
                    !status.Succeeded()) return status;
                if (auto status = Bind(op.clientKey, GraphRecordKind::Trigger, row->id, true); !status.Succeeded()) return status;
                return Position(GraphRecordKind::Trigger, row->id, op.parent, *before.value);
            }
        }, op.value);
    }
    Result<GraphFieldValue> Field(GraphRecordKind kind, StableId id, GraphField field) {
        if (kind == GraphRecordKind::Category && field == GraphField::Comment) return Result<GraphFieldValue>::Success(Find(doc.categories, id)->comment != 0);
        if (kind == GraphRecordKind::Trigger) {
            const auto* row = Find(doc.triggers, id);
            switch (field) {
            case GraphField::Comment: return Result<GraphFieldValue>::Success(row->type != 0);
            case GraphField::Description: return Result<GraphFieldValue>::Success(row->description.text);
            case GraphField::Enabled: return Result<GraphFieldValue>::Success(row->enabled != 0);
            case GraphField::InitiallyOn: return Result<GraphFieldValue>::Success(row->initiallyClosed == 0);
            case GraphField::RunOnInit: return Result<GraphFieldValue>::Success(row->runOnInit != 0);
            default: break;
            }
        }
        if (kind == GraphRecordKind::Variable) {
            const auto* row = Find(doc.variables, id);
            switch (field) {
            case GraphField::VariableType: return Result<GraphFieldValue>::Success(row->typeName.text);
            case GraphField::VariableArray: return Result<GraphFieldValue>::Success(row->isArray != 0);
            case GraphField::VariableArraySize: return Result<GraphFieldValue>::Success(row->size);
            case GraphField::VariableInitialized: return Result<GraphFieldValue>::Success(row->hasDefault != 0);
            case GraphField::VariableInitialValue: return Result<GraphFieldValue>::Success(row->value.text);
            default: break;
            }
        }
        if (kind == GraphRecordKind::Eca && field == GraphField::Enabled) return Result<GraphFieldValue>::Success(Find(doc.ecaNodes, id)->enabled != 0);
        if (kind == GraphRecordKind::Argument && field == GraphField::ArgumentScalar) {
            const auto* row = Find(doc.argumentNodes, id);
            if (row->callEca || row->indexArgument) return Result<GraphFieldValue>::Failure(kDomain, "TRIGGER_GRAPH_ARGUMENT_COMPLEX", "复杂参数使用有 guard 的移除/插入完整子树，不丢弃 call/index。");
            return Result<GraphFieldValue>::Success(GraphScalarValue{row->type, row->value.text});
        }
        return Result<GraphFieldValue>::Failure(kDomain, "TRIGGER_GRAPH_FIELD_UNSUPPORTED", "该字段不适用或属于尚未开放的代码字段。");
    }
    Status Apply(const GraphSet& op) {
        const auto id = Resolve(op.target); if (!id.Succeeded()) return {id.diagnostics};
        const auto current = Field(op.target.kind, *id.value, op.field); if (!current.Succeeded()) return {current.diagnostics};
        // 注释存的是 Text::kEditorLineBreak，调用方常按 \n 报前值；换行写成哪一种不算变化。
        const auto said = [&](const GraphFieldValue& value) {
            const auto* text = op.field == GraphField::Description ? std::get_if<std::string>(&value) : nullptr;
            return text ? GraphFieldValue(Text::WithLineBreaks(*text, "\n")) : value;
        };
        if (said(*current.value) != said(op.expected)) return Fail("TRIGGER_GRAPH_FIELD_STALE", "字段前值已变化。");
        if (op.value.index() != current.value->index()) return Fail("TRIGGER_GRAPH_FIELD_TYPE", "字段新值类型不符，禁止字符串转布尔/整数。");
        if (op.target.kind == GraphRecordKind::Trigger) {
            auto* row = Find(doc.triggers, *id.value);
            if (row->customTextFlag) return Fail("TRIGGER_GRAPH_CUSTOM_READ_ONLY", "完整 T 批次不编辑既有自定义脚本触发器。");
            switch (op.field) {
            case GraphField::Comment: row->type = std::get<bool>(op.value) ? 1 : 0; return Status::Ok();
            case GraphField::Description:
                return TriggerDocumentEditor::SetTriggerComment(doc, row->id, Text::WithLineBreaks(std::get<std::string>(op.value), Text::kEditorLineBreak));
            case GraphField::Enabled:
                if (std::get<bool>(op.value)) for (const auto root : row->ecas) TouchEcaTree(root);
                return TriggerDocumentEditor::SetTriggerEnabled(doc, row->id, std::get<bool>(op.value));
            case GraphField::InitiallyOn: return TriggerDocumentEditor::SetTriggerInitiallyOn(doc, row->id, std::get<bool>(op.value));
            case GraphField::RunOnInit: return TriggerDocumentEditor::SetTriggerRunOnInit(doc, row->id, std::get<bool>(op.value));
            default: break;
            }
        } else if (op.target.kind == GraphRecordKind::Category) {
            Find(doc.categories, *id.value)->comment = std::get<bool>(op.value) ? 1 : 0; return Status::Ok();
        } else if (op.target.kind == GraphRecordKind::Variable) {
            auto* row = Find(doc.variables, *id.value); typedVariables.insert(row->id);
            switch (op.field) {
            case GraphField::VariableType:
                changedVariableTypes.insert(row->id);
                return SetText(row->typeName, VariableType(std::get<std::string>(op.value)));
            case GraphField::VariableArray: {
                const bool array = std::get<bool>(op.value);
                if (array && row->isArray == 0) newArrays.insert(row->id);
                if (!array) newArrays.erase(row->id);
                row->isArray = array ? 1 : 0;
                break;
            }
            case GraphField::VariableArraySize: row->size = std::get<std::int32_t>(op.value); break;
            case GraphField::VariableInitialized: row->hasDefault = std::get<bool>(op.value) ? 1 : 0; break;
            case GraphField::VariableInitialValue: return SetText(row->value, std::get<std::string>(op.value));
            default: break;
            }
            return Status::Ok();
        } else if (op.target.kind == GraphRecordKind::Eca) {
            if (std::get<bool>(op.value)) {
                const auto* node = Find(doc.ecaNodes, *id.value);
                if (node) TouchEcaTree(static_cast<std::uint32_t>(node - doc.ecaNodes.data()));
            }
            return TriggerDocumentEditor::SetEcaEnabled(doc, *id.value, std::get<bool>(op.value));
        } else {
            const auto& scalar = std::get<GraphScalarValue>(op.value); typedArguments.insert(*id.value);
            return TriggerDocumentEditor::SetScalarArgument(doc, *id.value, scalar.kind, scalar.value);
        }
        return Fail("TRIGGER_GRAPH_FIELD_UNSUPPORTED", "字段不适用。");
    }
    Status Apply(const GraphCodeIdentityChange& op) {
        if (!op.prepared) return Fail("TRIGGER_CODE_SOURCE_STALE", "没有核定的代码身份计划。");
        const auto applied = op.prepared->ApplyTo(doc, catalog);
        if (applied.Succeeded()) {
            ++receipt.codeIdentityChanges;
            nextId = detail::NextGeneratedCounter(doc);
        }
        return applied;
    }
    Status Apply(const GraphRename& op) {
        const auto id = Resolve(op.target); if (!id.Succeeded()) return {id.diagnostics};
        RawText* name = nullptr;
        if (op.target.kind == GraphRecordKind::Category) name = &Find(doc.categories, *id.value)->name;
        if (op.target.kind == GraphRecordKind::Variable) name = &Find(doc.variables, *id.value)->name;
        if (op.target.kind == GraphRecordKind::Trigger) {
            const auto* row = Find(doc.triggers, *id.value);
            if (row->customTextFlag) return Fail("TRIGGER_GRAPH_CUSTOM_READ_ONLY", "完整 T 批次不重命名既有自定义脚本触发器。");
            name = &Find(doc.triggers, *id.value)->name;
        }
        if (!name) return Fail("TRIGGER_GRAPH_RENAME_UNSUPPORTED", "只有类别、变量和触发器声明可重命名。");
        if (!SameRaw(*name, op.expectedName)) return Fail("TRIGGER_GRAPH_NAME_STALE", "名称原字节、编码或解码值已变化。");
        if (op.target.kind == GraphRecordKind::Category) {
            if (!op.codeAudits.empty()) return Fail("TRIGGER_GRAPH_RENAME_AUDIT_INVALID", "类别改名不接受符号代码审计。");
            const auto category = Find(doc.categories, *id.value)->categoryId;
            if (auto status = TriggerDirectoryEditor::ValidateCategoryName(doc, op.name, category); !status.Succeeded()) return status;
            return TriggerDirectoryEditor::RenameCategory(doc, category, op.name);
        }
        if (op.target.kind == GraphRecordKind::Trigger) {
            // 名称、重名、结构等错误优先报出；编辑器核查过不含旧名称、也没有按名称动态调用的块自动放行，
            // 其余块逐块报位置和原文，等调用方审计。代码只扫一遍。
            auto renamed = TriggerDocumentEditor::RenameTriggerReviewed(doc, catalog, *id.value, op.name, op.codeAudits, op.acceptDynamicLookups);
            if (!renamed.Succeeded()) return {renamed.diagnostics};
            receipt.renames.push_back(std::move(*renamed.value)); return Status::Ok();
        }
        auto renamed = TriggerDocumentEditor::RenameVariableAtomic(doc, catalog, *id.value, op.name, op.codeAudits);
        if (!renamed.Succeeded()) return {renamed.diagnostics};
        receipt.renames.push_back(std::move(*renamed.value)); return Status::Ok();
    }
    Status Apply(const GraphMove& op) {
        const auto id = Resolve(op.target); if (!id.Succeeded()) return {id.diagnostics};
        if (auto status = Guard(op.from, *id.value); !status.Succeeded()) return status;
        if (auto status = Guard(op.to); !status.Succeeded()) return status;
        const auto before = Before(op.to, op.before); if (!before.Succeeded()) return {before.diagnostics};
        return Position(op.target.kind, *id.value, op.to, *before.value);
    }
    Status Apply(const GraphPlace& op) {
        if (op.target.kind != op.anchor.kind || (op.target.kind != GraphRecordKind::Trigger && op.target.kind != GraphRecordKind::Category))
            return Fail("TRIGGER_GRAPH_PLACE_UNSUPPORTED", "轻量移动只支持触发器或类别，且 target 与 anchor 种类相同；ECA 用 patch_trigger_text 改写。");
        const auto id = Resolve(op.target); if (!id.Succeeded()) return {id.diagnostics};
        const auto anchor = Resolve(op.anchor); if (!anchor.Succeeded()) return {anchor.diagnostics};
        if (*id.value == *anchor.value) return Fail("TRIGGER_GRAPH_PLACE_SELF", "target 与 anchor 是同一个记录。");
        GraphParentExpectation parent{GraphParentKind::Categories, {}, {}, std::nullopt};
        if (op.target.kind == GraphRecordKind::Trigger) {
            const auto categoryId = Find(doc.triggers, *anchor.value)->categoryId;
            const auto category = std::find_if(doc.categories.begin(), doc.categories.end(), [&](const auto& row) { return row.categoryId == categoryId; });
            if (category == doc.categories.end()) return Fail("TRIGGER_GRAPH_PARENT_INVALID", "anchor 所在类别不存在。");
            parent = {GraphParentKind::CategoryTriggers, {GraphRecordKind::Category, category->id, {}}, {}, std::nullopt};
        }
        const auto children = Children(parent); if (!children.Succeeded()) return {children.diagnostics};
        auto at = std::find(children.value->begin(), children.value->end(), *anchor.value);
        StableId before = *anchor.value;
        if (op.after) {
            before = 0;
            for (++at; at != children.value->end(); ++at) if (*at != *id.value) { before = *at; break; }
        }
        return Position(op.target.kind, *id.value, parent, before);
    }
    Status Apply(const GraphRemove& op) {
        const auto id = Resolve(op.target); if (!id.Succeeded()) return {id.diagnostics};
        if (auto status = Guard(op.parent, *id.value); !status.Succeeded()) return status;
        if (op.target.kind != ChildKind(op.parent.kind)) return Fail("TRIGGER_GRAPH_PARENT_INVALID", "移除对象的父种类不符。");
        std::string name;
        switch (op.target.kind) {
        case GraphRecordKind::Category: name = Find(doc.categories, *id.value)->name.text; break;
        case GraphRecordKind::Variable: name = Find(doc.variables, *id.value)->name.text; break;
        case GraphRecordKind::Trigger: name = Find(doc.triggers, *id.value)->name.text; break;
        case GraphRecordKind::Eca: name = Find(doc.ecaNodes, *id.value)->name.text; break;
        default: return Fail("TRIGGER_GRAPH_REMOVE_UNSUPPORTED", "不能直接移除参数槽。");
        }
        if (name != op.expectedName) return Fail("TRIGGER_GRAPH_NAME_STALE", "移除目标名称前值已变化。");
        if (op.target.kind == GraphRecordKind::Category) return TriggerDirectoryEditor::RemoveEmptyCategory(doc, Find(doc.categories, *id.value)->categoryId);
        if (op.target.kind == GraphRecordKind::Eca) {
            auto removed = TriggerDocumentEditor::RemoveEcaSubtree(doc, *id.value); return {std::move(removed.diagnostics)};
        }
        auto resolved = op; resolved.target.id = *id.value; resolved.target.clientKey.clear();
        if (auto checked = CheckDeclarationRemovalAudit(doc, catalog, resolved, mapObjects, &limits.removalPreprocessProvider); !checked.Succeeded()) return checked;
        receipt.removalAudits.insert(receipt.removalAudits.end(), op.codeAudits.begin(), op.codeAudits.end());
        if (op.target.kind == GraphRecordKind::Variable) return TriggerDocumentEditor::RemoveVariable(doc, name);
        if (Find(doc.triggers, *id.value)->customTextFlag) return Fail("TRIGGER_GRAPH_CUSTOM_READ_ONLY", "不能删除既有自定义代码槽。");
        auto removed = TriggerDocumentEditor::RemoveTrigger(doc, *id.value); return {std::move(removed.diagnostics)};
    }
    Status Apply(const GraphBatchRemove& op) {
        if (op.targets.empty() && op.categoryIds.empty())
            return Fail("TRIGGER_REMOVE_BATCH_EMPTY", "批量删除至少需要一个触发器、变量或分类。");
        if (op.targets.size() > 512 || op.categoryIds.size() > 128)
            return Fail("TRIGGER_REMOVE_BATCH_BUDGET", "批量删除超出上限（最多 512 个声明与 128 个分类）。");
        std::vector<GraphRemove> resolvedTargets;
        resolvedTargets.reserve(op.targets.size());
        std::vector<StableId> triggerIds, variableIds;
        std::set<std::pair<GraphRecordKind, StableId>> seenTargets;
        for (const auto& item : op.targets) {
            const auto id = Resolve(item.target);
            if (!id.Succeeded()) return {id.diagnostics};
            if (item.target.kind != GraphRecordKind::Trigger && item.target.kind != GraphRecordKind::Variable)
                return Fail("TRIGGER_GRAPH_REMOVE_UNSUPPORTED", "批量删除声明只支持触发器或变量。");
            if (!seenTargets.emplace(item.target.kind, *id.value).second)
                return Fail("TRIGGER_REMOVE_BATCH_DUPLICATE", "批量删除列表中包含重复目标。");
            if (item.target.kind == GraphRecordKind::Variable) {
                const auto* variable = Find(doc.variables, *id.value);
                if (!variable || variable->name.text != item.expectedName)
                    return Fail("TRIGGER_GRAPH_NAME_STALE", "批量删除变量身份或名称前值已变化：" + item.expectedName);
                variableIds.push_back(*id.value);
            } else {
                const auto* trigger = Find(doc.triggers, *id.value);
                if (!trigger || trigger->name.text != item.expectedName)
                    return Fail("TRIGGER_GRAPH_NAME_STALE", "批量删除触发器身份或名称前值已变化：" + item.expectedName);
                if (trigger->customTextFlag != 0)
                    return Fail("TRIGGER_GRAPH_CUSTOM_READ_ONLY", "批量删除不能删除既有自定义代码槽：" + item.expectedName);
                triggerIds.push_back(*id.value);
            }
            GraphRemove resolved;
            resolved.target = {item.target.kind, *id.value, {}};
            resolved.expectedName = item.expectedName;
            resolvedTargets.push_back(std::move(resolved));
        }
        std::set<StableId> seenCategories;
        for (const StableId catId : op.categoryIds) {
            if (!seenCategories.insert(catId).second)
                return Fail("TRIGGER_REMOVE_BATCH_DUPLICATE", "批量删除分类列表中存在重复 ID。");
            if (!Find(doc.categories, catId))
                return Fail("TRIGGER_GRAPH_TARGET_MISSING", "批量删除中找不到目标分类。");
        }
        if (!resolvedTargets.empty()) {
            const BatchRemovalPreprocessProvider* provider = limits.batchRemovalPreprocessProvider
                ? &limits.batchRemovalPreprocessProvider : nullptr;
            if (auto checked = CheckBatchDeclarationRemovalAudit(doc, catalog, resolvedTargets, op.codeAudits, mapObjects, provider);
                !checked.Succeeded()) return checked;
            receipt.removalAudits.insert(receipt.removalAudits.end(), op.codeAudits.begin(), op.codeAudits.end());
        }
        if (!triggerIds.empty()) {
            if (auto removed = TriggerDocumentEditor::RemoveTriggers(doc, triggerIds); !removed.Succeeded()) return removed;
        }
        if (!variableIds.empty()) {
            if (auto removed = TriggerDocumentEditor::RemoveVariables(doc, variableIds); !removed.Succeeded()) return removed;
        }
        for (const StableId catId : op.categoryIds) {
            const auto* cat = Find(doc.categories, catId);
            if (!cat) return Fail("TRIGGER_GRAPH_TARGET_MISSING", "批量删除中找不到目标分类。");
            if (auto removed = TriggerDirectoryEditor::RemoveEmptyCategory(doc, cat->categoryId); !removed.Succeeded()) return removed;
        }
        return Status::Ok();
    }
    Status ConfigureArgumentAt(std::uint32_t argIndex, StableId triggerId, const GraphArgumentValue& spec,
        const std::string& expected, std::size_t depth, bool isIndex) {
        if (depth > limits.maxDepth) return Fail("TRIGGER_GRAPH_BUDGET", "参数递归超过预算。");
        const StableId id = doc.argumentNodes[argIndex].id;
        if (auto status = Bind(spec.clientKey, GraphRecordKind::Argument, id); !status.Succeeded()) return status;
        if (!spec.origin.empty()) origins[id] = spec.origin;
        if (doc.argumentNodes[argIndex].callEca) {
            const auto detached = TriggerDocumentEditor::DetachArgumentCall(doc, id);
            if (!detached.Succeeded()) return {detached.diagnostics};
            const auto* relocated = Find(doc.argumentNodes, id);
            if (!relocated) return Status::Failure("Trigger.Edit", "TRIGGER_ARGUMENT_MISSING", "找不到目标参数。");
            argIndex = static_cast<std::uint32_t>(relocated - doc.argumentNodes.data());
        }
        typedArguments.insert(id);
        if (spec.call) {
            // 函数槽（eventcall/boolexpr/boolcall/code）可填对应的事件/条件/动作；其余只能是 Call。
            const auto slot = TriggerTypeSystem::FunctionSlotKind(expected);
            if (spec.index || spec.scalar.kind != 3 || !spec.scalar.value.empty()
                || (spec.call->kind != UiDefinitionKind::Call && spec.call->kind != slot)
                || spec.call->childBranch || !spec.call->children.empty())
                return Fail("TRIGGER_GRAPH_CALL_INVALID", slot
                    ? "参数类型 " + expected + " 的函数须为 " + std::string(ToString(*slot)) + " 或返回该类型的 call，无子分支或数组下标。"
                    : "参数函数须为真实 Call，无子分支或数组下标。");
            if (doc.argumentNodes[argIndex].insertCall != 0 || doc.argumentNodes[argIndex].callEca.has_value())
                return Status::Failure("Trigger.Edit", "TRIGGER_CALL_REPLACE_UNSUPPORTED", "该参数已经包含函数；请进入现有函数编辑其参数。");
            const UiDefinitionKind chosen = spec.call->kind;
            const UiDefinition* definition = catalog.Find(chosen, spec.call->function);
            if (definition == nullptr) {
                if (chosen == UiDefinitionKind::Call && slot && catalog.Find(*slot, spec.call->function) != nullptr) {
                    return Status::Failure("Trigger.Edit", "TRIGGER_CALL_SLOT_MISMATCH",
                        spec.call->function + " 是" + std::string(ToString(*slot)) + " 函数；此参数槽请按 "
                            + std::string(ToString(*slot)) + " 种类填写。");
                }
                return Status::Failure("Trigger.Edit", "TRIGGER_CALL_NOT_CREATABLE",
                    "函数库里没有函数：" + std::string(ToString(chosen)) + " " + spec.call->function);
            }
            const auto returnType = UiField(definition->Active(), "returns");
            if (chosen == UiDefinitionKind::Call && !expected.empty()
                && (!returnType.has_value() || !types.Accepts(expected, *returnType))) {
                return Status::Failure("Trigger.Edit", "TRIGGER_CALL_TYPE_MISMATCH", "所选函数返回类型与参数要求不一致。");
            }
            if (isIndex && expected != "integer") {
                return Status::Failure("Trigger.Edit", "TRIGGER_CALL_TYPE_MISMATCH", "数组下标函数必须显式绑定 integer 返回类型。");
            }
            const auto argEncoding = doc.argumentNodes[argIndex].value.encoding;
            auto built = BuildEcaSubtree(triggerId, *spec.call, depth + 1, std::nullopt, argEncoding, definition);
            if (!built.Succeeded()) return {built.diagnostics};
            auto& target = doc.argumentNodes[argIndex];
            target.type = 2;
            target.value.text = definition->name;
            target.value.originalBytes.clear();
            target.insertCall = 1;
            target.callEca = *built.value;
            return Status::Ok();
        }
        if (spec.scalar.kind != 0 && spec.scalar.kind != 1 && spec.scalar.kind != 3 && spec.scalar.kind != -1)
            return Fail("TRIGGER_GRAPH_ARGUMENT_KIND", "参数种类须为预设、变量、字面值、未设置或显式递归函数。");
        {
            auto& target = doc.argumentNodes[argIndex];
            if (target.callEca.has_value() || target.insertIndex != 0 || target.indexArgument.has_value())
                return Status::Failure("Trigger.Edit", "TRIGGER_COMPLEX_ARGUMENT_READ_ONLY", "嵌套函数或数组索引参数需要进入对应节点编辑，不能改写为标量。");
            if (spec.scalar.kind == -1 && !spec.scalar.value.empty())
                return Status::Failure("Trigger.Edit", "TRIGGER_ARGUMENT_KIND_INVALID", "标量参数类型只能是预设、变量、直接值或未设置。");
            if (spec.scalar.value.find('\0') != std::string::npos)
                return Status::Failure("Trigger.Edit", "TRIGGER_ARGUMENT_NUL", "参数文本不能包含 NUL 字符。");
            target.insertCall = 0;
            target.type = spec.scalar.kind;
            target.value.text = spec.scalar.value;
            target.value.originalBytes.clear();
        }
        if (spec.index) {
            if (spec.scalar.kind != 1) return Fail("TRIGGER_GRAPH_INDEX_INVALID", "只有真实数组变量可携带下标。");
            const auto reference = ResolveVariableReference(doc, spec.scalar.value, mapObjects);
            if (!reference.Succeeded()) return {reference.diagnostics};
            if (!reference.value->isArray) return Fail("TRIGGER_GRAPH_INDEX_INVALID", "下标来源不是当前已声明数组。");
            if (doc.argumentNodes.size() >= kInvalidNodeIndex) return Fail("TRIGGER_GRAPH_BUDGET", "参数索引空间已耗尽。");
            const auto identity = NewId(); if (!identity.Succeeded()) return {identity.diagnostics};
            ArgumentNode index; index.id = *identity.value; index.type = 3;
            index.value = RawText{"0", doc.argumentNodes[argIndex].value.encoding, {}};
            const auto childIndex = static_cast<std::uint32_t>(doc.argumentNodes.size());
            doc.argumentNodes.push_back(std::move(index));
            doc.argumentNodes[argIndex].insertIndex = 1;
            doc.argumentNodes[argIndex].indexArgument = childIndex;
            return ConfigureArgumentAt(childIndex, triggerId, *spec.index, "integer", depth + 1, true);
        }
        return Status::Ok();
    }
    // 最深一层带位置的失败节点给首条诊断补上位置；外层不重复追加。
    // 代码类参数（scriptcode）：默认自然 T，作者明确要求写代码的批次才新写代码，一条只写一行，和原版编辑器的输入框一样。
    // 任何批次都放行两种不是新代码的值：
    // 纯标识符（如 YDWE 局部变量名 loc_u，中文名亦可）；整体替换时原样保留的目标触发器已有代码。
    static bool PlainIdentifier(std::string_view value) {
        if (value.empty() || std::isdigit(static_cast<unsigned char>(value.front()))) return false;
        return std::all_of(value.begin(), value.end(), [](char c) {
            const auto byte = static_cast<unsigned char>(c);
            return byte >= 0x80 || std::isalnum(byte) || c == '_';
        });
    }
    bool CodeValueAllowed(StableId trigger, std::string_view function, const std::string& value) const {
        return PlainIdentifier(value) || preservedCode.contains({trigger, value})
            || (allowNewCode && !limits.luaScript && function != "CommentString" && value.find_first_of("\r\n") == std::string::npos);
    }
    // “注释”动作的参数按 // 单行输出，不执行；单行文本不是新代码，换行可能夹带代码，任何批次都拒绝。
    static bool CommentText(std::string_view function, std::string_view value) {
        return function == "CommentString" && value.find_first_of("\r\n") == std::string_view::npos;
    }
    // 作者要求接 Lua 时的 YDWE 入口：“自定义代码”动作去掉首尾空白后恰好是 call Cheat("exec-lua: \"模块\"")，
    // 模块名按测试运行同一解析器校验。只认这一种带引号的规范写法；不查模块文件是否已导入。
    static bool LuaEntryCode(std::string_view function, std::string_view value) {
        if (function != "CustomScriptCode") return false;
        const auto blank = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
        while (!value.empty() && blank(value.front())) value.remove_prefix(1);
        while (!value.empty() && blank(value.back())) value.remove_suffix(1);
        constexpr std::string_view head = "call Cheat(\"exec-lua: \\\"", tail = "\\\"\")";
        if (value.size() <= head.size() + tail.size() || !value.starts_with(head) || !value.ends_with(tail)) return false;
        // 模块名里不许有引号、反斜杠或换行，整行因此只能是一条语句、一个字符串字面量。
        const auto module = value.substr(head.size(), value.size() - head.size() - tail.size());
        if (module.find_first_of("\"\\\r\n") != std::string_view::npos) return false;
        const auto entry = Audastra::Runtime32::ParseLuaEntryCommand("exec-lua: \"" + std::string(module) + "\"");
        return entry.recognized && entry.error.empty() && entry.module == module;
    }
    Status CodeRejected() const {
        if (allowNewCode && limits.luaScript) return Status::Failure(kDomain, "TRIGGER_GRAPH_CODE_LANGUAGE",
            "当前地图使用 Lua，触发器里不能写 JASS 代码；注释里也不能换行。");
        if (allowNewCode) return Status::Failure(kDomain, "TRIGGER_GRAPH_CODE_UNSUPPORTED",
            "代码类参数只接受写在引号里的一行代码；多行代码一行写一条“自定义代码”，或者用 replace_trigger_code 把整个触发器写成代码。注释里不能换行。");
        return Status::Failure(kDomain, "TRIGGER_GRAPH_CODE_UNSUPPORTED",
            "代码类参数只接受标识符（如 YDWE 局部变量名）或整体替换时原样保留的已有代码；默认写自然 T。"
            "作者明确要求写代码时，给这一批带上 allow_new_code=true。");
    }
    void CollectCode(std::uint32_t index, const std::vector<LocalVariable>& locals, std::size_t depth) {
        if (depth > 256 || index >= doc.ecaNodes.size()) return;
        const auto& eca = doc.ecaNodes[index];
        for (std::size_t i = 0; i < eca.arguments.size(); ++i) {
            if (eca.arguments[i] >= doc.argumentNodes.size()) continue;
            const auto& argument = doc.argumentNodes[eca.arguments[i]];
            if (argument.type == 3) {
                const auto expected = types.ExpectedType(doc, eca, i, locals);
                if (types.LiteralKind(expected) == TriggerTypeSystem::Literal::Script) preservedCode.emplace(eca.sourceTriggerId, argument.value.text);
                else preservedLiterals.emplace(eca.sourceTriggerId, expected, argument.value.text);
            }
            if (argument.type == 2 && argument.callEca) CollectCode(*argument.callEca, locals, depth + 1);
        }
        for (const auto child : eca.children) CollectCode(child, locals, depth + 1);
    }
    static void Locate(Status& status, const std::string& origin) {
        if (origin.empty() || status.diagnostics.empty()) return;
        auto& message = status.diagnostics.front().message;
        if (message.find("【位置") == std::string::npos) message += "【位置：" + origin + "】";
    }
    // 直接按真实 Catalog 与请求子树构建 ECA/参数/子节点（O(子树大小)），
    // 不经过“先生成默认调用子树再逐个 Detach + 全图 CompactNodes”的交互编辑路径，避免大图退化为 O(N²)。
    Result<std::uint32_t> BuildEcaSubtree(StableId triggerId, const GraphEcaValue& spec, std::size_t depth,
        std::optional<std::int32_t> childBranch, TextEncoding encoding, const UiDefinition* resolvedDefinition = nullptr) {
        auto built = BuildEcaSubtreeBody(triggerId, spec, depth, childBranch, encoding, resolvedDefinition);
        if (!built.Succeeded()) {
            Status status{std::move(built.diagnostics)};
            Locate(status, spec.origin);
            return Failed<std::uint32_t>(status);
        }
        return built;
    }
    Result<std::uint32_t> BuildEcaSubtreeBody(StableId triggerId, const GraphEcaValue& spec, std::size_t depth,
        std::optional<std::int32_t> childBranch, TextEncoding encoding, const UiDefinition* resolvedDefinition) {
        if (depth > limits.maxDepth) return Result<std::uint32_t>::Failure(kDomain, "TRIGGER_GRAPH_BUDGET", "ECA 递归超过预算。");
        const UiDefinition* definition = resolvedDefinition ? resolvedDefinition : catalog.Find(spec.kind, spec.function);
        if (definition == nullptr) {
            return Result<std::uint32_t>::Failure("Trigger.Edit", "TRIGGER_UI_DEFINITION_MISSING",
                "函数库里没有函数：" + spec.function);
        }
        std::int32_t ecaType = 0;
        switch (definition->kind) {
        case UiDefinitionKind::Event: ecaType = 0; break;
        case UiDefinitionKind::Condition: ecaType = 1; break;
        case UiDefinitionKind::Action: ecaType = 2; break;
        case UiDefinitionKind::Call: ecaType = 3; break;
        default:
            return Result<std::uint32_t>::Failure("Trigger.Edit", "TRIGGER_DEFINITION_KIND", "该 UI 定义不能创建 ECA 节点。");
        }
        std::size_t expectedArgCount = 0;
        for (const auto& argumentDefinition : definition->Active().arguments) {
            if (argumentDefinition.type != "nothing") ++expectedArgCount;
        }
        if (expectedArgCount != spec.arguments.size())
            return Result<std::uint32_t>::Failure(kDomain, "TRIGGER_GRAPH_ARGUMENT_COUNT", "递归参数数量与真实 Catalog 签名不符。");
        if (doc.ecaNodes.size() >= kInvalidNodeIndex)
            return Result<std::uint32_t>::Failure("Trigger.Edit", "TRIGGER_ECA_LIMIT", "ECA 数量超过格式上限。");
        if (expectedArgCount > static_cast<std::size_t>(kInvalidNodeIndex) - doc.argumentNodes.size())
            return Result<std::uint32_t>::Failure("Trigger.Edit", "TRIGGER_ARGUMENT_LIMIT", "参数数量超过格式上限。");
        const auto ecaId = NewId(); if (!ecaId.Succeeded()) return Failed<std::uint32_t>(ecaId);
        const std::uint32_t ecaIndex = static_cast<std::uint32_t>(doc.ecaNodes.size());
        EcaNode node;
        node.id = *ecaId.value;
        node.sourceTriggerId = triggerId;
        node.type = ecaType;
        node.name = RawText{definition->name, encoding, {}};
        node.enabled = spec.enabled ? 1 : 0;
        node.childId = childBranch;
        node.uiSource = definition->Active().source;
        node.uiLayer = definition->Active().layer;
        node.uiSignature = definition->Signature();
        node.arguments.reserve(expectedArgCount);
        for (std::size_t i = 0; i < expectedArgCount; ++i) {
            const auto argId = NewId(); if (!argId.Succeeded()) return Failed<std::uint32_t>(argId);
            const std::uint32_t argIndex = static_cast<std::uint32_t>(doc.argumentNodes.size());
            ArgumentNode argument;
            argument.id = *argId.value;
            argument.type = 3;
            argument.value = RawText{"", encoding, {}};
            doc.argumentNodes.push_back(std::move(argument));
            node.arguments.push_back(argIndex);
        }
        doc.ecaNodes.push_back(std::move(node));
        if (!spec.origin.empty()) origins[*ecaId.value] = spec.origin;
        if (auto status = Bind(spec.clientKey, GraphRecordKind::Eca, *ecaId.value); !status.Succeeded())
            return Failed<std::uint32_t>(status);
        typedEcas.insert(*ecaId.value);

        for (std::size_t i = 0; i < expectedArgCount; ++i) {
            const auto expected = types.ExpectedType(doc, doc.ecaNodes[ecaIndex], i);
            if (expected.empty() || expected == "Null")
                return Result<std::uint32_t>::Failure(kDomain, "TRIGGER_GRAPH_TYPE_UNRESOLVED", "递归参数期望类型无法从真实 Catalog 和已配置前参数确定。");
            if (types.LiteralKind(expected) == TriggerTypeSystem::Literal::Script) {
                const auto& value = spec.arguments[i];
                // 函数库定义的预设也不是新代码。
                const bool preset = value.scalar.kind == 0 && FindPreset(catalog, value.scalar.value).has_value();
                const auto& nodeName = doc.ecaNodes[ecaIndex].name.text;
                const bool fixedText = value.scalar.kind == 3 && (CommentText(nodeName, value.scalar.value)
                    || LuaEntryCode(nodeName, value.scalar.value));
                if (value.call || value.index || (!preset && !fixedText
                        && (value.scalar.kind != 3 || !CodeValueAllowed(triggerId, nodeName, value.scalar.value))))
                    return Failed<std::uint32_t>(CodeRejected());
            }
            const std::uint32_t argIndex = doc.ecaNodes[ecaIndex].arguments[i];
            if (auto status = ConfigureArgumentAt(argIndex, triggerId, spec.arguments[i], expected, depth + 1, false); !status.Succeeded())
                return Failed<std::uint32_t>(status);
        }
        const TextEncoding childEncoding = detail::NewTextEncoding(doc);
        for (const auto& child : spec.children) {
            if (!child || !child->childBranch || *child->childBranch < 0 || child->kind == UiDefinitionKind::Call)
                return Result<std::uint32_t>::Failure(kDomain, "TRIGGER_GRAPH_BRANCH_INVALID", "子 ECA 必须带非负分支号，不能将 Call 当作分支语句。");
            auto builtChild = BuildEcaSubtree(triggerId, *child, depth + 1, child->childBranch, childEncoding);
            if (!builtChild.Succeeded()) return builtChild;
            InsertEcaIndex(doc, doc.ecaNodes[ecaIndex].children, *builtChild.value, child->childBranch, 0);
        }
        return Result<std::uint32_t>::Success(ecaIndex);
    }
    Status Apply(const GraphInsertSubtree& op) {
        if (!op.root || (op.parent.kind != GraphParentKind::TriggerEcas && op.parent.kind != GraphParentKind::EcaChildren))
            return Fail("TRIGGER_GRAPH_PARENT_INVALID", "递归子树须插入触发器根或 ECA children。");
        if (auto status = Guard(op.parent); !status.Succeeded()) return status;
        const auto before = Before(op.parent, op.before); if (!before.Succeeded()) return {before.diagnostics};
        const auto owner = Resolve(op.parent.owner); if (!owner.Succeeded()) return {owner.diagnostics};
        const auto triggerId = op.parent.kind == GraphParentKind::TriggerEcas ? *owner.value : Find(doc.ecaNodes, *owner.value)->sourceTriggerId;
        if (auto status = RequireStatementParent(op.parent, triggerId); !status.Succeeded()) return status;
        return InsertRoot(op.parent, *before.value, triggerId, *op.root);
    }
    // 挂到 ECA children 时，父 ECA 必须经 children 从目标触发器根可达（与 MoveEca 同一判定、同一错误码）：
    // 挂在参数调用或回调里的 ECA 不是语句块，在它下面挂语句是 WE 无法表达的结构。
    Status RequireStatementParent(const GraphParentExpectation& parent, StableId triggerId) {
        if (parent.kind != GraphParentKind::EcaChildren) return Status::Ok();
        const auto owner = Resolve(parent.owner); if (!owner.Succeeded()) return {owner.diagnostics};
        const auto ownerTrigger = TriggerDocumentEditor::EcaOwnerTrigger(doc, *owner.value);
        if (ownerTrigger == 0 || ownerTrigger != triggerId)
            return Status::Failure("Trigger.Edit", "ECA_MOVE_CROSS_TRIGGER",
                "目标子块不在该触发器的语句树中（可能挂在参数调用里），不能在其下插入语句。");
        return Status::Ok();
    }
    // 调用方须先经 RequireStatementParent 核对 ECA children 父节点（每个操作一次，不随根数量重复整图上溯）。
    Status InsertRoot(const GraphParentExpectation& parent, StableId before, StableId triggerId, const GraphEcaValue& root) {
        if (root.kind == UiDefinitionKind::Call || root.childBranch != parent.childBranch)
            return Fail("TRIGGER_GRAPH_BRANCH_INVALID", "根 ECA 的种类或分支与父挂载不符。");
        const auto* trigger = Find(doc.triggers, triggerId);
        if (!trigger) return Status::Failure("Trigger.Edit", "TRIGGER_OWNER_MISSING", "找不到目标触发器。");
        if (trigger->customTextFlag != 0)
            return Status::Failure("Trigger.Edit", "TRIGGER_CUSTOM_TEXT_READ_ONLY", "自定义脚本触发器不能插入 GUI ECA。");
        const auto owner = Resolve(parent.owner); if (!owner.Succeeded()) return {owner.diagnostics};
        auto built = BuildEcaSubtree(triggerId, root, 0, parent.childBranch, detail::NewTextEncoding(doc));
        if (!built.Succeeded()) return {built.diagnostics};
        if (parent.kind == GraphParentKind::TriggerEcas) {
            auto* targetTrigger = Find(doc.triggers, *owner.value);
            if (!targetTrigger) return Status::Failure("Trigger.Edit", "TRIGGER_OWNER_MISSING", "找不到目标触发器。");
            InsertEcaIndex(doc, targetTrigger->ecas, *built.value, std::nullopt, before);
        } else {
            auto* parentEca = Find(doc.ecaNodes, *owner.value);
            if (!parentEca) return Status::Failure("Trigger.Edit", "ECA_MOVE_PARENT_MISSING", "目标子块不存在。");
            InsertEcaIndex(doc, parentEca->children, *built.value, parent.childBranch, before);
        }
        return Status::Ok();
    }
    Status Apply(const GraphInsertText& op) {
        if (op.parent.kind != GraphParentKind::TriggerEcas && op.parent.kind != GraphParentKind::EcaChildren)
            return Fail("TRIGGER_GRAPH_PARENT_INVALID", "紧凑写法须插入触发器根或 ECA children。");
        if (auto status = Guard(op.parent); !status.Succeeded()) return status;
        const auto before = Before(op.parent, op.before); if (!before.Succeeded()) return {before.diagnostics};
        const auto owner = Resolve(op.parent.owner); if (!owner.Succeeded()) return {owner.diagnostics};
        TriggerTextTarget target;
        StableId triggerId = *owner.value;
        if (op.parent.kind == GraphParentKind::EcaChildren) {
            const auto* block = Find(doc.ecaNodes, *owner.value);
            target.blockFunction = block->name.text; target.childBranch = *op.parent.childBranch; triggerId = block->sourceTriggerId;
        }
        if (auto status = RequireStatementParent(op.parent, triggerId); !status.Succeeded()) return status;
        const auto roots = ParseTriggerText(op.text, doc, catalog, target, limits);
        if (!roots.Succeeded()) return {roots.diagnostics};
        if (roots.value->empty()) return Fail("TRIGGER_TEXT_EMPTY", "文本里没有任何语句。");
        for (const auto& root : *roots.value)
            if (auto status = InsertRoot(op.parent, *before.value, triggerId, *root); !status.Succeeded()) return status;
        return Status::Ok();
    }
    Status Apply(const GraphReplaceTriggerText& op) {
        if (op.trigger.kind != GraphRecordKind::Trigger) return Fail("TRIGGER_GRAPH_PARENT_INVALID", "整体替换的目标必须是触发器。");
        const auto id = Resolve(op.trigger); if (!id.Succeeded()) return {id.diagnostics};
        const auto* trigger = Find(doc.triggers, *id.value);
        if (trigger->customTextFlag != 0) return CustomCodeHasNoText();
        const auto roots = ParseTriggerText(op.text, doc, catalog, {}, limits);
        if (!roots.Succeeded()) return {roots.diagnostics};
        const auto locals = types.CollectLocals(doc, *trigger);
        for (const auto index : trigger->ecas) CollectCode(index, locals, 0);
        if (auto cleared = TriggerDocumentEditor::ClearTriggerEcas(doc, *id.value); !cleared.Succeeded()) return cleared;
        const GraphParentExpectation parent{GraphParentKind::TriggerEcas, {GraphRecordKind::Trigger, *id.value, {}}, {}, std::nullopt};
        for (const auto& root : *roots.value)
            if (auto status = InsertRoot(parent, 0, *id.value, *root); !status.Succeeded()) return status;
        return Status::Ok();
    }
    // 功能写法：按名字对齐类别、变量与触发器，各步复用本批次的创建、设置与整体替换（同一校验与撤销）；
    // 变量与触发器的错误一次列出，各带功能文本中的行号。
    Status Apply(const GraphApplyFeatureText& op) {
        auto feature = ParseFeatureText(op.text);
        if (!feature.Succeeded() || !feature.value) return {feature.diagnostics};
        const std::string prefix = op.clientKey.empty() ? "feature" : op.clientKey;
        const auto key = [&](std::string_view kind, const std::string& name, std::size_t index) {
            const auto readable = prefix + "/" + std::string(kind) + "/" + name;
            return readable.size() <= 128 ? readable : prefix + "/" + std::string(kind) + "#" + std::to_string(index);
        };
        const auto ordered = [&](GraphParentKind kind, GraphRecordRef owner) {
            GraphParentExpectation parent{kind, std::move(owner), {}, std::nullopt};
            if (const auto ids = Children(parent); ids.Succeeded())
                for (const auto id : *ids.value) parent.orderedChildren.push_back({ChildKind(kind), id, {}});
            return parent;
        };
        std::vector<Diagnostic> errors;
        const auto collect = [&](Status status, std::size_t line, const std::string& what) {
            for (auto& diagnostic : status.diagnostics) {
                if (diagnostic.severity != DiagnosticSeverity::Error || errors.size() >= 64) continue;
                // 触发器体的紧凑 T 报错已带整段文本的行列；其余补上标题行号。
                if (diagnostic.message.find("第 ") != 0) diagnostic.message = "第 " + std::to_string(line) + " 行（" + what + "）：" + diagnostic.message;
                errors.push_back(std::move(diagnostic));
            }
            return status.Succeeded();
        };
        const auto set = [&](GraphRecordRef target, GraphField field, GraphFieldValue value) -> Status {
            auto current = Field(target.kind, target.id, field);
            if (!current.Succeeded() || !current.value) return {current.diagnostics};
            if (*current.value == value) return Status::Ok();
            return Apply(GraphSet{target, field, *current.value, std::move(value)});
        };

        StableId category = 0;
        for (const auto& row : doc.categories) {
            if (row.name.text != op.category) continue;
            if (category != 0) return Fail("TRIGGER_FEATURE_CATEGORY_AMBIGUOUS", "有多个类别叫“" + op.category + "”，无法确定写入哪一个。");
            category = row.id;
        }
        if (category == 0) {
            const auto categoryKey = prefix + "/category";
            if (auto status = Apply(GraphCreate{categoryKey, GraphCategoryValue{op.category, false},
                    ordered(GraphParentKind::Categories, {}), std::nullopt}); !status.Succeeded()) return status;
            category = receipt.created.at(categoryKey).id;
        }

        for (std::size_t index = 0; index < feature.value->variables.size(); ++index) {
            const auto& variable = feature.value->variables[index];
            const auto what = "变量 " + variable.name;
            const auto existing = std::find_if(doc.variables.begin(), doc.variables.end(),
                [&](const auto& row) { return row.name.text == variable.name; });
            if (existing == doc.variables.end()) {
                collect(Apply(GraphCreate{key("variable", variable.name, index),
                    GraphVariableValue{variable.name, variable.type, variable.isArray, variable.size,
                        variable.initial.has_value(), variable.initial.value_or("")},
                    ordered(GraphParentKind::Variables, {}), std::nullopt}), variable.line, what);
                continue;
            }
            if (existing->typeName.text != VariableType(variable.type) || (existing->isArray != 0) != variable.isArray) {
                collect(Fail("TRIGGER_FEATURE_VARIABLE_CONFLICT", "已有同名变量，类型为 " + existing->typeName.text
                    + (existing->isArray != 0 ? "[]" : "") + "；功能文本不能改变已有变量的类型或是否数组。"), variable.line, what);
                continue;
            }
            const GraphRecordRef ref{GraphRecordKind::Variable, existing->id, {}};
            if (variable.isArray && !collect(set(ref, GraphField::VariableArraySize, variable.size), variable.line, what)) continue;
            if (!collect(set(ref, GraphField::VariableInitialized, variable.initial.has_value()), variable.line, what)) continue;
            if (variable.initial) collect(set(ref, GraphField::VariableInitialValue, *variable.initial), variable.line, what);
        }
        if (!errors.empty()) return {std::move(errors)};

        const auto categoryId = Find(doc.categories, category)->categoryId;
        std::optional<GraphRecordRef> anchor = op.after;
        if (anchor) {
            const auto id = anchor->kind == GraphRecordKind::Trigger ? Resolve(*anchor)
                : Result<StableId>::Failure(kDomain, "TRIGGER_FEATURE_ANCHOR_INVALID", "after 须是触发器。");
            if (!id.Succeeded()) return {id.diagnostics};
            if (Find(doc.triggers, *id.value)->categoryId != categoryId)
                return Fail("TRIGGER_FEATURE_ANCHOR_INVALID", "after 指定的触发器不在类别“" + op.category + "”里。");
        }
        // 先建好（或找到）全部触发器再写触发器体：同一功能里的触发器互相运行时，前面的也能引用后面的。
        std::vector<std::optional<GraphRecordRef>> bodies(feature.value->triggers.size());
        for (std::size_t index = 0; index < feature.value->triggers.size(); ++index) {
            const auto& trigger = feature.value->triggers[index];
            const auto what = "触发器 " + trigger.name;
            const TriggerRecord* existing = nullptr;
            std::size_t matches = 0;
            for (const auto& row : doc.triggers) if (row.name.text == trigger.name) { existing = &row; ++matches; }
            GraphRecordRef ref;
            if (matches > 1 || (existing && existing->categoryId != categoryId)) {
                // 指明已有触发器所在类别，作者才知道去哪里移动或改名。
                std::string where;
                for (const auto& row : doc.triggers) if (row.name.text == trigger.name) {
                    const auto owner = std::find_if(doc.categories.begin(), doc.categories.end(),
                        [&](const auto& item) { return item.categoryId == row.categoryId; });
                    where += (where.empty() ? "“" : "、“") + (owner != doc.categories.end() ? owner->name.text : std::string("?")) + "”";
                }
                collect(Fail("TRIGGER_FEATURE_TRIGGER_ELSEWHERE", (matches > 1 ? "有多个同名触发器，分别在类别 " : "同名触发器在类别 ")
                    + where + " 里；先移动或改名。"), trigger.line, what);
                continue;
            }
            if (!existing) {
                const auto triggerKey = key("trigger", trigger.name, index);
                if (!collect(Apply(GraphCreate{triggerKey, GraphTriggerValue{trigger.name, {}, trigger.enabled, trigger.initiallyOn, trigger.runOnInit, false},
                        ordered(GraphParentKind::CategoryTriggers, {GraphRecordKind::Category, category, {}}), std::nullopt}), trigger.line, what)) continue;
                ref = receipt.created.at(triggerKey);
                if (anchor) {
                    if (!collect(Apply(GraphPlace{ref, *anchor, true}), trigger.line, what)) continue;
                    anchor = ref;
                }
            } else {
                ref = {GraphRecordKind::Trigger, existing->id, {}};
                if (!collect(set(ref, GraphField::Enabled, trigger.enabled), trigger.line, what)
                    || !collect(set(ref, GraphField::InitiallyOn, trigger.initiallyOn), trigger.line, what)
                    || !collect(set(ref, GraphField::RunOnInit, trigger.runOnInit), trigger.line, what)) continue;
            }
            bodies[index] = ref;
        }
        for (std::size_t index = 0; index < feature.value->triggers.size(); ++index) {
            const auto& trigger = feature.value->triggers[index];
            if (bodies[index]) collect(Apply(GraphReplaceTriggerText{*bodies[index], trigger.body}), trigger.line, "触发器 " + trigger.name);
        }
        if (!errors.empty()) return {std::move(errors)};
        return Status::Ok();
    }
    Status Apply(const GraphPatchTriggerText& op) {
        if (op.trigger.kind != GraphRecordKind::Trigger) return Fail("TRIGGER_GRAPH_PARENT_INVALID", "局部替换的目标必须是触发器。");
        const auto id = Resolve(op.trigger); if (!id.Succeeded()) return {id.diagnostics};
        if (Find(doc.triggers, *id.value)->customTextFlag != 0) return CustomCodeHasNoText();
        const auto current = RenderTriggerText(doc, catalog, *id.value, limits.maxRequestTextBytes, nullptr, mapObjects);
        if (!current.Succeeded() || !current.value) return {current.diagnostics};
        auto patched = PatchLines(*current.value, op.fromLine, op.toLine, op.expected, op.text, "\n", "trigger_text");
        if (!patched.Succeeded() || !patched.value) return {patched.diagnostics};
        return Apply(GraphReplaceTriggerText{{GraphRecordKind::Trigger, *id.value, {}}, std::move(*patched.value)});
    }
    Status Apply(const GraphPatchCode& op) {
        StableId id = 0;
        const RawText* code = &doc.wct.customCode;
        if (op.trigger) {
            if (op.trigger->kind != GraphRecordKind::Trigger) return Fail("TRIGGER_GRAPH_PARENT_INVALID", "改代码的目标必须是触发器或地图头。");
            const auto found = Resolve(*op.trigger); if (!found.Succeeded()) return {found.diagnostics};
            id = *found.value;
            const auto* trigger = Find(doc.triggers, id);
            if (trigger->customTextFlag == 0)
                return Fail("TRIGGER_GRAPH_CODE_REQUIRED", "触发器“" + trigger->name.text + "”是 T，不是自定义代码；请用 patch_trigger_text 改它。");
            code = &trigger->customText;
        }
        auto patched = PatchLines(code->text, op.fromLine, op.toLine, op.expected, op.text, FirstNewline(code->text), "code 表");
        if (!patched.Succeeded() || !patched.value) return {patched.diagnostics};
        receipt.patchedCode.insert(id);
        return id ? TriggerDocumentEditor::SetCustomText(doc, id, std::move(*patched.value))
            : TriggerDocumentEditor::SetGlobalCustomCode(doc, std::move(*patched.value));
    }
    // 与代码编辑器相同：新写的行用原文的第一种换行，原文没有换行时用 Text::kEditorLineBreak。
    static std::string FirstNewline(const std::string& code) {
        const auto lines = Text::LineSpans(code);
        return lines.empty() || lines.front().next == lines.front().end ? std::string(Text::kEditorLineBreak)
            : code.substr(lines.front().end, lines.front().next - lines.front().end);
    }
    Status Apply(const GraphReplaceTriggerCode& op) {
        if (!allowNewCode)
            return Fail("TRIGGER_GRAPH_CODE_UNSUPPORTED", "把触发器写成代码须作者明确要求；作者要求了，就给这一批带上 allow_new_code=true，否则写自然 T。");
        if (limits.luaScript) return Fail("TRIGGER_GRAPH_CODE_LANGUAGE", "当前地图使用 Lua，不能把触发器写成 JASS 代码。");
        if (op.trigger.kind != GraphRecordKind::Trigger) return Fail("TRIGGER_GRAPH_PARENT_INVALID", "写成代码的目标必须是触发器。");
        const auto id = Resolve(op.trigger); if (!id.Succeeded()) return {id.diagnostics};
        const auto* trigger = Find(doc.triggers, *id.value);
        if (trigger->type != 0) return Fail("TRIGGER_GRAPH_CODE_TARGET", "“" + trigger->name.text + "”是注释，不能写成代码。");
        if (trigger->customTextFlag != 0) {
            if (!op.text) return Fail("TRIGGER_GRAPH_CODE_TARGET", "触发器“" + trigger->name.text + "”已经是代码，没有可以转换的 T；要换掉正文，请给出 text。");
            receipt.patchedCode.insert(*id.value);
            writtenCode.insert(*id.value);
            return TriggerDocumentEditor::SetCustomText(doc, *id.value, Text::WithLineBreaks(*op.text, FirstNewline(trigger->customText.text)));
        }
        const bool runOnInit = trigger->runOnInit != 0 || TriggerDocumentEditor::HasMapInitEvent(doc, *trigger);
        std::string text;
        if (op.text) text = *op.text;
        else {
            if (!limits.generatedCodeProvider) return Fail("TRIGGER_GRAPH_CODE_GENERATOR_MISSING", "这里不能把 T 转成代码，请直接给出代码正文 text。");
            auto generated = limits.generatedCodeProvider(doc, catalog, *id.value);
            if (!generated.Succeeded()) return {generated.diagnostics};
            text = std::move(*generated.value);
            // 和界面里的转换一样留下原来的 T：代码没再改过时，能原样转回去，禁用的语句也在。
            auto original = GuiConversionSnapshots::Prepare(doc, catalog, *id.value, text);
            if (!original.Succeeded()) return {original.diagnostics};
            receipt.convertedOriginals.insert_or_assign(*id.value,
                std::make_shared<GuiConversionSnapshots::PreparedSnapshot>(std::move(*original.value)));
        }
        if (auto status = TriggerDocumentEditor::ConvertToCustomText(doc, *id.value, std::move(text)); !status.Succeeded()) return status;
        if (runOnInit) Find(doc.triggers, *id.value)->runOnInit = 1;
        writtenCode.insert(*id.value);
        return Status::Ok();
    }
    // 名字按整批做完以后的样子给：同一批里可能还改了名或又删掉了。
    void DescribeWrittenCode() {
        for (const auto id : writtenCode) {
            const auto* trigger = Find(doc.triggers, id);
            if (!trigger || trigger->customTextFlag == 0) continue;
            GraphWrittenCode written{id, trigger->name.text, TriggerDirectoryEditor::TriggerSymbol(trigger->name),
                "InitTrig_" + TriggerDirectoryEditor::ScriptName(trigger->name), false};
            written.definesInit = DefinesFunction(trigger->customText.text, written.initFunction);
            receipt.writtenCode.push_back(std::move(written));
        }
    }
    static Status CustomCodeHasNoText() {
        return Fail("TRIGGER_GRAPH_CUSTOM_READ_ONLY", "自定义代码触发器没有 T 树，不能用紧凑写法修改；作者要求改这段代码时，用 code 表读取、patch_code 改写。");
    }
    Status Apply(const GraphReplaceArgument& op) {
        if (op.target.kind != GraphRecordKind::Argument)
            return Fail("TRIGGER_GRAPH_ARGUMENT_TARGET_INVALID", "原位替换目标必须是已有参数槽。");
        const auto id = Resolve(op.target); if (!id.Succeeded()) return {id.diagnostics};
        const auto inspected = detail::InspectArgumentReplacement(doc, catalog, *id.value, limits, mapObjects);
        if (!inspected.Succeeded()) return {inspected.diagnostics};
        if (inspected.value->guard != op.expected)
            return Fail("TRIGGER_GRAPH_ARGUMENT_STALE", "参数挂载、实际类型、目录签名或完整子树原字节身份已变化。");
        // 替换值来源，不重建父 ECA；未编辑的兄弟脚本槽不进入 typedEcas/typedArguments。
        const auto ownerId = inspected.value->guard.ownerEcaId;
        const auto* owner = Find(doc.ecaNodes, ownerId);
        const auto sourceId = inspected.value->guard.sourceTriggerId;
        const auto localsBefore = types.CollectLocals(doc, *Find(doc.triggers, sourceId));
        std::vector<StableId> siblings;
        std::vector<std::string> siblingTypes;
        for (std::size_t ordinal = 0; ordinal < owner->arguments.size(); ++ordinal) {
            siblings.push_back(doc.argumentNodes[owner->arguments[ordinal]].id);
            siblingTypes.push_back(types.ExpectedType(doc, *owner, ordinal, localsBefore));
        }
        GraphArgumentReplacementReceipt replacement;
        replacement.argumentId = *id.value;
        replacement.beforeSubtreeSha256 = inspected.value->guard.subtreeSha256;
        if (Find(doc.argumentNodes, *id.value)->callEca) {
            const auto detached = TriggerDocumentEditor::DetachArgumentCall(doc, *id.value);
            if (!detached.Succeeded()) return {detached.diagnostics};
            replacement.removedEcas = detached.value->removedEcas.size();
            replacement.removedArguments = detached.value->removedArguments.size();
        }
        if (replacement.removedEcas != inspected.value->removedEcas
            || replacement.removedArguments != inspected.value->removedArguments)
            return Fail("TRIGGER_GRAPH_ARGUMENT_CLOSURE_INVALID", "摘除节点数量与已验证参数闭包不符。");
        const auto* targetArg = Find(doc.argumentNodes, *id.value);
        if (!targetArg) return Status::Failure("Trigger.Edit", "TRIGGER_ARGUMENT_MISSING", "找不到目标参数。");
        const auto targetArgIndex = static_cast<std::uint32_t>(targetArg - doc.argumentNodes.data());
        if (auto status = ConfigureArgumentAt(targetArgIndex, sourceId, op.value, inspected.value->guard.expectedType, 0, false); !status.Succeeded())
            return status;
        owner = Find(doc.ecaNodes, ownerId);
        if (!owner || owner->arguments.size() != siblings.size())
            return Fail("TRIGGER_GRAPH_ARGUMENT_OWNER_INVALID", "原位替换不得改变父 ECA 参数列表。");
        const auto localsAfter = types.CollectLocals(doc, *Find(doc.triggers, sourceId));
        for (std::size_t ordinal = 0; ordinal < siblings.size(); ++ordinal) {
            if (doc.argumentNodes[owner->arguments[ordinal]].id != siblings[ordinal])
                return Fail("TRIGGER_GRAPH_ARGUMENT_OWNER_INVALID", "原位替换不得改动兄弟参数身份或顺序。");
            if (ordinal != inspected.value->guard.argumentOrdinal
                && types.ExpectedType(doc, *owner, ordinal, localsAfter) != siblingTypes[ordinal])
                return Fail("TRIGGER_GRAPH_ARGUMENT_DEPENDENT_TYPE_CHANGED", "本次来源替换改变了未编辑兄弟参数的动态类型，不能静默重解释原树。");
        }
        const auto after = detail::FingerprintArgumentSubtree(doc, catalog, *id.value, limits, mapObjects);
        if (!after.Succeeded()) return {after.diagnostics};
        replacement.afterSubtreeSha256 = *after.value;
        receipt.argumentReplacements.push_back(std::move(replacement));
        return Status::Ok();
    }
    Status TypedArgument(const ArgumentNode& argument, const std::string& expected, StableId trigger,
        std::string_view function = {}) {
        if (expected.empty() || expected == "Null") return Fail("TRIGGER_GRAPH_TYPE_UNRESOLVED", "期望类型不确定，不能将未知当兼容。");
        if (types.LiteralKind(expected) == TriggerTypeSystem::Literal::Script)
            return !argument.indexArgument && ((argument.type == 3 && (CodeValueAllowed(trigger, function, argument.value.text)
                || CommentText(function, argument.value.text) || LuaEntryCode(function, argument.value.text)))
                || (argument.type == 0 && FindPreset(catalog, argument.value.text).has_value())) ? Status::Ok() : CodeRejected();
        if (argument.type == 0) {
            const auto actual = types.PresetType(argument.value.text);
            if (!actual || !types.Accepts(expected, *actual)) return Fail("TRIGGER_GRAPH_TYPE_MISMATCH", "预设缺失或类型不符：" + argument.value.text);
        } else if (argument.type == 1) {
            const auto reference = ResolveVariableReference(doc, argument.value.text, mapObjects);
            if (!reference.Succeeded()) return {reference.diagnostics};
            const bool indexed = argument.indexArgument.has_value();
            if (!types.AcceptsVariable(expected, reference.value->type, reference.value->isArray) || reference.value->isArray != indexed) {
                const std::string name = "“" + argument.value.text + "”";
                return Fail("TRIGGER_GRAPH_TYPE_MISMATCH", !TriggerTypeSystem::NamedVariableType(expected).empty()
                        ? "这个事件按名字找变量，只能用不是数组的实数变量：" + argument.value.text
                    : reference.value->isArray && !indexed ? "数组变量" + name + "没有填下标。"
                    : !reference.value->isArray && indexed ? "变量" + name + "不是数组，这里却带着下标；要取消“数组”，先把这些地方换成别的值。"
                    : "变量" + name + "的类型是 " + reference.value->type + "，这里要用 " + expected + "。");
            }
        } else if (argument.type == 2 && argument.callEca && *argument.callEca < doc.ecaNodes.size()) {
            const auto& call = doc.ecaNodes[*argument.callEca];
            if (call.type != 3) {
                const auto slot = TriggerTypeSystem::FunctionSlotKind(expected);
                if (!slot || EcaTypeFromUiDefinitionKind(*slot) != call.type)
                    return Fail("TRIGGER_GRAPH_TYPE_MISMATCH", "函数槽种类与参数类型不符：" + call.name.text);
            } else {
                const auto actual = types.ReturnType(doc, call);
                if (actual.empty() || !types.Accepts(expected, actual)) return Fail("TRIGGER_GRAPH_TYPE_MISMATCH", "参数函数返回类型不符。");
            }
        } else if (argument.type == 3) {
            if (expected == "code") return Fail("TRIGGER_GRAPH_CODE_UNSUPPORTED", "代码回调不能由字面源码代替 typed 函数。");
            // 整体替换可原样保留触发器里已有的值（即使不规范），但不能新写无效值。
            if (auto status = types.ValidateLiteral(expected, argument.value.text);
                !status.Succeeded() && !preservedLiterals.contains({trigger, expected, argument.value.text})) return status;
        } else return Fail("TRIGGER_GRAPH_ARGUMENT_KIND", "参数来源结构无效。");
        if (argument.indexArgument) {
            if (*argument.indexArgument >= doc.argumentNodes.size()) return Fail("TRIGGER_GRAPH_INDEX_INVALID", "数组下标索引无效。");
            return TypedArgument(doc.argumentNodes[*argument.indexArgument], "integer", trigger);
        }
        return Status::Ok();
    }
    // 一次列出全部参数类型问题（上限 64 条），紧凑写法的节点带行列。
    // 自身或上级语句被禁用的 ECA（含参数函数）。
    std::vector<char> InactiveEcas() const {
        std::vector<char> inactive(doc.ecaNodes.size(), 0);
        const auto mark = [&](const auto& self, std::uint32_t index, bool off, std::size_t depth) -> void {
            if (index >= doc.ecaNodes.size() || depth > 512) return;
            const auto& node = doc.ecaNodes[index];
            off = off || node.enabled == 0;
            inactive[index] = off ? 1 : 0;
            for (const auto argument : node.arguments)
                if (argument < doc.argumentNodes.size() && doc.argumentNodes[argument].callEca)
                    self(self, *doc.argumentNodes[argument].callEca, off, depth + 1);
            for (const auto child : node.children) self(self, child, off, depth + 1);
        };
        for (const auto& trigger : doc.triggers) for (const auto root : trigger.ecas) mark(mark, root, false, 0);
        return inactive;
    }
    // 普通变量改成数组以后，还在直接用它的地方都带上下标 0，意思不变；同一批里已经换成带下标的不动。
    // 按名字找变量的事件不能用数组，照样补上，由后面的类型核对说明原因。
    Status IndexNewArrays() {
        std::unordered_set<std::string> names;
        for (const auto id : newArrays) if (const auto* row = Find(doc.variables, id)) {
            names.insert(row->name.text);
            names.insert("udg_" + row->name.text);
        }
        if (names.empty()) return Status::Ok();
        for (std::size_t at = 0, count = doc.argumentNodes.size(); at < count; ++at) {
            const auto& used = doc.argumentNodes[at];
            if (used.type != 1 || used.callEca || used.indexArgument || used.insertIndex != 0 || !names.contains(used.value.text)) continue;
            const auto id = NewId(); if (!id.Succeeded()) return {id.diagnostics};
            ArgumentNode index;
            index.id = *id.value;
            index.type = 3;
            index.value = RawText{"0", used.value.encoding, {}};
            doc.argumentNodes.push_back(std::move(index));
            doc.argumentNodes[at].insertIndex = 1;
            doc.argumentNodes[at].indexArgument = static_cast<std::uint32_t>(doc.argumentNodes.size() - 1);
            ++receipt.indexedReferences;
        }
        return Status::Ok();
    }
    Status ValidateTouched() {
        Status failures;
        std::vector<StableId> safetyScope;
        std::optional<std::vector<char>> inactive;
        std::map<StableId, std::vector<LocalVariable>> replacementLocals;
        for (const auto id : typedVariables) if (const auto* row = Find(doc.variables, id)) {
            auto status = ValidateVariable(*row);
            if (!status.Succeeded()) return status;
            for (auto& diagnostic : status.diagnostics) {
                diagnostic.message += "（variable_id=" + std::to_string(row->id) + "，变量“" + row->name.text + "”初值）";
                failures.diagnostics.push_back(std::move(diagnostic));
            }
        }
        std::unordered_set<std::string> changedVarTypeNames, typedVarNames;
        if (!changedVariableTypes.empty() || !typedVariables.empty()) {
            for (const auto& variable : doc.variables) {
                if (changedVariableTypes.contains(variable.id)) {
                    changedVarTypeNames.insert(variable.name.text);
                    changedVarTypeNames.insert("udg_" + variable.name.text);
                }
                if (typedVariables.contains(variable.id)) {
                    typedVarNames.insert(variable.name.text);
                    typedVarNames.insert("udg_" + variable.name.text);
                }
            }
        }
        const bool checkAnyEca = !typedEcas.empty() || !typedArguments.empty()
            || !changedVarTypeNames.empty() || !typedVarNames.empty();
        if (checkAnyEca) for (const auto& eca : doc.ecaNodes) {
            if (eca.arguments.empty()) continue;
            const bool ecaTouched = typedEcas.contains(eca.id);
            bool anyDirectTouch = ecaTouched;
            if (!ecaTouched) {
                for (std::size_t i = 0; i < eca.arguments.size() && !anyDirectTouch; ++i) {
                    auto index = eca.arguments[i];
                    for (std::size_t depth = 0; depth <= 256 && index < doc.argumentNodes.size(); ++depth) {
                        const auto& current = doc.argumentNodes[index];
                        if (typedArguments.contains(current.id)
                            || (current.type == 1 && (!typedVarNames.empty() && typedVarNames.contains(current.value.text)))
                            || (depth == 0 && current.type == 1 && !changedVarTypeNames.empty() && changedVarTypeNames.contains(current.value.text))) {
                            anyDirectTouch = true;
                            break;
                        }
                        if (!current.indexArgument) break;
                        index = *current.indexArgument;
                    }
                }
            }
            if (!anyDirectTouch) continue;
            const UiDefinition* definition = ecaTouched ? nullptr : catalog.Find(eca.type, eca.name.text);
            for (std::size_t i = 0; i < eca.arguments.size(); ++i) {
                const auto& argument = doc.argumentNodes[eca.arguments[i]];
                bool changed = ecaTouched;
                if (!changed && definition && TriggerTypeSystem::DeclaredType(*definition, i) == "Null") {
                    for (std::size_t prior = 0; prior < i && !changed; ++prior) {
                        const auto& selector = doc.argumentNodes[eca.arguments[prior]];
                        if (typedArguments.contains(selector.id) && types.IsTypeSelector(TriggerTypeSystem::DeclaredType(*definition, prior))) changed = true;
                        if (selector.type == 1 && !changedVarTypeNames.empty() && changedVarTypeNames.contains(selector.value.text)) changed = true;
                    }
                }
                if (!changed) {
                    auto index = eca.arguments[i];
                    for (std::size_t depth = 0; depth <= 256 && index < doc.argumentNodes.size(); ++depth) {
                        const auto& current = doc.argumentNodes[index];
                        if (typedArguments.contains(current.id)
                            || (current.type == 1 && !typedVarNames.empty() && typedVarNames.contains(current.value.text))) {
                            changed = true;
                            break;
                        }
                        if (!current.indexArgument) break;
                        index = *current.indexArgument;
                    }
                }
                if (changed) {
                    safetyScope.push_back(argument.id);
                    // 禁用语句（含其禁用上级下的语句）不生成脚本，WE 允许其中留着未设置或失效的参数，不做类型门禁。
                    if (!inactive) inactive = InactiveEcas();
                    if ((*inactive)[static_cast<std::size_t>(&eca - doc.ecaNodes.data())]) continue;
                    if (eca.type == 2 && eca.name.text == "SetVariable" && !eca.arguments.empty()) {
                        const auto& target = doc.argumentNodes[eca.arguments[0]];
                        if (auto status = types.ValidateWritableVariable(doc, target, types.ValueType(doc, target)); !status.Succeeded()) return status;
                    }
                    if (i == 0 && eca.type == 2 && (eca.name.text == "ForLoopVar" || eca.name.text == "ForLoopVarMultiple")) {
                        if (auto status = types.ValidateWritableVariable(doc, argument, "integer"); !status.Succeeded()) return status;
                    }
                    auto expected = types.ExpectedType(doc, eca, i);
                    if (std::any_of(receipt.argumentReplacements.begin(), receipt.argumentReplacements.end(),
                            [&](const auto& replacement) { return replacement.argumentId == argument.id; })) {
                        auto found = replacementLocals.find(eca.sourceTriggerId);
                        if (found == replacementLocals.end()) {
                            const auto* trigger = Find(doc.triggers, eca.sourceTriggerId);
                            if (!trigger) return Fail("TRIGGER_GRAPH_ARGUMENT_OWNER_INVALID", "参数替换的触发器上下文已不存在。");
                            found = replacementLocals.emplace(eca.sourceTriggerId, types.CollectLocals(doc, *trigger)).first;
                        }
                        expected = types.ExpectedType(doc, eca, i, found->second);
                    }
                    auto status = argument.type == -1
                        ? Fail("TRIGGER_GRAPH_ARGUMENT_UNSET", "参数未设置（?）只能留在禁用的语句里。")
                        : TypedArgument(argument, expected, eca.sourceTriggerId, eca.name.text);
                    if (!status.diagnostics.empty()) {
                        for (auto& diagnostic : status.diagnostics) diagnostic.message += "（trigger_id=" + std::to_string(eca.sourceTriggerId)
                            + "，eca_id=" + std::to_string(eca.id) + "，argument_id=" + std::to_string(argument.id) + "）";
                        if (const auto argumentOrigin = origins.find(argument.id); argumentOrigin != origins.end())
                            Locate(status, argumentOrigin->second);
                        else if (const auto found = origins.find(eca.id); found != origins.end())
                            Locate(status, found->second + " 第 " + std::to_string(i + 1) + " 个参数");
                        for (auto& diagnostic : status.diagnostics) failures.diagnostics.push_back(std::move(diagnostic));
                        if (failures.diagnostics.size() >= 64) return failures;
                    }
                }
            }
        }
        if (!safetyScope.empty()) {
            auto safety = AnalyzeTriggerValues(doc, catalog, safetyScope, limits.storageCapabilities.get());
            if (!safety.Succeeded()) return Status{safety.diagnostics};
            if (!limits.storageCapabilities && limits.storageCapabilityProvider) {
                std::set<std::string> required;
                for (const auto& issue : safety.value->issues) if (issue.enabled && !issue.storageType.empty()) required.insert(issue.storageType);
                if (!required.empty()) {
                    const std::vector<std::string> names(required.begin(), required.end());
                    const auto captured = limits.storageCapabilityProvider(names);
                    if (!captured.Succeeded()) return Status{captured.diagnostics};
                    safety = AnalyzeTriggerValues(doc, catalog, safetyScope, captured.value->get());
                    if (!safety.Succeeded()) return Status{safety.diagnostics};
                }
            }
            std::map<StableId, std::vector<TriggerTextArgumentAnchor>> renderedPositions;
            for (auto& issue : safety.value->issues) {
                Status located{{std::move(issue.diagnostic)}};
                if (const auto found = origins.find(issue.argumentId); found != origins.end()) Locate(located, found->second);
                else if (const auto ecaOrigin = origins.find(issue.ecaId); ecaOrigin != origins.end())
                    Locate(located, ecaOrigin->second + " 第 " + std::to_string(issue.position + 1) + " 个参数");
                else {
                    auto positions = renderedPositions.find(issue.triggerId);
                    if (positions == renderedPositions.end()) {
                        std::vector<TriggerTextArgumentAnchor> anchors;
                        const auto rendered = RenderTriggerText(doc, catalog, issue.triggerId, limits.maxRequestTextBytes, nullptr, mapObjects, &anchors);
                        if (!rendered.Succeeded()) return Fail("TRIGGER_VALUE_CHECK_CONTEXT_INCOMPLETE", "不能将参数诊断定位回当前T文本，请先补齐该触发器的可读上下文。");
                        positions = renderedPositions.emplace(issue.triggerId, std::move(anchors)).first;
                    }
                    const auto anchor = std::find_if(positions->second.begin(), positions->second.end(), [&](const auto& row) { return row.argumentId == issue.argumentId; });
                    if (anchor == positions->second.end()) return Fail("TRIGGER_VALUE_CHECK_CONTEXT_INCOMPLETE", "当前T文本没有此参数的精确位置。");
                    Locate(located, "当前T第 " + std::to_string(anchor->line) + " 行第 " + std::to_string(anchor->column) + " 列");
                }
                failures.diagnostics.push_back(std::move(located.diagnostics.front()));
            }
        }
        return failures;
    }
};
} // namespace

Result<TriggerGraphBinding> CaptureTriggerGraphBinding(const TriggerDocument& document, const UiCatalog& catalog,
    const MapObjectReferenceSnapshot* mapObjects) {
    if (!document.HasTrustedSourceSeal() || document.UiCatalogSha256() != catalog.Sha256())
        return Result<TriggerGraphBinding>::Failure(kDomain, "TRIGGER_GRAPH_SOURCE_UNTRUSTED", "图编辑需要真实 codec 来源 seal 和原 Catalog 身份。");
    const auto encoded = WtgWctCodec{}.Serialize(document, catalog);
    if (!encoded.Succeeded()) return Failed<TriggerGraphBinding>(encoded);
    const auto wtg = Sha256(encoded.value->wtg), wct = Sha256(encoded.value->wct);
    if (!wtg.Succeeded()) return Failed<TriggerGraphBinding>(wtg);
    if (!wct.Succeeded()) return Failed<TriggerGraphBinding>(wct);
    return Result<TriggerGraphBinding>::Success({std::string(document.SourceWtgSha256()), std::string(document.SourceWctSha256()),
        catalog.Sha256(), *wtg.value, *wct.value, mapObjects ? mapObjects->Identity() : std::string{}});
}

namespace {
Status CheckGraphBatchRequest(const TriggerGraphEditBatch& batch, const TriggerGraphEditLimits& limits) {
    if (batch.operations.empty() || batch.operations.size() > limits.maxOperations || limits.maxDepth == 0 || limits.maxDepth > 128)
        return Fail("TRIGGER_GRAPH_BUDGET", "批次为空、操作预算不足或递归预算不安全。");
    RequestBudget budget{limits};
    for (const auto& op : batch.operations) if (!budget.Operation(op))
        return Fail("TRIGGER_GRAPH_BUDGET", "请求文本、递归或新增记录超过预算，或包含 NUL/空子节点。");
    return Status::Ok();
}
struct GraphCodeProtection {
    struct Custom { StableId id; std::int32_t flag; RawText code; };
    RawText code, comment;
    std::vector<Custom> customs;
};
GraphCodeProtection CaptureGraphCodeProtection(const TriggerDocument& source) {
    GraphCodeProtection result{source.wct.customCode, source.wct.customComment, {}};
    for (const auto& old : source.triggers) if (old.customTextFlag)
        result.customs.push_back({old.id, old.customTextFlag, old.customText});
    return result;
}
// patched 是本批点名改过的代码，其余代码仍须逐字节不变。
Status CheckGraphCodeProtection(const GraphCodeProtection& source, TriggerDocument& candidate, const std::set<StableId>& patched) {
    if ((!patched.contains(0) && !SameRaw(source.code, candidate.wct.customCode)) || !SameRaw(source.comment, candidate.wct.customComment))
        return Fail("TRIGGER_GRAPH_CODE_CHANGED", "批次不得修改全局代码或 WCT 头部。");
    for (const auto& old : source.customs) {
        const auto* now = Find(candidate.triggers, old.id);
        if (!now || now->customTextFlag != old.flag || (!patched.contains(old.id) && !SameRaw(old.code, now->customText)))
            return Fail("TRIGGER_GRAPH_CODE_CHANGED", "既有自定义代码必须原样保留。");
    }
    return Status::Ok();
}
// 唯一 private-candidate 执行/类型/codec/代码保护路径；调用者负责来源和原子发布。
Result<TriggerGraphEditReceipt> ApplyPrivateGraphCandidate(const GraphCodeProtection& source,
    TriggerDocument& candidate, const UiCatalog& catalog, const TriggerGraphEditBatch& batch,
    const TriggerGraphBinding& before, const TriggerGraphEditLimits& limits,
    const MapObjectReferenceSnapshot* mapObjects) {
    Editor editor{candidate, catalog, TriggerTypeSystem(catalog, mapObjects), limits, mapObjects, {}, {}, {}, {}, detail::NextGeneratedCounter(candidate)};
    editor.receipt.before = before;
    editor.allowNewCode = batch.allowNewCode;
    std::size_t added = 0;
    for (const auto& op : batch.operations) {
        const auto oldCount = RecordCount(candidate);
        const auto status = std::visit([&](const auto& value) { return editor.Apply(value); }, op);
        if (!status.Succeeded()) return Failed<TriggerGraphEditReceipt>(status);
        const auto newCount = RecordCount(candidate);
        if (newCount > oldCount) {
            if (newCount - oldCount > limits.maxAddedRecords - added)
                return Result<TriggerGraphEditReceipt>::Failure(kDomain, "TRIGGER_GRAPH_BUDGET", "实际新增图（含 Catalog 默认函数）超过工作预算。");
            added += newCount - oldCount;
        }
        ++editor.receipt.appliedOperations;
    }
    if (const auto indexed = editor.IndexNewArrays(); !indexed.Succeeded()) return Failed<TriggerGraphEditReceipt>(indexed);
    if (const auto valid = WtgWctCodec{}.Validate(candidate, catalog); !valid.Succeeded()) return Failed<TriggerGraphEditReceipt>(valid);
    editor.DescribeWrittenCode();
    auto valueSafety = editor.ValidateTouched();
    if (!valueSafety.Succeeded()) return Failed<TriggerGraphEditReceipt>(valueSafety);
    // 普通 T 不应产生 WCT 变化；对没有点名修改的既有代码槽再次逐字节复核。
    if (!editor.receipt.codeIdentityChanges) {
        if (const auto valid = CheckGraphCodeProtection(source, candidate, editor.receipt.patchedCode); !valid.Succeeded())
            return Failed<TriggerGraphEditReceipt>(valid);
    } else if (const auto valid = candidate.VerifyCodeIdentityAuthorization(candidate); !valid.Succeeded())
        return Failed<TriggerGraphEditReceipt>(valid);
    auto result = Result<TriggerGraphEditReceipt>::Success(std::move(editor.receipt));
    result.diagnostics = std::move(valueSafety.diagnostics);
    return result;
}
} // namespace

Result<TriggerGraphEditReceipt> ApplyOwnedTriggerGraphEditBatch(TriggerDocument& ownedCandidate, const UiCatalog& catalog,
    const TriggerGraphEditBatch& batch, const TriggerGraphEditLimits& limits, const MapObjectReferenceSnapshot* mapObjects) {
    if (const auto request = CheckGraphBatchRequest(batch, limits); !request.Succeeded()) return Failed<TriggerGraphEditReceipt>(request);
    const auto before = CaptureTriggerGraphBinding(ownedCandidate, catalog, mapObjects); if (!before.Succeeded()) return Failed<TriggerGraphEditReceipt>(before);
    if (!SameBinding(*before.value, batch.expected)) return Result<TriggerGraphEditReceipt>::Failure(kDomain,
        "TRIGGER_GRAPH_SOURCE_STALE", "原来源、Catalog、当前 overlay 的 WTG/WCT 或预放对象身份已变化。");
    const auto protectedCode = CaptureGraphCodeProtection(ownedCandidate);
    auto edited = ApplyPrivateGraphCandidate(protectedCode, ownedCandidate, catalog, batch, *before.value, limits, mapObjects);
    if (!edited.Succeeded()) return edited;
    const auto after = CaptureTriggerGraphBinding(ownedCandidate, catalog, mapObjects); if (!after.Succeeded()) return Failed<TriggerGraphEditReceipt>(after);
    edited.value->after = *after.value;
    return edited;
}

Result<TriggerGraphEditReceipt> ApplyTriggerGraphEditBatch(TriggerDocument& document, const UiCatalog& catalog,
    const TriggerGraphEditBatch& batch, const TriggerGraphEditLimits& limits, const MapObjectReferenceSnapshot* mapObjects) {
    TriggerDocument candidate = document;
    auto edited = ApplyOwnedTriggerGraphEditBatch(candidate, catalog, batch, limits, mapObjects);
    if (!edited.Succeeded()) return edited;
    document = std::move(candidate);
    return edited;
}

#include "TriggerGraphScalarReplay.h"

Result<DeclarationRemovalReview> QueryDeclarationRemovalAudit(const TriggerDocument& document, const UiCatalog& catalog,
    const TriggerGraphEditBatch& batch, std::size_t operationIndex, const TriggerGraphEditLimits& limits,
    const MapObjectReferenceSnapshot* objects) {
    using Out = Result<DeclarationRemovalReview>;
    if (const auto status = CheckGraphBatchRequest(batch, limits); !status.Succeeded()) return Failed<DeclarationRemovalReview>(status);
    if (operationIndex >= batch.operations.size() || !std::holds_alternative<GraphRemove>(batch.operations[operationIndex]))
        return Out::Failure(kDomain, "TRIGGER_GRAPH_REMOVE_UNSUPPORTED", "operation_index必须指向remove操作。");
    const auto binding = CaptureTriggerGraphBinding(document, catalog, objects);
    if (!binding.Succeeded()) return Failed<DeclarationRemovalReview>(binding);
    if (!SameBinding(*binding.value, batch.expected)) return Out::Failure(kDomain, "TRIGGER_GRAPH_SOURCE_STALE", "删除取证的来源修订已变化。");
    auto candidate = document;
    auto operation = std::get<GraphRemove>(batch.operations[operationIndex]);
    if (operationIndex) {
        auto prefix = batch; prefix.operations.resize(operationIndex);
        const auto applied = ApplyTriggerGraphEditBatch(candidate, catalog, prefix, limits, objects);
        if (!applied.Succeeded()) return Failed<DeclarationRemovalReview>(applied);
        if (!operation.target.clientKey.empty()) {
            const auto found = applied.value->created.find(operation.target.clientKey);
            if (found == applied.value->created.end()) return Out::Failure(kDomain, "TRIGGER_GRAPH_TARGET_MISSING", "删除目标client_key未由前序操作创建。");
            operation.target = found->second;
        }
    }
    return QueryDeclarationRemovalAudit(candidate, catalog, operation, objects, &limits.removalPreprocessProvider);
}

} // namespace War3Map::Trigger
