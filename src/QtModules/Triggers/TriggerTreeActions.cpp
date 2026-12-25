#include "TriggerModule.h"
#include "UiLibraryDialog.h"

#include "EditorProject.h"
#include "Icons/SvgIcons.h"
#include "TriggerActionHelpers.h"
#include "TriggerModels.h"
#include "Modules/ModuleHost.h"
#include "War3MapCore/Plugins/CoreSlots.h"
#include "War3MapCore/Services/ScriptSavePreparation.h"
#include "War3MapCore/Trigger/LegacyTriggerReferences.h"

#include <QAction>
#include <QCheckBox>
#include <QBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSortFilterProxyModel>
#include <QToolButton>
#include <QTreeView>
#include <QUndoStack>

// 触发器目录的视图部分：右键菜单、键盘、刷新（保留折叠 / 当前项 / 滚动）与信息条；以及函数库入口。
namespace War3Map::Modules {
namespace {

QIcon Icon(const char* name) {
    return UiKit::SvgIcon(QString::fromLatin1(name));
}

} // namespace

void TriggerModule::AddNewItemActions(QMenu& menu) {
    const auto add = [&](const char* name, const char* icon, const QString& text, auto callback) {
        auto* action = menu.addAction(Icon(icon), text);
        action->setObjectName(QString::fromLatin1(name));
        connect(action, &QAction::triggered, this, callback);
    };
    add("triggerNewGuiAction", "lucide/plus", tr("新建触发器"), [this] { NewTrigger(); });
    add("triggerNewCodeAction", "lucide/file-code-2", tr("新建自定义代码"), [this] { NewCustomTrigger(); });
    add("triggerNewCommentAction", "lucide/pencil", tr("新建注释"), [this] { NewComment(); });
    add("triggerNewCategoryAction", "lucide/folder-plus", tr("新建类别"), [this] { NewCategory(); });
}

namespace {

// 目录右键菜单里带图标和快捷键提示的一项。
QAction* AddMenuItem(QMenu& menu, const char* icon, const QString& text, const QKeySequence& key = {}) {
    QAction* action = menu.addAction(Icon(icon), text);
    action->setShortcut(key);
    action->setShortcutVisibleInContextMenu(true);
    return action;
}

} // namespace

// 目录右键菜单。菜单项不在这里手写进 QMenu：四段（新建 / 复制粘贴 / 允许与移动 / 引用与删除）登记在
// contextMenus.triggers.tree 插槽里（RegisterContextMenus），弹出时由插槽按分组填，分隔线由分组决定。
// 这里只交代右键点在了什么上。
void TriggerModule::ShowTreeContextMenu(const QPoint& pos) {
    auto* document = project_.triggerDocument_.get();
    if (document == nullptr || project_.triggerUndoStack_ == nullptr) {
        return;
    }
    const QModelIndex proxyIndex = explorerView_->indexAt(pos);
    TriggerActions::FocusForContextMenu(*explorerView_, proxyIndex); // 右键即选中（原型行为）；点在选区内保留选区
    const qsizetype selectedRows = explorerView_->selectionModel()->selectedRows(0).size();
    treeMenu_.proxyIndex = proxyIndex;
    treeMenu_.item = proxyIndex.isValid() ? explorerModel_->ItemAt(filter_->mapToSource(proxyIndex)) : std::nullopt;
    // 在多选的某一项上右键：命令作用于整个选区。
    treeMenu_.multi = proxyIndex.isValid() && selectedRows > 1;
    const auto& item = treeMenu_.item;
    QtPlugins::SlotContext context;
    context.insert(QStringLiteral("kind"), treeMenu_.multi ? QStringLiteral("selection") : !item ? QStringLiteral("blank")
        : item->category ? QStringLiteral("category") : QStringLiteral("trigger"));
    if (item && item->category) context.insert(QStringLiteral("category_id"), item->categoryId);
    if (item && !item->category) context.insert(QStringLiteral("trigger_id"), static_cast<qulonglong>(item->triggerId));
    context.insert(QStringLiteral("selection_count"), selectedRows);
    context.insert(QStringLiteral("document_revision"), project_.DocumentRevisionText());
    QMenu menu(page_);
    menu.setObjectName("triggerDirectoryContextMenu");
    menu.setToolTipsVisible(true);
    menuRuns_.Clear();
    (void)slotMenus_.Get().Populate(menu, Plugins::SlotId::kContextTriggersTree, context);
    menuRuns_.Run(menu.exec(explorerView_->viewport()->mapToGlobal(pos)));
}

// 新建：四项，首尾两项带目录键盘用的快捷键提示。
void TriggerModule::AddTreeNewSection(QMenu& menu) {
    const qsizetype before = menu.actions().size();
    AddNewItemActions(menu);
    const QList<QAction*> added = menu.actions().mid(before);
    if (added.isEmpty()) return;
    added.front()->setShortcut(QKeySequence(Qt::Key_Insert));
    added.back()->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_G));
    for (auto* action : added) action->setShortcutVisibleInContextMenu(true);
}

