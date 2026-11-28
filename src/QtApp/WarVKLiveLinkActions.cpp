#include "MainWindow.h"

#include "War3MapCore/MapData/WarVKMapSettings.h"

#include <QJsonObject>
#include <QLabel>

using War3Map::QtApp::WarVKLiveLinkController;

void MainWindow::StartWarVKLiveLink(std::wstring pipeName) {
    warvkLiveLink_.reset();
    // 只发这张地图的设置：编辑器里换了地图后，旧游戏不再收到别的地图的设置。
    const auto source = project_->sourceArchivePath_;
    auto settings = [this, source]() -> War3Map::Result<std::vector<std::string>> {
        if (project_->sourceArchivePath_ != source)
            return War3Map::Result<std::vector<std::string>>::Failure("WarVK.LiveLink", "WARVK_LIVELINK_MAP_CHANGED",
                "编辑器里已换成别的地图。");
        const auto current = project_->QueryWarVKMapSettings();
        if (!current.Succeeded() || !current.value) return {std::nullopt, current.diagnostics};
        return War3Map::MapData::WarVKInitCommands(*current.value);
    };
    auto started = WarVKLiveLinkController::Start(std::move(pipeName), std::move(settings));
    if (!started.Succeeded() || !started.value) {
        for (const auto& diagnostic : started.diagnostics)
            project_->AddDiagnostic(tr("警告"), tr("WarVK 联动"), QString::fromStdString(diagnostic.code),
                QString::fromStdString(diagnostic.message));
        statusLiveLink_->hide();
        return;
    }
    warvkLiveLink_ = std::move(*started.value);
    auto* link = warvkLiveLink_.get();
    // WarVK 设置存在地图成员里，改动经导入表发布；与上次发出的相同时不发。
    connect(project_.get(), &War3Map::QtProject::EditorProject::ImportsChanged, link, &WarVKLiveLinkController::SettingsChanged);
    connect(link, &WarVKLiveLinkController::Problem, this, [this](const QString& code, const QString& message) {
        project_->AddDiagnostic(tr("警告"), tr("WarVK 联动"), code, message);
    });
    connect(link, &WarVKLiveLinkController::StatusChanged, this, [this, link](const QString& text) {
        statusLiveLink_->setText(text);
        statusLiveLink_->setToolTip(link->EndReason());
    });
    statusLiveLink_->setText(link->StatusText());
    statusLiveLink_->setToolTip(QString());
    statusLiveLink_->show();
}

void MainWindow::EndWarVKLiveLink() {
    if (warvkLiveLink_) warvkLiveLink_->GameEnded();
}

QJsonObject MainWindow::WarVKLiveLinkStatusJson() const {
    if (!warvkLiveLink_) return {{"enabled", false}};
    const auto status = warvkLiveLink_->ClientStatus();
    const auto state = warvkLiveLink_->CurrentState();
    QJsonObject result{{"enabled", true},
        {"state", state == WarVKLiveLinkController::State::Linked ? "linked"
            : state == WarVKLiveLinkController::State::Waiting ? "waiting" : "ended"},
        {"game_pid", static_cast<double>(status.gamePid)}, {"map_epoch", static_cast<double>(status.mapEpoch)},
        {"pending_entries", static_cast<double>(status.pendingEntries)},
        {"batches_in_flight", static_cast<double>(status.batchesInFlight)}};
    if (!warvkLiveLink_->EndReason().isEmpty()) result.insert("end_reason", warvkLiveLink_->EndReason());
    return result;
}
