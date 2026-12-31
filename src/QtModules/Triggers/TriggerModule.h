#pragma once

#include "Modules/EditorModule.h"
#include "Modules/SelectionReporter.h"
#include "SlotMenus.h"
#include "TriggerDirectoryItem.h"
#include "Widgets/FieldPresence.h"
#include "Widgets/ObjectResourcePicker.h"

#include "War3MapCore/Trigger/TriggerDirectory.h"
#include "War3MapCore/Script/MapScript.h"
#include "War3MapCore/Trigger/TriggerCodeEditing.h"
#include "War3MapCore/Trigger/GuiConversionSnapshots.h"
#include "War3MapCore/Trigger/TriggerPresentation.h"
#include "War3MapCore/Trigger/TriggerSelection.h"
#include "War3MapCore/Types.h"

#include <QIcon>
#include <QByteArray>
#include <QHash>
#include <QObject>
#include <QPersistentModelIndex>
#include <QPointer>
#include <QStringList>

#include <functional>
#include <atomic>
#include <string>
#include <string_view>
#include <unordered_map>
#include <memory>
#include <optional>
#include <set>
#include <stop_token>
#include <utility>
#include <vector>

class QCheckBox;
class QComboBox;
class QHBoxLayout;
class QModelIndex;
class QPoint;
class QAction;
class QLabel;
class QMenu;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QRect;
class QSortFilterProxyModel;
class QToolButton;
class QTabWidget;
class QTreeView;
class QVBoxLayout;
class TriggerEcaModel;
class TriggerExplorerModel;
struct EcaMoveRequest;
struct EcaSlot;
struct TriggerArgumentEditRequest;
struct TriggerValueChoice;
struct TriggerValueObject;
class QUndoCommand;
class TriggerBlueprint;
class TriggerSentenceDelegate;
class TriggerValuePanel;
class TriggerParameterDialog;
struct TriggerDirectoryMove;
namespace TriggerBlueprintDetail { struct PinTarget; }
namespace War3Map::QtProject { class EditorProject; class WorldPickBroker; struct RemovalCodeNotice; namespace detail { struct TriggerScalarUiNotice; } }
namespace War3Map { class MapDocument; }
namespace War3Map::Trigger { struct TriggerRecord; class TriggerTypeSystem; class UiCatalog; class MapObjectReferenceSnapshot;
    struct ArgumentNode; struct VariableReference; }
namespace War3Map::Services { class CodeCheckProjectCache; struct CodeCheckLuaSources; }
namespace War3Map::UiKit { class CodeView; class CodeProblemsView; }

namespace War3Map::Modules {

class TriggerLuaScripts;
class TriggerReplaceDialog;

// 触发器模块：左侧触发器目录 + 右侧属性区与自然语言逻辑。
// 文档、函数目录与撤销栈都在工程层；这里只保存视图状态（选中项、剪贴板、搜索）。
class TriggerModule final : public QObject, public Shell::EditorModule {
    Q_OBJECT

public:
    explicit TriggerModule(QtProject::EditorProject& project);
    ~TriggerModule() override;

    Shell::ModuleInfo Info() const override;
    QWidget* Widget() override;
    void AttachHost(Shell::ModuleHost* host) override;
    bool Reveal(const Shell::NavigationTarget& target) override;
    QJsonObject SaveViewState() const override;
    void RestoreViewState(const QJsonObject& state) override;
    std::optional<QJsonObject> CaptureNavigationBookmark() const override;
    Shell::NavigationRestoreResult RestoreNavigationBookmark(const QJsonObject& state) override;
    QJsonObject CapturePlace() const override;
    void RestorePlace(const QJsonObject& place) override;
    bool PrepareNavigationLeave() override { return CommitPendingEdits(); }
    void CancelNavigationRestoration() override;
    QUndoStack* UndoStack() override;

    // 保存、关闭、恢复点之前提交属性区草稿（例如仍在编辑的注释）。
    bool CommitPendingEdits();
    [[nodiscard]] bool HasPendingCodeDraft() const;
    [[nodiscard]] bool HasPendingNavigationDraft() const;
    void DiscardPendingCodeDraft();
    [[nodiscard]] QPlainTextEdit* CodeEditor() const;
    [[nodiscard]] TriggerLuaScripts* LuaScripts() const noexcept { return luaScripts_; }
    bool ShowGlobalCustomCode();
    void ShowFindReplace();
    void NewCustomTrigger();
    bool CreateCustomTrigger(const QString& name);
    bool ConvertCurrentTriggerToCustomCode();
    // 代码转回 T：未改动时按转换前快照原样恢复，否则按代码重建并逐词核对；不一致时指出行号。
    bool ConvertCurrentCodeToTrigger();
    [[nodiscard]] Script::MapScriptInputs CodeConversionInputs();
    // 撤销 / 重做或图标资源变化后刷新，保留当前选中的节点。
    void RefreshAfterUndo();
    void RefreshEditor(StableId preferredEcaId = 0);
    void SetSearchText(const QString& text);
    // 启动探针：触发器目录与逻辑区都已载入真实内容。
    [[nodiscard]] bool HasLoadedContent() const;
    [[nodiscard]] QPlainTextEdit* CommentEditor() const;