// 复制粘贴一段：多选、空白处或类别、单个触发器三种情况内容不同。
void TriggerModule::AddTreeEditSection(QMenu& menu) {
    if (treeMenu_.multi) {
        AddSelectionEditActions(menu);
        return;
    }
    const auto& item = treeMenu_.item;
    const QModelIndex proxyIndex = treeMenu_.proxyIndex;
    const std::size_t pending = triggerCut_.empty() ? triggerClipboard_.size() : triggerCut_.size();
    const QString pasteText = pending == 0 ? tr("粘贴")
        : triggerCut_.empty() && pending == 1 ? tr("粘贴 %1").arg(QString::fromUtf8(triggerClipboard_.front().trigger.name.text))
        : tr("粘贴 %1 个触发器").arg(pending);
    if (!item || item->category) {
        QAction* paste = AddMenuItem(menu, "lucide/copy", pasteText, QKeySequence::Paste);
        paste->setEnabled(pending != 0 && item.has_value());
        menuRuns_.Bind(paste, [this]() { PasteTrigger(); });
        return;
    }
    const auto* trigger = explorerModel_->TriggerAt(filter_->mapToSource(proxyIndex));
    if (trigger == nullptr) return;
    auto* convert = AddMenuItem(menu, "lucide/file-code-2", tr("转换为自定义代码…"));
    convert->setObjectName("triggerConvertCodeAction");
    convert->setEnabled(trigger->type == 0 && trigger->customTextFlag == 0 && ClassicCodeAllowed());
    convert->setToolTip(tr("转换为 JASS / vJass；确认后可撤销。"));
    menuRuns_.Bind(convert, [this] { (void)ConvertCurrentTriggerToCustomCode(); });
    menuRuns_.Bind(AddMenuItem(menu, "lucide/copy", tr("创建副本"), QKeySequence(Qt::CTRL | Qt::Key_D)), [this]() { DuplicateCurrentTrigger(); });
    menuRuns_.Bind(AddMenuItem(menu, "lucide/copy", tr("复制"), QKeySequence::Copy), [this]() { CopyCurrentTrigger(); });
    menuRuns_.Bind(AddMenuItem(menu, "lucide/copy", tr("剪切"), QKeySequence::Cut), [this]() { CutSelectedTriggers(); });
    QAction* paste = AddMenuItem(menu, "lucide/copy", pasteText, QKeySequence::Paste);
    paste->setEnabled(pending != 0);
    menuRuns_.Bind(paste, [this]() { PasteTrigger(); });
    menuRuns_.Bind(AddMenuItem(menu, "lucide/pencil", tr("重命名"), QKeySequence(Qt::Key_F2)),
        [this, proxyIndex]() { explorerView_->edit(proxyIndex.siblingAtColumn(0)); });
}

