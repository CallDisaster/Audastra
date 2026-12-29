#pragma once

#include "War3MapCore/Trigger/TriggerDocument.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Trigger {

// 新写的代码和触发器注释用这种换行，和原版编辑器一样；它的文字框不认单独的 \n，会把整段挤在一行。
inline constexpr std::string_view kEditorLineBreak = "\r\n";

enum class EcaAppendPlacement : std::uint8_t {
    TriggerRoot,
    ArgumentCall,
};

// 收据包含撤销/重做所需的最小尾部图，不复制整份大型 WTG 文档。
struct EcaAppendReceipt {
    EcaAppendPlacement placement = EcaAppendPlacement::TriggerRoot;
    StableId rootEcaId = 0;
    StableId triggerId = 0;
    StableId argumentId = 0;
    std::size_t row = 0;
    std::size_t previousEcaCount = 0;
    std::size_t previousArgumentCount = 0;
    std::vector<EcaNode> appendedEcas;
    std::vector<ArgumentNode> appendedArguments;
    std::optional<ArgumentNode> argumentBefore;
    std::optional<ArgumentNode> argumentAfter;
};

enum class AtomicRenameCodeKind : std::uint8_t {
    GlobalCustomCode,
    TriggerCustomCode,
    ArgumentCode,
    VariableInitialValue,
};

// 这是调用方对不改动的代码块作出的显式“本次改名不影响它”审计，不是词法分析结论。
// 身份绑定当前槽位原字节、编码、目录和本次两个生成符号；不能复用为通用放行开关。
struct AtomicRenameCodeAudit {
    AtomicRenameCodeKind kind = AtomicRenameCodeKind::GlobalCustomCode;
    StableId id = 0; // 全局自定义代码为 0；其余为所属记录/参数 ID。
    TextEncoding encoding = TextEncoding::Utf8;
    std::string sourceSha256;
    std::string uiCatalogSha256;
    std::string oldName;
    std::string newName;
    std::string oldSymbol;
    std::string newSymbol;
    std::string reason;
};

enum class AtomicRenameCodeCoverage : std::uint8_t {
    NoOpaqueCode,
    CallerAssertedNotRuntimeProven,
};

struct AtomicRenameReceipt {
    StableId declarationId = 0;
    std::string oldName, newName;
    std::string oldSymbol, newSymbol;
    std::vector<StableId> changedArgumentIds;
    // 旧名称在脚本里与另一触发器同名（中文/符号只按字节数换算）时，引用该脚本名的参数判定不了指哪一个：
    // 原样保留（改名后归另一个触发器），列在这里供调用方提醒作者。
    std::vector<StableId> sharedSymbolArgumentIds;
    std::string sharedSymbolTrigger;
    std::vector<AtomicRenameCodeAudit> externallyAuditedCode;
    AtomicRenameCodeCoverage codeCoverage = AtomicRenameCodeCoverage::NoOpaqueCode;
    // 只覆盖该 WTG/WCT 文档；外部库、include 和动态字符串分发未经本接口证明。
    bool externalDependenciesVerified = false;
};

class TriggerDocumentEditor {
public:
    // insertRow 为空时追加到触发器根末尾；否则插到指定行（越界自动夹紧）。
    [[nodiscard]] static Result<EcaAppendReceipt> AppendRootEca(
        TriggerDocument& document,
        const UiCatalog& catalog,
        StableId triggerId,
        UiDefinitionKind kind,
        std::string_view functionName,
        std::optional<std::size_t> insertRow = std::nullopt);

    [[nodiscard]] static Result<EcaAppendReceipt> AppendArgumentCall(
        TriggerDocument& document,
        const UiCatalog& catalog,
        StableId argumentId,
        std::string_view expectedReturnType,
        std::string_view functionName,
        // 函数槽参数（eventcall/boolexpr/boolcall/code）可填事件/条件/动作 ECA；
        // 为空时按槽位优先找同名事件/条件/动作，找不到再按返回类型找 Call。
        std::optional<UiDefinitionKind> kind = std::nullopt);