    // 触发器目录（TriggerDirectoryActions.cpp）：对应原型 TriggerTree。全部经撤销栈，可由测试直接调用。
    // 删除前确认：title、正文与引用位置（最多列 8 条），返回是否继续。测试可替换为非模态实现。
    using ConfirmHandler = std::function<bool(const QString& title, const QString& body, const QStringList& references)>;
    void SetConfirmHandler(ConfirmHandler handler) { confirm_ = std::move(handler); }
    // 模型、图像类参数的“选择…”按钮打开物编同一个资源选择器（与物编共用索引）。
    void SetResourcePickerFactory(ObjectResourcePickerFactory factory) { resourcePickerFactory_ = std::move(factory); }
    // 注入共用的插槽宿主（组装处调用，早于界面创建）；不注入时模块用自带的一份。
    void SetSlotMenus(QtPlugins::SlotMenus* menus) { slotMenus_.Attach(menus); }
    // “在地图中选择”与世界页共用的点选会话（TriggerMapPick.cpp）；没有设置或世界页没有登记时不显示入口。
    void SetWorldPick(QtProject::WorldPickBroker* broker);
    void NewTrigger();
    // 新建注释条目（原版“新建注释”：WTG isComment = 1，只有说明文字）。
    void NewComment();
    void NewCategory();
    void CopyCurrentTrigger();
    void PasteTrigger();
    void DuplicateCurrentTrigger();
    void DeleteCurrentItem();
    void ApplyDirectoryMove(const TriggerDirectoryMove& move);
    // 就地重命名：校验失败返回 false 并在状态栏说明；通过后排队执行（不在模型回调中重置模型）。
    bool RenameDirectoryItem(const TriggerDirectoryItem& item, const QString& name);

    // 多选（TriggerSelectionView.cpp）：Windows 式 Ctrl / Shift 选取。当前项仍决定属性区、重命名与参数编辑，
    // 批量命令作用于整个选区：选中的类别代表其中全部触发器，选中的块语句代表其中的子语句。
    // 选区按稳定 ID 记住，目录与逻辑区刷新、撤销后仍保留。
    [[nodiscard]] std::vector<TriggerDirectoryItem> SelectedDirectoryItems() const;
    // 选中这些项（目录显示顺序无关），第一项为当前项。
    void SelectDirectoryItems(const std::vector<TriggerDirectoryItem>& items);
    // 选中的语句（显示顺序，祖先也被选中时只保留祖先，分组头 / 分支头不算）；没有选区时为当前语句。
    [[nodiscard]] std::vector<StableId> SelectedEcaIds() const;
    // 选中这些语句，第一条为当前语句。
    void SelectEcas(const std::vector<StableId>& ecaIds);
    // 目录批量（TriggerDirectoryBatch.cpp）：剪切在粘贴时移动；允许 / 初始打开对选中的全部触发器生效（注释条目除外）。
    void CutSelectedTriggers();
    void SetSelectedTriggerFlags(std::optional<bool> enabled, std::optional<bool> initiallyOn);

    // 语句批量（TriggerEcaActions.cpp / TriggerEcaBatch.cpp）：都作用于选中的语句，每次操作一步撤销。
    void DeleteSelectedEca();
    void CopySelectedEca(bool cut);
    // 粘贴到当前语句之后（同一分支）；块语句分支不接受的语句类型整体拒绝。
    void PasteEca();
    // 副本放在各段选中语句之后。
    void DuplicateSelectedEca();
    void SetSelectedEcaEnabled(bool enabled);

    // 语句结构（TriggerEcaStructure.cpp）：对应原型传统视图的上移 / 下移、拖放、添加到子块。
    // 多选时只能整体移动同一分支里相邻的一段语句。
    void MoveSelectedEca(int delta);
    void ApplyEcaMove(const EcaMoveRequest& request);
    // 在位置 slot 中 beforeEcaId 之前（0 = 末尾）插入语句；返回新语句的稳定 ID（失败为 0）。
    StableId InsertEca(const EcaSlot& slot, StableId beforeEcaId, const std::string& functionName);