// 允许、初始打开、移到类别：只对触发器（多选时对选中的触发器）。
void TriggerModule::AddTreeStateSection(QMenu& menu) {
    if (treeMenu_.multi) {
        AddSelectionStateActions(menu);
        return;
    }
    const auto& item = treeMenu_.item;
    auto* document = project_.triggerDocument_.get();
    if (document == nullptr || !item || item->category) return;
    const auto* trigger = explorerModel_->TriggerAt(filter_->mapToSource(treeMenu_.proxyIndex));
    if (trigger == nullptr) return;
    const StableId triggerId = trigger->id;
    const bool enabled = trigger->enabled != 0;
    const bool initiallyOn = trigger->initiallyClosed == 0;
    if (trigger->type == 0) { // 注释条目没有允许 / 初始打开
        QAction* allow = menu.addAction(tr("允许"));
        allow->setCheckable(true);
        allow->setChecked(enabled);
        allow->setToolTip(ScriptRebuildNotice());
        menuRuns_.Bind(allow, [this, triggerId, enabled, initiallyOn]() {
            SetTriggerFlags(triggerId, !enabled, initiallyOn, enabled ? tr("禁用触发器") : tr("允许触发器"));
        });
        QAction* open = menu.addAction(tr("初始打开"));
        open->setCheckable(true);
        open->setChecked(initiallyOn);
        open->setEnabled(enabled);
        open->setToolTip(ScriptRebuildNotice());
        menuRuns_.Bind(open, [this, triggerId, enabled, initiallyOn]() {
            SetTriggerFlags(triggerId, enabled, !initiallyOn, tr("触发器初始状态"));
        });
    }
    QMenu* moveTo = menu.addMenu(Icon("lucide/folder-open"), tr("移到类别"));
    for (const auto& category : document->categories) {
        if (category.categoryId == trigger->categoryId) continue;
        const std::int32_t target = category.categoryId;
        QAction* action = moveTo->addAction(QString::fromUtf8(category.name.text));
        menuRuns_.Bind(action, [this, target, item]() { ApplyDirectoryMove({*item, target, 0, std::nullopt}); });
    }
    moveTo->setEnabled(!moveTo->isEmpty());
}

// 引用与删除：类别是重命名和删除类别；触发器是查看引用、改正旧版引用和删除；空白处没有。
void TriggerModule::AddTreeManageSection(QMenu& menu) {
    if (treeMenu_.multi) {
        AddSelectionManageActions(menu);
        return;
    }
    const auto& item = treeMenu_.item;
    auto* document = project_.triggerDocument_.get();
    if (document == nullptr || !item) return;
    const QModelIndex proxyIndex = treeMenu_.proxyIndex;
    if (item->category) {
        menuRuns_.Bind(AddMenuItem(menu, "lucide/pencil", tr("重命名"), QKeySequence(Qt::Key_F2)),
            [this, proxyIndex]() { explorerView_->edit(proxyIndex.siblingAtColumn(0)); });
        menuRuns_.Bind(AddMenuItem(menu, "lucide/trash-2", tr("删除类别"), QKeySequence::Delete), [this, item]() { DeleteDirectoryItem(*item); });
        return;
    }
    const auto* trigger = explorerModel_->TriggerAt(filter_->mapToSource(proxyIndex));
    if (trigger == nullptr) return;
    const StableId triggerId = trigger->id;
    QAction* references = AddMenuItem(menu, "lucide/search", tr("查看引用（物体管理）"));
    references->setEnabled(host_ != nullptr);
    menuRuns_.Bind(references, [this, triggerId]() { host_->Navigate({"manager", "trigger", QString::number(triggerId), {}}); });
    if (const auto legacy = Trigger::FindLegacyTriggerReferences(*document, triggerId); !legacy.empty()) {
        QAction* fix = AddMenuItem(menu, "lucide/check", tr("改正旧版触发器引用（%1 处）").arg(legacy.size()));
        fix->setObjectName("triggerFixLegacyReferencesAction");
        fix->setToolTip(ScriptRebuildNotice());
        menuRuns_.Bind(fix, [this, triggerId]() { FixLegacyTriggerReferences(triggerId); });
    }
    menuRuns_.Bind(AddMenuItem(menu, "lucide/trash-2", tr("删除触发器"), QKeySequence::Delete), [this, item]() { DeleteDirectoryItem(*item); });
}

