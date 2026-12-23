#include "MainWindow.h"

#include "WorldModule.h"
#include "WorldSelectionPresenter.h"
#include "WorldAnimationPlayer.h"
#include "WorldViewport.h"
#include "WorldScreenshotEncoder.h"

#include <QDir>
#include <QJsonArray>
#include <QSaveFile>

#include <QApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QJsonDocument>
#include <QLabel>
#include <QMouseEvent>
#include <QPointingDevice>
#include <QScreen>
#include <QToolButton>
#include <QTimer>
#include <QTextStream>

#include <algorithm>
#include <cmath>
#include <map>
#include <numbers>

// 无界面世界交互探针：窗口放在桌面可见范围之外、不抢焦点，只向本进程控件发送 Qt 合成事件，
// 不产生系统级鼠标键盘输入。用于在真实大地图副本上复现播放、点选、框选与镜头旋转。

namespace {

void Pump(int milliseconds) {
    QEventLoop loop;
    QTimer::singleShot(milliseconds, &loop, &QEventLoop::quit);
    loop.exec();
}

void SendMouse(QWidget& widget, QEvent::Type type, QPointF point, Qt::MouseButton button,
    Qt::MouseButtons buttons, Qt::KeyboardModifiers modifiers) {
    QMouseEvent event(type, point, widget.mapToGlobal(point), button, buttons, modifiers);
    QApplication::sendEvent(&widget, &event);
}

QString ButtonState(QWidget& page, const char* name) {
    auto* button = page.findChild<QAbstractButton*>(QString::fromLatin1(name));
    return button ? QStringLiteral("%1=%2").arg(QString::fromLatin1(name), button->isEnabled() ? "on" : "off")
                  : QStringLiteral("%1=missing").arg(QString::fromLatin1(name));
}

} // namespace

void MainWindow::SetWorldStaticModelsOnly(bool enabled) {
    if (worldModule_) worldModule_->SetStaticModelsOnly(enabled);
}

void MainWindow::PreviewWarVKLighting(float hours) {
    if (!worldModule_) return;
    worldModule_->SetWarVKLighting(true, false);
    worldModule_->SetWarVKLightingHours(hours);
}

