#include "MainWindow.h"
#include "MapFileWatch.h"
#include "RecoveryPoints.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSettings>
#include <QSizePolicy>
#include <QStatusBar>
#include <QToolBar>

#include <utility>

namespace {
QString PathText(const std::filesystem::path& path) {
    return QString::fromStdWString(path.wstring());
}

QString Utf8Text(const std::string& text) {
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}
}

void MainWindow::SetupProjectNotices() {
    if (projectNoticeBar_) return;

    projectNoticeBar_ = new QToolBar(tr("工程通知"), this);
    projectNoticeBar_->setObjectName("projectNoticeBar");
    projectNoticeBar_->setMovable(false);
    projectNoticeBar_->setFloatable(false);
    projectNoticeBar_->setContextMenuPolicy(Qt::PreventContextMenu);
    auto* content = new QWidget(projectNoticeBar_);
    content->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto* layout = new QHBoxLayout(content);
    layout->setContentsMargins(12, 3, 10, 3);
    layout->setSpacing(8);
    projectNoticeText_ = new QLabel(content);
    projectNoticeText_->setObjectName("projectNoticeText");
    projectNoticeText_->setMinimumWidth(0);
    projectNoticeText_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    projectNoticeText_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    projectNoticeAction_ = new QPushButton(content);
    projectNoticeAction_->setObjectName("projectNoticeAction");
    projectNoticeDismiss_ = new QPushButton(tr("稍后"), content);
    projectNoticeDismiss_->setObjectName("projectNoticeDismiss");
    layout->addWidget(projectNoticeText_, 1);
    layout->addWidget(projectNoticeAction_);
    projectNoticeForget_ = new QPushButton(tr("不用了"), content);
    projectNoticeForget_->setObjectName("projectNoticeForget");
    layout->addWidget(projectNoticeDismiss_);
    layout->addWidget(projectNoticeForget_);
    projectNoticeBar_->addWidget(content);
    addToolBarBreak(Qt::TopToolBarArea);
    addToolBar(Qt::TopToolBarArea, projectNoticeBar_);
    projectNoticeBar_->hide();

    connect(project_.get(), &War3Map::QtProject::EditorProject::SourceStateChanged,
        this, &MainWindow::UpdateProjectNotice);
    SetupMapFileWatch();
    connect(projectNoticeAction_, &QPushButton::clicked, this, [this] {
        if (ShowsMapFileNotice()) {
            (void)ReloadMap(false);
            return;
        }
        if (project_->sourceChangeSuspected_ || project_->recoveryNoticePath_.empty()) {
            CheckProjectSources();
            return;
        }
        // 打开入口先完成全部格式检查，再询问已有修改的处理方式。
        // 不自动重载，不删除恢复文件，也不绕过取消/保存保护。
        const auto path = project_->recoveryNoticePath_;
        if (OpenEditorProjectPath(path)) {
            project_->recoveryNoticePath_.clear();
            recoveryFailure_.clear();
        } else {
            // 失败原因留在提示条上，按钮保留可以再试；恢复文件不动。
            recoveryFailure_ = lastProjectOpenFailure_.isEmpty() ? tr("原因见错误列表") : lastProjectOpenFailure_;
        }
        UpdateProjectNotice();
    });
    connect(projectNoticeDismiss_, &QPushButton::clicked, this, [this] {
        if (ShowsMapFileNotice()) {
            mapNoticeDismissed_ = true;
            UpdateProjectNotice();
            return;
        }
        if (!project_->sourceChangeSuspected_ && !project_->recoveryNoticePath_.empty()) {
            project_->recoveryNoticePath_.clear();
            recoveryFailure_.clear();
        }
        project_->projectNoticeDismissed_ = true;
        UpdateProjectNotice();
    });
    connect(projectNoticeForget_, &QPushButton::clicked, this, [this] {
        // 只是不再提示，文件照样放满三十天，从“恢复编辑…”还能打开。
        QSettings settings;
        auto forgotten = settings.value("project/forgottenRecovery").toStringList();
        forgotten.removeIf([](const QString& path) { return !QFileInfo::exists(path); });
        forgotten << PathText(std::exchange(project_->recoveryNoticePath_, {}));
        settings.setValue("project/forgottenRecovery", forgotten);
        recoveryFailure_.clear();
        UpdateProjectNotice();
        ShowRecoveryNotice(); // 还有别的窗口留下的，接着问
    });
}

void MainWindow::ResetProjectWatch() {
    project_->ResetProjectWatch();
}

void MainWindow::RefreshProjectWatch() {
    project_->RefreshProjectWatch();
}