// 三个右键菜单（目录、语句树、蓝图）的各段登记到插槽，来源 core。只做一次。
void TriggerModule::RegisterContextMenus() {
    if (std::exchange(contextMenusRegistered_, true)) return;
    namespace SlotId = Plugins::SlotId;
    namespace Group = Plugins::SlotGroup;
    using QtPlugins::SlotContext;
    QtPlugins::SlotMenus& menus = slotMenus_.Get();
    const auto add = [&menus](std::string_view slot, std::string_view group, std::string_view id, const QString& title,
                         QtPlugins::SlotMenus::Build build) {
        Plugins::SlotItem describe;
        describe.title = title.toStdString();
        const auto status = menus.AddBuilder(slot, group, 10, std::string(id), std::move(build), std::move(describe));
        // 内置菜单登记不上是这张表自己写错了，启动即暴露。
        if (!status.Succeeded())
            qFatal("trigger context menus: %s", status.diagnostics.empty() ? "registration failed" : status.diagnostics.front().message.c_str());
    };

    add(SlotId::kContextTriggersTree, Group::kTriggersNew, "new", tr("新建触发器、自定义代码、注释、类别"),
        [this](QMenu& menu, const SlotContext&) { AddTreeNewSection(menu); });
    add(SlotId::kContextTriggersTree, Group::kTriggersEdit, "edit", tr("转换、创建副本、复制、剪切、粘贴、重命名"),
        [this](QMenu& menu, const SlotContext&) { AddTreeEditSection(menu); });
    add(SlotId::kContextTriggersTree, Group::kTriggersState, "state", tr("允许、初始打开、移到类别"),
        [this](QMenu& menu, const SlotContext&) { AddTreeStateSection(menu); });
    add(SlotId::kContextTriggersTree, Group::kTriggersManage, "manage", tr("查看引用、改正旧版引用、删除"),
        [this](QMenu& menu, const SlotContext&) { AddTreeManageSection(menu); });

    // 语句本身的三段命令，传统视图和蓝图的右键菜单共用。
    for (const std::string_view slot : {SlotId::kContextTriggersNode, SlotId::kContextTriggersBlueprint}) {
        add(slot, Group::kNodeStatement, "statement", tr("编辑参数、启用、禁用"),
            [this](QMenu& menu, const SlotContext&) { AddEcaStatementCommands(menu, ecaMenu_.ecaId); });
        add(slot, Group::kNodeClipboard, "clipboard", tr("复制、剪切、粘贴、创建副本"),
            [this](QMenu& menu, const SlotContext&) { AddEcaClipboardCommands(menu, ecaMenu_.ecaId); });
        add(slot, Group::kNodeManage, "manage", tr("在另一视图中定位、删除"),
            [this](QMenu& menu, const SlotContext&) { AddEcaManageCommands(menu, ecaMenu_.ecaId); });
    }
    add(SlotId::kContextTriggersNode, Group::kNodeStructure, "structure", tr("添加语句、上移、下移"),
        [this](QMenu& menu, const SlotContext&) { AddEcaStructureMenu(menu, ecaMenu_.index); });
    add(SlotId::kContextTriggersBlueprint, Group::kBlueprintInsert, "insert", tr("在这里添加语句"),
        [this](QMenu& menu, const SlotContext&) { AddBlueprintInsertActions(menu); });
}

bool TriggerModule::ExplorerEditorOpen() const {
    if (!explorerView_) return false;
    for (const auto* editor : explorerView_->viewport()->findChildren<QLineEdit*>(QString(), Qt::FindDirectChildrenOnly))
        if (editor->isVisible()) return true;
    return false;
}

