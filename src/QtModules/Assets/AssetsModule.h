#pragma once

#include "../../QtCommon/HiddenPageRefresh.h"
#include "Modules/EditorModule.h"
#include "Modules/SelectionReporter.h"
#include "SlotMenus.h"

#include <QObject>
#include <QPointer>
#include <QSet>
#include <QStringList>

#include <functional>
#include <array>
#include <optional>
#include <vector>

class QHBoxLayout;
class QLabel;
class QLineEdit;
class QModelIndex;
class QStandardItem;
class QStandardItemModel;
class QPushButton;
class QScrollArea;
class QToolButton;
class QTreeView;
class QUndoStack;
namespace War3Map::QtProject { class EditorProject; struct AssetEntry; struct AssetState; }

namespace War3Map::Modules {

// 资源模块（类似 Windows 资源管理器）：左侧是按归档路径组成的虚拟文件夹树，右侧是当前文件夹的
// 详细信息列表（名称 / 类型 / 大小 / 状态 / 完整路径），上方是路径栏。
// 地图原有成员与待导入文件一起显示；改名、移动（拖到文件夹）、新建文件夹、删除都可撤销，保存时写入归档与导入清单。
// 按钮图标缺少暂停图标（DISBTN / DISPAS）时在状态列显示黄色感叹号，保存时自动生成。
class AssetsModule final : public QObject, public Shell::EditorModule {
    Q_OBJECT

public:
    explicit AssetsModule(QtProject::EditorProject& project);
    ~AssetsModule() override;

    Shell::ModuleInfo Info() const override;
    QWidget* Widget() override;
    void AttachHost(Shell::ModuleHost* host) override;
    bool Reveal(const Shell::NavigationTarget& target) override;
    QJsonObject SaveViewState() const override;
    void RestoreViewState(const QJsonObject& state) override;
    std::optional<QJsonObject> CaptureNavigationBookmark() const override;
    Shell::NavigationRestoreResult RestoreNavigationBookmark(const QJsonObject& bookmark) override;
    QUndoStack* UndoStack() override;

    // 注入共用的插槽宿主（组装处调用，早于界面创建）；不注入时模块用自带的一份。
    void SetSlotMenus(QtPlugins::SlotMenus* menus) { slotMenus_.Attach(menus); }
    // 导入磁盘文件；folder 为空时按文件类型建议路径（按钮图标进标准文件夹），否则放进该文件夹。
    void AddFiles(const QStringList& diskPaths, const QString& folder = {});
    // 打开文件夹（归档内路径，空为根）。
    void OpenFolder(const QString& folder);
    [[nodiscard]] QString CurrentFolder() const { return folder_; }
    // 资源操作（均可撤销）。返回空字符串表示成功，否则为原因。
    QString MoveAssets(const QStringList& paths, const QString& folder);
    QString RenameAsset(const QString& path, const QString& newPath);
    QString RenameFolder(const QString& folder, const QString& newName);
    QString DeleteAssets(const QStringList& paths);
    // 用磁盘文件替换资源内容，归档路径与名字不变（可撤销）。
    QString ReplaceAssetFile(const QString& path, const QString& diskPath);
    // 删除列表中选中的全部行：文件，以及选中文件夹里的全部资源（一条撤销）；选中的空文件夹从视图移除。
    QString DeleteSelection();
    void NewFolder(const QString& name);
    // 双击 / F2：导入文件属性对话框，下面列着用到它的地方；usages 为真时光标直接放在那里。
    void EditProperties(const QString& path, bool usages = false);

    // 测试与探针：当前列表各行的文字（列之间用 | 连接）、文件夹树的全部文件夹路径、待导入的归档路径。
    [[nodiscard]] QStringList ListedRows() const;
    [[nodiscard]] QStringList FolderPaths() const;
    [[nodiscard]] QStringList PendingPaths() const;
    [[nodiscard]] int AssetCount() const;
    [[nodiscard]] int PendingCount() const { return static_cast<int>(PendingPaths().size()); }
    [[nodiscard]] QTreeView* FileList() const;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void Refresh();
    void RebuildTree();
    void RebuildList();
    void RebuildBreadcrumb();
    void QueueResponsiveLayout();
    void UpdateResponsiveLayout();
    void ShowContextMenu(const QPoint& pos);
    // 右键菜单项登记到插槽（只做一次）；弹出时由插槽按当时点中的目标填。
    void RegisterContextMenu();
    // 右键“替换文件…”：选磁盘文件（默认同类型），类型不同时先确认。
    void ChooseReplacementFile(const QString& path);
    // 执行一次资源编辑并登记撤销；失败时恢复原状态并提示。
    QString Record(const QString& text, const std::function<QString(QtProject::AssetState&)>& edit);
    [[nodiscard]] QStringList SelectedPaths() const;
    // 选中上报：列表里选中的资源；没选资源时是当前文件夹。
    [[nodiscard]] Plugins::SelectionRecord CurrentSelection() const;
    [[nodiscard]] QString FolderAt(const QModelIndex& index) const;
    bool HandleDrop(QObject* watched, QEvent* event);
    void Status(const QString& text) const;

    QtProject::EditorProject& project_;
    Shell::ModuleHost* host_ = nullptr;
    Shell::SelectionReporter selectionReporter_;
    QtPlugins::SlotMenusHandle slotMenus_;
    bool contextMenuRegistered_ = false;
    // 这次右键点中的目标：哪个视图、哪个资源（没点在资源上为空）、所在或点中的文件夹。
    struct ContextTarget {
        QPointer<QTreeView> view;
        QString path;
        QString folder;
        bool onFolder = false;
    };
    ContextTarget contextTarget_;
    QPointer<QWidget> page_;
    QtCommon::HiddenPageRefresh whenShown_{[this] { Refresh(); }};
    QPointer<QWidget> toolbar_;
    QPointer<QLabel> toolbarTitle_;
    QPointer<QPushButton> importButton_;
    std::array<QPointer<QPushButton>, 3> secondaryButtons_;
    std::vector<QPointer<QPushButton>> pluginButtons_;
    QPointer<QToolButton> moreButton_;
    QPointer<QTreeView> tree_;
    QPointer<QTreeView> files_;
    QPointer<QLineEdit> search_;
    QPointer<QWidget> breadcrumb_;
    QPointer<QScrollArea> breadcrumbScroll_;
    QPointer<QToolButton> currentCrumb_;
    QHBoxLayout* breadcrumbLayout_ = nullptr;
    QPointer<QLabel> summary_;
    QStandardItemModel* treeModel_ = nullptr;
    QStandardItemModel* listModel_ = nullptr;
    QUndoStack* undoStack_ = nullptr;
    QString folder_;
    // 新建但还没有文件的文件夹（只在本次会话显示）。
    QSet<QString> emptyFolders_;
    QSet<QString> expanded_;
    bool rebuilding_ = false;
    bool layoutQueued_ = false;
    bool updatingLayout_ = false;
};

} // namespace War3Map::Modules