    // 取值面板（TriggerValueActions.cpp）：点击语句中的参数或按 Enter 打开，选择后作为一次修改入栈。
    // index 大于 0 时改的是这个参数的第几层数组下标。
    void OpenValuePanel(StableId ecaId, std::size_t position, const QRect& anchor, std::size_t index = 0);
    bool EditScalarArgument(StableId ecaId, std::size_t position, const QRect& anchor);
    bool ApplyValueChoice(StableId ecaId, std::size_t position, const TriggerValueChoice& choice, std::size_t index = 0);
    // 参数的期望类型（Null 按类型系统解析：类型选择器 / 前一个参数；局部变量按所在触发器）。
    [[nodiscard]] std::string ResolvedArgumentType(const Trigger::EcaNode& eca, std::size_t position) const;
    [[nodiscard]] TriggerValuePanel* ValuePanel() const;

    // 视图切换（TriggerBlueprintActions.cpp）：传统视图与蓝图共享选中项与全部语句操作。
    void SetBlueprintVisible(bool visible);
    [[nodiscard]] bool BlueprintVisible() const;
    [[nodiscard]] TriggerBlueprint* Blueprint() const { return blueprint_; }
    // 最近一次蓝图右键菜单的条目文字（测试用）。
    [[nodiscard]] const QStringList& LastBlueprintMenu() const noexcept { return lastBlueprintMenu_; }

signals:
    // 注释逐字编辑未入撤销栈，但需要调度恢复点。
    void DraftEdited();
    // 请求组装处切换 UI 数据根（涉及本机设置与确认对话框）。
    void UiRootRequested();
    // 刚复制了选中的触发器、条件或动作；剪切不算。
    void Copied();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void BuildPage();
    void UpdateLogicColumns();
    void BuildShortcuts();
    void ReleaseDocument();
    void BindDocument();
    void OnTriggerDocumentChanged();
    void OnEditTrackingBaselineChanged(quint64 generation, quint64 revision);
    void RememberScalarUiBinding();
    void InvalidateScalarUiBinding();
    [[nodiscard]] bool CanRefreshScalarUi() const;
    void UpdateSummary();
    [[nodiscard]] const Trigger::TriggerRecord* CurrentTrigger() const;
    void SelectTrigger(StableId triggerId);
    void ShowSelectedTrigger();
    void ShowSelectedEca();
    void PopulateProperties(const Trigger::TriggerRecord* trigger);
    void CommitProperties();
    bool CommitCodeDraft();
    bool ApplyCodePlan(const Trigger::TriggerCodeEditPlan& plan, const QString& label,
        Trigger::GuiConversionSnapshots::PreparedSnapshot snapshot = {});
    void LoadCodeTarget(Trigger::CodeBlockTarget target);
    void RefreshCodeFromDocument();
    void UpdateCodeDraftState();
    void ConfigureCodeChecking();
    void ConfigureLuaAssist();
    [[nodiscard]] bool ClassicCodeAllowed() const;
    [[nodiscard]] bool CodeAuthoringAllowed() const;
    void RefreshCodeSourceState();
    void ShowStatus(const QString& text, int timeoutMs);
    void RestoreNavigationCodeView(UiKit::CodeView* view, const QJsonObject& state);