bool TriggerModule::HandleExplorerKey(QEvent* event) {
    if (event->type() != QEvent::KeyPress && event->type() != QEvent::ShortcutOverride) {
        return false;
    }
    // 就地重命名时，编辑框不处理的按键（Insert、Ctrl+G、Ctrl+T、Ctrl+D 等）会冒泡到视图；这时不能当成目录快捷键，
    // 否则会新建或复制条目、重建整棵树，把正在输入的编辑框连同文字一起关掉。
    if (ExplorerEditorOpen()) return false;
    auto* key = static_cast<QKeyEvent*>(event);
    const bool ctrl = key->modifiers() == Qt::ControlModifier;
    const bool plain = key->modifiers() == Qt::NoModifier || key->modifiers() == Qt::KeypadModifier;
    std::function<void()> run;
    if (plain && key->key() == Qt::Key_F2) {
        // 当前格落在右侧状态列时，视图自带的 F2 编辑不到名称列；统一改名称列。
        run = [this]() {
            const QModelIndex current = explorerView_->currentIndex();
            if (current.isValid()) explorerView_->edit(current.siblingAtColumn(0));
        };
    }
    else if (plain && key->key() == Qt::Key_Delete) run = [this]() { DeleteCurrentItem(); };
    else if ((plain && key->key() == Qt::Key_Insert) || (ctrl && key->key() == Qt::Key_T)) run = [this]() { NewTrigger(); };
    else if (ctrl && key->key() == Qt::Key_G) run = [this]() { NewCategory(); };
    else if (ctrl && key->key() == Qt::Key_C) run = [this]() { CopyCurrentTrigger(); };
    else if (ctrl && key->key() == Qt::Key_X) run = [this]() { CutSelectedTriggers(); };
    else if (ctrl && key->key() == Qt::Key_V) run = [this]() { PasteTrigger(); };
    else if (ctrl && key->key() == Qt::Key_D) run = [this]() { DuplicateCurrentTrigger(); };
    else if (plain && (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter)) {
        run = [this]() {
            const QModelIndex current = explorerView_->currentIndex();
            if (explorerModel_->CategoryIdAt(filter_->mapToSource(current))) {
                explorerView_->setExpanded(current.siblingAtColumn(0), !explorerView_->isExpanded(current.siblingAtColumn(0)));
            } else if (ecaView_->isVisible()) {
                ecaView_->setFocus(); // 触发器：进入逻辑区
            }
        };
    }
    if (!run) {
        return false;
    }
    // ShortcutOverride：声明目录自己处理这个键，窗口级快捷键（例如逻辑区的 Ctrl+D）不抢。
    event->accept();
    if (event->type() == QEvent::KeyPress) {
        run();
    }
    return true;
}

void TriggerModule::RefreshExplorer(StableId selectTriggerId) {
    if (!page_ || project_.triggerDocument_ == nullptr) {
        return;
    }
    if (selectTriggerId != 0) {
        selectedTrigger_ = selectTriggerId;
        selectedCategory_.reset();
        explorerSelection_ = {{}, {selectTriggerId}};
    }
    refreshingExplorer_ = true;
    const int scroll = explorerView_->verticalScrollBar()->value();
    // 结构未变时模型只发数据变化，视图展开状态原样保留，不必重新展开。
    if (explorerModel_->RefreshDocument(project_.triggerDocument_.get())) ApplyExplorerExpansion();
    QModelIndex source;
    if (selectedTrigger_ != 0) {
        source = explorerModel_->IndexForTriggerId(selectedTrigger_);
    } else if (selectedCategory_) {
        source = explorerModel_->IndexForCategoryId(*selectedCategory_);
    }
    if (!source.isValid()) {
        // 已被删除（例如撤销了新建）：退回到它所在的类别。
        selectedTrigger_ = 0;
        selectedCategory_.reset();
        explorerSelection_ = {};
        if (selectionCategory_) {
            source = explorerModel_->IndexForCategoryId(*selectionCategory_);
            if (source.isValid()) selectedCategory_ = selectionCategory_;
        }
    }
    const QModelIndex proxy = filter_->mapFromSource(source);
    RestoreExplorerSelection(proxy);
    explorerView_->verticalScrollBar()->setValue(scroll);
    if (proxy.isValid() && selectTriggerId != 0) {
        explorerView_->scrollTo(proxy);
    }
    refreshingExplorer_ = false;
    UpdateSummary();
    if (displayedTrigger_ != selectedTrigger_) {
        ShowSelectedTrigger();
    }
}

void TriggerModule::ApplyExplorerExpansion() {
    if (!page_) {
        return;
    }
    const bool previous = refreshingExplorer_;
    refreshingExplorer_ = true;
    explorerView_->expandAll();
    if (explorerSearch_->text().isEmpty()) {
        for (int row = 0; row < filter_->rowCount(); ++row) {
            const QModelIndex index = filter_->index(row, 0);
            const auto categoryId = explorerModel_->CategoryIdAt(filter_->mapToSource(index));
            if (categoryId && collapsedCategories_.contains(*categoryId)) {
                explorerView_->collapse(index);
            }
        }
    }
    refreshingExplorer_ = previous;
    UpdateCategoryIcons();
}

