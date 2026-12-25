#include "MainWindow.h"
#include "../QtCommon/DiagnosticTimings.h"
#include "AppHelpers.h"
#include "StartupGameData.h"
#include "AssetsModule.h"
#include "MapEntitiesModule.h"
#include "ObjectModule.h"
#include "TriggerModule.h"
#include "VariablesModule.h"
#include <QTemporaryDir>
#include "TriggerCommands.h"

#include "War3MapCore/CompatibilityProfile.h"
#include "War3MapCore/EditorSession.h"
#include "War3MapCore/MapArchiveSession.h"
#include "War3MapCore/VerifiedFile.h"
#include "War3MapCore/MapDocument.h"
#include "War3MapCore/Resources/ImportTable.h"
#include "War3MapCore/ObjectData/LniObjectCodec.h"
#include "War3MapCore/ObjectData/NativeObjectCodec.h"
#include "War3MapCore/ObjectData/ObjectImport.h"
#include "War3MapCore/ObjectData/StandardObjectCatalog.h"
#include "War3MapCore/ObjectData/ObjectFieldSchema.h"
#include "War3MapCore/Trigger/TriggerCodec.h"
#include "War3MapCore/Trigger/TriggerEditing.h"
#include "War3MapCore/Trigger/TriggerPresentation.h"
#include "War3MapCore/Trigger/UiCatalog.h"
#include "War3MapCore/Mpq/MpqWriter.h"
#include "War3MapCore/Text/TextUtil.h"
#include "War3MapCore/Game/GameDataSource.h"
#include "War3MapCore/Workspace.h"
#include "Icons/IconProvider.h"

#include <QAbstractItemView>
#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QCloseEvent>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QDockWidget>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QShortcut>
#include <QSizePolicy>
#include <QSplitter>
#include <QStackedWidget>
#include <QStandardItemModel>
#include <QStatusBar>
#include <QSortFilterProxyModel>
#include <QStyleOptionViewItem>
#include <QTableView>
#include <QTabWidget>
#include <QTextBrowser>
#include <QTimer>
#include <QTextDocument>
#include <QIcon>
#include <QPixmap>
#include <QToolBar>
#include <QTreeView>
#include <QUndoStack>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <fstream>
#include <optional>
#include <span>
#include <string_view>
#include <system_error>
#include <vector>

// 本机资源设置：Warcraft III 安装目录、扩展图标目录与触发器定义（UI 数据根）。

using namespace AppDetail;

void MainWindow::LoadUiDataRootFromSettings() {
    QSettings settings;
    const QString saved = settings.value(QStringLiteral("ui/dataRoot")).toString();
    if (saved.isEmpty()) {
        return;
    }
    const std::filesystem::path root = NormalizeUiDataRoot(
        std::filesystem::path(saved.toStdWString()));
    if (War3Map::Trigger::UiCatalog::IsGameRoot(root)) {
        // 填的是游戏目录：等于没有 YDWE，函数表用游戏自带的。设置清掉，F9 测试等直接读它的地方也就不会去游戏目录里找 YDWE。
        settings.setValue(QStringLiteral("ui/dataRoot"), QString());
        return;
    }
    if (!HasUiCatalogConfig(root)) {
        project_->unavailableUiDataRoot_ = root;
        AddDiagnostic(
            tr("警告"),
            tr("UI"),
            tr("UI_ROOT_SETTING_INVALID"),
            tr("设置里的 YDWE / KKWE 目录现在读不到函数表（找不到 ui\\config 或 share\\mpq\\config）：%1。"
               "请在“设置 → YDWE / 触发器定义目录…”中重新选择；没用到 YDWE / KKWE 的地图，也可以在那里选游戏目录，改用游戏自带的函数表。")
                .arg(QString::fromStdWString(root.wstring())));
        return;
    }
    project_->uiDataRoot_ = root;
    project_->unavailableUiDataRoot_.clear();
}

