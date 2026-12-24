#include "MainWindow.h"
#include "EditorPlugins.h"

#include "WorldModule.h"
#include "WorldViewport.h"

#include "../QtCommon/PluginEditorSettings.h"
#include "War3MapCore/MapData/WarVKMapSettings.h"
#include "War3MapCore/PluginEntries.h"
#include "War3MapCore/Plugins/HookChain.h"
#include "War3MapCore/Plugins/WarVKPackageCommands.h"
#include "War3MapCore/Render/TerrainPicking.h"
#include "War3MapCore/Services/MapTestWorkspace.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QSettings>
#include <QThread>

using War3Map::QtApp::WarVKLiveLinkController;

void MainWindow::RegisterFirstPartyMapTestHooks() {
    namespace Plugins = War3Map::Plugins;
    // 只登记清单里声明了、这一版也开放的 hook；包不在、入口关掉、安全模式第一级（停用底层改动）时不挂。
    const auto package = Plugins::FindInstalledPluginPackage(Plugins::kWarVKPluginId);
    if (package && Plugins::PluginEntriesShown(Plugins::kWarVKPluginId) && !War3Map::QtApp::PluginSafeModeUnsafe())
        for (const auto& hook : package->hooks) {
            if (hook.target != "mapTest.prepare") continue;
            if (const auto open = Plugins::CheckHookDeclaration(hook, Plugins::kWarVKPluginId); !open.Succeeded()) {
                project_->AddDiagnostics(open.diagnostics);
                continue;
            }
            // 联动只给作者自己按的测试（且勾了联动），或明确要求只准备联动测试的调用：配对在启动前生成，
            // 管道名经启动器（或调用方）的环境变量交给游戏。作者的测试配对失败不挡测试，只记一条警告。
            auto step = [this](War3Map::QtApp::MapTestPrepareContext& context) -> War3Map::Status {
                QSettings settings;
                if (context.match) return War3Map::Status::Ok(); // 联动只连得上一个游戏
                if (!context.prepareOnly && !(context.interactive && War3Map::QtCommon::PluginSettingBool(settings,
                        War3Map::QtCommon::PluginSettingsFullKey(Plugins::kWarVKPluginId, Plugins::WarVKSettings::kLiveLink), false)))
                    return War3Map::Status::Ok();
                auto pairing = War3Map::Services::CreateWarVKLiveLinkPairing();
                if (!pairing.Succeeded() || !pairing.value) {
                    for (const auto& diagnostic : pairing.diagnostics)
                        project_->AddDiagnostic(tr("警告"), tr("WarVK 联动"), QString::fromStdString(diagnostic.code),
                            QString::fromStdString(diagnostic.message));
                    return War3Map::Status::Ok();
                }
                WarVKPreparedLink prepared{std::move(*pairing.value), 0};
                // 这一局确实开了联动时，点光以联动为准：测试副本不建（由联动建），避免游戏里建两遍。设置类指令照写。
                if (!context.luaMap)
                    if (const auto warvk = project_->QueryWarVKMapSettings(); warvk.Succeeded() && warvk.value)
                        prepared.omittedObjects = warvk.value->pointLights.size();
                context.environment.insert(context.environment.end(), prepared.pairing.environment.begin(), prepared.pairing.environment.end());
                context.statusNotes.push_back("WarVK 联动" + (prepared.omittedObjects
                    ? "（副本不建 " + std::to_string(prepared.omittedObjects) + " 盏点光）" : std::string()));
                warvkPrepared_ = std::move(prepared);
                return War3Map::Status::Ok();
            };
            const auto problem = [this](std::string code, std::string message) {
                project_->AddDiagnostic(tr("警告"), tr("插件"), QString::fromStdString(code), QString::fromStdString(message));
            };
            const auto added = mapTestPrepare_.AddStep(
                {std::string(Plugins::kWarVKPluginId), hook.target, hook.reason, hook.mode, hook.priority},
                War3Map::QtApp::GuardMapTestPrepareStep(std::string(Plugins::kWarVKPluginId), true, std::move(step), problem));
            if (!added.Succeeded()) project_->AddDiagnostics(added.diagnostics);
        }
}