bool MainWindow::ProbeWorldInteraction(int seconds, QStringList& log, bool passive, int readyTimeoutSeconds,
    const std::filesystem::path& captureOutput, bool frameOnly, bool modelListOnly, const QString& focusHostKey,
    std::optional<std::uint32_t> sequenceIndex, std::optional<std::uint64_t> elapsedMs, std::optional<std::uint64_t> globalMs,
    std::vector<double> cameraTarget, std::optional<float> warvkLightingHours,
    std::optional<std::int32_t> warvkShadows, std::vector<std::string> warvkCommands,
    std::optional<std::uint32_t> warvkShadowResolution, bool hidePathingHelpers) {
    log << QStringLiteral("world-probe-actual-qt-platform=%1").arg(QApplication::platformName());
    if (frameOnly && (passive || captureOutput.empty() || seconds != 0)) {
        log << QStringLiteral("world-probe-frame-only=refused-conflicting-or-missing-output");
        return false;
    }
    if (modelListOnly && (passive || frameOnly || captureOutput.empty() || seconds != 0)) {
        log << QStringLiteral("world-probe-model-list-only=refused-conflicting-or-missing-output");
        return false;
    }
    if (!focusHostKey.isEmpty() && (!frameOnly || passive || modelListOnly || captureOutput.empty())) return false;
    const bool clockRequested = sequenceIndex || elapsedMs || globalMs;
    if (clockRequested && (!sequenceIndex || !elapsedMs || !globalMs || focusHostKey.isEmpty()
        || !frameOnly || passive || modelListOnly || captureOutput.empty())) return false;
    QString captureDirectory;
    bool captureWritten = false;
    if (!captureOutput.empty()) {
        std::error_code error;
        // 每次验收一个新目录；拒绝覆盖任何先前证据，也不为父路径创建目录。
        if (passive || !std::filesystem::create_directory(captureOutput, error) || error) {
            log << QStringLiteral("world-capture-output=refused-existing-or-invalid-directory");
            return false;
        }
        captureDirectory = QString::fromStdWString(captureOutput.wstring());
    }
    if (!worldModule_) { log << QStringLiteral("world-module=missing"); return false; }
    setAttribute(Qt::WA_ShowWithoutActivating);
    setWindowFlag(Qt::WindowDoesNotAcceptFocus);
    resize(1600, 1000);
    QRect screens;
    for (const auto* screen : QApplication::screens()) screens = screens.united(screen->geometry());
    if (screens.isEmpty()) { log << QStringLiteral("world-probe-outcome=no-screen-geometry"); return false; }
    // 使用当前所有显示器的外接矩形，固定负坐标未必真的在多显示器桌面之外。
    move(screens.left() - width() - 256, screens.top() - height() - 256);
    show();
    if (warvkLightingHours) {
        // 只在本进程打开预览并定在给定时刻，不写设置；后端不支持时照旧显示并在元数据里记明。
        worldModule_->SetWarVKLighting(true, false);
        worldModule_->SetWarVKLightingHours(*warvkLightingHours);
        // 阴影开关与分辨率不跟作者设置走：默认开、与游戏相同，只按探针参数改。
        worldModule_->SetWarVKSunShadowsEnabled(true, false);
        (void)worldModule_->SetWarVKShadowResolution(warvkShadowResolution.value_or(0u), false);
        if (warvkShadows) worldModule_->SetWarVKSunShadows(*warvkShadows >= 0, static_cast<std::uint32_t>(std::max(*warvkShadows, 0)));
        if (!warvkCommands.empty()) worldModule_->SetWarVKExtraCommands(std::move(warvkCommands));
    } else {
        // 探针截图不跟作者设置走：没要光照时关掉，和光照默认关时的结果一致。
        worldModule_->SetWarVKLighting(false, false);
    }
    ActivateModule("world");
    auto* page = worldModule_->Widget();
    auto* viewport = worldModule_->Viewport();
    if (!page || !viewport) { log << QStringLiteral("world-viewport=missing"); return false; }
    // 工具栏随世界页一起建，所以在建页之后设；场景加载时按开关决定画不画辅助。
    if (hidePathingHelpers) {
        if (!worldModule_->SetPathingHelpersShown(false)) {
            log << QStringLiteral("world-probe-pathing-helpers=unavailable"); return false;
        }
        log << QStringLiteral("world-probe-pathing-helpers=hidden");
    }
    const auto modelStatus = [&] {
        auto* label = page->findChild<QLabel*>(QStringLiteral("worldModelStatus"));
        return label ? label->text() : QStringLiteral("model-status-missing");
    };
    const auto writeCapture = [&](War3Map::Render::CapturedFrameRgba frame, QJsonObject probe) {
        auto input = War3Map::Modules::MakeWorldScreenshotEncodeInput(std::move(frame));
        input.metadata.insert("probe", std::move(probe));
        War3Map::Modules::WorldScreenshotEncoder encoder;
        if (!encoder.Submit(std::move(input))) {
            log << QStringLiteral("world-capture-encoder=refused"); return false;
        }
        auto encoded = encoder.Finish();
        if (!encoded || !encoded->Succeeded()) {
            log << QStringLiteral("world-capture-encoder=%1")
                .arg(encoded ? encoded->diagnostic : QStringLiteral("no-result"));
            return false;
        }
        const auto write = [&](const char* name, const QByteArray& bytes) {
            QSaveFile file(QDir(captureDirectory).filePath(QString::fromLatin1(name)));
            file.setDirectWriteFallback(false);
            return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
        };
        if (!write("world.png", encoded->png)
            || !write("world.json", QJsonDocument(encoded->metadata).toJson(QJsonDocument::Indented))) {
            log << QStringLiteral("world-capture-write=failed; incomplete-evidence-retained"); return false;
        }
        log << QStringLiteral("world-capture-written=%1; rgba-source=renderer-completed-frame").arg(captureDirectory);
        return true;
    };
    const auto recentMetrics = [&]() {
        QJsonArray rows;
        const auto index = viewport->ReadFrameMetrics(0);
        if (!index.Succeeded() || !index.value) return rows;
        const auto latest = index.value->page.latestFrame;
        const auto page = viewport->ReadFrameMetrics(latest > 8 ? latest - 8 : 0);
        if (!page.Succeeded() || !page.value) return rows;
        for (const auto& metric : page.value->records) {
            if (rows.size() == 8) break;
            const auto& frame = metric.completed;
            rows.append(QJsonObject{{"flags", static_cast<int>(metric.flags)},
                {"result", metric.result}, {"present_result", metric.presentResult},
                {"frame_number", QString::number(frame.view.frameCount)},
                {"surface_epoch", QString::number(frame.view.surfaceEpoch)},
                {"scene_epoch", QString::number(frame.view.sceneEpoch)},
                {"view_epoch", QString::number(frame.view.viewEpoch)},
                {"animation_scene_version", QString::number(frame.skin.sceneVersion)},
                {"animation_content_version", QString::number(frame.skin.contentVersion)}});
        }
        return rows;
    };
    const auto snapshot = [&](const QString& tag) {
        const auto frame = viewport->AnimationTarget();
        log << QStringLiteral("[%1] renderer=%2 failed=%3 anim=%4 content=%5 timer=%6 %7 %8 | status=%9 | model=%10 | hover=%11 | selection=%12")
            .arg(tag).arg(viewport->RendererReady()).arg(viewport->RendererFailed()).arg(viewport->HasAnimationScene())
            .arg(frame ? QString::number(frame->contentVersion) : QStringLiteral("-")).arg(viewport->FrameTimerActive())
            .arg(ButtonState(*page, "worldAnimationPlay"), ButtonState(*page, "worldAnimationPause"),
                viewport->StatusText(), modelStatus(), viewport->HoverText(), viewport->SelectionText());
        QElapsedTimer diagnosticTimer; diagnosticTimer.start();
        auto diagnostic = worldModule_->PlaybackDiagnosticSnapshot();
        diagnostic.insert("modelDiagnostics", worldModule_->ModelDiagnosticProgressSnapshot());
        diagnostic.insert("diagnosticCaptureElapsedMs", diagnosticTimer.nsecsElapsed() / 1000000.0);
        diagnostic.insert("tag", tag);
        diagnostic.insert("passive", passive);
        diagnostic.insert("visible_acceptance", false);
        diagnostic.insert("viewport_physical_width", viewport->MeasurementPhysicalSize().width());
        diagnostic.insert("viewport_physical_height", viewport->MeasurementPhysicalSize().height());
        diagnostic.insert("viewport_dpr", viewport->devicePixelRatioF());
        diagnostic.insert("camera", viewport->SaveCamera());
        diagnostic.insert("frame_metrics", recentMetrics());
        const auto stateLine = QStringLiteral("world-playback-state=")
            + QString::fromUtf8(QJsonDocument(diagnostic).toJson(QJsonDocument::Compact));
        // 长加载/失败也即时落到调用者stdout，进程异常退出不会丢掉全部现场。
        QTextStream progress(stdout);
        progress.setEncoding(QStringConverter::Utf8);
        progress << stateLine << '\n';
        progress.flush();
    };

    QElapsedTimer clock; clock.start();
    const auto completedEmptyModelScene = [&] {
        const auto* player = worldModule_->AnimationPlayer();
        // 空指针本身不是成功：只有当前地图/修订已完成模型捕获才允许纯地形截图。
        return worldModule_->TerrainOnlySceneReady() && player && !player->Ready()
            && !player->Busy() && !player->InstancesBusy() && !player->Scene() && !player->Frame()
            && !viewport->AnimationTarget() && !viewport->HasAnimationScene();
    };
    const auto serviceReady = [&] {
        const auto* player = worldModule_->AnimationPlayer();
        if (!viewport->RendererReady() || viewport->VertexCount() == 0 || !player) return false;
        if (warvkLightingHours && !worldModule_->WarVKLightingSettled()) return false;
        if (modelListOnly) return worldModule_->ModelDiagnosticsReady();
        return player->Ready() || (frameOnly && (completedEmptyModelScene() || worldModule_->StaticModelSceneReady()));
    };
    snapshot(QStringLiteral("loading-start"));
    qint64 nextStatusMs = 5000;
    while (clock.elapsed() < static_cast<qint64>(readyTimeoutSeconds) * 1000 && !serviceReady()) {
        Pump(250);
        if (clock.elapsed() >= nextStatusMs) {
            snapshot(QStringLiteral("loading@%1ms").arg(clock.elapsed()));
            nextStatusMs = clock.elapsed() + 5000;
        }
        if (viewport->RendererFailed() || worldModule_->TerrainLoadFailed() || worldModule_->ModelLoadFailed()) break;
    }
    snapshot(QStringLiteral("ready@%1ms").arg(clock.elapsed()));
    if (!serviceReady()) {
        log << (worldModule_->TerrainLoadFailed() ? QStringLiteral("world-probe-outcome=terrain-load-failed")
            : worldModule_->ModelLoadFailed() ? QStringLiteral("world-probe-outcome=model-load-failed")
            : QStringLiteral("world-probe-outcome=player-not-ready; retained-picture-is-not-playback"));
        return false;
    }

    QJsonObject clockReceipt;
    if (!focusHostKey.isEmpty()) {
        const auto scene = worldModule_->AnimationPlayer()->Scene();
        if (!scene) {
            log << QStringLiteral("world-focus=refused-empty-model-scene");
            return false;
        }
        const War3Map::Render::AnimationInstanceSpec* target = nullptr;
        std::size_t targetIndex = 0;
        for (std::size_t i = 0; i < scene->specs.size(); ++i) if (QString::fromStdString(scene->specs[i].hostKey) == focusHostKey) {
            if (target) { log << QStringLiteral("world-focus=refused-ambiguous-host-key"); return false; }
            target = &scene->specs[i]; targetIndex = i;
        }
        if (!target) { log << QStringLiteral("world-focus=refused-missing-host-key"); return false; }
        auto camera = viewport->SaveCamera();
        camera["x"] = target->model.position[0]; camera["y"] = target->model.position[1];
        camera["z"] = target->model.position[2]; camera["distance"] = 900;
        if (!viewport->RestoreCamera(camera)) return false;
        Pump(250);
        log << QStringLiteral("world-focus-host-key=%1; selection=false").arg(focusHostKey);
        if (clockRequested) {
            auto* player = worldModule_->AnimationPlayer();
            player->SetPlaying(false);
            QElapsedTimer pause; pause.start();
            while (pause.elapsed() < 2000 && (player->Busy() || player->InstancesBusy() || player->Playing())) Pump(20);
            if (player->Scene() != scene || player->Busy() || player->InstancesBusy() || player->Playing()
                || targetIndex >= scene->sequences.size() || *sequenceIndex >= scene->sequences[targetIndex].size()) {
                log << QStringLiteral("world-clock=refused-stale-owner-or-sequence"); return false;
            }
            War3Map::Render::AnimationEdit edit;
            edit.identity = target->identity; edit.sequenceIndex = *sequenceIndex;
            edit.elapsedMs = *elapsedMs; edit.globalMs = *globalMs; edit.playing = false;
            player->EditMany({edit});
            const auto accepted = [&] {
                const auto frame = player->Frame();
                return player->Scene() == scene && frame && frame == viewport->AnimationTarget()
                    && !player->Busy() && !player->InstancesBusy() && !player->Playing()
                    && frame->sceneVersion == scene->sceneVersion && frame->documentRevision == scene->documentRevision
                    && targetIndex < frame->states.size() && frame->states[targetIndex].identity == target->identity
                    && frame->states[targetIndex].sequenceIndex == *sequenceIndex
                    && frame->states[targetIndex].elapsedMs == *elapsedMs && frame->states[targetIndex].globalMs == *globalMs
                    && !frame->states[targetIndex].playing;
            };
            QElapsedTimer editWait; editWait.start();
            while (editWait.elapsed() < 5000 && !accepted()) Pump(20);
            if (!accepted()) { log << QStringLiteral("world-clock=refused-target-clock-not-accepted"); return false; }
            clockReceipt = {{"hostKey", focusHostKey}, {"identity", QString::number(target->identity.value)},
                {"identityGeneration", QString::number(target->identity.generation)},
                {"requestIndex", static_cast<double>(targetIndex)},
                {"sequenceIndex", static_cast<double>(*sequenceIndex)}, {"elapsedMs", QString::number(*elapsedMs)},
                {"globalMs", QString::number(*globalMs)}, {"playing", false}, {"accepted", true},
                {"acceptedContentVersion", QString::number(player->Frame()->contentVersion)}};
            log << QStringLiteral("world-clock=accepted; sequence=%1; elapsed=%2; global=%3")
                .arg(*sequenceIndex).arg(*elapsedMs).arg(*globalMs);
        }
    }
    if (cameraTarget.size() >= 4) {
        // 显示问题常与镜头位置有关：按给定目标点和距离取景，再等新视野的那一帧被接受。
        auto camera = viewport->SaveCamera();
        camera["x"] = cameraTarget[0]; camera["y"] = cameraTarget[1];
        camera["z"] = cameraTarget[2]; camera["distance"] = cameraTarget[3];
        if (cameraTarget.size() > 4) camera["pitch"] = cameraTarget[4] * std::numbers::pi / 180.0;
        if (cameraTarget.size() > 5) camera["yaw"] = cameraTarget[5] * std::numbers::pi / 180.0;
        if (!viewport->RestoreCamera(camera)) { log << QStringLiteral("world-camera=refused"); return false; }
        Pump(1500);
        const auto* player = worldModule_->AnimationPlayer();
        QElapsedTimer settle; settle.start();
        while (settle.elapsed() < 10000 && player && (player->Busy() || player->InstancesBusy())) Pump(50);
        log << QStringLiteral("world-camera=%1,%2,%3,%4").arg(cameraTarget[0]).arg(cameraTarget[1])
            .arg(cameraTarget[2]).arg(cameraTarget[3]);
        snapshot(QStringLiteral("camera-set"));
    }

    if (modelListOnly) {
        // 独立显式模式：生产诊断窗口的实际绑定视图；不产生选择/定位或GPU签收。
        auto* player = worldModule_->AnimationPlayer();
        player->SetPlaying(false);
        QElapsedTimer settle; settle.start();
        while (settle.elapsed() < 2000 && (player->Busy() || player->InstancesBusy() || player->Playing())) Pump(20);
        if (player->Busy() || player->InstancesBusy() || player->Playing()) {
            log << QStringLiteral("world-model-list-only=refused-unsettled-animation"); return false;
        }
        QElapsedTimer captureTimer; captureTimer.start();
        auto capture = worldModule_->CaptureModelDiagnosticsView();
        if (!capture.Succeeded() || !capture.value) {
            log << QStringLiteral("world-model-list-only=refused-stale-or-unready-binding"); return false;
        }
        capture.value->binding.insert("widgetCaptureElapsedMs", captureTimer.nsecsElapsed() / 1000000.0);
        const auto imagePath = QDir(captureDirectory).filePath(QStringLiteral("model-list.png"));
        QSaveFile image(imagePath); image.setDirectWriteFallback(false);
        if (!image.open(QIODevice::WriteOnly) || !capture.value->image.save(&image, "PNG") || !image.commit()) {
            log << QStringLiteral("world-model-list-only=image-publication-failed"); return false;
        }
        const auto write = [&](const char* name, const QByteArray& bytes) {
            QSaveFile file(QDir(captureDirectory).filePath(QString::fromLatin1(name)));
            file.setDirectWriteFallback(false);
            return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
        };
        if (!write("model-list.json", QJsonDocument(capture.value->binding).toJson(QJsonDocument::Indented))
            || !write("model-list.txt", capture.value->exportText.toUtf8())) {
            log << QStringLiteral("world-model-list-only=metadata-publication-failed"); return false;
        }
        snapshot(QStringLiteral("model-list-only-end"));
        log << QStringLiteral("world-probe-outcome=model-list-widget-captured; interaction=false; gpu-proof=false; author-visible-acceptance=false");
        return true;
    }

    if (frameOnly) {
        // 独立GPU读回证据；不执行点击、不授予选择圈或前台可见签收。
        // 岸边浪花在后台另外准备：等它挂上、播一会儿铺开了再拍；没有浪花或读不出来时不等。
        if (worldModule_->ShoreWaveState()["waves"].toInt() > 0) {
            const auto shore = [&](const char* key) { return worldModule_->ShoreWaveState()[QLatin1String(key)].toBool(); };
            QElapsedTimer shoreWait; shoreWait.start();
            while (shoreWait.elapsed() < 10000 && !shore("failed") && !shore("submitted")) Pump(50);
            if (shore("submitted")) Pump(4000);
            log << QStringLiteral("world-shore-waves=%1")
                .arg(QString::fromUtf8(QJsonDocument(worldModule_->ShoreWaveState()).toJson(QJsonDocument::Compact)));
        }
        auto* player = worldModule_->AnimationPlayer();
        player->SetPlaying(false);
        QElapsedTimer pauseWait; pauseWait.start();
        while (pauseWait.elapsed() < 2000 && (player->Busy() || player->InstancesBusy() || player->Playing())) Pump(20);
        const auto stableFrame = viewport->AnimationTarget();
        const auto stableScene = player->Scene();
        const auto revision = viewport->DocumentRevision();
        const bool terrainOnly = completedEmptyModelScene();
        // 探针要求的静态模型场景同样没有动画帧；截图只绑定渲染完成帧与文档修订。
        const bool staticOnly = worldModule_->StaticModelSceneReady();
        const bool noAnimation = terrainOnly || staticOnly;
        Pump(50);
        if ((!noAnimation && (!stableFrame || !stableScene))
            || (terrainOnly && !completedEmptyModelScene())
            || (staticOnly && !worldModule_->StaticModelSceneReady())
            || player->Busy() || player->InstancesBusy() || player->Playing()
            || player->Frame() != stableFrame || viewport->AnimationTarget() != stableFrame
            || player->Scene() != stableScene || viewport->DocumentRevision() != revision
            || (!noAnimation && (stableFrame->sceneVersion != stableScene->sceneVersion
                || stableFrame->documentRevision != stableScene->documentRevision))) {
            log << QStringLiteral("world-frame-only=refused-unstable-animation"); return false;
        }
        if (clockRequested) {
            const auto request = clockReceipt["requestIndex"].toInt(-1);
            if (request < 0 || static_cast<std::size_t>(request) >= stableFrame->states.size()) return false;
            const auto& state = stableFrame->states[static_cast<std::size_t>(request)];
            if (QString::number(state.identity.value) != clockReceipt["identity"].toString()
                || QString::number(state.identity.generation) != clockReceipt["identityGeneration"].toString()
                || state.sequenceIndex != *sequenceIndex || state.elapsedMs != *elapsedMs
                || state.globalMs != *globalMs || state.playing) {
                log << QStringLiteral("world-clock=refused-capture-clock-changed"); return false;
            }
            clockReceipt["capturedContentVersion"] = QString::number(stableFrame->contentVersion);
            clockReceipt["capturedSceneVersion"] = QString::number(stableFrame->sceneVersion);
            clockReceipt["capturedDocumentRevision"] = QString::number(stableFrame->documentRevision);
        }
        const auto sourceStable = [&] {
            return viewport->AnimationTarget() == stableFrame && player->Frame() == stableFrame && player->Scene() == stableScene
                && !player->Busy() && !player->InstancesBusy() && !player->Playing() && viewport->DocumentRevision() == revision
                && (!terrainOnly || completedEmptyModelScene())
                && (!staticOnly || worldModule_->StaticModelSceneReady());
        };
        const QJsonObject noModelLayer{{"applicable", false},
            {"reason", staticOnly ? "static-model-scene" : "completed-empty-model-scene"}};
        const auto capturePrem = [&](const War3Map::Render::CapturedFrameRgba& captured) {
            return noAnimation ? War3Map::Result<QJsonObject>::Success(noModelLayer)
                : worldModule_->ModelPremCaptureSnapshot(captured);
        };
        const auto captureBug = [&](const War3Map::Render::CapturedFrameRgba& captured) {
            return noAnimation ? War3Map::Result<QJsonObject>::Success(noModelLayer)
                : worldModule_->ModelBugPlaceholderCaptureSnapshot(captured);
        };
        auto frame = viewport->CaptureCompletedFrame(revision, War3Map::Render::kMaximumFrameCaptureBytes);
        War3Map::Result<QJsonObject> premCapture, bugCapture;
        if (frame.Succeeded() && frame.value) {
            premCapture = capturePrem(*frame.value);
            bugCapture = captureBug(*frame.value);
        }
        QElapsedTimer completionWait; completionWait.start();
        while (sourceStable() && completionWait.elapsed() < 5000 && (!frame.Succeeded() || !frame.value
            || !premCapture.Succeeded() || !premCapture.value || !bugCapture.Succeeded() || !bugCapture.value)) {
            Pump(250); // 有界等待实际层完成，保持同一父包；不把CPU提交即视为已绘制。
            if (!sourceStable()) break;
            frame = viewport->CaptureCompletedFrame(revision, War3Map::Render::kMaximumFrameCaptureBytes);
            if (frame.Succeeded() && frame.value) {
                premCapture = capturePrem(*frame.value);
                bugCapture = captureBug(*frame.value);
            }
        }
        if (!sourceStable()) { log << QStringLiteral("world-frame-only=refused-completion-wait-source-changed"); return false; }
        if (!frame.Succeeded() || !frame.value) {
            for (const auto& diagnostic : frame.diagnostics)
                log << QStringLiteral("world-frame-only-refused=%1; %2")
                    .arg(QString::fromStdString(diagnostic.code), QString::fromStdString(diagnostic.message));
            return false;
        }
        if (!premCapture.Succeeded() || !premCapture.value) {
            for (const auto& diagnostic : premCapture.diagnostics)
                log << QStringLiteral("world-prem-capture-refused=%1; %2")
                    .arg(QString::fromStdString(diagnostic.code), QString::fromStdString(diagnostic.message));
            return false;
        }
        if (frame.value->animation != stableFrame || !sourceStable()) {
            log << QStringLiteral("world-frame-only=refused-capture-source-changed"); return false;
        }
        const auto metrics = recentMetrics();
        QJsonObject capturedMetric;
        for (const auto& row : metrics) {
            const auto metric = row.toObject();
            const auto flags = static_cast<std::uint32_t>(metric["flags"].toInt());
            if (metric["frame_number"].toString().toULongLong() == frame.value->view.identity.frameCount
                && metric["result"].toInt() == 0
                && (flags & (WAR3_RENDER_FRAME_METRICS_DRAW_COMPLETED | WAR3_RENDER_FRAME_METRICS_UPLOAD_VALID
                    | WAR3_RENDER_FRAME_METRICS_READBACK)) == (WAR3_RENDER_FRAME_METRICS_DRAW_COMPLETED
                    | WAR3_RENDER_FRAME_METRICS_UPLOAD_VALID | WAR3_RENDER_FRAME_METRICS_READBACK)
                && metric["animation_scene_version"].toString().toULongLong() == (stableFrame ? stableFrame->sceneVersion : 0)
                && metric["animation_content_version"].toString().toULongLong() == (stableFrame ? stableFrame->contentVersion : 0)
                && metric["surface_epoch"].toString().toULongLong() == frame.value->view.identity.surfaceEpoch
                && metric["scene_epoch"].toString().toULongLong() == frame.value->view.identity.sceneEpoch
                && metric["view_epoch"].toString().toULongLong() == frame.value->view.identity.viewEpoch) capturedMetric = metric;
        }
        if (capturedMetric.isEmpty()) {
            log << QStringLiteral("world-frame-only=refused-no-same-readback-metric"); return false;
        }
        QJsonObject context{{"mode", "frame-only"}, {"selection_acceptance", false},
            {"author_visible_acceptance", false}, {"input_kind", "owned-widget-no-interaction"},
            {"model_scene", staticOnly ? "static" : terrainOnly ? "completed-empty" : "animated"},
            {"stable_animation_content_version", stableFrame ? QJsonValue(QString::number(stableFrame->contentVersion)) : QJsonValue::Null},
            {"frame_metrics", metrics}, {"capture_frame_metrics", capturedMetric}};
        if (!bugCapture.Succeeded() || !bugCapture.value) {
            for (const auto& diagnostic : bugCapture.diagnostics)
                log << QStringLiteral("world-placeholder-capture-refused=%1; %2")
                    .arg(QString::fromStdString(diagnostic.code), QString::fromStdString(diagnostic.message));
            return false;
        }
        context["bug_placeholders"] = *bugCapture.value;
        context["prem_preview"] = *premCapture.value;
        context["terrain_only"] = worldModule_->TerrainOnlySceneDiagnosticSnapshot();
        context["map_binding"] = worldModule_->ModelDiagnosticProgressSnapshot()["binding"];
        if (!focusHostKey.isEmpty()) context["focused_host_key"] = focusHostKey;
        if (clockRequested) context["requested_accepted_animation_clock"] = clockReceipt;
        if (warvkLightingHours) {
            if (!worldModule_->WarVKLightingSettled()) {
                log << QStringLiteral("world-warvk-lighting=refused-unsettled"); return false;
            }
            // 阴影事实按帧号对上截图：等插件发布到截图这一帧或之后（设置序号不变）的事实，最多 3 秒；GPU 时间晚一两帧才有。
            const auto capturedFrame = frame.value->view.identity.frameCount;
            QElapsedTimer shadowWait; shadowWait.start();
            for (auto status = viewport->SunShadowStatus(); viewport->SunShadowsRevision() && shadowWait.elapsed() < 3000
                && (!status || status->frameCount < capturedFrame); status = viewport->SunShadowStatus()) Pump(50);
            for (auto status = viewport->PointLightStatus(); viewport->PointLightsRevision() && shadowWait.elapsed() < 3000
                && (!status || status->frameCount < capturedFrame); status = viewport->PointLightStatus()) Pump(50);
            const auto lighting = worldModule_->WarVKLightingSnapshot();
            context["warvk_lighting"] = lighting;
            context["warvk_sun_shadows_captured_frame"] = QString::number(capturedFrame);
            // GPU 时间：截图后同一镜头重交 24 次（每次画一帧），逐帧收太阳投射物与接收端、立方阴影投射物的时间（按帧号去重）；
            // 立方阴影另记该帧的投射物 draw 次数。
            QJsonArray shadowTimings, pointTimings;
            if (viewport->SunShadowsRevision() || viewport->PointLightsRevision()) {
                std::uint64_t lastFrame = 0, lastPointFrame = 0;
                QElapsedTimer timingWait; timingWait.start();
                for (int redraw = 0; redraw < 24 && timingWait.elapsed() < 8000; ++redraw) {
                    (void)viewport->SetCamera(viewport->Camera(), revision);
                    Pump(40);
                    if (const auto status = viewport->SunShadowStatus(); status && status->frameCount > lastFrame
                        && (status->flags & WAR3_RENDER_SUN_SHADOWS_GPU_TIME)) {
                        lastFrame = status->frameCount;
                        shadowTimings.append(QJsonArray{QString::number(status->frameCount),
                            static_cast<double>(status->casterGpuNs), static_cast<double>(status->receiverGpuNs)});
                    }
                    if (const auto status = viewport->PointLightStatus(); status && status->frameCount > lastPointFrame
                        && (status->flags & WAR3_RENDER_POINT_LIGHTS_GPU_TIME)) {
                        lastPointFrame = status->frameCount;
                        pointTimings.append(QJsonArray{QString::number(status->frameCount),
                            static_cast<double>(status->casterGpuNs), static_cast<int>(status->casterDrawCount)});
                    }
                }
            }
            context["warvk_sun_shadow_gpu_samples"] = shadowTimings;
            context["warvk_point_shadow_gpu_samples"] = pointTimings;
            log << QStringLiteral("world-warvk-lighting=") + QString::fromUtf8(QJsonDocument(lighting).toJson(QJsonDocument::Compact));
        }
        if (!writeCapture(std::move(*frame.value), std::move(context))) return false;
        snapshot(QStringLiteral("frame-only-end"));
        log << QStringLiteral("world-probe-outcome=frame-only-completed; interaction=false; selection-acceptance=false; author-visible-acceptance=false");
        return true;
    }

    // 持续播放：每 5 秒记录一次，观察是否停住。
    clock.restart();
    std::uint64_t lastContent = 0; int stalls = 0;
    while (clock.elapsed() < static_cast<qint64>(seconds) * 1000) {
        const auto remaining = static_cast<qint64>(seconds) * 1000 - clock.elapsed();
        if (remaining <= 0) break;
        Pump(static_cast<int>(std::min<qint64>(5000, remaining)));
        const auto frame = viewport->AnimationTarget();
        const auto content = frame ? frame->contentVersion : 0;
        if (content == lastContent) ++stalls;
        lastContent = content;
        snapshot(QStringLiteral("play@%1s").arg(clock.elapsed() / 1000));
    }
    log << QStringLiteral("play-stalled-samples=%1").arg(stalls);
    if (passive) {
        snapshot(QStringLiteral("passive-end"));
        log << QStringLiteral("world-probe-outcome=diagnostic-completed; interaction=false; visible-acceptance=false");
        return serviceReady();
    }

    // 镜头拉近到第一个可选实例附近，再逐个单击其投影中心。
    int clickHits = 0, clickTried = 0;
    std::optional<std::uint32_t> clickedRequest;
    int clickedSignal = -1;
    // 单击信号直接带来源请求编号，不再经点选表下标转换。
    QObject::connect(viewport, &War3Map::Modules::WorldViewport::RequestClicked, page, [&](int request, int) {
        log << QStringLiteral("  signal RequestClicked %1").arg(request);
        clickedSignal = request;
        clickedRequest.reset();
        const auto* currentPlayer = worldModule_->AnimationPlayer();
        const auto scene = currentPlayer ? currentPlayer->Scene() : nullptr;
        if (request >= 0 && scene && static_cast<std::size_t>(request) < scene->specs.size()) {
            clickedRequest = static_cast<std::uint32_t>(request);
            log << QStringLiteral("  click-source request=%1 host=%2")
                .arg(request).arg(QString::fromStdString(scene->specs[static_cast<std::size_t>(request)].hostKey));
        }
        if (request >= 0) ++clickHits;
    });
    // 选取圈附加层的准备/提交结果（失败原因只在这里报出）。
    auto* selectionPresenter = worldModule_->findChild<War3Map::Modules::WorldSelectionPresenter*>();
    if (auto* presenter = selectionPresenter) {
        QObject::connect(presenter, &War3Map::Modules::WorldSelectionPresenter::Message, page, [&](const QString& text) {
            log << QStringLiteral("  selection-circle %1").arg(text);
        });
    } else log << QStringLiteral("selection-circle presenter=missing");
    int boxSignals = 0, boxCount = 0;
    QObject::connect(viewport, &War3Map::Modules::WorldViewport::RequestsBoxSelected, page, [&](const QVector<int>& requests, int) {
        ++boxSignals; boxCount = requests.size();
    });
    // 渲染实例下标会随裁剪改变；保留来源请求，再从每次接受的Picking重新定位。
    auto* player = worldModule_->AnimationPlayer();
    const auto targetScene = player ? player->Scene() : nullptr;
    if (!targetScene) { log << QStringLiteral("world-probe-outcome=no-target-scene"); return false; }
    const auto describe = [&](std::uint32_t request) {
        const auto& spec = targetScene->specs[request];
        const auto& circle = spec.model.selection;
        return QStringLiteral("request=%1 host=%2 model=%3 circle-known=%4 circle-scale=%5")
            .arg(request).arg(QString::fromStdString(spec.hostKey), QString::fromStdString(spec.model.modelPath))
            .arg(circle && circle->circleScaleKnown)
            .arg(circle ? QString::number(circle->circleScale, 'g', 9) : QStringLiteral("absent"));
    };
    // 保留旧抽样110的元数据回执；不根据没有圈层的结果反推dummy或零尺寸。
    if (const auto picking = player->Picking(); picking && picking->instanceRequests.size() > 110) {
        const auto request = picking->instanceRequests[110];
        if (request < targetScene->specs.size())
            log << QStringLiteral("world-probe-legacy-target=110; %1").arg(describe(request));
    }
    std::vector<std::uint32_t> eligible;
    for (std::uint32_t request = 0; request < targetScene->specs.size(); ++request) {
        const auto& circle = targetScene->specs[request].model.selection;
        if (circle && circle->circleScaleKnown && std::isfinite(circle->circleScale)
            && circle->circleScale > 0 && std::isfinite(circle->circleHeight)) eligible.push_back(request);
    }
    std::vector<std::uint32_t> targets;
    const auto total = viewport->ModelInstanceCount();
    for (std::size_t index = 0; index < eligible.size() && targets.size() < 10;
        index += std::max<std::size_t>(1, eligible.size() / 10)) targets.push_back(eligible[index]);
    log << QStringLiteral("instances=%1 click-targets=%2 positive-circle-requests=%3")
        .arg(total).arg(targets.size()).arg(eligible.size());
    const auto resolve = [&](std::uint32_t request) -> std::optional<std::uint32_t> {
        const auto scene = player->Scene();
        const auto picking = player->Picking();
        if (!scene || !picking || scene->generation != targetScene->generation
            || scene->sceneVersion != targetScene->sceneVersion || request >= scene->specs.size()
            || scene->specs[request].hostKey != targetScene->specs[request].hostKey) return std::nullopt;
        for (std::uint32_t index = 0; index < picking->instanceRequests.size(); ++index)
            if (picking->instanceRequests[index] == request && viewport->SelectableInstancePosition(index)) return index;
        return std::nullopt;
    };
    for (const auto request : targets) {
        const auto position = targetScene->specs[request].model.position;
        log << QStringLiteral("world-probe-target %1").arg(describe(request));
        auto camera = viewport->SaveCamera();
        camera["x"] = position[0]; camera["y"] = position[1]; camera["z"] = position[2]; camera["distance"] = 900;
        (void)viewport->RestoreCamera(camera);
        Pump(1200);
        const auto resolved = resolve(request);
        if (!resolved) { log << QStringLiteral("request %1 not selectable after camera").arg(request); continue; }
        const auto target = *resolved;
        const auto projected = viewport->ProjectedSelectableInstances(100000);
        const auto found = std::find_if(projected.begin(), projected.end(), [&](const auto& item) { return item.first == target; });
        if (found == projected.end()) { log << QStringLiteral("target %1 not projected").arg(target); continue; }
        ++clickTried;
        const auto point = found->second + QPointF(0, -12); // 稍高于脚底中心，落在模型身体上
        SendMouse(*viewport, QEvent::MouseMove, point, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        Pump(150);
        if (resolve(request) != target) { log << QStringLiteral("request %1 remapped before click").arg(request); continue; }
        clickedRequest.reset();
        SendMouse(*viewport, QEvent::MouseButtonPress, point, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        log << QStringLiteral("  on-press hover=%1").arg(viewport->HoverText());
        SendMouse(*viewport, QEvent::MouseButtonRelease, point, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        log << QStringLiteral("  on-release hover=%1").arg(viewport->HoverText());
        Pump(100);
        log << QStringLiteral("  after-100ms hover=%1").arg(viewport->HoverText());
        Pump(1700);
        log << QStringLiteral("click target=%1 at=(%2,%3) selected=%4 | hover=%5 | selection=%6")
            .arg(target).arg(point.x(), 0, 'f', 1).arg(point.y(), 0, 'f', 1)
            .arg(viewport->SelectedInstance() ? QString::number(*viewport->SelectedInstance()) : QStringLiteral("none"))
            .arg(viewport->HoverText(), viewport->SelectionText());
        const auto selected = viewport->SelectedInstance();
        const auto currentTarget = resolve(request);
        const auto selectedFrame = viewport->AnimationTarget();
        if (const auto picking = player->Picking(); selected && picking && *selected < picking->instanceRequests.size()) {
            const auto selectedRequest = picking->instanceRequests[*selected];
            const auto scene = player->Scene();
            log << QStringLiteral("world-probe-selected instance=%1 request=%2 host=%3 target-request=%4 same-target=%5")
                .arg(*selected).arg(selectedRequest)
                .arg(scene && selectedRequest < scene->specs.size()
                    ? QString::fromStdString(scene->specs[selectedRequest].hostKey) : QStringLiteral("invalid"))
                .arg(request).arg(currentTarget && selected == currentTarget);
        }
        // 动画裁剪会正常重排渲染下标；真实点击与当前选择必须仍绑定同一来源请求。
        if (!captureDirectory.isEmpty() && !captureWritten && selectionPresenter
            && clickedRequest == request && currentTarget && selected == currentTarget && selectedFrame) {
            auto frame = viewport->CaptureCompletedFrame(viewport->DocumentRevision(),
                War3Map::Render::kMaximumFrameCaptureBytes);
            if (!frame.Succeeded() || !frame.value) {
                for (const auto& diagnostic : frame.diagnostics)
                    log << QStringLiteral("world-capture-refused=%1; %2")
                        .arg(QString::fromStdString(diagnostic.code), QString::fromStdString(diagnostic.message));
                continue;
            }
            if (frame.value->animation != selectedFrame || viewport->SelectedInstance() != selected
                || resolve(request) != selected) {
                log << QStringLiteral("world-capture-refused=selection-source-or-frame-changed");
                continue;
            }
            const auto circleId = selectionPresenter->LayerId();
            log << QStringLiteral("world-capture-context circle-id=%1 layers=%2 host-frames=%3")
                .arg(circleId).arg(frame.value->modelLayers.size()).arg(frame.value->modelLayerFrames.size());
            bool hasCircle = false;
            for (std::size_t index = 0; index < frame.value->modelLayers.size(); ++index) {
                const auto hostFrame = index < frame.value->modelLayerFrames.size()
                    ? frame.value->modelLayerFrames[index] : nullptr;
                log << QStringLiteral("world-capture-layer id=%1 instances=%2 states=%3")
                    .arg(frame.value->modelLayers[index].layerId)
                    .arg(hostFrame ? hostFrame->instances.size() : 0)
                    .arg(hostFrame ? hostFrame->states.size() : 0);
                // 选取圈是静态实例帧，没有播放 states；实际层实例须非空且已通过同帧GPU身份核验。
                if (frame.value->modelLayers[index].layerId == circleId
                    && index < frame.value->modelLayerFrames.size() && frame.value->modelLayerFrames[index]
                    && !frame.value->modelLayerFrames[index]->instances.empty()) hasCircle = true;
            }
            if (!hasCircle) {
                log << QStringLiteral("world-capture-target=%1; selection-circle-layer=absent").arg(target);
                continue;
            }
            auto context = QJsonObject{{"mode", "strict"}, {"selection_acceptance", true}, {"selected_instance", QString::number(*selected)},
                {"projected_instance_before_click", QString::number(target)},
                {"clicked_request_at_signal", QString::number(clickedSignal)},
                {"selected_source_request", QString::number(request)},
                {"selected_host_key", QString::fromStdString(targetScene->specs[request].hostKey)},
                {"selected_circle_scale", targetScene->specs[request].model.selection->circleScale},
                {"selection_circle_layer_id", QString::number(circleId)},
                {"selected_world_position", QJsonArray{position[0], position[1], position[2]}},
                {"input_kind", "owned-widget-qt-events"}, {"author_visible_acceptance", false}};
            if (!writeCapture(std::move(*frame.value), std::move(context))) return false;
            captureWritten = true;
        }
    }
    log << QStringLiteral("click-hits=%1/%2").arg(clickHits).arg(clickTried);

    // 普通框选：覆盖视口中央大部分区域。
    const QPointF from(viewport->width() * 0.15, viewport->height() * 0.15), to(viewport->width() * 0.85, viewport->height() * 0.85);
    SendMouse(*viewport, QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    for (int step = 1; step <= 8; ++step)
        SendMouse(*viewport, QEvent::MouseMove, from + (to - from) * (step / 8.0), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    SendMouse(*viewport, QEvent::MouseButtonRelease, to, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    Pump(1500);
    log << QStringLiteral("box-signals=%1 box-count=%2 selection=%3").arg(boxSignals).arg(boxCount).arg(viewport->SelectionText());

    // Ctrl+右键拖动旋转镜头。
    const auto before = QJsonDocument(viewport->SaveCamera()).toJson(QJsonDocument::Compact);
    const QPointF center(viewport->width() / 2.0, viewport->height() / 2.0);
    SendMouse(*viewport, QEvent::MouseButtonPress, center, Qt::RightButton, Qt::RightButton, Qt::ControlModifier);
    for (int step = 1; step <= 10; ++step)
        SendMouse(*viewport, QEvent::MouseMove, center + QPointF(step * 12.0, step * 4.0), Qt::NoButton, Qt::RightButton, Qt::ControlModifier);
    SendMouse(*viewport, QEvent::MouseButtonRelease, center + QPointF(120, 40), Qt::RightButton, Qt::NoButton, Qt::ControlModifier);
    Pump(500);
    const auto after = QJsonDocument(viewport->SaveCamera()).toJson(QJsonDocument::Compact);
    log << QStringLiteral("camera-before=%1").arg(QString::fromUtf8(before));
    log << QStringLiteral("camera-after=%1").arg(QString::fromUtf8(after));
    snapshot(QStringLiteral("end"));
    if (auto* label = page->findChild<QLabel*>(QStringLiteral("worldModelStatus")))
        log << QStringLiteral("model-details=%1").arg(War3Map::Modules::WorldLabelDiagnostics(*label).replace(QLatin1Char('\n'), QStringLiteral(" / ")));
    if (const auto frame = viewport->AnimationTarget()) {
        std::map<std::string, int> codes; int simulated = 0;
        for (const auto& link : frame->particleLinks) {
            if (link.simulated) ++simulated;
            ++codes[link.rejectionCode.empty() ? std::string("-") : link.rejectionCode];
        }
        log << QStringLiteral("particle-links=%1 simulated=%2 budget-instances=%3").arg(frame->particleLinks.size()).arg(simulated).arg(frame->budgetParticleInstances);
        for (const auto& [code, count] : codes) log << QStringLiteral("  link %1 = %2").arg(QString::fromStdString(code)).arg(count);
        // 镜头附近（3000 内）的粒子实例覆盖情况。
        const auto camera = viewport->SaveCamera();
        const double cx = camera["x"].toDouble(), cy = camera["y"].toDouble();
        int near = 0, nearSimulated = 0;
        for (const auto& link : frame->particleLinks) {
            if (link.requestIndex >= frame->states.size()) continue;
            const auto& t = frame->states[link.requestIndex].transform;
            if (std::hypot(t[3] - cx, t[7] - cy) > 3000) continue;
            ++near; if (link.simulated) ++nearSimulated;
        }
        log << QStringLiteral("near-camera particle instances=%1 simulated=%2").arg(near).arg(nearSimulated);
    }
    if (!captureDirectory.isEmpty() && !captureWritten) {
        log << QStringLiteral("world-capture-outcome=no-selected-unit-circle-completed-frame");
        return false;
    }
    return true;
}
