#pragma once

#include "War3MapCore/Trigger/TriggerEditing.h"

#include <QUndoCommand>
#include <QPointer>
#include <memory>
#include "War3MapCore/Trigger/TriggerCodeEditing.h"
#include "War3MapCore/Trigger/GuiConversionSnapshots.h"
#include "War3MapCore/Trigger/TriggerGraphEditing.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

// Core 回执类型的本地别名（嵌套于 TriggerDocumentEditor）。
using EcaRemoveReceipt = War3Map::Trigger::TriggerDocumentEditor::EcaRemoveReceipt;
using TriggerRemoveReceipt =
    War3Map::Trigger::TriggerDocumentEditor::TriggerRemoveReceipt;
using EcaSubtreeSnapshot =
    War3Map::Trigger::TriggerDocumentEditor::EcaSubtreeSnapshot;

// 粘贴 ECA 子树（推入时 Core PasteEcaSubtree 已应用）。
// undo=删除粘贴体，redo=按快照重新粘贴。
class PasteEcaUndoCommand final : public QUndoCommand {
public:
    PasteEcaUndoCommand(
        War3Map::Trigger::TriggerDocument* document,
        const War3Map::Trigger::UiCatalog* catalog,
        EcaSubtreeSnapshot snapshot,
        War3Map::StableId parentTriggerId,
        War3Map::StableId parentEcaId,
        std::size_t row,
        std::optional<std::int32_t> rootChildId,
        War3Map::StableId rootEcaId,
        QString text,
        QUndoCommand* parent = nullptr);

    void undo() override;
    void redo() override;

private:
    War3Map::Trigger::TriggerDocument* document_ = nullptr;
    const War3Map::Trigger::UiCatalog* catalog_ = nullptr;
    EcaSubtreeSnapshot snapshot_;
    War3Map::StableId parentTriggerId_ = 0;
    War3Map::StableId parentEcaId_ = 0;
    std::size_t row_ = 0;
    std::optional<std::int32_t> rootChildId_;
    War3Map::StableId rootEcaId_ = 0;
    bool firstRedo_ = true;
};

// 新建触发器（推入时 Core AddTrigger 已应用）。undo=删除整个触发器，
// redo=按删除回执恢复。
class AddTriggerUndoCommand final : public QUndoCommand {
public:
    AddTriggerUndoCommand(
        War3Map::Trigger::TriggerDocument* document,
        War3Map::StableId triggerId,
        QString text,
        QUndoCommand* parent = nullptr,
        War3Map::Trigger::GuiConversionSnapshots* snapshots = nullptr);

    void undo() override;
    void redo() override;

private:
    War3Map::Trigger::TriggerDocument* document_ = nullptr;
    War3Map::StableId triggerId_ = 0;
    std::optional<TriggerRemoveReceipt> removal_;
    War3Map::Trigger::GuiConversionSnapshots* snapshots_ = nullptr;
    War3Map::Trigger::GuiConversionSnapshots::PreparedSnapshot snapshot_;
    bool firstRedo_ = true;
};

class RenameTriggerUndoCommand final : public QUndoCommand {
public:
    RenameTriggerUndoCommand(
        War3Map::Trigger::TriggerDocument* document,
        War3Map::StableId triggerId,
        std::string before,
        std::string after,
        QString text,
        QUndoCommand* parent = nullptr);

    void undo() override;
    void redo() override;

private:
    void Apply(const std::string& name);

    War3Map::Trigger::TriggerDocument* document_ = nullptr;
    War3Map::StableId triggerId_ = 0;
    std::string before_;
    std::string after_;
    bool firstRedo_ = true;
};

class RemoveTriggerUndoCommand final : public QUndoCommand {
public:
    RemoveTriggerUndoCommand(
        War3Map::Trigger::TriggerDocument* document,
        TriggerRemoveReceipt receipt,
        QString text,
        QUndoCommand* parent = nullptr,
        War3Map::Trigger::GuiConversionSnapshots* snapshots = nullptr);