    [[nodiscard]] static Status UndoAppend(
        TriggerDocument& document,
        const EcaAppendReceipt& receipt);
    [[nodiscard]] static Status RedoAppend(
        TriggerDocument& document,
        const EcaAppendReceipt& receipt);

    // 带下标的数组变量只能换成另一个数组变量，下标留着；换成别的来源要先摘除下标。
    [[nodiscard]] static Status SetScalarArgument(
        TriggerDocument& document,
        StableId argumentId,
        std::int32_t valueKind,
        std::string value);

    [[nodiscard]] static EcaNode* FindEca(
        TriggerDocument& document,
        StableId ecaId) noexcept;
    [[nodiscard]] static ArgumentNode* FindArgument(
        TriggerDocument& document,
        StableId argumentId) noexcept;
    [[nodiscard]] static TriggerRecord* FindTrigger(
        TriggerDocument& document,
        StableId triggerId) noexcept;

    // 触发器元数据（启用/初始关闭/初始化运行/注释）。用于 WE 式属性区编辑。
    [[nodiscard]] static Status SetTriggerEnabled(
        TriggerDocument& document,
        StableId triggerId,
        bool enabled);
    [[nodiscard]] static Status SetTriggerInitiallyOn(
        TriggerDocument& document,
        StableId triggerId,
        bool initiallyOn);
    [[nodiscard]] static Status SetTriggerRunOnInit(
        TriggerDocument& document,
        StableId triggerId,
        bool runOnInit);
    [[nodiscard]] static Status SetTriggerComment(
        TriggerDocument& document,
        StableId triggerId,
        std::string comment);

    // 启用/禁用单个 ECA 节点（禁用后在 WE 中显示为灰字 + 红齿轮，不编译进脚本）。
    [[nodiscard]] static Status SetEcaEnabled(
        TriggerDocument& document,
        StableId ecaId,
        bool enabled);

    // 自定义文本使用原槽编码，不能表示/含 NUL 时拒绝。普通修改不隐式删除 GUI 树。
    [[nodiscard]] static Status SetCustomText(TriggerDocument& document, StableId triggerId, std::string text);
    [[nodiscard]] static Status SetGlobalCustomCode(TriggerDocument& document, std::string text);
    // 显式转换才移除 GUI 闭包；调用方必须先核对完整原树，整个操作进入同一编辑事务。正文按 kEditorLineBreak 换行。
    [[nodiscard]] static Status ConvertToCustomText(TriggerDocument& document, StableId triggerId, std::string text);
    // 有没有启用着的“地图初始化”事件；写成代码以后没有这个事件，要改记在 runOnInit 上。
    [[nodiscard]] static bool HasMapInitEvent(const TriggerDocument& document, const TriggerRecord& trigger);

    // 删除 ECA 子树的完整回执：压实重排所需的旧索引与撤销重挂所需的全部数据。
    struct EcaRemoveReceipt {
        StableId ecaId = 0;
        StableId parentTriggerId = 0; // 非 0：顶层节点，挂在触发器 ecas
        StableId parentEcaId = 0;     // 非 0：嵌套子节点，挂在父节点 children
        std::size_t row = 0;
        std::uint32_t rootOldIndex = 0; // 根节点删除前的旧索引
        // 子树全部节点/参数（按删除前旧索引升序，旧索引向量与其一一对齐）。
        std::vector<EcaNode> removedEcas;
        std::vector<std::uint32_t> removedEcaOldIndices;
        std::vector<ArgumentNode> removedArguments;
        std::vector<std::uint32_t> removedArgumentOldIndices;
    };

    // 删除 ECA 子树并压实节点表：闭包遍历 children/arguments/callEca/indexArgument，
    // 重建索引引用，文档保持可序列化（无孤儿）。
    [[nodiscard]] static Result<EcaRemoveReceipt> RemoveEcaSubtree(
        TriggerDocument& document,
        StableId ecaId);

