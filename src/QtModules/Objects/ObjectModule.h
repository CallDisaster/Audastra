#pragma once

#include "Modules/EditorModule.h"
#include "Modules/SelectionReporter.h"
#include "SlotMenus.h"
#include "Widgets/ObjectCatalogWidgets.h"
#include "Widgets/ObjectResourcePicker.h"
#include "War3MapCore/ObjectData/ObjectFieldLimits.h"
#include "War3MapCore/ObjectData/ObjectTypes.h"

#include <QHash>
#include <QObject>
#include <QPointer>
#include <QStringList>
#include <QVector>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QModelIndex;
class QPushButton;
class QSortFilterProxyModel;
class QStackedWidget;
class QStandardItem;
class QStandardItemModel;
class QTableView;
class QTabWidget;
class NativeWorkbenchTests;
class ProjectWatchTests;
class ObjectDirectEditTests;
class ObjectBatchUiTests;
class ObjectFieldDelegate;
class ObjectFieldModel;
class ObjectListModel;
namespace War3Map::QtProject { class EditorProject; }
namespace War3Map::QtApp { class ObjectTreeBrowser; }
namespace War3Map::ObjectData { class LniObjectDocument; }
namespace War3Map::Services { struct ObjectCommandPlan; struct ObjectDeletionAssessment; }

namespace War3Map::Modules {

// 物体编辑器模块：七类物编的原版目录（只读）与地图覆盖（可编辑）。
// 文档、原版目录、字段定义与撤销栈都在工程层；这里只保存视图状态。
class ObjectModule final : public QObject, public Shell::EditorModule {
    Q_OBJECT
    // P1 过渡：原生工作台回归仍直接检查物编控件与模型，按模块测试替换后移除。
    friend class ::NativeWorkbenchTests;
    friend class ::ProjectWatchTests;
    friend class ::ObjectDirectEditTests;
    friend class ::ObjectBatchUiTests;

public:
    explicit ObjectModule(QtProject::EditorProject& project);
    ~ObjectModule() override;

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
    // 当前类别的地图覆盖撤销栈；原版目录页只读，没有撤销目标。
    QUndoStack* UndoStack() override;