    // 触发器目录（TriggerDirectoryActions.cpp）
    // 目录键盘：Delete、Insert / Ctrl+T、Ctrl+G、Ctrl+C / V / D、Enter（F2 与方向键由视图处理）。
    bool HandleExplorerKey(QEvent* event);
    void ShowTreeContextMenu(const QPoint& pos);
    void AddNewItemActions(QMenu& menu);
    // 三个右键菜单（目录、语句树、蓝图）的各段登记到插槽（TriggerTreeActions.cpp），只做一次。
    void RegisterContextMenus();
    // 目录右键菜单的四段：新建 / 复制粘贴 / 允许与移动 / 引用与删除。
    void AddTreeNewSection(QMenu& menu);
    void AddTreeEditSection(QMenu& menu);
    void AddTreeStateSection(QMenu& menu);
    void AddTreeManageSection(QMenu& menu);
    [[nodiscard]] std::optional<TriggerDirectoryItem> CurrentDirectoryItem() const;
    [[nodiscard]] std::optional<std::int32_t> CurrentCategoryId() const;
    void SelectDirectoryItem(const TriggerDirectoryItem& item, bool edit = false);
    void DeleteDirectoryItem(const TriggerDirectoryItem& item);
    void AddDirectoryTrigger(bool comment);
    void DeleteCategory(std::int32_t categoryId);
    void PasteSnapshot(const Trigger::TriggerSnapshot& snapshot, std::int32_t categoryId, StableId afterTriggerId);
    // 粘贴出的触发器名称：原名加“ 副本”，重名时编号。
    [[nodiscard]] std::string PasteTriggerName(const std::string& base) const;
    void SetTriggerFlags(StableId triggerId, bool enabled, bool initiallyOn, const QString& label);
    // 把触发器里旧版本编辑器写法的触发器引用改成 WE 写法（LegacyTriggerReferences.h），一条撤销命令。
    void FixLegacyTriggerReferences(StableId triggerId);
    void PushDirectoryChange(Trigger::TriggerDirectoryLayout before, const QString& label);
    void ApplyRename(const TriggerDirectoryItem& item, const std::string& name);
    // 重命名没有生效：问题列表与运行日志各记一条，并在原位置重新打开编辑框（保留刚输入的文字）、在下面写出原因。
    // 状态栏会被撤销栈的提示立刻覆盖，不能只写在那里。
    void ReportRenameFailure(const TriggerDirectoryItem& item, const QString& attempted, const QString& reason);
    // 目录树上是否开着就地改名的编辑框（视图的编辑状态接口不公开，按可见编辑框判断）。
    [[nodiscard]] bool ExplorerEditorOpen() const;
    // 自定义代码触发器的改名、复制：走与 Agent 共用的代码身份服务（同步 InitTrig 与代码里的生成符号），一条撤销命令。
    // 成功时返回结果触发器（复制为新触发器，改名为原触发器）；失败时 failure 收到原因。
    std::optional<StableId> ApplyCustomCodeIdentity(bool copy, StableId triggerId, const std::string& name,
        std::int32_t categoryId, StableId afterTriggerId, QString* failure = nullptr);
    // 这些触发器（gg_trg_ 名称）在它们之外的引用：最多渲染 8 行，total 为总数。
    [[nodiscard]] QStringList TriggerReferenceLines(const std::vector<StableId>& triggerIds, std::size_t& total) const;
    [[nodiscard]] bool Confirm(const QString& title, const QString& body, const QStringList& references);
    // 删除前按与 Agent 删除门禁同一审计查代码里的引用；作者取消或检查期间地图有变化时返回空（已提示原因）。
    [[nodiscard]] std::optional<QtProject::RemovalCodeNotice> CheckRemovalCode(const std::vector<StableId>& triggerIds);
    // 目录整体刷新：保留折叠状态、当前项与滚动位置；selectTriggerId 非 0 时改选该触发器。
    void RefreshExplorer(StableId selectTriggerId = 0);
    void ApplyExplorerExpansion();
    // 展开的类别显示打开的文件夹图标。
    void UpdateCategoryIcons();
    // 信息条（允许 / 初始打开 / 注释）
    void UpdateMetaBar(const Trigger::TriggerRecord* trigger);
    [[nodiscard]] QString ScriptRebuildNotice();
    // 提示与转换共用的工具链查询缓存，按工具/UI 根失效；include 文件是否存在仍每次实查。
    void EnsureScriptCapability(const std::filesystem::path& toolRoot);
    [[nodiscard]] const std::vector<std::filesystem::path>& ScriptSystemIncludes(const std::filesystem::path& toolRoot);
    // 函数库管理（TriggerTreeActions.cpp）：应用后按新的有效层序重新载入触发器。
    void OpenUiLibraries();
    [[nodiscard]] std::string TriggerReplaceRevision() const;
    [[nodiscard]] Status PrepareTriggerReplaceSources();
    void InvalidateTriggerReplace(bool sourcesChanged = false);

