#include "TriggerModule.h"
#include "War3MapCore/Plugins/CoreSlots.h"

#include "EditorProject.h"
#include "TriggerActionHelpers.h"
#include "TriggerCommands.h"
#include "TriggerDialogs.h"
#include "TriggerBlueprint.h"
#include "TriggerModels.h"

#include "War3MapCore/Trigger/TriggerCodec.h"
#include "War3MapCore/Trigger/UiCatalog.h"

#include <QAction>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QShortcut>
#include <QTreeView>
#include <QUndoStack>

#include <algorithm>
#include <tuple>

// ECA 节点编辑：新增、参数、删除、复制 / 剪切 / 粘贴与右键菜单。
// 每次改动先在文档上执行，再做整图验证；验证不过立即回滚，只有通过的修改才入撤销栈。
// 选中多条语句时，删除 / 复制 / 粘贴转到 TriggerEcaBatch.cpp 的批量实现。
namespace War3Map::Modules {
namespace {

using Editor = Trigger::TriggerDocumentEditor;

} // namespace

void TriggerModule::BuildShortcuts() {
    // 逻辑区快捷键只在逻辑区有焦点时生效（目录的同名按键由 HandleExplorerKey 处理）。
    const auto bind = [this](const QKeySequence& key, auto slot) {
        for (QWidget* target : {static_cast<QWidget*>(ecaView_), static_cast<QWidget*>(blueprint_)}) {
            auto* shortcut = new QShortcut(key, target);
            shortcut->setContext(Qt::WidgetShortcut);
            connect(shortcut, &QShortcut::activated, this, slot);
        }
    };
    // Enter：在取值面板中编辑首个参数（原型传统视图）；F2 / 双击：参数对话框。
    for (const QKeySequence& key : {QKeySequence(Qt::Key_Return), QKeySequence(Qt::Key_Enter)}) {
        bind(key, [this]() { EditFirstArgument(); });
    }
    bind(QKeySequence(Qt::Key_F2), [this]() { EditSelectedEca(); });
    bind(QKeySequence::Delete, [this]() { DeleteSelectedEca(); });
    bind(QKeySequence::Copy, [this]() { CopySelectedEca(false); });
    bind(QKeySequence::Cut, [this]() { CopySelectedEca(true); });
    bind(QKeySequence::Paste, [this]() { PasteEca(); });
    // Ctrl+D 快速复制节点（复制 + 立即粘贴到原节点后；多选时每段之后各放一份）。
    bind(QKeySequence(Qt::CTRL | Qt::Key_D), [this]() { DuplicateSelectedEca(); });
    // Alt+↑↓ 在同一分支内重排（原型传统视图）。
    bind(QKeySequence(Qt::ALT | Qt::Key_Up), [this]() { MoveSelectedEca(-1); });
    bind(QKeySequence(Qt::ALT | Qt::Key_Down), [this]() { MoveSelectedEca(1); });
}

bool TriggerModule::ValidateOrReport() {
    const Status validation = Trigger::WtgWctCodec{}.Validate(
        *project_.triggerDocument_, *project_.uiCatalog_);
    if (!validation.Succeeded()) {
        project_.AddDiagnostics(validation.diagnostics);
    }
    return validation.Succeeded();
}

void TriggerModule::ShowEcaContextMenu(const QPoint& pos) {
    ShowEcaMenuAt(ecaView_->indexAt(pos), ecaView_->viewport()->mapToGlobal(pos));
}

// 语句本身的命令分三段（编辑参数与启用 / 复制粘贴 / 定位与删除），传统视图和蓝图的右键菜单共用。
// 三段各登记在插槽的一个分组里，段与段之间的分隔线由插槽加。
void TriggerModule::AddEcaStatementCommands(QMenu& menu, StableId ecaId) {
    auto* document = project_.triggerDocument_.get();
    const auto* eca = document == nullptr ? nullptr : Editor::FindEca(*document, ecaId);
    if (eca == nullptr || project_.triggerUndoStack_ == nullptr) {
        return;
    }
    const bool enabled = eca->enabled != 0;
    // 在选区内的语句上打开菜单：允许 / 禁用与删除作用于整个选区。
    const auto rows = SelectedEcaRowIds();
    const bool multi = rows.size() > 1 && std::find(rows.begin(), rows.end(), ecaId) != rows.end();
    QAction* edit = menu.addAction(tr("编辑参数…"));
    edit->setShortcut(QKeySequence(Qt::Key_F2));
    edit->setShortcutVisibleInContextMenu(true);
    edit->setEnabled(!eca->uiSource.empty() && !eca->arguments.empty());
    menuRuns_.Bind(edit, [this, ecaId]() { EditEcaParameters(ecaId); });
    if (multi) {
        for (const bool next : {true, false}) {
            auto* action = menu.addAction((next ? tr("启用 %1 条语句") : tr("禁用 %1 条语句")).arg(rows.size()));
            action->setEnabled(std::ranges::any_of(rows, [&](StableId id) {
                const auto* row = Editor::FindEca(*document, id);
                return row != nullptr && (row->enabled != 0) != next;
            }));
            menuRuns_.Bind(action, [this, next] { SetSelectedEcaEnabled(next); });
        }
    } else {
        auto* toggle = menu.addAction(enabled ? tr("禁用") : tr("启用"));
        toggle->setToolTip(tr("禁用后该语句显示为灰字，不会编译进脚本"));
        menuRuns_.Bind(toggle, [this, document, ecaId, enabled]() {
            project_.triggerUndoStack_->push(new SetEcaEnabledUndoCommand(
                document, ecaId, enabled, !enabled, enabled ? tr("禁用语句") : tr("启用语句")));
            RefreshEditor(ecaId);
        });
    }
}

namespace {

QAction* AddShortcutItem(QMenu& menu, const QString& text, const QKeySequence& key) {
    QAction* action = menu.addAction(text);
    action->setShortcut(key);
    action->setShortcutVisibleInContextMenu(true);
    return action;
}

} // namespace

void TriggerModule::AddEcaClipboardCommands(QMenu& menu, StableId ecaId) {
    auto* document = project_.triggerDocument_.get();
    if (document == nullptr || project_.triggerUndoStack_ == nullptr) {
        return;
    }
    const bool statement = Editor::FindEca(*document, ecaId) != nullptr;
    if (!statement && !ecaModel_->SlotAt(ecaMenu_.index)) {
        return;
    }
    // 分组头 / 分支头上没有可复制的语句，只有粘贴。
    if (statement) {
        menuRuns_.Bind(AddShortcutItem(menu, tr("复制"), QKeySequence::Copy), [this]() { CopySelectedEca(false); });
        menuRuns_.Bind(AddShortcutItem(menu, tr("剪切"), QKeySequence::Cut), [this]() { CopySelectedEca(true); });
    }
    menuRuns_.Bind(AddShortcutItem(menu, tr("粘贴"), QKeySequence::Paste), [this]() { PasteEca(); })->setEnabled(!clipboard_.empty());
    if (!statement) return;
    menuRuns_.Bind(AddShortcutItem(menu, tr("创建副本"), QKeySequence(Qt::CTRL | Qt::Key_D)), [this]() { DuplicateSelectedEca(); });
}

void TriggerModule::AddEcaManageCommands(QMenu& menu, StableId ecaId) {
    auto* document = project_.triggerDocument_.get();
    if (document == nullptr || Editor::FindEca(*document, ecaId) == nullptr || project_.triggerUndoStack_ == nullptr) {
        return;
    }
    const auto rows = SelectedEcaRowIds();
    const bool multi = rows.size() > 1 && std::find(rows.begin(), rows.end(), ecaId) != rows.end();
    const bool blueprint = BlueprintVisible();
    menuRuns_.Bind(menu.addAction(blueprint ? tr("在传统视图中定位") : tr("在蓝图中定位")), [this, blueprint, ecaId]() {
        SetBlueprintVisible(!blueprint);
        if (!blueprint) Blueprint()->Select(ecaId);
        else ecaView_->scrollTo(ecaModel_->IndexForStableId(ecaId), QAbstractItemView::PositionAtCenter);
    });
    const std::size_t removing = multi ? SelectedEcaIds().size() : 1;
    menuRuns_.Bind(AddShortcutItem(menu, removing > 1 ? tr("删除 %1 条语句").arg(removing) : tr("删除"), QKeySequence::Delete),
        [this]() { DeleteSelectedEca(); })->setToolTip(tr("删除该语句及其整个子块（可撤销）"));
}

// 语句树的右键菜单：结构一段（添加、上移、下移）加语句命令三段，都登记在 contextMenus.triggers.node 插槽里。
void TriggerModule::ShowEcaMenuAt(const QModelIndex& index, const QPoint& globalPos) {
    auto* document = project_.triggerDocument_.get();
    if (document == nullptr || project_.triggerUndoStack_ == nullptr) {
        return;
    }
    TriggerActions::FocusForContextMenu(*ecaView_, index); // 右键即选中；点在选区内保留选区
    const auto* eca = ecaModel_->EcaAt(index);
    ecaMenu_.index = index;
    ecaMenu_.ecaId = eca != nullptr ? eca->id : 0;
    QtPlugins::SlotContext context;
    context.insert(QStringLiteral("trigger_id"), static_cast<qulonglong>(displayedTrigger_));
    if (eca != nullptr) context.insert(QStringLiteral("eca_id"), static_cast<qulonglong>(eca->id));
    context.insert(QStringLiteral("document_revision"), project_.DocumentRevisionText());
    QMenu menu(page_);
    menuRuns_.Clear();
    (void)slotMenus_.Get().Populate(menu, Plugins::SlotId::kContextTriggersNode, context);
    // 这个位置什么都做不了（没有可添加的位置，也不是语句）：不弹空菜单。
    if (menuRuns_.Empty()) {
        return;
    }
    menuRuns_.Run(menu.exec(globalPos));
}

void TriggerModule::AddEca(int ecaType) {
    auto* document = project_.triggerDocument_.get();
    if (document == nullptr || project_.uiCatalog_ == nullptr) {
        return;
    }
    const auto* trigger = CurrentTrigger();
    if (trigger == nullptr || trigger->customTextFlag != 0) {
        QMessageBox::information(page_, tr("不能插入 GUI 语句"),
            tr("请先选择一个普通 GUI 触发器；自定义脚本触发器没有 ECA 编辑结构。"));
        return;
    }
    // 目标位置（原型行为：添加到所选行之后）：选中的分组头 / 分支头接受该类型时放进去；
    // 选中同类型语句时插在它之后；否则放到触发器根该组末尾。
    EcaSlot slot{0, std::nullopt, ecaType == 0 ? 0 : ecaType == 1 ? 1 : 2, {}};
    StableId before = 0;
    const QModelIndex current = ecaView_->currentIndex();
    if (const auto header = ecaModel_->SlotAt(current); header && header->type == slot.type) {
        slot = *header;
    } else if (const auto* selected = ecaModel_->EcaAt(current)) {
        if (const auto own = ecaModel_->SlotOf(selected->id); own && own->type == slot.type) {
            slot = *own;
            const auto siblings = ecaModel_->SiblingsOf(selected->id);
            const auto at = std::find(siblings.begin(), siblings.end(), selected->id);
            if (at != siblings.end() && at + 1 != siblings.end()) before = *(at + 1);
        }
    }
    ChooseAndInsertEca(slot, before);
}

void TriggerModule::EditSelectedEca() {
    const QModelIndex selected = ecaView_->currentIndex();
    const auto* eca = ecaModel_->EcaAt(selected);
    if (eca == nullptr) {
        return;
    }
    EditEcaParameters(eca->id);
}

void TriggerModule::DeleteSelectedEca() {
    auto* document = project_.triggerDocument_.get();
    if (document == nullptr || project_.uiCatalog_ == nullptr || project_.triggerUndoStack_ == nullptr) {
        return;
    }
    const auto selected = SelectedEcaIds();
    if (selected.empty()) {
        return; // 分组头 / 角色头或空白：无可删除节点
    }
    if (selected.size() > 1) {
        DeleteEcas(selected);
        return;
    }
    const StableId ecaId = selected.front();
    auto removed = Editor::RemoveEcaSubtree(*document, ecaId);
    if (!removed.Succeeded()) {
        project_.AddDiagnostics(removed.diagnostics);
        return;
    }
    if (!ValidateOrReport()) {
        (void)Editor::UndoRemoveEcaSubtree(*document, *removed.value);
        QMessageBox::warning(page_, tr("无法删除节点"), tr("删除后未通过 WTG/WCT 图验证，修改已经回滚。"));
        return;
    }
    project_.triggerUndoStack_->push(new RemoveEcaUndoCommand(document, std::move(*removed.value), tr("删除节点")));
    RefreshEditor();
    project_.AddDiagnostic(tr("信息"), tr("触发器"), tr("ECA_REMOVED"),
        tr("已删除节点 %1（含其子树）；修改仅存在于内存事务，源 WTG/WCT 未被覆盖。").arg(static_cast<qulonglong>(ecaId)));
}

void TriggerModule::CopySelectedEca(bool cut) {
    auto* document = project_.triggerDocument_.get();
    if (document == nullptr) {
        return;
    }
    const auto selected = SelectedEcaIds();
    if (selected.empty()) {
        ShowStatus(tr("请先选中一个节点再复制。"), 5000);
        return;
    }
    // 多选按显示顺序复制，粘贴时保持这个顺序。
    std::vector<Editor::EcaSubtreeSnapshot> copies;
    std::size_t nodeCount = 0;
    for (const StableId id : selected) {
        auto snapshot = Editor::CopyEcaSubtree(*document, id);
        if (!snapshot.Succeeded()) {
            ShowStatus(tr("无法复制该节点。"), 8000);
            return;
        }
        nodeCount += snapshot.value->ecas.size();
        copies.push_back(std::move(*snapshot.value));
    }
    clipboard_ = std::move(copies);
    ShowStatus(cut ? tr("已剪切 %1 个节点，Ctrl+V 粘贴。").arg(nodeCount) : tr("已复制 %1 个节点，Ctrl+V 粘贴。").arg(nodeCount), 6000);
    if (cut) {
        DeleteSelectedEca();
    } else emit Copied();
}

void TriggerModule::PasteEca() {
    auto* document = project_.triggerDocument_.get();
    if (document == nullptr || project_.uiCatalog_ == nullptr || project_.triggerUndoStack_ == nullptr ||
        clipboard_.empty()) {
        return;
    }
    const QModelIndex selected = ecaView_->currentIndex();
    const auto* eca = ecaModel_->EcaAt(selected);
    // 选中的是分组头 / 分支头：放到那一处末尾。什么都没选中时放到触发器根，各归各组（与新增语句相同）。
    const auto* trigger = CurrentTrigger();
    if (eca == nullptr && (trigger == nullptr || trigger->customTextFlag != 0)) {
        ShowStatus(tr("请先选中粘贴位置"), 6000);
        return;
    }
    if (eca == nullptr || clipboard_.size() > 1) {
        const EcaSlot slot = eca == nullptr ? ecaModel_->SlotAt(selected).value_or(EcaSlot{}) : EcaSlot{};
        EcaPastePlan plan{eca == nullptr ? 0 : eca->id, {}, eca == nullptr ? &slot : nullptr};
        for (const auto& snapshot : clipboard_) plan.snapshots.push_back(&snapshot);
        (void)PasteEcaPlans({plan}, clipboard_.size() > 1 ? tr("粘贴 %1 条语句").arg(clipboard_.size()) : tr("粘贴节点"));
        return;
    }
    // 兄弟语义：粘贴到当前节点之后，分支号（childId）与当前节点一致。
    const auto placement = Editor::LocateEcaPlacement(*document, eca->id);
    if (!placement.found) {
        return;
    }
    const auto childId = eca->childId;
    auto paste = Editor::PasteEcaSubtree(*document, *project_.uiCatalog_, clipboard_.front(),
        placement.parentTriggerId, placement.parentEcaId, placement.row + 1, childId);
    if (!paste.Succeeded()) {
        project_.AddDiagnostics(paste.diagnostics);
        return;
    }
    if (!ValidateOrReport()) {
        (void)Editor::RemoveEcaSubtree(*document, paste.value->rootEcaId);
        QMessageBox::warning(page_, tr("无法粘贴"), tr("粘贴后未通过 WTG/WCT 图验证，修改已经回滚。"));
        return;
    }
    project_.triggerUndoStack_->push(new PasteEcaUndoCommand(document, project_.uiCatalog_.get(), clipboard_.front(),
        placement.parentTriggerId, placement.parentEcaId, placement.row + 1, childId,
        paste.value->rootEcaId, tr("粘贴节点")));
    RefreshEditor(paste.value->rootEcaId);
}

void TriggerModule::EditEcaParameters(StableId ecaId) {
    // 参数对话框（F2 / 双击）：接受后按与取值面板相同的管线应用。编辑嵌套函数（原有的，或新选的带参数函数）
    // 时打开它的对话框，关掉后回到外层对话框（与 WE 相同），外层已应用的修改保留。
    // 数组变量的下标也一样，在自己的窗口里填（indexOf 是那个数组变量所在的参数）。
    CancelMapPick();
    std::vector<std::pair<StableId, StableId>> parents;
    StableId indexOf = 0;
    while (ecaId != 0 && project_.triggerDocument_ != nullptr && project_.uiCatalog_ != nullptr) {
        auto& document = *project_.triggerDocument_;
        if (Editor::FindEca(document, ecaId) == nullptr) {
            return;
        }
        if (const auto* owner = indexOf ? Editor::FindArgument(document, indexOf) : nullptr; indexOf && (!owner || !owner->indexArgument)) {
            return;
        }
        TriggerParameterDialog dialog(document, *project_.uiCatalog_, ecaId, page_, indexOf);
        dialog.SetCategoryIcons(CategoryIcons());
        dialog.SetResourcePickerFactory(resourcePickerFactory_);
        dialog.SetMapPick([this](const std::string& type, bool writable) { return MapPickAvailable(type, writable); });
        dialog.ShowPeople(Fields(), CellOf(ecaId));
        // 窗口开着时助手和插件照样能动触发器。整份换掉（重新载入、换了函数库、恢复历史）以后窗口里的内容对不上了，收起它。
        bool replaced = false;
        connect(&project_, &QtProject::EditorProject::TriggerDocumentAboutToChange, &dialog,
            [&replaced, window = static_cast<QDialog*>(&dialog)] { replaced = true; window->reject(); });
        std::optional<StableId> nested, index;
        int result = dialog.exec();
        // 在地图中选择：窗口先收起，点选结束后带着各参数尚未应用的修改回到同一窗口（与 WE 相同）。
        while (result == TriggerParameterDialog::kMapPickResult) {
            if (!WaitForDialogMapPick(ecaId, dialog)) return;
            result = dialog.exec();
        }
        if (replaced) {
            ShowStatus(tr("触发器已重新载入，参数窗口已关闭，窗口里未应用的修改已放弃。"), 8000);
            return;
        }
        if (result == QDialog::Accepted) {
            std::optional<StableId> newNestedEcaId, newIndexOwner;
            if (!ApplyArgumentEdits(ecaId, dialog.PendingEdits(), tr("编辑参数"), nullptr, &newNestedEcaId, &newIndexOwner)) {
                return;
            }
            nested = dialog.RequestedNestedEca();
            index = dialog.RequestedIndex();
            if (!nested.has_value() && !index.has_value()) {
                nested = newNestedEcaId;
                index = newIndexOwner;
            }
            if (nested.has_value()) {
                const auto* call = Editor::FindEca(document, *nested);
                if (call == nullptr || call->arguments.empty()) nested.reset();
            }
        }
        if (nested.has_value() || index.has_value()) {
            parents.emplace_back(ecaId, indexOf);
            if (nested.has_value()) ecaId = *nested;
            indexOf = nested.has_value() ? 0 : *index;
            continue;
        }
        if (parents.empty()) {
            return;
        }
        std::tie(ecaId, indexOf) = parents.back();
        parents.pop_back();
    }
}

} // namespace War3Map::Modules