    // 给参数填上数组变量，并挂一个从 0 开始的下标；下标自己也是参数，调用方随后可以改成别的值、变量或函数。
    // 参数里还有函数或下标时先摘除。撤销重做与挂接函数相同（UndoAppend / RedoAppend）。
    [[nodiscard]] static Result<EcaAppendReceipt> AppendArgumentIndex(
        TriggerDocument& document,
        StableId argumentId,
        std::string variable);
    // 语句的第 position 个参数；index 大于 0 时是它的第 index 层数组下标。没有时返回空。
    [[nodiscard]] static const ArgumentNode* ArgumentAt(
        const TriggerDocument& document,
        const EcaNode& eca,
        std::size_t position,
        std::size_t index = 0) noexcept;

    // 参数当前由函数提供，或者是带下标的数组变量：摘除函数子树或下标（压实节点表），参数成为空的直接值，
    // 调用方随后写入新的来源（预设 / 变量 / 值 / 另一个函数）。撤销按原索引精确补回。
    struct ArgumentCallDetachReceipt {
        StableId argumentId = 0;
        StableId rootEcaId = 0;
        StableId rootIndexId = 0; // 摘的是数组下标时：下标参数的编号
        ArgumentNode argumentBefore;
        std::uint32_t rootOldIndex = 0;
        std::vector<EcaNode> removedEcas;
        std::vector<std::uint32_t> removedEcaOldIndices;
        std::vector<ArgumentNode> removedArguments;
        std::vector<std::uint32_t> removedArgumentOldIndices;
    };
    [[nodiscard]] static Result<ArgumentCallDetachReceipt> DetachArgumentCall(
        TriggerDocument& document,
        StableId argumentId);
    [[nodiscard]] static Status UndoDetachArgumentCall(
        TriggerDocument& document,
        const ArgumentCallDetachReceipt& receipt);
    [[nodiscard]] static Status RedoDetachArgumentCall(
        TriggerDocument& document,
        const ArgumentCallDetachReceipt& receipt);

    // 一次删掉触发器的全部根 ECA 子树（只压实一次）；整体替换内容用，撤销由调用方的文档快照负责。
    [[nodiscard]] static Status ClearTriggerEcas(
        TriggerDocument& document,
        StableId triggerId);
    // 撤销 RemoveEcaSubtree：按回执把子树补回原索引并重挂到原挂载点。
    [[nodiscard]] static Status UndoRemoveEcaSubtree(
        TriggerDocument& document,
        const EcaRemoveReceipt& receipt);

    // 新建空触发器（无 ECA；WCT 自定义文本为空槽）。返回新触发器稳定 ID。
    [[nodiscard]] static Result<StableId> AddTrigger(
        TriggerDocument& document,
        std::int32_t categoryId,
        std::string name);

    // 重命名触发器（空名/NUL 拒绝）。
    [[nodiscard]] static Status RenameTrigger(
        TriggerDocument& document,
        StableId triggerId,
        std::string name);

    // 声明和全部明确 type=1 引用原子改名。数组索引和嵌套调用复用同一参数池。
    // 非空自定义/未解析代码默认拒绝；显式逐块 audit 只保留代码，不改字符串或 WCT。
    // 旧 RenameTrigger 的 UI 行为保持独立，调用方须显式选择此能力。
    [[nodiscard]] static Result<AtomicRenameReceipt> RenameTriggerAtomic(
        TriggerDocument& document, const UiCatalog& catalog,
        StableId triggerId, std::string name,
        std::span<const AtomicRenameCodeAudit> codeAudits = {});

