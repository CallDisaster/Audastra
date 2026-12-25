#include "AssetsModule.h"

#include "AssetPropertiesDialog.h"
#include "AssetsDetail.h"
#include "EditorProject.h"
#include "Icons/SvgIcons.h"
#include "Modules/ModuleHost.h"
#include "War3MapCore/Plugins/CoreSlots.h"
#include "War3MapCore/Render/ModelGameLimits.h"

#include <QApplication>
#include <QClipboard>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QInputDialog>
#include <QItemSelectionModel>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QScrollArea>
#include <QSet>
#include <QTreeView>
#include <QUndoCommand>
#include <QUndoStack>

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>

// 资源操作：导入、移动、改名、删除、新建文件夹，全部经 Record 登记撤销；拖放与右键菜单。
namespace War3Map::Modules {

using namespace AssetsDetail;

namespace {
// 导入或替换的模型里有几何体超出游戏上限时记入问题列表（只提醒，照常导入）；返回涉及的模型数。
int ReportModelGameLimits(QtProject::EditorProject& project, const QStringList& diskPaths) {
    int flagged = 0;
    for (const auto& disk : diskPaths) {
        const auto name = QFileInfo(disk).fileName().toStdString();
        if (!Render::IsMdxPath(name)) continue;
        if (auto limits = Render::GeosetGameLimitWarningsForFile(std::filesystem::path(disk.toStdWString()), name); !limits.empty()) {
            project.AddDiagnostics(std::move(limits)); ++flagged;
        }
    }
    return flagged;
}
QString ModelGameLimitNote(int flagged) {
    return flagged ? QObject::tr("；%1 个模型的几何体超出游戏上限，详见问题列表").arg(flagged) : QString{};
}
} // namespace

QString AssetsModule::Record(const QString& text, const std::function<QString(QtProject::AssetState&)>& edit) {
    const auto problem = project_.RecordAssetEdit(text, edit);
    if (!problem.isEmpty()) Status(problem);
    return problem;
}

void AssetsModule::AddFiles(const QStringList& diskPaths, const QString& folder) {
    (void)Widget();
    int added = 0;
    (void)Record(tr("导入文件"), [&](QtProject::AssetState& state) {
        added = project_.AddImportFiles(state, diskPaths, Normalized(folder));
        return added > 0 ? QString{} : tr("没有可以导入的文件。");
    });
    if (added > 0) Status(tr("已添加 %1 个文件到导入列表，保存地图时写入。").arg(added)
        + ModelGameLimitNote(ReportModelGameLimits(project_, diskPaths)));
}

QString AssetsModule::MoveAssets(const QStringList& paths, const QString& folder) {
    const QString target = Normalized(folder);
    return Record(tr("移动资源"), [&](QtProject::AssetState& state) -> QString {
        for (const QString& item : paths) {
            if (item.startsWith(QLatin1String("folder:"))) {
                const QString source = item.mid(7);
                if (InFolder(target, source)) return tr("不能把文件夹移到它自己里面。");
                const QString destination = JoinPath(target, FileName(source));
                for (const auto& entry : project_.AssetEntries(state)) {
                    const QString path = Normalized(entry.path);
                    if (!InFolder(path, source)) continue;
                    const QString moved = destination + path.mid(source.size());
                    if (const QString failed = project_.MoveAsset(state, path, moved); !failed.isEmpty()) return failed;
                }
                continue;
            }
            if (SameFolder(ParentFolder(item), target)) continue;
            if (const QString failed = project_.MoveAsset(state, item, JoinPath(target, FileName(item))); !failed.isEmpty()) return failed;
        }
        return {};
    });
}

QString AssetsModule::RenameAsset(const QString& path, const QString& newPath) {
    return Record(tr("重命名资源"), [&](QtProject::AssetState& state) { return project_.MoveAsset(state, path, Normalized(newPath)); });
}

QString AssetsModule::RenameFolder(const QString& folder, const QString& newName) {
    if (newName.isEmpty()) return {};
    const QString source = Normalized(folder);
    const QString destination = JoinPath(ParentFolder(source), newName);
    if (const QString problem = QtProject::EditorProject::CheckAssetPath(destination + QStringLiteral("\\x")); !problem.isEmpty()) {
        Status(problem);
        return problem;
    }
    const QString result = Record(tr("重命名文件夹"), [&](QtProject::AssetState& state) -> QString {
        for (const auto& entry : project_.AssetEntries(state)) {
            const QString path = Normalized(entry.path);
            if (!InFolder(path, source)) continue;
            if (const QString failed = project_.MoveAsset(state, path, destination + path.mid(source.size())); !failed.isEmpty()) return failed;
        }
        return {};
    });
    if (result.isEmpty()) {
        if (emptyFolders_.remove(source)) emptyFolders_.insert(destination);
        if (InFolder(folder_, source)) folder_ = destination + folder_.mid(source.size());
        Refresh();
    }
    return result;
}

QString AssetsModule::DeleteAssets(const QStringList& paths) {
    if (paths.isEmpty()) return {};
    const QString result = Record(tr("删除资源"), [&](QtProject::AssetState& state) -> QString {
        for (const QString& path : paths) {
            if (const QString failed = project_.RemoveAsset(state, path); !failed.isEmpty()) return failed;
        }
        return {};
    });
    if (result.isEmpty()) Status(tr("已删除 %1 个资源（保存地图时生效，可撤销）。").arg(paths.size()));
    return result;
}

QString AssetsModule::ReplaceAssetFile(const QString& path, const QString& diskPath) {
    const QString result = Record(tr("替换文件"), [&](QtProject::AssetState& state) {
        return project_.ReplaceAssetFile(state, path, diskPath);
    });
    if (result.isEmpty()) Status(tr("已用 %1 替换 %2（路径不变），保存地图时写入。").arg(QFileInfo(diskPath).fileName(), path)
        + ModelGameLimitNote(ReportModelGameLimits(project_, {diskPath})));
    return result;
}

void AssetsModule::ChooseReplacementFile(const QString& path) {
    const QString suffix = QFileInfo(path).suffix();
    const QString filter = suffix.isEmpty() ? tr("所有文件 (*.*)") : tr("同类型文件 (*.%1);;所有文件 (*.*)").arg(suffix);
    const QString chosen = QFileDialog::getOpenFileName(page_, tr("替换 %1").arg(FileName(path)), QString{}, filter);
    if (chosen.isEmpty()) return;
    const QString chosenSuffix = QFileInfo(chosen).suffix();
    if (chosenSuffix.compare(suffix, Qt::CaseInsensitive) != 0
        && QMessageBox::question(page_, tr("替换文件"), tr("所选文件类型（.%1）与原资源（.%2）不同，仍按原路径和名字替换？")
            .arg(chosenSuffix, suffix), QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) {
        return;
    }
    (void)ReplaceAssetFile(path, chosen);
}

QString AssetsModule::DeleteSelection() {
    QStringList paths = SelectedPaths();
    QStringList folders;
    if (files_) {
        for (const QModelIndex& index : files_->selectionModel()->selectedRows(0))
            if (index.data(kKindRole).toInt() == 0) folders << index.data(kPathRole).toString();
    }
    if (!folders.isEmpty()) {
        const auto inSelectedFolder = [&folders](const QString& path) {
            return std::any_of(folders.begin(), folders.end(), [&path](const QString& folder) { return InFolder(path, folder); });
        };
        QSet<QString> seen;
        for (const QString& path : paths) seen.insert(Normalized(path).toLower());
        for (const auto& entry : project_.AssetEntries()) {
            const QString path = Normalized(entry.path);
            if (inSelectedFolder(path) && !seen.contains(path.toLower())) {
                seen.insert(path.toLower());
                paths << path;
            }
        }
        emptyFolders_.removeIf([&inSelectedFolder](const QString& empty) { return inSelectedFolder(empty); });
    }
    if (paths.isEmpty()) {
        if (!folders.isEmpty()) Refresh();
        return {};
    }
    return DeleteAssets(paths);
}

void AssetsModule::NewFolder(const QString& name) {
    (void)Widget();
    QString folderName = name;
    if (folderName.isEmpty()) {
        bool accepted = false;
        folderName = QInputDialog::getText(page_, tr("新建文件夹"), tr("文件夹名（英文字母、数字与常见符号）："),
            QLineEdit::Normal, QStringLiteral("NewFolder"), &accepted).trimmed();
        if (!accepted || folderName.isEmpty()) return;
    }
    const QString path = JoinPath(folder_, folderName);
    if (const QString problem = QtProject::EditorProject::CheckAssetPath(path + QStringLiteral("\\x")); !problem.isEmpty()) {
        Status(problem);
        return;
    }
    emptyFolders_.insert(path);
    RebuildTree();
    RebuildList();
}

void AssetsModule::EditProperties(const QString& path, bool usages) {
    const auto entries = project_.AssetEntries();
    const auto found = std::find_if(entries.begin(), entries.end(), [&](const auto& entry) { return SameFolder(entry.path, path); });
    if (found == entries.end()) return;
    QString iconState;
    if (const QString disabled = QtProject::EditorProject::DisabledIconPath(found->path); !disabled.isEmpty()) {
        const bool missing = project_.MissingDisabledIcons().contains(found->path);
        iconState = missing ? (project_.campaignScope_ ? tr("⚠ 缺少 %1；请导入对应暂停图标。").arg(disabled)
            : tr("⚠ 缺少 %1，保存地图时自动生成（去色压暗）。").arg(disabled)) : tr("已有 %1").arg(disabled);
    }
    const QString original = found->path;
    AssetPropertiesDialog dialog(project_, *found, [this, original](const QString& candidate) -> QString {
        if (const QString problem = QtProject::EditorProject::CheckAssetPath(candidate); !problem.isEmpty()) return problem;
        const QString key = QtProject::EditorProject::AssetKey(candidate);
        for (const auto& entry : project_.AssetEntries()) {
            if (QtProject::EditorProject::AssetKey(entry.path) == key && !SameFolder(entry.path, original)) return tr("已有同名资源。");
        }
        return {};
    }, iconState, page_);
    if (usages) dialog.FocusUsages();
    if (dialog.exec() == QDialog::Accepted && dialog.Path() != Normalized(original)) {
        (void)RenameAsset(original, dialog.Path());
    }
    if (dialog.Target() && host_) host_->Navigate(*dialog.Target());
}

QString AssetsModule::FolderAt(const QModelIndex& index) const {
    const QModelIndex name = index.siblingAtColumn(0);
    if (!name.isValid()) return folder_;
    return name.data(kKindRole).toInt() == 0 ? name.data(kPathRole).toString() : ParentFolder(name.data(kPathRole).toString());
}

void AssetsModule::ShowContextMenu(const QPoint& pos) {
    auto* view = qobject_cast<QTreeView*>(sender());
    if (view == nullptr) return;
    const QModelIndex index = view->indexAt(pos);
    const bool onTree = view == tree_;
    const bool onFolder = index.isValid() && index.siblingAtColumn(0).data(kKindRole).toInt() == 0;
    const QString folder = index.isValid() ? FolderAt(index) : folder_;
    // 菜单项登记在 contextMenus.assets.item 插槽里（RegisterContextMenu），这里只交代右键点在了什么上。
    contextTarget_ = {};
    contextTarget_.view = view;
    contextTarget_.folder = folder;
    if (!onTree && index.isValid() && !onFolder) contextTarget_.path = index.siblingAtColumn(0).data(kPathRole).toString();
    contextTarget_.onFolder = onFolder && !folder.isEmpty();
    QtPlugins::SlotContext context;
    context.insert(QStringLiteral("kind"), !contextTarget_.path.isEmpty() ? QStringLiteral("file")
        : contextTarget_.onFolder ? QStringLiteral("folder") : QStringLiteral("blank"));
    context.insert(QStringLiteral("path"), contextTarget_.path);
    context.insert(QStringLiteral("folder"), folder);
    context.insert(QStringLiteral("document_revision"), project_.DocumentRevisionText());
    QMenu menu(page_);
    (void)slotMenus_.Get().Populate(menu, Plugins::SlotId::kContextAssetsItem, context);
    menu.exec(view->viewport()->mapToGlobal(pos));
}

// 资源页的右键菜单：三组（选中的资源、选中的文件夹、新建与导入），各项登记到插槽，弹出时按当时点中的目标现建。
void AssetsModule::RegisterContextMenu() {
    if (std::exchange(contextMenuRegistered_, true)) return;
    namespace Group = Plugins::SlotGroup;
    QtPlugins::SlotMenus& menus = slotMenus_.Get();
    std::string lastGroup;
    int next = 10;
    const auto add = [&](std::string_view group, std::string_view id, const QString& title, QtPlugins::SlotMenus::Build build) {
        if (lastGroup != group) {
            lastGroup = std::string(group);
            next = 10;
        }
        Plugins::SlotItem describe;
        describe.title = title.toStdString();
        const auto status = menus.AddBuilder(Plugins::SlotId::kContextAssetsItem, group, next, std::string(id), std::move(build), std::move(describe));
        if (!status.Succeeded())
            qFatal("asset context menu: %s", status.diagnostics.empty() ? "registration failed" : status.diagnostics.front().message.c_str());
        next += 10;
    };
    using Menu = QMenu;
    using Context = QtPlugins::SlotContext;

    // 选中的资源。
    add(Group::kAssetsFile, "properties", tr("属性…"), [this](Menu& menu, const Context&) {
        const QString path = contextTarget_.path;
        if (path.isEmpty()) return;
        menu.addAction(tr("属性…"), this, [this, path]() { EditProperties(path); })->setShortcut(QKeySequence(Qt::Key_F2));
    });
    add(Group::kAssetsFile, "usages", tr("查找引用"), [this](Menu& menu, const Context&) {
        const QString path = contextTarget_.path;
        if (path.isEmpty()) return;
        menu.addAction(UiKit::SvgIcon(QStringLiteral("lucide/search")), tr("查找引用"), this, [this, path]() { EditProperties(path, true); });
    });
    add(Group::kAssetsFile, "replace", tr("替换文件…"), [this](Menu& menu, const Context&) {
        const QString path = contextTarget_.path;
        if (path.isEmpty()) return;
        menu.addAction(UiKit::SvgIcon(QStringLiteral("lucide/refresh-cw")), tr("替换文件…"), this, [this, path]() { ChooseReplacementFile(path); });
    });
    add(Group::kAssetsFile, "copy-path", tr("复制完整路径"), [this](Menu& menu, const Context&) {
        const QString path = contextTarget_.path;
        const QPointer<QTreeView> view = contextTarget_.view;
        if (path.isEmpty()) return;
        menu.addAction(UiKit::SvgIcon(QStringLiteral("lucide/copy")), tr("复制完整路径"), this, [view, path]() {
            if (!view) return;
            // 右键的是多选中的一行时复制全部选中行的路径，每行一个，按列表顺序。
            QModelIndexList rows = view->selectionModel()->selectedRows(0);
            std::sort(rows.begin(), rows.end(), [](const QModelIndex& left, const QModelIndex& right) { return left.row() < right.row(); });
            QStringList paths;
            for (const QModelIndex& row : rows) paths << row.data(kPathRole).toString();
            QApplication::clipboard()->setText(paths.contains(path) ? paths.join(QLatin1Char('\n')) : path);
        });
    });
    add(Group::kAssetsFile, "delete", tr("删除"), [this](Menu& menu, const Context&) {
        if (contextTarget_.path.isEmpty()) return;
        menu.addAction(UiKit::SvgIcon(QStringLiteral("lucide/trash-2")), tr("删除"), this, [this]() { (void)DeleteSelection(); })
            ->setShortcut(QKeySequence::Delete);
    });

    // 选中的文件夹。
    add(Group::kAssetsFolder, "open", tr("打开"), [this](Menu& menu, const Context&) {
        const QString folder = contextTarget_.folder;
        if (!contextTarget_.onFolder) return;
        menu.addAction(tr("打开"), this, [this, folder]() { OpenFolder(folder); });
    });
    add(Group::kAssetsFolder, "rename", tr("重命名文件夹…"), [this](Menu& menu, const Context&) {
        const QString folder = contextTarget_.folder;
        if (!contextTarget_.onFolder) return;
        menu.addAction(UiKit::SvgIcon(QStringLiteral("lucide/pencil")), tr("重命名文件夹…"), this, [this, folder]() {
            bool accepted = false;
            const QString name = QInputDialog::getText(page_, tr("重命名文件夹"), tr("新名称："), QLineEdit::Normal, FileName(folder), &accepted).trimmed();
            if (accepted) (void)RenameFolder(folder, name);
        });
    });
    add(Group::kAssetsFolder, "delete-folder", tr("删除文件夹及其中的资源"), [this](Menu& menu, const Context&) {
        const QString folder = contextTarget_.folder;
        if (!contextTarget_.onFolder) return;
        menu.addAction(UiKit::SvgIcon(QStringLiteral("lucide/trash-2")), tr("删除文件夹及其中的资源"), this, [this, folder]() {
            QStringList paths;
            for (const auto& entry : project_.AssetEntries()) {
                if (InFolder(entry.path, folder)) paths << Normalized(entry.path);
            }
            emptyFolders_.remove(folder);
            if (paths.isEmpty()) Refresh();
            else (void)DeleteAssets(paths);
        });
    });

    // 新建与导入：点在哪里都有。
    add(Group::kAssetsCreate, "new-folder", tr("新建文件夹…"), [this](Menu& menu, const Context&) {
        const QString folder = contextTarget_.folder;
        menu.addAction(UiKit::SvgIcon(QStringLiteral("lucide/folder-plus")), tr("新建文件夹…"), this, [this, folder]() {
            folder_ = folder;
            NewFolder({});
        });
    });
    add(Group::kAssetsCreate, "import", tr("导入文件到这里…"), [this](Menu& menu, const Context&) {
        const QString folder = contextTarget_.folder;
        menu.addAction(UiKit::SvgIcon(QStringLiteral("lucide/file-plus-2")), tr("导入文件到这里…"), this, [this, folder]() {
            const QStringList chosen = QFileDialog::getOpenFileNames(page_, tr("选择要导入的文件"), QString{}, tr("所有文件 (*.*)"));
            if (!chosen.isEmpty()) AddFiles(chosen, folder);
        });
    });
}

bool AssetsModule::HandleDrop(QObject* watched, QEvent* event) {
    QTreeView* view = watched == tree_->viewport() ? tree_.data() : watched == files_->viewport() ? files_.data() : nullptr;
    if (view == nullptr) return false;
    auto* drag = static_cast<QDropEvent*>(event);
    const QMimeData* data = drag->mimeData();
    const bool internal = data->hasFormat(QString::fromLatin1(kMime));
    if (!internal && !data->hasUrls()) return false;
    QStringList externalFiles;
    if (!internal) {
        for (const QUrl& url : data->urls()) {
            if (url.isLocalFile()) externalFiles << url.toLocalFile();
        }
        // 导入只引用磁盘来源，不向外部拖放源回报移动；Move-only 也不能入队。
        if (externalFiles.isEmpty() || !(drag->possibleActions() & Qt::CopyAction)) {
            drag->ignore();
            return true;
        }
    }
    const auto accept = [&] {
        if (internal) drag->acceptProposedAction();
        else {
            drag->setDropAction(Qt::CopyAction);
            drag->accept();
        }
    };
    const QModelIndex index = view->indexAt(drag->position().toPoint());
    // 放在文件夹上 = 放进该文件夹；列表空白处 = 当前文件夹。
    const bool onFolder = index.isValid() && index.siblingAtColumn(0).data(kKindRole).toInt() == 0;
    const QString target = onFolder ? index.siblingAtColumn(0).data(kPathRole).toString() : (view == tree_ && index.isValid() ? FolderAt(index) : folder_);
    if (event->type() != QEvent::Drop) {
        const bool useful = !internal || view == tree_ || onFolder;
        if (useful) accept();
        else drag->ignore();
        return true;
    }
    accept();
    if (internal) {
        const QStringList paths = QString::fromUtf8(data->data(QString::fromLatin1(kMime))).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        (void)MoveAssets(paths, target);
    } else {
        AddFiles(externalFiles, target);
    }
    return true;
}

bool AssetsModule::eventFilter(QObject* watched, QEvent* event) {
    if (!rebuilding_ && (event->type() == QEvent::Resize || event->type() == QEvent::Show ||
        event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange) &&
        (watched == page_ || watched == toolbar_ ||
            (breadcrumbScroll_ && watched == breadcrumbScroll_->viewport()))) {
        QueueResponsiveLayout();
    }
    if (page_ && (event->type() == QEvent::DragEnter || event->type() == QEvent::DragMove || event->type() == QEvent::Drop)) {
        if (HandleDrop(watched, event)) return true;
    }
    if (page_ && watched == files_ && event->type() == QEvent::KeyPress) {
        const auto* key = static_cast<QKeyEvent*>(event);
        if (key->key() == Qt::Key_F2) {
            const QStringList selected = SelectedPaths();
            if (!selected.isEmpty()) EditProperties(selected.front());
            return true;
        }
        if (key->matches(QKeySequence::Delete)) {
            (void)DeleteSelection();
            return true;
        }
        if (key->key() == Qt::Key_Backspace) {
            OpenFolder(ParentFolder(folder_));
            return true;
        }
    }
    return QObject::eventFilter(watched, event);
}

} // namespace War3Map::Modules