    // ECA 编辑（TriggerEcaActions.cpp）
    void ShowEcaContextMenu(const QPoint& pos);
    void ShowEcaMenuAt(const QModelIndex& index, const QPoint& globalPos);
    void BuildBlueprint(QWidget* pane, QVBoxLayout* layout, QHBoxLayout* heading);
    void SyncBlueprint();
    // 蓝图端口连线：把语句移到端口对应的位置（类型不符时提示）；右键菜单（TriggerBlueprintActions.cpp）。
    void ConnectBlueprint(StableId ecaId, const EcaSlot& slot, StableId beforeEcaId);
    void ShowBlueprintMenu(StableId ecaId, const std::vector<TriggerBlueprintDetail::PinTarget>& targets, const QPoint& globalPos);
    // 语句本身的命令分三段（编辑参数与启用 / 复制粘贴 / 定位与删除），传统视图与蓝图的右键菜单共用。
    void AddEcaStatementCommands(QMenu& menu, StableId ecaId);
    void AddEcaClipboardCommands(QMenu& menu, StableId ecaId);
    void AddEcaManageCommands(QMenu& menu, StableId ecaId);
    // 蓝图右键菜单的第一段：这里可以添加语句的位置。
    void AddBlueprintInsertActions(QMenu& menu);
    void AddEca(int ecaType);
    void EditSelectedEca();
    void EditEcaParameters(StableId ecaId);
    // 应用一组参数修改（先挂接函数和数组下标、再改标量），整图验证不过全部回滚；prefix 为同一撤销宏中先压入的命令。
    // newNestedEcaId / newIndexOwner 收到新挂上的函数、刚换成数组变量的参数（各取第一个），供调用方接着填写。
    bool ApplyArgumentEdits(StableId ecaId, const std::vector<TriggerArgumentEditRequest>& requests, const QString& label,
        std::unique_ptr<QUndoCommand> prefix, std::optional<StableId>* newNestedEcaId, std::optional<StableId>* newIndexOwner = nullptr);
    void EditFirstArgument();
    [[nodiscard]] std::vector<TriggerValueObject> ObjectsFor(const std::string& uiType) const;
    // 函数列表的分类图标来源（工程的游戏 / YDWE / 地图图标服务）。
    [[nodiscard]] std::function<QIcon(const QString& categoryId)> CategoryIcons() const;
    // 打开语句选择器，把所选语句插入 slot（TriggerEcaStructure.cpp）。
    void ChooseAndInsertEca(const EcaSlot& slot, StableId beforeEcaId);
    void AddEcaStructureMenu(QMenu& menu, const QModelIndex& index);
    // 编辑后的整图验证；失败时写诊断并返回 false，调用方负责回滚。
    [[nodiscard]] bool ValidateOrReport();
    // 改过的参数的引用资格（ApplyArgumentEdits 内调用）；返回空表示通过，否则为拒绝原因。
    [[nodiscard]] QString CheckChangedReferences(StableId ecaId, const std::vector<StableId>& changed);
    // 密封的预放对象选择（取值面板与参数窗口共用）：重新捕获实际成员与分类来源，身份不同或捕获失败时
    // 返回拒绝原因，identity 为空时只捕获；current 收到本次捕获（失败为空）供后续解析。
    [[nodiscard]] QString CheckMapObjectSnapshot(const std::string& identity,
        std::shared_ptr<const Trigger::MapObjectReferenceSnapshot>& current);
    // 变量来源引用的共同核对（取值面板与参数窗口共用）：重新捕获来源；带快照身份的选择只能是当前快照里的
    // 预放对象，且只作只读标量（不新建变量或函数、不带数组下标）；不带身份的引用不能是预放对象。
    // 失败时已登记诊断并在状态栏说明，返回 false；成功时 mapObjects / reference 收到本次捕获与解析结果。
    [[nodiscard]] bool CheckReferenceChoice(const Trigger::ArgumentNode& argument, std::int32_t valueKind,
        const std::string& value, const std::string& snapshotIdentity, bool composite,
        std::shared_ptr<const Trigger::MapObjectReferenceSnapshot>& mapObjects, Trigger::VariableReference& reference);
    void RejectReferenceChoice(const QString& code, const QString& message);

    // 在地图中选择（TriggerMapPick.cpp）：切到世界页点选预放对象，值、撤销与快照核对同列表选择。
    struct MapPickResult;
    struct MapPickBinding;
    [[nodiscard]] bool MapPickAvailable(const std::string& expectedType, bool writableTarget) const;
    // 点选开始时的触发器文档身份（两条路径共用）；点选期间触发器有任何修改即过期。
    [[nodiscard]] std::shared_ptr<MapPickBinding> BindMapPick(StableId ecaId);
    [[nodiscard]] bool MapPickCurrent(const MapPickBinding& binding) const;
    // 捕获当前来源并登记点选请求，返回本次的触发器身份；不能开始时返回空（来源不可用时已在状态栏说明）。
    std::shared_ptr<const MapPickBinding> StartMapPick(StableId ecaId, const std::string& expectedType,
        std::function<void(const MapPickResult&)> finished);
    // 取值面板：选中后按 ApplyValueChoice 写入，回到触发器页；点选期间触发器被改过则不写。
    void StartValueMapPick(StableId ecaId, std::size_t position, const std::string& expectedType);
    // 参数窗口：等待一次点选并填回窗口；返回 false 表示窗口不再打开（退出点选、被顶替，或点选期间触发器已修改），
    // 已在状态栏说明。
    bool WaitForDialogMapPick(StableId ecaId, TriggerParameterDialog& dialog);
    // 联机时谁停在哪一格。嵌套函数的参数算在它所在的语句上，格子写成“2/0”：第 2 个参数里那个函数的第 0 个参数。
    [[nodiscard]] UiKit::FieldPresence* Fields() const;
    [[nodiscard]] UiKit::FieldPlace CellOf(StableId ecaId) const;
    [[nodiscard]] std::optional<QColor> VisitorAt(const QModelIndex& index, std::size_t position) const;
    void NoteCodePlace(); // 代码有没应用的草稿时算正在改
    // 结束本模块发起、尚未完成的点选（按被顶替处理，不切页面）。
    void CancelMapPick();
    void ReturnFromMapPick();