bool MainWindow::UseUiDataRoot(const std::filesystem::path& path) {
    // 仅本次会话生效，不写入 QSettings；外部根只读使用。
    const std::filesystem::path root = NormalizeUiDataRoot(path);
    if (!HasUiCatalogConfig(root)) return false;
    project_->uiDataRoot_ = root;
    project_->unavailableUiDataRoot_.clear();
    return true;
}

void MainWindow::LoadGameRootFromSettings() {
    QSettings settings;
    const QString saved = settings.value(QStringLiteral("war3/gameRoot")).toString();
    if (!saved.isEmpty()) {
        const std::filesystem::path root(saved.toStdWString());
        if (ApplyGameRoot(root, /*announce=*/false)) {
            // 额外图标目录（可选，YDWE 自带纹理回退）。
            const QString extraDir =
                settings.value(QStringLiteral("war3/extraIconDir")).toString();
            if (!extraDir.isEmpty()) {
                ApplyExtraIconDir(std::filesystem::path(extraDir.toStdWString()),
                                  /*persistSettings=*/true, /*announce=*/false);
            }
            return;
        }
    }
    // 首次启动或路径失效：提示（非强制，图标会优雅回退）。
    statusBar()->showMessage(
        tr("尚未设置 Warcraft III 路径：触发器将使用程序化图标。点“魔兽资源”可启用真实图标。"),
        10000);
}

void MainWindow::RefreshWorldEditStringsAfterGameRoot() {
    auto prefetched = War3Map::QtProject::TakeStartupGameData();
    if (!prefetched) {
        project_->RefreshWorldEditStrings();
        return;
    }
    // 预读时取的游戏目录与 UI 根必须就是现在生效的来源；否则丢掉，按原流程现读。
    if (prefetched->strings.gameRoot == project_->war3GameRoot_ && prefetched->strings.toolRoot == project_->UiToolRoot())
        War3Map::QtProject::StagePreparedProjectObjectCatalog(*project_, std::move(prefetched->catalog));
    project_->RefreshWorldEditStringsUsing(std::move(prefetched->strings));
}

bool MainWindow::ApplyGameRoot(const std::filesystem::path& war3Root, bool announce) {
    // 先校验。
    auto validation = War3Map::Game::GameDataSource::Validate(war3Root);
    if (!validation.Usable()) {
        if (announce) {
            QMessageBox::warning(
                this, tr("魔兽资源"),
                tr("所选目录不是有效的 Warcraft III 安装目录（需包含 war3.mpq 与 war3x.mpq）。\n\n%1")
                    .arg(QString::fromStdString(validation.Summary())));
        }
        return false;
    }
    // 函数表取自旧游戏目录时要跟着换：函数表和基础脚本不能来自两个游戏目录。重新载入会放弃没保存的触发器修改，先问。
    const bool followsGame = War3Map::Trigger::UiCatalog::IsGameRoot(project_->activeUiDataRoot_)
        && project_->activeUiDataRoot_ != war3Root;
    if (announce && followsGame && !project_->projectRoot_.empty() && !MayCloseMap(tr("更换游戏目录"))) {
        return false;
    }
    if (project_->iconProvider_ == nullptr) {
        project_->iconProvider_ = std::make_unique<War3Map::QtApp::IconProvider>();
    }
    if (!project_->iconProvider_->SetGameRoot(war3Root)) {
        if (announce) {
            QMessageBox::warning(this, tr("魔兽资源"),
                                 tr("无法挂载游戏 MPQ。"));
        }
        return false;
    }
    project_->war3GameRoot_ = war3Root;
    if (followsGame) {
        project_->activeUiDataRoot_ = project_->GameUiRoot();
    }
    {
        War3Map::QtCommon::DiagnosticTimingScope timing("game-root-strings-and-catalog");
        RefreshWorldEditStringsAfterGameRoot();
    }
    {
        War3Map::QtCommon::DiagnosticTimingScope timing("game-root-object-module");
        // 上一步换字符串表时目录已按新游戏目录载入；这里只复核，不再强制整读一遍（启动省约 1.2 秒）。
        objectsModule_->RefreshStandardCatalog(false);
    }
    {
        War3Map::QtCommon::DiagnosticTimingScope timing("game-root-entities");
        entitiesModule_->Refresh();
    }

    // SetGameRoot 会清空映射：按当前 Catalog 实际启用的层重新合并，不预设第三方库。
    War3Map::QtCommon::DiagnosticTimingScope iconTiming("game-root-icon-mappings");
    project_->RefreshUiIconMappings();
    iconTiming.Finish();

    // 持久化。
    QSettings settings;
    settings.setValue(QStringLiteral("war3/gameRoot"),
                      QString::fromStdWString(war3Root.wstring()));

    if (announce) {
        AddDiagnostic(tr("信息"), tr("游戏资源"), tr("GAME_ROOT_SET"),
                      tr("已挂载 Warcraft III 资源，分类图标映射 %1 项。")
                          .arg(project_->iconProvider_->CategoryCount()));
        statusBar()->showMessage(
            tr("已启用真实图标资源：%1")
                .arg(QString::fromStdWString(war3Root.wstring())), 8000);
        // 重载触发器以刷新图标；函数表要跟着游戏目录换、或者刚才还没有函数表时，整个重新载入。
        const bool waitingForTable = project_->triggerDocument_ == nullptr && !project_->GameUiRoot().empty();
        if (!project_->projectRoot_.empty() && (followsGame || waitingForTable)) {
            project_->LoadTriggers();
            UpdateExportAvailability();
        } else if (!project_->projectRoot_.empty() && project_->triggerDocument_ != nullptr) {
            triggersModule_->RefreshEditor();
        }
    }
    return true;
}