void MainWindow::StartWarVKLiveLink(std::wstring pipeName, std::size_t omittedObjects) {
    warvkLiveLink_.reset();
    SyncWarVKClipPlanes();
    // 只发这张地图的设置：编辑器里换了地图后，旧游戏不再收到别的地图的设置。
    const auto source = project_->sourceArchivePath_;
    auto settings = [this, source]() -> War3Map::Result<War3Map::Services::WarVKLiveLinkMapState> {
        if (project_->sourceArchivePath_ != source)
            return War3Map::Result<War3Map::Services::WarVKLiveLinkMapState>::Failure("WarVK.LiveLink", "WARVK_LIVELINK_MAP_CHANGED",
                "编辑器里已换成别的地图。");
        const auto current = project_->QueryWarVKMapSettings();
        if (!current.Succeeded() || !current.value) return {std::nullopt, current.diagnostics};
        // 命令文字由 WarVK 包里的 Lua 生成，和存图初始化同一份。
        return War3Map::Plugins::WarVKPackageCommandSet(*current.value);
    };
    // 视口镜头换成魔兽字段；没打开世界页、还没有完成帧或换了地图时不发。
    auto camera = [this, source]() -> std::optional<War3Map::Services::WarVKLiveLinkCamera> {
        auto* viewport = worldModule_ ? worldModule_->Viewport() : nullptr;
        if (project_->sourceArchivePath_ != source || !viewport || !viewport->RendererReady()) return std::nullopt;
        const auto lens = viewport->CompletedViewLens();
        if (!lens.Succeeded() || !lens.value) return std::nullopt;
        const auto current = viewport->Camera();
        War3Map::Services::WarVKLiveLinkEditorView view;
        view.targetX = current.targetX; view.targetY = current.targetY; view.targetZ = current.targetZ;
        view.distance = current.distance; view.yawRadians = current.yawRadians; view.pitchRadians = current.pitchRadians;
        view.horizontalFieldOfView = lens.value->horizontalFieldOfView; view.aspect = lens.value->aspect;
        view.nearZ = lens.value->nearZ; view.farZ = lens.value->farZ;
        std::optional<double> ground;
        if (const auto* edits = project_->MapEdits())
            if (const auto terrain = edits->Terrain())
                if (const auto height = War3Map::Render::SampleTerrainHeight(*terrain, view.targetX, view.targetY)) ground = *height;
        War3Map::Services::WarVKLiveLinkCameraLimits limits;
        if (const auto settings = project_->QueryWarVKMapSettings(); settings.Succeeded() && settings.value && settings.value->cameraLimits) {
            limits.maxDistance = settings.value->cameraLimits->maxDistance;
            limits.nearClip = settings.value->cameraLimits->nearClip;
        }
        auto converted = War3Map::Services::WarVKLiveLinkCameraFromEditor(view, ground, limits);
        if (!converted.Succeeded() || !converted.value) return std::nullopt;
        return *converted.value;
    };
    auto started = WarVKLiveLinkController::Start(std::move(pipeName), std::move(settings), std::move(camera), omittedObjects);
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
    if (worldModule_)
        connect(worldModule_, &War3Map::Modules::WorldModule::ViewportCameraChanged, link, &WarVKLiveLinkController::CameraChanged);
    connect(link, &WarVKLiveLinkController::Problem, this, [this](const QString& code, const QString& message) {
        project_->AddDiagnostic(tr("警告"), tr("WarVK 联动"), code, message);
    });
    connect(link, &WarVKLiveLinkController::StatusChanged, this, [this, link](const QString& text) {
        statusLiveLink_->setText(text);
        statusLiveLink_->setToolTip(link->EndReason());
        SyncWarVKClipPlanes();
    });
    connect(link, &WarVKLiveLinkController::GameCameraChanged, this, [this] { SyncWarVKClipPlanes(); });
    statusLiveLink_->setText(link->StatusText());
    statusLiveLink_->setToolTip(QString());
    statusLiveLink_->show();
}