    // 多选（TriggerSelectionView.cpp）
    void ConfigureMultiSelection();
    void OnExplorerCurrentChanged(const QModelIndex& current);
    void CaptureExplorerSelection();
    void CaptureEcaSelection();
    // 按记住的稳定 ID 恢复选区，current 为当前项；选区只有当前项时与单选行为相同。
    void RestoreExplorerSelection(const QModelIndex& current);
    void RestoreEcaSelection(const QModelIndex& current);
    // 选中上报：目录和逻辑区谁最后被改了选区就报谁；逻辑区没有选中语句时报目录里选的。
    enum class SelectionPane : std::uint8_t { Explorer, Statements };
    void NoteSelection(SelectionPane pane);
    [[nodiscard]] Plugins::SelectionRecord CurrentSelection() const;
    [[nodiscard]] Trigger::DirectorySelection NormalizedDirectorySelection() const;
    // 选区代表的全部触发器（目录显示顺序）。
    [[nodiscard]] std::vector<StableId> SelectedTriggerIds() const;
    // 选中的全部语句行（含被选中祖先之下单独选中的子语句），用于允许 / 禁用。
    [[nodiscard]] std::vector<StableId> SelectedEcaRowIds() const;
    // Shift 单独点击或 Shift+方向键：从锚点重新选一段（不保留之前 Ctrl 选的项）；Ctrl+A 全选。
    bool HandleSelectionInput(QObject* watched, QEvent* event);

    // 目录批量（TriggerDirectoryBatch.cpp）
    struct TriggerPasteGroup {
        std::int32_t categoryId = 0;
        StableId afterTriggerId = 0;
        std::vector<Trigger::TriggerSnapshot> snapshots;
    };
    // 在多选的某一项上右键时目录菜单的三段（TriggerDirectoryBatch.cpp）。
    void AddSelectionEditActions(QMenu& menu);
    void AddSelectionStateActions(QMenu& menu);
    void AddSelectionManageActions(QMenu& menu);
    void DeleteDirectoryItems(const std::vector<TriggerDirectoryItem>& items);
    void PasteTriggerGroups(std::vector<TriggerPasteGroup> groups, const QString& label);
    void PasteCutTriggers();
    void ApplyDirectoryMoves(const TriggerDirectoryMove& move);

    // 语句批量（TriggerEcaBatch.cpp）
    struct EcaPastePlan {
        StableId anchorEcaId = 0; // 粘贴到它之后、同一分支
        std::vector<const Trigger::TriggerDocumentEditor::EcaSubtreeSnapshot*> snapshots;
        const EcaSlot* slot = nullptr; // 选中的是分组头 / 分支头，没有参照语句：放到这一处末尾
    };
    void DeleteEcas(const std::vector<StableId>& ecaIds);
    [[nodiscard]] Trigger::TriggerDocumentEditor::EcaPlacement EndOfSlot(const EcaSlot& slot, std::int32_t type) const;
    bool PasteEcaPlans(const std::vector<EcaPastePlan>& plans, const QString& label);
    void MoveSelectedEcaBlock(int delta);
    void ApplyEcaMoves(const EcaMoveRequest& request);

    // 地图脚本 war3map.j 只读查看（TriggerMapScript.cpp）
    void BuildMapScriptView(QWidget* pane, QVBoxLayout* layout);
    [[nodiscard]] std::optional<QByteArray> ReadMapScriptBytes() const;
    void ShowMapScript(std::optional<QByteArray> prepared = std::nullopt);
    void LeaveMapScript();