    void undo() override;
    void redo() override;

private:
    War3Map::Trigger::TriggerDocument* document_ = nullptr;
    TriggerRemoveReceipt receipt_;
    War3Map::Trigger::GuiConversionSnapshots* snapshots_ = nullptr;
    War3Map::Trigger::GuiConversionSnapshots::PreparedSnapshot snapshot_;
    bool firstRedo_ = true;
};

class AddVariableUndoCommand final : public QUndoCommand {
public:
    AddVariableUndoCommand(
        War3Map::Trigger::TriggerDocument* document,
        std::string name,
        std::string typeName,
        bool isArray,
        QString text,
        QUndoCommand* parent = nullptr);

    void undo() override;
    void redo() override;

private:
    War3Map::Trigger::TriggerDocument* document_ = nullptr;
    std::string name_;
    std::string typeName_;
    bool isArray_ = false;
    bool firstRedo_ = true;
    std::optional<War3Map::Trigger::VariableRecord> record_; // 撤销时收着，重做放回同一个：编号变了，用它的地方就对不上
    std::size_t row_ = 0;
};

class RenameVariableUndoCommand final : public QUndoCommand {
public:
    RenameVariableUndoCommand(
        War3Map::Trigger::TriggerDocument* document,
        std::string before,
        std::string after,
        QString text,
        QUndoCommand* parent = nullptr);

    void undo() override;
    void redo() override;

private:
    void Apply(const std::string& from, const std::string& to);

    War3Map::Trigger::TriggerDocument* document_ = nullptr;
    std::string before_;
    std::string after_;
    bool firstRedo_ = true;
};

class RemoveVariableUndoCommand final : public QUndoCommand {
public:
    RemoveVariableUndoCommand(
        War3Map::Trigger::TriggerDocument* document,
        War3Map::Trigger::VariableRecord record,
        std::size_t row,
        QString text,
        QUndoCommand* parent = nullptr);

    void undo() override;
    void redo() override;

private:
    War3Map::Trigger::TriggerDocument* document_ = nullptr;
    War3Map::Trigger::VariableRecord record_;
    std::size_t row_ = 0;
    bool firstRedo_ = true;
};

// 一次删除多个全局变量（按稳定 ID）：从行号大的往小删，合成一条撤销记录，撤销时按原行号插回。
// 任一变量删除失败时把已删的全部插回并返回空，status 带出原因；成功时由调用方推入撤销栈。
[[nodiscard]] std::unique_ptr<QUndoCommand> RemoveVariables(War3Map::Trigger::TriggerDocument& document,
    const std::vector<War3Map::StableId>& ids, const QString& text, War3Map::Status& status);

struct TriggerArgumentChange {
    War3Map::StableId argumentId = 0;
    War3Map::Trigger::ArgumentNode before;
    War3Map::Trigger::ArgumentNode after;
};

// 触发器属性快照（启用/初始关闭/初始化运行/注释）。
struct TriggerPropertyState {
    std::int32_t enabled = 1;
    std::int32_t initiallyClosed = 0;
    std::int32_t runOnInit = 0;
    std::string comment;
};

class AppendEcaUndoCommand final : public QUndoCommand {
public:
    AppendEcaUndoCommand(
        War3Map::Trigger::TriggerDocument* document,
        War3Map::Trigger::EcaAppendReceipt receipt,
        QString text,
        QUndoCommand* parent = nullptr);

    void undo() override;
    void redo() override;

private:
    War3Map::Trigger::TriggerDocument* document_ = nullptr;
    War3Map::Trigger::EcaAppendReceipt receipt_;
    bool firstRedo_ = true;
};

class EditTriggerArgumentsUndoCommand final : public QUndoCommand {
public:
    EditTriggerArgumentsUndoCommand(
        War3Map::Trigger::TriggerDocument* document,
        std::vector<TriggerArgumentChange> changes,
        QString text,
        QUndoCommand* parent = nullptr);