bool MainWindow::CheckProjectSources() {
    const auto result = project_->CheckProjectSources();
    for (const auto& diagnostic : result.diagnostics)
        AddDiagnostic(tr("警告"), tr("来源"), Utf8Text(diagnostic.code), Utf8Text(diagnostic.message));
    statusBar()->showMessage(result.Succeeded() ? tr("来源检查通过")
        : tr("来源检查未通过 · 当前编辑已保留"), 5000);
    return result.Succeeded();
}

QString MainWindow::RecoveryToOffer() const {
    const QSettings settings;
    return War3Map::QtProject::RecoveryPointToOffer(War3Map::QtProject::RecoveryFolder(),
        settings.value("project/latestRecovery").toString(), settings.value("project/forgottenRecovery").toStringList());
}

void MainWindow::ShowRecoveryNotice() {
    // 无界面验证不能读取或修改使用者的持久恢复状态。
    if (startupMode_ != StartupMode::Normal || !projectNoticeBar_) return;
    const auto point = RecoveryToOffer();
    if (point.isEmpty()) return;
    project_->recoveryNoticePath_ = std::filesystem::path(point.toStdWString());
    project_->projectNoticeDismissed_ = false;
    recoveryFailure_.clear();
    UpdateProjectNotice();
}

bool MainWindow::ShowsMapFileNotice() const {
    return !mapNoticeDismissed_ && project_->mapFileWatch_->State() != War3Map::SourceFileState::Opened
        && (!project_->sourceChangeSuspected_ || project_->projectNoticeDismissed_);
}

void MainWindow::UpdateProjectNotice() {
    if (!projectNoticeBar_) return;
    const bool mapFile = ShowsMapFileNotice();
    if (project_->projectNoticeDismissed_ && !mapFile) {
        projectNoticeBar_->hide();
        return;
    }
    QString text;
    QString detail;
    const bool gone = mapFile && project_->mapFileWatch_->State() == War3Map::SourceFileState::Missing;
    projectNoticeAction_->setVisible(!gone);
    projectNoticeDismiss_->setText(gone ? tr("知道了") : tr("稍后"));
    projectNoticeForget_->setVisible(!mapFile && !project_->sourceChangeSuspected_ && !project_->recoveryNoticePath_.empty());
    if (mapFile) {
        detail = PathText(project_->sourceArchivePath_);
        if (gone) {
            text = project_->archiveSession_ ? tr("地图文件不在原来的地方了 · 内容都还在，保存时会重新写一份") : tr("地图文件不在原来的地方了");
        } else {
            const auto reason = mapReloadFailure_.isEmpty() ? WhyKeepMap() : tr("重新载入没有成功：%1").arg(mapReloadFailure_);
            text = reason.isEmpty() ? tr("地图被别的程序改过") : tr("地图被别的程序改过 · %1").arg(reason);
            projectNoticeAction_->setText(mapReloadFailure_.isEmpty() ? tr("重新载入") : tr("再试一次"));
        }
    } else if (project_->sourceChangeSuspected_) {
        text = project_->sourceChangeConfirmed_ ? tr("来源检查未通过 · 当前编辑已保留")
                                     : tr("源文件可能已变化 · 当前编辑已保留");
        detail = tr("检查地图、工作区及工程文件是否仍与打开时的快照一致。检查不会重载或丢弃编辑。");
        projectNoticeAction_->setText(tr("检查来源"));
    } else if (!project_->recoveryNoticePath_.empty()) {
        detail = PathText(project_->recoveryNoticePath_);
        text = recoveryFailure_.isEmpty() ? tr("可恢复工程 · %1 · %2").arg(War3Map::QtProject::RecoveryPointTitle(detail),
                                                QFileInfo(detail).lastModified().toString(QStringLiteral("MM-dd HH:mm")))
                                          : tr("恢复失败 · %1").arg(recoveryFailure_);
        projectNoticeAction_->setText(tr("恢复编辑"));
    } else if (project_->projectWatchLimited_) {
        text = tr("部分路径未实时监测 · 保存前仍会完整检查");
        detail = tr("实时观察最多 2048 个路径；部分路径可能不存在或系统未接受观察请求。保存前仍检查完整来源。");
        projectNoticeAction_->setText(tr("检查来源"));
    } else {
        projectNoticeBar_->hide();
        return;
    }
    projectNoticeText_->setText(text);
    projectNoticeText_->setToolTip(detail);
    projectNoticeText_->setAccessibleName(text);
    projectNoticeAction_->setToolTip(detail);
    projectNoticeBar_->show();
}