    QtProject::EditorProject& project_;
    Shell::ModuleHost* host_ = nullptr;
    QtPlugins::SlotMenusHandle slotMenus_;
    // 右键菜单选中后要做的事，exec 返回后运行。
    QtPlugins::MenuRuns menuRuns_;
    bool contextMenusRegistered_ = false;
    // 这次目录右键点中的目标。
    struct TreeMenuTarget {
        QPersistentModelIndex proxyIndex;
        std::optional<TriggerDirectoryItem> item;
        bool multi = false;
    };
    TreeMenuTarget treeMenu_;
    // 这次语句右键点中的目标：语句树里的位置（蓝图里没有）和语句 id（不在语句上为 0）。
    struct EcaMenuTarget {
        QPersistentModelIndex index;
        StableId ecaId = 0;
    };
    EcaMenuTarget ecaMenu_;
    // 蓝图右键时可以添加语句的位置；只在弹出期间有效。
    const std::vector<TriggerBlueprintDetail::PinTarget>* blueprintMenuTargets_ = nullptr;
    QPointer<QWidget> page_;
    QTabWidget* workspaceTabs_ = nullptr;
    TriggerLuaScripts* luaScripts_ = nullptr;
    int lastWorkspaceTab_ = 0;
    QLabel* summary_ = nullptr;
    QTreeView* explorerView_ = nullptr;
    QTreeView* ecaView_ = nullptr;
    QPointer<QWidget> logicViewport_;
    static constexpr int kLogicTypeColumnWidth = 96;
    static constexpr int kMaximumLogicColumnWidth = 8192;
    bool manualLogicColumns_ = false;
    bool updatingLogicColumns_ = false;
    bool logicColumnsUpdateQueued_ = false;
    TriggerExplorerModel* explorerModel_ = nullptr;
    TriggerEcaModel* ecaModel_ = nullptr;
    std::shared_ptr<const QtProject::detail::TriggerScalarUiNotice> pendingScalarUiNotice_;
    QPointer<QUndoStack> scalarUiStack_;
    std::uint64_t pendingScalarUiModelEpoch_ = 0;
    const Trigger::TriggerDocument* scalarUiDocument_ = nullptr;
    const Trigger::UiCatalog* scalarUiCatalog_ = nullptr;
    std::uint64_t scalarUiGeneration_ = 0, scalarUiRevision_ = 0, scalarUiNavigationGeneration_ = 0;
    QSortFilterProxyModel* filter_ = nullptr;
    QPushButton* addEventButton_ = nullptr;
    QPushButton* addConditionButton_ = nullptr;
    QPushButton* addActionButton_ = nullptr;
    QPushButton* editEcaButton_ = nullptr;
    QLineEdit* explorerSearch_ = nullptr;
    QCheckBox* enabledCheck_ = nullptr;
    QCheckBox* initiallyOnCheck_ = nullptr;
    QCheckBox* runOnInitCheck_ = nullptr;
    QWidget* propertiesBox_ = nullptr;
    QLabel* metaNote_ = nullptr;
    QString reportedScriptNotice_; // 已写入错误列表的“不能保存”警告，避免同一地图重复写入
    bool scriptCapabilityCached_ = false;
    std::filesystem::path scriptCapabilityToolRoot_;
    std::filesystem::path scriptCapabilityUiRoot_;
    QString scriptCapabilityNotice_;
    QString scriptCapabilityDetails_;
    std::vector<std::filesystem::path> scriptCapabilityIncludes_;
    QToolButton* commentToggle_ = nullptr;
    QPlainTextEdit* commentEdit_ = nullptr;
    UiKit::CodeView* scriptView_ = nullptr;
    UiKit::CodeProblemsView* codeProblems_ = nullptr;
    QWidget* codeTools_ = nullptr;
    QComboBox* codeLanguage_ = nullptr;
    // Lua 代码块：接口目录与地图 Lua 文件，补全与检查共用；不是 Lua 时为空。
    std::shared_ptr<const Services::CodeCheckLuaSources> codeLuaSources_;
    // 代码悬停的函数库说明，按函数库身份缓存。
    QHash<QString, QString> codeSymbolNotes_;
    std::string codeSymbolNotesCatalog_;
    QWidget* codeActions_ = nullptr;
    QPushButton* applyCodeButton_ = nullptr;
    QPushButton* discardCodeButton_ = nullptr;
    QPushButton* convertCodeButton_ = nullptr;
    QPushButton* recoverCodeButton_ = nullptr;
    // 本次会话转换为代码前的 GUI 快照，按触发器身份保存；文档释放时清空。
    QLabel* codeDraftNote_ = nullptr;
    std::optional<Trigger::CodeBlockTarget> codeTarget_;
    std::optional<Trigger::TriggerCodeEditPlan> codeBaselinePlan_;
    // Core 原正文只用于密封未改计划；Qt 显示基线允许 QTextDocument 的 Unicode 规范化。
    QString codeBaselineText_;
    QString codeDisplayBaselineText_;
    std::optional<std::uint64_t> codeDisplayLoadGeneration_;
    bool sourceDisplayLossless_ = true;
    std::string codeSourceSettingsSha256_;
    bool codeNativeLua_ = false;
    bool suppressCodeSignals_ = false;
    bool publishingCode_ = false;
    bool codeDraftPending_ = false;
    bool showingGlobalCode_ = false;
    QLabel* logicTitle_ = nullptr;
    QLabel* logicHint_ = nullptr;
    QPushButton* mapScriptButton_ = nullptr;
    UiKit::CodeView* mapScriptView_ = nullptr;
    UiKit::CodeProblemsView* mapScriptProblems_ = nullptr;
    QWidget* mapScriptTools_ = nullptr;
    QCheckBox* mapScriptRawBytes_ = nullptr;
    QByteArray mapScriptBytes_;
    TriggerSentenceDelegate* sentenceDelegate_ = nullptr;
    UiKit::PeopleHere* codePeople_ = nullptr;
    UiKit::FieldPresence::Stay* codeStay_ = nullptr;
    TriggerBlueprint* blueprint_ = nullptr;
    QToolButton* traditionalButton_ = nullptr;
    QToolButton* blueprintButton_ = nullptr;
    bool syncingSelection_ = false;
    QStringList lastBlueprintMenu_;
    // 参数中的四字码 → 物体名称；传统视图与蓝图共用。
    std::function<Trigger::ReferencePresentation(std::string_view, std::string_view)> referenceResolver_;
    QCheckBox* showRawValues_ = nullptr;
    QPointer<TriggerValuePanel> valuePanel_;
    QPointer<QtProject::WorldPickBroker> worldPick_;
    std::uint64_t mapPickSerial_ = 0; // 本模块发起、尚未结束的点选请求
    QPointer<TriggerReplaceDialog> triggerReplaceDialog_;
    // 取消后仍等旧 owned worker 真正结束；关闭/重建面板也不会并行准备两份大图。
    std::shared_ptr<std::atomic_bool> triggerReplaceBusy_ = std::make_shared<std::atomic_bool>(false);
    std::shared_ptr<std::stop_source> triggerReplaceStop_;
    std::unique_ptr<Trigger::TriggerTypeSystem> triggerReplaceTypes_;
    const Trigger::UiCatalog* triggerReplaceCatalog_ = nullptr;
    std::string triggerReplaceCatalogSha_;
    std::unique_ptr<MapDocument> triggerReplaceStrings_;
    std::string triggerReplacePreparedRevision_;
    std::uint64_t triggerReplaceMapRevision_ = 0;
    bool triggerReplaceMapPrepared_ = false;
    std::uint64_t triggerReplaceSourceEpoch_ = 0;
    bool showingMapScript_ = false;
    bool suppressPropertySignals_ = false;
    StableId propertyTriggerId_ = 0;
    QString propertyCommentBaseline_;
    // ECA 子树剪贴板（应用内），多选时按显示顺序。
    std::vector<Trigger::TriggerDocumentEditor::EcaSubtreeSnapshot> clipboard_;
    // 触发器剪贴板：整个触发器的快照（目录顺序），源触发器删除后仍可粘贴。
    std::vector<Trigger::TriggerSnapshot> triggerClipboard_;
    // 剪切的触发器：粘贴时移到当前类别（文档在粘贴前不变）。
    std::vector<StableId> triggerCut_;
    // 多选：目录与逻辑区按稳定 ID 记住的选区；恢复期间的选区变化不回写。
    Trigger::DirectorySelection explorerSelection_;
    std::vector<StableId> ecaSelection_;
    bool restoringExplorerSelection_ = false;
    bool restoringEcaSelection_ = false;
    SelectionPane selectionPane_ = SelectionPane::Explorer;
    Shell::SelectionReporter selectionReporter_;
    // 撤销 / 重做后的刷新：保留多选，不因当前语句改选。
    bool keepEcaSelection_ = false;
    // 折叠的类别（按 categoryId）；刷新目录后据此恢复。默认全部展开，与原型一致。
    std::set<std::int32_t> collapsedCategories_;
    bool refreshingExplorer_ = false;
    // 目录当前项（不从视图索引反推：文档刚改动、模型尚未刷新时视图索引会指向错误的行）。
    StableId selectedTrigger_ = 0;
    StableId displayedTrigger_ = 0;
    // 当前项所在类别：当前触发器被删除（例如撤销新建）后退回到这个类别。
    std::optional<std::int32_t> selectionCategory_;
    std::optional<std::int32_t> selectedCategory_;
    ConfirmHandler confirm_;
    ObjectResourcePickerFactory resourcePickerFactory_;
    QJsonObject pendingViewState_;
    // 只用于丢弃晚到的视图恢复；不持有文档正文、模型索引或裸回调控件。
    std::uint64_t navigationRestoreGeneration_ = 0;
    std::uint64_t navigationDocumentGeneration_ = 0;
    // 上次绑定目录时的文档与文档代次：同一份文档整图编辑（改名等）后重新绑定时，
    // 保留折叠的类别、选中项和滚动位置；换文档（ReleaseDocument 递增代次）才回到默认。
    const Trigger::TriggerDocument* boundExplorerDocument_ = nullptr;
    std::uint64_t boundExplorerGeneration_ = 0;
    QMetaObject::Connection navigationTextLoaded_;
};

} // namespace War3Map::Modules