    void undo() override;
    void redo() override;

private:
    void Apply(bool after);

    War3Map::Trigger::TriggerDocument* document_ = nullptr;
    std::vector<TriggerArgumentChange> changes_;
    bool firstRedo_ = true;
};

class EditTriggerPropertiesUndoCommand final : public QUndoCommand {
public:
    EditTriggerPropertiesUndoCommand(
        War3Map::Trigger::TriggerDocument* document,
        War3Map::StableId triggerId,
        TriggerPropertyState before,
        TriggerPropertyState after,
        QString text,
        QUndoCommand* parent = nullptr);

    void undo() override;
    void redo() override;

private:
    void Apply(const TriggerPropertyState& state);

    War3Map::Trigger::TriggerDocument* document_ = nullptr;
    War3Map::StableId triggerId_ = 0;
    TriggerPropertyState before_;
    TriggerPropertyState after_;
};

class SetEcaEnabledUndoCommand final : public QUndoCommand {
public:
    SetEcaEnabledUndoCommand(
        War3Map::Trigger::TriggerDocument* document,
        War3Map::StableId ecaId,
        bool before,
        bool after,
        QString text,
        QUndoCommand* parent = nullptr);

    void undo() override;
    void redo() override;

private:
    void Apply(bool enabled);

    War3Map::Trigger::TriggerDocument* document_ = nullptr;
    War3Map::StableId ecaId_ = 0;
    bool before_ = true;
    bool after_ = true;
};

class RemoveEcaUndoCommand final : public QUndoCommand {
public:
    RemoveEcaUndoCommand(
        War3Map::Trigger::TriggerDocument* document,
        EcaRemoveReceipt receipt,
        QString text,
        QUndoCommand* parent = nullptr);

    void undo() override;
    void redo() override;

private:
    War3Map::Trigger::TriggerDocument* document_ = nullptr;
    EcaRemoveReceipt receipt_;
    bool firstRedo_ = true;
};

namespace War3Map::Services {
struct MapRuntimeSettings;
}