void MainWindow::EndWarVKLiveLink() {
    if (warvkLiveLink_) warvkLiveLink_->GameEnded();
    SyncWarVKClipPlanes();
}

void MainWindow::SyncWarVKClipPlanes() {
    auto* viewport = worldModule_ ? worldModule_->Viewport() : nullptr;
    if (!viewport) return;
    std::optional<std::array<double, 2>> planes;
    if (warvkLiveLink_ && warvkLiveLink_->CurrentState() == WarVKLiveLinkController::State::Linked)
        if (const auto& game = warvkLiveLink_->GameCamera()) {
            // 先用这一帧投影矩阵里的近/远面（地图改过镜头近裁剪面时也对）；矩阵给不出时才用镜头字段。
            planes = War3Map::Services::WarVKLiveLinkClipPlanes(*game);
            if (!planes) planes = std::array<double, 2>{game->camera.nearZ, game->camera.farZ};
        }
    viewport->SetGameClipPlanes(planes);
}

void MainWindow::ReleaseLiveLinkPreparedFiles() {
    auto files = std::move(liveLinkPreparedFiles_);
    liveLinkPreparedFiles_.reset();
    if (!files) return;
    // 清理按创建时的目录/文件身份核对（大图要算 SHA），放在工作线程；游戏还开着副本时删不掉的保留并报告。
    const auto result = std::make_shared<War3Map::Status>();
    auto* worker = QThread::create([files, result] {
        try {
            *result = files->Cleanup(true);
        } catch (...) {
            *result = War3Map::Status::Failure("Map.Test", "MAP_TEST_CLEANUP_EXCEPTION", "联动测试副本清理未能完成，未确认的文件已保留。");
        }
    });
    connect(worker, &QThread::finished, this, [this, result] { project_->AddDiagnostics(result->diagnostics); });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start(QThread::LowPriority);
}

QString MainWindow::LiveLinkPreparedBusy() const {
    if (!liveLinkPreparedFiles_ || !warvkLiveLink_
        || warvkLiveLink_->CurrentState() != WarVKLiveLinkController::State::Linked) return {};
    return tr("上一次准备的 WarVK 联动测试游戏还连着，请先退出那局游戏再测试。");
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
        {"batches_in_flight", static_cast<double>(status.batchesInFlight)},
        // 这一局测试副本没有建、交给联动建的点光数。
        {"omitted_objects", static_cast<double>(warvkLiveLink_->OmittedObjects())}};
    if (!warvkLiveLink_->EndReason().isEmpty()) result.insert("end_reason", warvkLiveLink_->EndReason());
    // 发出的镜头与游戏回传的实际镜头同一组字段名，便于逐项对照。
    const auto cameraFields = [](const War3Map::Services::WarVKLiveLinkCamera& c) {
        return QJsonObject{{"target_x", c.targetX}, {"target_y", c.targetY}, {"z_offset", c.zOffset}, {"rotation", c.rotation},
            {"angle_of_attack", c.angleOfAttack}, {"target_distance", c.targetDistance}, {"roll", c.roll},
            {"field_of_view", c.fieldOfView}, {"far_z", c.farZ}, {"near_z", c.nearZ}};
    };
    // 编辑器最近一次发出的视口镜头（已换成魔兽字段；aspect 是编辑器视口的宽高比）。
    if (const auto& sent = warvkLiveLink_->SentCamera()) {
        auto fields = cameraFields(*sent);
        fields.insert("aspect", sent->aspect);
        result.insert("sent_camera", fields);
    }
    // 游戏回传的实际镜头与矩阵：W1 验收时与编辑器视口比较，定下换算公式。
    if (const auto& game = warvkLiveLink_->GameCamera()) {
        const auto numbers = [](const auto& values) {
            QJsonArray array;
            for (const double value : values) array.append(value);
            return array;
        };
        auto fields = cameraFields(game->camera);
        fields.insert("target_z", game->targetZ);
        fields.insert("width", game->width); fields.insert("height", game->height);
        fields.insert("viewport", numbers(game->viewport));
        fields.insert("view", numbers(game->view)); fields.insert("projection", numbers(game->projection));
        result.insert("game_camera", fields);
    }
    return result;
}