    // 改名前逐块核查 RenameTriggerAtomic 会要求审计的代码块，只读、按词法。
    // NameUse：代码里写着旧名称或它生成的 gg_trg_/Trig_/InitTrig_ 名字（含 ExecuteFunc 的固定文字参数）；
    // DynamicLookup：没写旧名称，但有按名称动态查找（ExecuteFunc 非固定文字参数、## 拼接生成名前缀、
    // Lua 全局表动态查找）或非字面量派发参数，可能在运行时按名字找到它。
    // None 的块已写好编辑器放行理由；其余理由留空，由调用方请作者确认或说明后填写。
    enum class RenameEvidence : std::uint8_t { None, NameUse, DynamicLookup };
    struct RenameCodeReview {
        AtomicRenameCodeAudit audit;
        bool mayReference = false;          // evidence != None
        RenameEvidence evidence = RenameEvidence::None;
        std::string location;               // 给人看的位置：全局代码、触发器“X”的自定义代码……
        std::size_t line = 0;               // 证据所在行（1 起）；派发参数为 0
        std::string excerpt;                // 该行原文，最多 160 字节
    };
    [[nodiscard]] static Result<std::vector<RenameCodeReview>> ReviewTriggerRenameCode(
        const TriggerDocument& document, const UiCatalog& catalog,
        StableId triggerId, const std::string& name);
    // 图编辑改名：调用方给了审计的块按审计核对；没给审计的块由编辑器当场按 ReviewTriggerRenameCode
    // 同一规则核查，无证据直接放行；acceptDynamicLookups 时只是按名称动态调用的块也放行（界面改名，作者 11-14）。
    // 其余块逐块报 TRIGGER_RENAME_CODE_AUDIT_REQUIRED（位置、行号、原文和审计字段）。代码只扫一遍。
    [[nodiscard]] static Result<AtomicRenameReceipt> RenameTriggerReviewed(
        TriggerDocument& document, const UiCatalog& catalog,
        StableId triggerId, std::string name,
        std::span<const AtomicRenameCodeAudit> provided, bool acceptDynamicLookups);

    // 删除整个触发器的回执（含其全部 ECA 子树快照）。
    struct TriggerRemoveReceipt {
        TriggerRecord trigger;
        std::size_t row = 0;
        std::vector<EcaNode> removedEcas;
        std::vector<std::uint32_t> removedEcaOldIndices;
        std::vector<ArgumentNode> removedArguments;
        std::vector<std::uint32_t> removedArgumentOldIndices;
    };

    // 删除整个触发器并压实节点表（无孤儿）。
    [[nodiscard]] static Result<TriggerRemoveReceipt> RemoveTrigger(
        TriggerDocument& document,
        StableId triggerId);

    // 批量删除多个触发器并只压实一次节点表（无孤儿，不改变其余顺序）。
    [[nodiscard]] static Status RemoveTriggers(
        TriggerDocument& document,
        std::span<const StableId> triggerIds);

    // 撤销 RemoveTrigger：触发器与其全部子树按回执恢复。
    [[nodiscard]] static Status UndoRemoveTrigger(
        TriggerDocument& document,
        const TriggerRemoveReceipt& receipt);

    // ECA 节点在图中的挂载点。
    struct EcaPlacement {
        StableId parentTriggerId = 0; // 非 0：顶层节点，挂在触发器 ecas
        StableId parentEcaId = 0;     // 非 0：嵌套子节点，挂在父节点 children
        std::size_t row = 0;
        bool found = false;
    };
    [[nodiscard]] static EcaPlacement LocateEcaPlacement(
        const TriggerDocument& document,
        StableId ecaId) noexcept;

    // 剪贴板快照：子树全部节点与参数（含内部引用的旧索引）。
    struct EcaSubtreeSnapshot {
        std::uint32_t rootOldIndex = 0; // 根节点在快照生成前的索引
        std::vector<EcaNode> ecas;
        std::vector<std::uint32_t> ecaOldIndices;
        std::vector<ArgumentNode> arguments;
        std::vector<std::uint32_t> argumentOldIndices;
    };