namespace War3Map::QtProject {
class EditorProject;
struct AssetState;

// GUI 与 MCP 共用事务撤销；一般图保持整图快照，标量批量持有 Core 密封收据。
// 两种存储都在首次 redo 真正发布；标量 Ready 只做会话门，Core 在 Apply 严核整图。
class TriggerGraphSnapshotUndoCommand final : public QUndoCommand {
public:
    TriggerGraphSnapshotUndoCommand(EditorProject& project,
        Trigger::TriggerDocument before, Trigger::TriggerDocument after,
        QString label, QUndoCommand* parent = nullptr,
        std::optional<Trigger::TriggerGraphReplayIdentity> precomputedAfter = std::nullopt,
        std::optional<Trigger::TriggerDocument> preparedFirst = std::nullopt);
    TriggerGraphSnapshotUndoCommand(EditorProject& project,
        Trigger::TriggerGraphScalarEditReceipt receipt,
        QString label, QUndoCommand* parent = nullptr);
    [[nodiscard]] bool Ready() const;
    // 修改后的整图身份没能捕获（不能序列化或超出身份预算）；与“来源已变化”是两回事，发布方据此给出准确原因。
    [[nodiscard]] bool IdentityCaptureFailed() const noexcept { return snapshot_ && snapshot_->afterCaptureFailed; }
    // 发布方刚从当前文档复制 before、复制之后没有回调或资源准备能改动工程时登记复制时的栈位置与修订；
    // 首次 Ready() 两者未变即不再整图核对 before。
    void TrustFreshBefore(int stackIndex, std::uint64_t revision);
    [[nodiscard]] Status PrepareAssets(const std::function<Status(AssetState&)>& prepare);
    [[nodiscard]] bool HasAssetChanges() const noexcept { return bool(assets_); }
    // 照原样转成代码的触发器：转换前的 T 随这条命令一起交给工程、一起撤销，入栈前调用。
    void KeepOriginals(const Trigger::TriggerGraphEditReceipt& receipt);
    [[nodiscard]] std::shared_ptr<const bool> FirstPublication() const { return firstPublication_; }
    void undo() override { Apply(false); }
    void redo() override { Apply(true); }

private:
    void Apply(bool forward);
    QPointer<EditorProject> project_;
    Trigger::TriggerDocument* document_ = nullptr;
    const Trigger::UiCatalog* catalog_ = nullptr;
    std::uint64_t generation_ = 0;
    struct SnapshotStorage {
        SnapshotStorage(Trigger::TriggerDocument beforeValue, Trigger::TriggerDocument afterValue)
            : before(std::move(beforeValue)), after(std::move(afterValue)) {}
        Trigger::TriggerDocument before, after;
        // before 身份按需捕获（before 副本不再改动，推迟捕获结果相同）。
        mutable std::optional<Trigger::TriggerGraphReplayIdentity> beforeBinding;
        mutable bool beforeCaptureFailed = false;
        std::optional<Trigger::TriggerGraphReplayIdentity> afterBinding;
        bool afterCaptureFailed = false;
        std::optional<Trigger::TriggerDocument> preparedFirst;
        std::vector<Trigger::GuiConversionSnapshots::PreparedSnapshot> changedSnapshots;
    };
    // 标量模式不构造 SnapshotStorage，也不拥有任何完整图候选。
    std::optional<SnapshotStorage> snapshot_;
    std::optional<Trigger::TriggerGraphScalarEditReceipt> scalarReceipt_;
    struct AssetStorage;
    std::shared_ptr<AssetStorage> assets_;
    std::shared_ptr<bool> firstPublication_ = std::make_shared<bool>(false);
    // Ready() 刚核对过整图、紧接着入栈的首次发布复用该结论（同一文档、栈位置与修订，只用一次），
    // 不在 Ready→push→redo 之间重复整图扫描。
    struct VerifiedReady { const Trigger::TriggerDocument* document = nullptr; int stackIndex = -1; std::uint64_t revision = 0; };
    mutable std::optional<VerifiedReady> verifiedReady_;
    std::optional<VerifiedReady> freshBefore_;
    [[nodiscard]] const Trigger::TriggerGraphReplayIdentity* BeforeBinding() const;
    [[nodiscard]] bool CanApply(bool forward, bool graphVerified = false) const;
};

// 按当前触发器文档签发绑定，在副本上应用整批图操作；内容有变化时作为一条撤销命令发布。
// beforePublish 在整批检查通过之后、发布之前调用（例如放入同一功能要用的导入文件），失败时不发布。
// 任一步失败都不改当前触发器文档并原样返回诊断。各模块的界面操作与 Agent 工具共用。
// allowNewCode 见 TriggerGraphEditBatch。
[[nodiscard]] Result<Trigger::TriggerGraphEditReceipt> PublishTriggerGraphOperations(EditorProject& project,
    std::vector<Trigger::GraphEditOperation> operations, const QString& undoLabel,
    const std::function<Status()>& beforePublish = {}, bool allowNewCode = false);

// 资源候选与触发器作为一条命令提交/撤销；prepare 不得修改工程或开启嵌套事件循环。
[[nodiscard]] Result<Trigger::TriggerGraphEditReceipt> PublishTriggerGraphOperationsWithAssets(EditorProject& project,
    std::vector<Trigger::GraphEditOperation> operations, const QString& undoLabel,
    const std::function<Status(AssetState&)>& prepareAssets);

// 地图运行库设置与本工程批准作为一条撤销命令提交；界面确认与 Agent 工具共用。批准须来自作者。
[[nodiscard]] Result<Trigger::TriggerGraphEditReceipt> PublishMapRuntimeSettings(EditorProject& project,
    const Services::MapRuntimeSettings& settings, const QString& undoLabel);
} // namespace War3Map::QtProject