    // 组装处调用：工程打开 / 关闭 / 保存 / 资源变化后的刷新。
    void ResetView();
    void DetachDocuments();
    void ShowObjectType(int index);
    void SelectFirstType();
    // 打开地图收尾用：页面没显示时只记下待办，第一次显示、定位或自检需要内容时才排列表（大地图约 0.25 秒）。
    void SelectFirstTypeWhenShown();
    // 有待办就现在排好；没有则什么也不做。
    void EnsureTypeShown();
    void SelectType(int index);
    void UpdateObjectReferenceEntries();
    // 本页已按当前目录、图标源和最近一次地图变更通知建过引用表时不再重建；打开地图的收尾步骤用它，
    // 编辑后的刷新仍直接调用 UpdateObjectReferenceEntries。
    void EnsureObjectReferenceEntries();
    // forceReload=false：来源未变时复用刚载入的目录（只复核已捕获来源），换游戏目录时不再重复整读一遍。
    void RefreshStandardCatalog(bool forceReload = true);
    void RefreshIcons();
    void SetSearchText(const QString& text);
    void SetResourcePickerFactory(ObjectResourcePickerFactory factory);
    // 注入共用的插槽宿主（组装处调用，早于界面创建）；不注入时模块用自带的一份。
    void SetSlotMenus(QtPlugins::SlotMenus* menus) { slotMenus_.Attach(menus); }
    // 删除确认框可替换（测试与自动化）：question 为 true 时返回作者是否确认；false 时只告知被拒绝的原因。
    using ConfirmHandler = std::function<bool(const QString& title, const QString& body, bool question)>;
    void SetConfirmHandler(ConfirmHandler handler) { confirm_ = std::move(handler); }
    // 助手想删自定义物体：把查到的列出来问作者，点了“删除”才删。answer 只叫一次，没有删时带着原因。窗口挂在 window 上，
    // 不挡着编辑，作者可以先去看看再答；等的时候地图改过就重新查一遍。同一时间只问一个，换了地图时自己收起。
    // 返回 true：问上了，answer 以后再叫；否则已经答过了。
    bool AskToDelete(QWidget* window, std::vector<Services::ObjectDeletionAssessment> assessments,
        const QStringList& unreadScripts, std::function<void(const Status&)> answer);
    // 收起正在问的那个窗口；why 为空就是作者不同意。没有在问时什么也不做。
    void WithdrawDeletion(const QString& why);
    [[nodiscard]] bool HasLoadedContent() const;
    [[nodiscard]] int CurrentObjectType() const noexcept { return currentObjectType_; }
    [[nodiscard]] bool EditingMapObjects() const;
    [[nodiscard]] QString BreadcrumbText() const;
    // 联机时标出别人停在哪个字段：字段表，和正显示着这个物体时那个字段的行（写法见 ObjectFieldModel::FieldAt）。
    [[nodiscard]] QTableView* FieldTable() const noexcept { return objectFieldView_; }
    [[nodiscard]] QModelIndex FieldRow(const std::string& kind, const std::string& rawcode, const std::string& field) const;

signals:
    // 字段被编辑：组装处核对修订、调度恢复点并刷新导出按钮。
    void DocumentEdited(int typeIndex);
    // 创建 / 撤销改变了文档结构：组装处刷新导出按钮与状态栏。
    void DocumentsChanged();
    void GameRootRequested();
    // 当前类别变化（面包屑）。
    void ContextChanged();

private:
    void BuildPage();
    void ShowStatus(const QString& text, int timeoutMs = 0);
    // 视图（ObjectModule.cpp）
    void RememberSelection();
    void ShowSelectedObject();
    void MarkCurrentObjectDocumentDirty();
    // 右键菜单（ObjectContextMenus.cpp）：菜单项登记到插槽，弹出时由插槽填。
    void RegisterContextMenus();
    void ShowObjectListContextMenu(const QPoint& pos);
    void DeleteSelectedObject();
    // 删除自定义物体（ObjectDeletion.cpp）：自己删和助手来问，查的、说的、删的都是同一套。
    struct Deletion;
    struct DeletionQuestion;
    [[nodiscard]] std::optional<std::pair<std::uint64_t, std::uint64_t>> EditStamp() const;
    [[nodiscard]] Deletion ReviewDeletion(ObjectData::ObjectType type, const QStringList& targets) const;
    [[nodiscard]] Deletion ReviewDeletion(std::vector<Services::ObjectDeletionAssessment> assessments, const QStringList& unreadScripts) const;
    [[nodiscard]] QString DeletionSubject(const Deletion& deletion) const;
    [[nodiscard]] QString DeletionRequestText(const Deletion& deletion) const;
    [[nodiscard]] Status DeletionBlocked(const Deletion& deletion) const;
    [[nodiscard]] Result<Services::ObjectCommandPlan> PlanDeletion(const Deletion& deletion) const;
    void AgreeToDeletion();
    void AnswerDeletion(const Status& status);
    void MapReplaced();
    // 字段展示（ObjectFieldsView.cpp）
    void ShowStandardObject(const QtApp::ObjectViewEntry& entry);
    void ShowPreviewIcon(const QString& texture, const std::string& category);
    void ShowObjectTip(const QString& rawcode); // 空编号时收起
    // 原版字段表里的一格是哪个字段；field 是 ObjectFieldModel::FieldText 的写法。
    [[nodiscard]] const ObjectData::ObjectFieldDefinition* StandardFieldDefinition(const QString& field) const;
    // 标准对象的数值字段就地编辑；forced 为真时不受字段表上下限限制（按住 Shift 打开）。
    void EditStandardField(const QModelIndex& proxyIndex, bool forced);
    void OnStandardFieldChanged(QStandardItem* item);
    void BeginStandardReferenceEdit(const QModelIndex& proxyIndex);
    void RefreshObjectFieldPresentation();
    void RebuildObjectFieldCategories();
    void UpdateObjectFieldControls();
    // 打开地图期间收到目录变化时不重排列表（打开成功会选第一类重新显示）；打开失败、旧图留着时，
    // 打开结束后按新目录补画一次。任何一次 ShowObjectType 都会清掉这个待办。
    void DeferCatalogRedraw();
    void FlushDeferredCatalogRedraw();
    bool eventFilter(QObject* watched, QEvent* event) override;
    bool catalogRedrawDeferred_ = false;
    QJsonObject placeWhenShown_; // 重新载入以后要回到的地方，等页面显示出来再回去
    void ShowObjectFieldContextMenu(const QPoint& pos);
    // 字段值复制粘贴（Ctrl+C / Ctrl+V 与右键菜单）：同类型字段之间直接粘贴，外部纯文本按目标字段校验。
    void CopyObjectFieldValue();
    void PasteObjectFieldValue();
    // 插件地图设置的对象勾选（ObjectPluginInspector.cpp）：描述里写了 inspector 的 rawcodes 字段，
    // 在对应类别的对象上显示一个勾选（当前对象在不在集合里），改动走插件地图设置的同一条撤销。
    [[nodiscard]] QWidget* BuildPluginInspector();
    void UpdatePluginInspector();
    // 字段表重读（改值、撤销、保存、联机和 AI 的改动）或同类别切换物体以后停在原来的位置；换了类别或筛选则从头显示。
    struct FieldSpot {
        QString view;             // 哪类物体的哪套筛选：FieldViewKey()
        std::string current;      // 当前行的字段
        bool valueColumn = false; // 是否停在值列（标准表第 1 列 / 地图表第 3 列）
        std::string anchor;       // 以哪一行定位置：当前行看得见就是它，否则是最上面露着的一行
        int top = 0;              // 最上面露着的是第几行
        int above = 0;            // anchor 上面还露着几行
        bool focused = false;
    };
    [[nodiscard]] QTableView* StandardFieldTable() const;
    [[nodiscard]] bool ShowingMapFields() const;
    [[nodiscard]] QString FieldViewKey() const;
    [[nodiscard]] std::string StandardFieldAt(int proxyRow) const;
    [[nodiscard]] int StandardRowOf(std::string_view field) const;
    void RememberActiveFieldSpot();
    void RememberFieldSpot();
    void RememberStandardFieldSpot();
    void RestoreFieldSpot();
    void RestoreStandardFieldSpot();
    void PlaceField(const FieldSpot& spot);
    void PlaceStandardField(const FieldSpot& spot);
    // 原版物体第一次改字段后换到地图字段表：这个字段在原版字段表里停在哪里。
    [[nodiscard]] FieldSpot StandardFieldSpot(const QString& field) const;
    [[nodiscard]] QString CurrentObjectRawcode() const;
    void AutofillObjectFieldLevels(int row);
    // 原版风格目录树（ObjectTreeActions.cpp）
    void RebuildObjectTree();
    void OnObjectTreeSelected(const QString& id, bool custom);
    void SyncObjectTreeSelection();
    // 选中上报（ObjectTreeActions.cpp）：目录里选中的物体；没有多选时是字段面板正在显示的那个。
    [[nodiscard]] Plugins::SelectionRecord CurrentSelection() const;
    void ShowObjectTreeMenu(const QPoint& globalPos);
    [[nodiscard]] QtPlugins::SlotContext ObjectTreeContext() const;
    // 创建与复制（ObjectCreation.cpp）
    // 给了 reason 时只把原因写进去，不在状态栏和错误列表里说。
    bool EnsureObjectDocument(int typeIndex, QString* reason = nullptr);
    void SelectMapObject(int typeIndex, const QString& rawcode);
    void RefreshObjectDocument(int typeIndex, const QString& preferredRawcode);
    void CommitObjectCreation(int typeIndex, ObjectData::LniObjectDocument next,
        const QString& rawcode, const QString& label);
    // 这个编号已经有人用：同一类的，或者共用编号的另一类的（NewObjectRules.h）。occupied 的意思见下面。
    [[nodiscard]] bool ObjectIdTaken(ObjectData::ObjectType type, const std::string& id,
        const ObjectData::LniObjectDocument* occupied = nullptr) const;
    // occupied 非空时按该候选文档查重（批量复制时已分配的新 ID 不会重复给出）。
    [[nodiscard]] QString SuggestObjectId(int typeIndex, const QString& baseRawcode,
        const ObjectData::LniObjectDocument* occupied = nullptr) const;
    bool CreateObjectFromBase(int typeIndex, const QString& baseRawcode, const QString& rawcode, const QString& name);
    bool CloneCustomObject(int typeIndex, const QString& sourceRawcode, const QString& newRawcode);
    // 多个自定义物体一次复制：自动分配空闲 ID，一条撤销；任一失败整批不改，返回空。
    QStringList CloneCustomObjects(int typeIndex, const QStringList& sourceRawcodes);
    // 目录多选中可复制的自定义物体（按目录顺序）。
    [[nodiscard]] QStringList SelectedCustomObjects() const;
    void DuplicateSelectedCustomObject();
    void EditSelectedStandardObject();
    // field 是 ObjectFieldModel::FieldText 的写法。没有提交时 problem（若给出）写明原因；没有特别原因时留空。
    bool CommitStandardFieldValue(const QString& rawcode, const QString& field, const QString& value,
        ObjectData::FieldRange range = ObjectData::FieldRange::Listed, QString* problem = nullptr);
    void CreateNewCustomObject();
    // 多个地图对象的同一可编辑字段以单条撤销命令提交。
    void BatchEditObjects();
    bool CommitBatchFieldValue(const std::vector<ObjectData::ObjectKey>& targets,
        const ObjectData::ModificationKey& field, const QString& value,
        ObjectData::FieldRange range = ObjectData::FieldRange::Listed, QString* problem = nullptr);