    // 收集子树为可粘贴快照（只读）。
    [[nodiscard]] static Result<EcaSubtreeSnapshot> CopyEcaSubtree(
        const TriggerDocument& document,
        StableId ecaId);

    struct EcaPasteReceipt {
        StableId rootEcaId = 0;
        StableId parentTriggerId = 0;
        StableId parentEcaId = 0;
        std::size_t row = 0;
    };

    // 粘贴：克隆子树（分配新稳定 ID，重映射内部引用），挂到指定挂载点。
    // parentTriggerId 非 0 挂触发器根，否则挂 parentEcaId 的 children 的 row 处；
    // rootChildId 为粘贴根节点的 childId（兄弟语义，通常取参照节点的分支号）。
    [[nodiscard]] static Result<EcaPasteReceipt> PasteEcaSubtree(
        TriggerDocument& document,
        const UiCatalog& catalog,
        const EcaSubtreeSnapshot& snapshot,
        StableId parentTriggerId,
        StableId parentEcaId,
        std::size_t row,
        std::optional<std::int32_t> rootChildId = std::nullopt);

    // 移动 ECA 子树（只改挂载关系，不复制、不压实节点表）：同一触发器内重排或跨分支移动。
    // 目标为触发器根（targetTriggerId 非 0，childId 必须为空）或某个 ECA 的子块（targetEcaId 非 0，
    // childId 为分支号）。beforeEcaId 非 0 时插在该兄弟之前，否则放在目标分支末尾。
    // 不能移入自身子树，不能跨触发器。
    struct EcaMoveReceipt {
        StableId ecaId = 0;
        StableId fromTriggerId = 0;
        StableId fromEcaId = 0;
        std::size_t fromRow = 0;
        std::optional<std::int32_t> fromChildId;
        StableId toTriggerId = 0;
        StableId toEcaId = 0;
        std::size_t toRow = 0;
        std::optional<std::int32_t> toChildId;
    };
    [[nodiscard]] static Result<EcaMoveReceipt> MoveEca(
        TriggerDocument& document,
        StableId ecaId,
        StableId targetTriggerId,
        StableId targetEcaId,
        std::optional<std::int32_t> childId,
        StableId beforeEcaId = 0);
    [[nodiscard]] static Status UndoMoveEca(TriggerDocument& document, const EcaMoveReceipt& receipt);
    [[nodiscard]] static Status RedoMoveEca(TriggerDocument& document, const EcaMoveReceipt& receipt);
    // ECA 所属触发器：只沿 children 父链上溯到触发器根 ecas（与 MoveEca 的同触发器判定相同）。
    // 挂在参数调用（argument.callEca）里的节点不经 children 可达，返回 0。
    [[nodiscard]] static StableId EcaOwnerTrigger(const TriggerDocument& document, StableId ecaId);
    // 从语句到参数里的某个函数：语句的编号，和一路经过的参数序号。ecaId 本身就是语句时序号为空；找不到时编号为 0。
    struct CallPath {
        StableId statement = 0;
        std::vector<std::size_t> positions;
    };
    [[nodiscard]] static CallPath PathToCall(const TriggerDocument& document, StableId ecaId);

    // 全局变量管理。
    [[nodiscard]] static Status AddVariable(
        TriggerDocument& document,
        std::string_view name,
        std::string_view typeName,
        bool isArray = false);
    [[nodiscard]] static Status RenameVariable(
        TriggerDocument& document,
        std::string_view oldName,
        std::string_view newName);
    [[nodiscard]] static Result<AtomicRenameReceipt> RenameVariableAtomic(
        TriggerDocument& document, const UiCatalog& catalog,
        StableId variableId, std::string name,
        std::span<const AtomicRenameCodeAudit> codeAudits = {});
    [[nodiscard]] static Status RemoveVariable(
        TriggerDocument& document,
        std::string_view name);
    [[nodiscard]] static Status RemoveVariables(
        TriggerDocument& document,
        std::span<const StableId> variableIds);
};

} // namespace War3Map::Trigger