bool MainWindow::ApplyExtraIconDir(const std::filesystem::path& selected,
                                   bool persistSettings, bool announce) {
    if (selected.empty()) {
        return false;
    }
    project_->extraIconDir_ = selected;
    if (project_->iconProvider_ != nullptr) {
        project_->iconProvider_->SetExtraIconDir(project_->extraIconDir_);
    }
    if (persistSettings) {
        QSettings settings;
        settings.setValue(QStringLiteral("war3/extraIconDir"),
                          QString::fromStdWString(selected.wstring()));
    }

    // 不少用户会按提示把 YDWE / KKWE 安装目录填进“扩展资源目录”，而未单独设置“YDWE / 触发器定义目录”；
    // 若尚未配置 UI 数据根且所选目录本身包含完整有效的 UI Catalog，则同步采纳为 UI/YDWE 数据根，
    // 避免出现“新建地图能建出来，保存与 F9 测试却报未设置工具目录”的割裂。
    bool adoptedUiRoot = false;
    const bool uiSettingEmpty = !persistSettings
        || QSettings{}.value(QStringLiteral("ui/dataRoot")).toString().trimmed().isEmpty();
    if (project_->uiDataRoot_.empty() && uiSettingEmpty) {
        const std::filesystem::path candidate = NormalizeUiDataRoot(selected);
        if (HasUiCatalogConfig(candidate) && War3Map::Trigger::UiCatalog::Load(candidate).Succeeded()) {
            project_->uiDataRoot_ = candidate;
            project_->unavailableUiDataRoot_.clear();
            adoptedUiRoot = true;
            if (persistSettings) {
                QSettings settings;
                settings.setValue(QStringLiteral("ui/dataRoot"),
                                  QString::fromStdWString(candidate.wstring()));
            }
            if (!project_->projectRoot_.empty() && project_->triggerDocument_ == nullptr) {
                project_->activeUiDataRoot_ = candidate;
                project_->LoadTriggers();
                UpdateExportAvailability();
            }
            if (announce) {
                AddDiagnostic(
                    tr("信息"), tr("UI"), tr("UI_ROOT_SET"),
                    tr("所选目录包含完整触发器与脚本定义，已同时设为 YDWE / 触发器定义目录（仅读）：%1")
                        .arg(QString::fromStdWString(candidate.wstring())));
            }
        }
    }

    project_->RefreshWorldEditStrings();
    project_->RefreshUiIconMappings();
    if (announce) {
        const QString display = QString::fromStdWString(selected.wstring());
        AddDiagnostic(
            tr("信息"), tr("游戏资源"), tr("EXTRA_ICON_DIR_SET"),
            tr("已设置额外图标目录：%1").arg(display));
        statusBar()->showMessage(
            adoptedUiRoot
                ? tr("已设置额外图标目录，并同步启用 YDWE / 触发器定义目录：%1").arg(display)
                : tr("已设置额外图标目录：%1").arg(display),
            8000);
        if (!project_->projectRoot_.empty() && project_->triggerDocument_ != nullptr) {
            triggersModule_->RefreshEditor();
        }
    }
    return adoptedUiRoot;
}