void TriggerModule::UpdateCategoryIcons() {
    if (!page_ || explorerModel_ == nullptr) {
        return;
    }
    std::set<std::int32_t> expanded;
    for (int row = 0; row < filter_->rowCount(); ++row) {
        const QModelIndex index = filter_->index(row, 0);
        const auto id = explorerModel_->CategoryIdAt(filter_->mapToSource(index));
        if (id && explorerView_->isExpanded(index)) expanded.insert(*id);
    }
    explorerModel_->SetExpandedCategories(std::move(expanded));
}

QString TriggerModule::ScriptRebuildNotice() {
    if (project_.luaMapTarget_ && project_.luaMapTargetSource_ == project_.sourceArchivePath_) {
        scriptCapabilityCached_ = false;
        scriptCapabilityDetails_ = tr("当前地图已选择Lua保存档案；实际生成和检查仍在保存时执行。");
        return {};
    }
    EnsureScriptCapability(project_.ScriptToolRoot());
    return scriptCapabilityNotice_;
}

const std::vector<std::filesystem::path>& TriggerModule::ScriptSystemIncludes(const std::filesystem::path& toolRoot) {
    EnsureScriptCapability(toolRoot);
    return scriptCapabilityIncludes_;
}

void TriggerModule::EnsureScriptCapability(const std::filesystem::path& toolRoot) {
    if (!scriptCapabilityCached_ || scriptCapabilityToolRoot_ != toolRoot || scriptCapabilityUiRoot_ != project_.activeUiDataRoot_) {
        const auto capability = Services::QueryScriptRebuildCapability(toolRoot, project_.activeUiDataRoot_);
        scriptCapabilityToolRoot_ = toolRoot; scriptCapabilityUiRoot_ = project_.activeUiDataRoot_;
        scriptCapabilityCached_ = true;
        scriptCapabilityIncludes_ = capability.layout ? capability.layout->systemIncludes
            : std::vector<std::filesystem::path>{toolRoot / "compiler" / "include"};
        switch (capability.state) {
        case Services::ScriptRebuildCapabilityState::Ready: scriptCapabilityNotice_.clear(); break;
        case Services::ScriptRebuildCapabilityState::Unsupported:
            scriptCapabilityNotice_ = tr("旧版图暂时无法保存触发器改动：旧版 YDWE 工具链尚未支持。"); break;
        case Services::ScriptRebuildCapabilityState::Missing:
            scriptCapabilityNotice_ = tr("工具链未就绪，触发器改动暂时无法保存。"); break;
        case Services::ScriptRebuildCapabilityState::Unknown:
            scriptCapabilityNotice_ = tr("工具链来源无法确认，触发器改动暂时无法保存。"); break;
        }
        QStringList details;
        for (const auto& diagnostic : capability.diagnostics)
            details << QString::fromStdString(diagnostic.code) + QStringLiteral(" · ") + QString::fromUtf8(diagnostic.message);
        scriptCapabilityDetails_ = details.join(QLatin1Char('\n'));
    }
}