    // 字段沿用旧主窗口命名，便于既有回归按原语义检查。
    QtProject::EditorProject* project_ = nullptr;
    ConfirmHandler confirm_;
    std::shared_ptr<DeletionQuestion> deletionQuestion_; // 正等作者答的那一个
    Shell::ModuleHost* host_ = nullptr;
    Shell::SelectionReporter selectionReporter_;
    QtPlugins::SlotMenusHandle slotMenus_;
    // 右键菜单选中后要做的事，exec 返回后运行。
    QtPlugins::MenuRuns menuRuns_;
    bool contextMenusRegistered_ = false;
    QPointer<QWidget> page_;
    QListWidget* objectCategories_ = nullptr;
    QTableView* objectListView_ = nullptr;
    QTableView* objectFieldView_ = nullptr;
    ObjectListModel* objectListModel_ = nullptr;
    ObjectFieldModel* objectFieldModel_ = nullptr;
    ObjectFieldDelegate* objectFieldDelegate_ = nullptr;
    FieldSpot fieldSpot_;
    QString shownFieldView_;      // 字段表里现在是哪张表；清空了、或目录换到一半字段不全时为空
    QSortFilterProxyModel* objectFilter_ = nullptr;
    QLineEdit* objectFieldSearch_ = nullptr;
    QLineEdit* mapObjectSearch_ = nullptr;
    QCheckBox* showRawFields_ = nullptr;
    QComboBox* objectFieldCategory_ = nullptr;
    QLabel* objectFieldCount_ = nullptr;
    QPushButton* resetObjectField_ = nullptr;
    QPushButton* undoObjectEdit_ = nullptr;
    QPushButton* redoObjectEdit_ = nullptr;
    QPushButton* editStandardObject_ = nullptr;
    QPushButton* createObjectButton_ = nullptr;
    struct InspectorToggle {
        std::string pluginId, key, objectType;
        QString text;
        QPointer<QCheckBox> box;
    };
    QWidget* pluginInspector_ = nullptr;
    std::vector<InspectorToggle> inspectorToggles_;
    QTabWidget* objectSourceTabs_ = nullptr;
    QStackedWidget* objectDetailPages_ = nullptr;
    QtApp::ObjectCatalogWidget* standardObjectBrowser_ = nullptr;
    // 左侧目录树（标准 / 自定义 → 种族 → …）；上面两页保留为隐藏的选择状态。
    QtApp::ObjectTreeBrowser* objectTree_ = nullptr;
    bool syncingObjectTree_ = false;
    QPointer<QtApp::ObjectPickerPopup> newObjectPicker_;
    QStandardItemModel* standardFieldModel_ = nullptr;
    QSortFilterProxyModel* standardFieldFilter_ = nullptr;
    QLabel* objectPreviewIcon_ = nullptr;
    QLabel* objectPreviewName_ = nullptr;
    QLabel* objectPreviewSource_ = nullptr;
    QLabel* objectTip_ = nullptr;
    ObjectData::FieldRange standardEditRange_ = ObjectData::FieldRange::Listed; // 标准对象正编辑的字段是怎么打开的
    QVector<QtApp::ObjectViewEntry> objectViewEntries_;
    // 类别:rawcode → objectViewEntries_ 下标（同键取第一个，与原来的顺序查找一致）。表格每次绘制都要按行查名称和图标，
    // 原来每行都顺序扫描全部对象，大图上排序、筛选、滚动都会卡。
    QHash<QString, qsizetype> objectViewIndex_;
    [[nodiscard]] const QtApp::ObjectViewEntry* FindObjectViewEntry(const QString& kind, const QString& id) const;
    std::array<QString, 7> lastSelectedObject_; // 每个分类记住上次选中的 rawcode
    int currentObjectType_ = 0;
    // 上次在页面上建引用表时的地图变更通知序号、目录与图标源；换目录、换文档、重置页面时作废。
    bool referencesBuilt_ = false;
    std::uint64_t referencesBuiltSerial_ = 0;
    const void* referencesBuiltCatalog_ = nullptr;
    const void* referencesBuiltIcons_ = nullptr;
    ObjectResourcePickerFactory resourcePickerFactory_;
};

} // namespace War3Map::Modules