void MainWindow::SelectExtraIconDir() {
    const QString selected = QFileDialog::getExistingDirectory(
        this,
        tr("选择额外图标目录（如 YDWE 安装目录）"),
        project_->extraIconDir_.empty()
            ? QString()
            : QString::fromStdWString(project_->extraIconDir_.wstring()),
        QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
    if (selected.isEmpty()) {
        return;
    }
    ApplyExtraIconDir(std::filesystem::path(selected.toStdWString()),
                      /*persistSettings=*/true, /*announce=*/true);
}

void MainWindow::SelectGameRoot() {
    const QString start = project_->war3GameRoot_.empty()
        ? QString()
        : QString::fromStdWString(project_->war3GameRoot_.wstring());
    const QString selected = QFileDialog::getExistingDirectory(
        this, tr("选择 Warcraft III 安装目录"), start,
        QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
    if (selected.isEmpty()) {
        return;
    }
    ApplyGameRoot(std::filesystem::path(selected.toStdWString()), /*announce=*/true);
}

namespace {
// 一批诊断里的第一个错误，给对话框用；全部内容在底部诊断里。
QString FirstErrorText(const std::vector<War3Map::Diagnostic>& diagnostics) {
    const auto found = std::find_if(diagnostics.begin(), diagnostics.end(),
        [](const auto& diagnostic) { return diagnostic.severity == War3Map::DiagnosticSeverity::Error; });
    if (found == diagnostics.end()) return {};
    return QString::fromStdString(std::string(War3Map::Text::HeadUtf8(found->message, 600)));
}
} // namespace

void MainWindow::SelectUiDataRoot() {
    const std::filesystem::path suggested = project_->ResolveUiDataRoot();
    const QString selected = QFileDialog::getExistingDirectory(
        this,
        tr("选择 YDWE / KKWE 或 UI 数据目录"),
        suggested.empty()
            ? QString::fromStdWString(project_->projectRoot_.parent_path().wstring())
            : QString::fromStdWString(suggested.wstring()),
        QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
    if (selected.isEmpty()) {
        return;
    }
    std::filesystem::path externalRoot = NormalizeUiDataRoot(
        std::filesystem::path(selected.toStdWString()));
    // 选游戏目录就是不用 YDWE：函数表改用游戏自带的，设置里不留 YDWE 目录。
    const bool useGame = War3Map::Trigger::UiCatalog::IsGameRoot(externalRoot);
    if (useGame) {
        std::error_code error;
        if (project_->war3GameRoot_.empty()
            || !std::filesystem::equivalent(externalRoot, project_->war3GameRoot_, error) || error) {
            QMessageBox::information(this, tr("YDWE / 触发器定义目录"),
                tr("所选的是游戏目录。要用游戏自带的函数表，请先在“设置 → Warcraft III 安装目录…”中把游戏目录设成它，再在这里选一次。"));
            return;
        }
    } else {
        const auto roots = War3Map::Trigger::UiCatalog::UiRootsNear(externalRoot);
        if (roots.size() != 1) {
            QStringList names;
            for (const auto& root : roots) names << QDir::toNativeSeparators(QString::fromStdWString(root.wstring()));
            AddDiagnostic(
                tr("错误"), tr("UI"), tr("UI_NO_CONFIG"),
                (roots.empty() ? tr("所选目录里没有触发器函数库（找不到 ui\\config 或 share\\mpq\\config），没有切换：%1")
                               : tr("所选目录里不止一份触发器函数库，没有切换：%1"))
                    .arg(QString::fromStdWString(externalRoot.wstring())));
            QMessageBox::warning(
                this,
                roots.empty() ? tr("没有找到函数库") : tr("不止一份函数库"),
                roots.empty() ? tr("这个目录里没有 YDWE 或 KKWE 的触发器函数库。\n"
                                   "请选它们的安装目录，也就是里面直接有 ui 或 share 文件夹的那一层。")
                              : tr("这个目录里有几份函数库，请选其中一个：\n%1").arg(names.join(QLatin1Char('\n'))));
            return;
        }
        externalRoot = roots.front();
    }

    // 在询问用户是否放弃当前修改之前先完整解析候选 Catalog。
    // 仅有 config 文件不代表层路径、编码与定义都可用。
    auto validatedCatalog = War3Map::Trigger::UiCatalog::Load(externalRoot);
    if (!validatedCatalog.Succeeded()) {
        for (const auto& diagnostic : validatedCatalog.diagnostics) {
            AddDiagnostic(
                DiagnosticLevel(diagnostic.severity),
                Utf8(diagnostic.subsystem),
                Utf8(diagnostic.code),
                Utf8(diagnostic.message));
        }
        QMessageBox::warning(
            this,
            tr("函数库读不出来"),
            tr("这份函数库有问题，没有换过去：\n%1").arg(FirstErrorText(validatedCatalog.diagnostics)));
        return;
    }

    // 已打开项目时，切库前必须让候选 Catalog 真正解析当前 WTG/WCT。
    // config 自身可解析并不代表它包含地图正在引用的所有可选函数定义。
    // 读当前来源（保存后就是刚写出的地图），按切换后重载的同一函数库层序解析，
    // 已安装并启用的函数库（不写进 config）也算在内。
    if (!project_->projectRoot_.empty()) {
        const auto source = project_->ReadTriggerSource();
        if (source.Succeeded() && source.value && source.value->present) {
            auto parsed = project_->ParseTriggersWithUiRoot(externalRoot, source.value->wtg, source.value->wct);
            if (!parsed.Succeeded()) {
                for (const auto& diagnostic : parsed.diagnostics) {
                    AddDiagnostic(
                        DiagnosticLevel(diagnostic.severity),
                        Utf8(diagnostic.subsystem),
                        Utf8(diagnostic.code),
                        Utf8(diagnostic.message));
                }
                QMessageBox::warning(
                    this,
                    tr("函数库里缺这张图用到的函数"),
                    tr("用这份函数库读不出这张图的触发器，没有换过去：\n%1\n\n"
                       "请选做这张图时用的 YDWE / KKWE，或者在它的函数库里打开缺的那个库。")
                        .arg(FirstErrorText(parsed.diagnostics)));
                return;
            }
        }
    }
    if (!MayCloseMap(tr("重载 UI 数据"))) {
        return;
    }

    // 只记录并直接使用用户选定的外部根；绝不复制或覆盖其中文件。
    project_->uiDataRoot_ = useGame ? std::filesystem::path{} : externalRoot;
    project_->unavailableUiDataRoot_.clear();
    project_->activeUiDataRoot_ = externalRoot;
    QSettings settings;
    settings.setValue(
        QStringLiteral("ui/dataRoot"),
        QString::fromStdWString(project_->uiDataRoot_.wstring()));
    AddDiagnostic(
        tr("信息"), tr("UI"), tr("UI_ROOT_SET"),
        useGame ? tr("已改用游戏自带的函数表：%1").arg(QString::fromStdWString(externalRoot.wstring()))
                : tr("已换成这份触发器函数库（只读，不会改动里面的文件）：%1")
                      .arg(QString::fromStdWString(externalRoot.wstring())));
    if (!project_->projectRoot_.empty()) {
        project_->LoadTriggers();
        UpdateExportAvailability();
        ActivateModule("triggers");
    } else {
        statusBar()->showMessage(useGame ? tr("已改用游戏自带的函数表。") : tr("已设置触发器函数库目录。"), 8000);
    }
}