void TriggerModule::UpdateMetaBar(const Trigger::TriggerRecord* trigger) {
    const bool has = trigger != nullptr;
    // 注释条目：隐藏允许 / 初始打开等开关，注释编辑框占满逻辑区（原版“触发器注释”面板）。
    const bool commentEntry = has && trigger->type != 0;
    const auto saveNotice = has && !commentEntry ? ScriptRebuildNotice() : QString{};
    // 不能保存触发器改动是警告：写入错误列表，不在属性区放说明文字。原因消失后再出现时重新写入。
    if (saveNotice.isEmpty()) reportedScriptNotice_.clear();
    if (const auto key = saveNotice + QLatin1Char('|') + QString::fromStdWString(project_.sourceArchivePath_.wstring());
        !saveNotice.isEmpty() && key != reportedScriptNotice_) {
        reportedScriptNotice_ = key;
        project_.AddDiagnostic(tr("警告"), tr("触发器"), QStringLiteral("SCRIPT_REBUILD_UNAVAILABLE"),
            scriptCapabilityDetails_.isEmpty() ? saveNotice : saveNotice + QLatin1Char('\n') + scriptCapabilityDetails_);
    }
    const auto hint = [&saveNotice](const QString& text) { return saveNotice.isEmpty() ? text : text + QLatin1Char('\n') + saveNotice; };
    enabledCheck_->setToolTip(hint(tr("取消后触发器不生成代码，也不会被创建")));
    initiallyOnCheck_->setToolTip(hint(tr("取消后触发器在地图初始化时被关闭，需要用“开启触发器”动作打开")));
    runOnInitCheck_->setToolTip(hint(tr("在地图初始化阶段自动运行该触发器")));
    for (QWidget* widget : {static_cast<QWidget*>(enabledCheck_), static_cast<QWidget*>(initiallyOnCheck_),
             static_cast<QWidget*>(runOnInitCheck_), static_cast<QWidget*>(metaNote_), static_cast<QWidget*>(commentToggle_)}) {
        widget->setVisible(!commentEntry);
    }
    commentEdit_->setVisible(commentEntry || commentToggle_->isChecked());
    if (commentEntry) {
        commentEdit_->setMinimumHeight(56);
        commentEdit_->setMaximumHeight(QWIDGETSIZE_MAX);
        commentEdit_->setPlaceholderText(tr("注释"));
    } else {
        commentEdit_->setFixedHeight(72);
        commentEdit_->setPlaceholderText(tr("触发器注释"));
    }
    if (auto* box = qobject_cast<QBoxLayout*>(propertiesBox_->parentWidget()->layout())) {
        box->setStretchFactor(propertiesBox_, commentEntry ? 1 : 0);
    }
    logicTitle_->setText(commentEntry ? tr("注释") : has ? QString::fromUtf8(trigger->name.text) : tr("触发器逻辑"));
    const bool off = has && !commentEntry && trigger->enabled == 0;
    initiallyOnCheck_->setEnabled(has && !off);
    metaNote_->setText(!has ? QString{}
        : off ? tr("已禁用")
        : trigger->initiallyClosed != 0 ? tr("初始关闭") : QString{});
    propertiesBox_->setProperty("off", off);
    const QString comment = has ? QString::fromUtf8(trigger->description.text) : QString{};
    const QString firstLine = comment.section(QRegularExpression(QStringLiteral("\\r?\\n")), 0, 0);
    commentToggle_->setText(comment.isEmpty() ? tr("添加触发器注释…")
        : tr("触发器注释：%1").arg(commentToggle_->fontMetrics().elidedText(firstLine, Qt::ElideRight, 360)));
    commentToggle_->setIcon(Icon(commentToggle_->isChecked() ? "lucide/chevron-down" : "lucide/chevron-right"));
}

void TriggerModule::OpenUiLibraries() {
    if (!CommitPendingEdits()) return;
    if (project_.uiCatalog_ && project_.uiCatalog_->FromGame()) {
        ShowStatus(tr("现在用的是游戏自带的函数表。要用函数库，请先在“设置 → YDWE / 触发器定义目录…”中选择 YDWE / KKWE 目录。"), 8000);
        return;
    }
    if (project_.uiLibraryPackages_.empty()) {
        ShowStatus(tr("这里没有可以开关的函数库。请先在“设置 → YDWE / 触发器定义目录…”中选择 YDWE / KKWE 目录，再打开地图。"), 6000);
        return;
    }
    UiLibraryDialog dialog(project_, page_);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }
    if (project_.triggerDirty_ && QMessageBox::question(page_, tr("函数库"),
            tr("重新载入触发器会放弃尚未保存的触发器修改。继续？"),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
        return;
    }
    if (!project_.ApplyUiLibrarySettings(dialog.Settings(), dialog.MapOnly())) {
        ShowStatus(tr("按新的函数库设置重新载入触发器失败，详见诊断。"), 8000);
    }
}

} // namespace War3Map::Modules
