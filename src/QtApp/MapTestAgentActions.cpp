#include "MainWindow.h"
#include "MapSaveJob.h"
#include "WindowFrameCapture.h"
#include "War3MapCore/Script/MapTestToolchain.h"
#include "War3MapCore/Services/LuaTestEval.h"
#include "War3MapCore/Services/MapTestScenario.h"
#include "../QtCommon/ApplicationPaths.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>
#include <QTimer>
#include <QUuid>

#include <Windows.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <future>
#include <optional>

// Agent 进游戏测试：map_test_start / map_test_stop / map_test_eval 的宿主实现。
// 测试步骤只接受紧凑 T，经与热重载相同的生成链变成 Lua 后送进本局测试游戏。
namespace {
namespace Services = War3Map::Services;
using Runtime32Result = Audastra::Runtime32::LuaReloadResult;
QJsonObject Failure(const char* code, const QString& message) {
    return {{"ok", false}, {"code", QString::fromLatin1(code)}, {"message", message}};
}
QJsonObject Failure(const std::vector<War3Map::Diagnostic>& diagnostics, const char* fallback) {
    QJsonArray rows;
    for (const auto& diagnostic : diagnostics) {
        if (diagnostic.severity != War3Map::DiagnosticSeverity::Error || rows.size() >= 32) continue;
        rows.append(QJsonObject{{"code", QString::fromStdString(diagnostic.code)}, {"message", QString::fromStdString(diagnostic.message)}});
    }
    if (rows.isEmpty()) return Failure(fallback, QObject::tr("测试步骤没有执行。"));
    auto result = rows.first().toObject();
    result.insert("ok", false); result.insert("diagnostics", rows);
    return result;
}
const char* ResultName(Runtime32Result code) {
    constexpr const char* names[]{"success", "syntax_error", "runtime_error", "budget_exceeded", "invalid_request",
        "identity_mismatch", "not_ready", "cancelled", "host_failure"};
    const auto index = static_cast<unsigned>(code);
    return index < std::size(names) ? names[index] : "unknown";
}
// 在界面线程等待，期间照常处理事件（游戏是独立进程）。
void Pause(int milliseconds) {
    QEventLoop loop; QTimer::singleShot(milliseconds, &loop, &QEventLoop::quit); loop.exec();
}
// 内部抽样全是同一颜色时视为没有取到画面：游戏还没绘制（显示器关闭时游戏不绘制）或绘制方式不受支持，
// 都会交回纯白或纯黑。避开边缘，系统圆角处的像素不算。
bool Uniform(const QImage& image) {
    if (image.isNull()) return true;
    const int margin = std::min({16, image.width() / 4, image.height() / 4});
    const auto first = image.pixel(margin, margin);
    for (int y = margin; y < image.height() - margin; y += 8)
        for (int x = margin; x < image.width() - margin; x += 8)
            if (image.pixel(x, y) != first) return false;
    return true;
}
// 客户区中心与四角内侧都直接露在屏幕上，才能按屏幕位置拷贝。
bool Unoccluded(HWND window, const RECT& client) {
    for (const auto [x, y] : {std::pair{client.right / 2, client.bottom / 2}, std::pair{4L, 4L}, std::pair{client.right - 5, 4L},
             std::pair{4L, client.bottom - 5}, std::pair{client.right - 5, client.bottom - 5}}) {
        POINT point{x, y};
        ClientToScreen(window, &point);
        if (GetAncestor(WindowFromPoint(point), GA_ROOT) != window) return false;
    }
    return true;
}
struct GameCapture { QImage image; QString method; QStringList problems; };
// 依次用系统图形捕获、窗口自绘、屏幕拷贝（仅窗口未被遮挡时）取一帧；都取不到时如实交回各自的原因。
// 后台测试的窗口不在屏幕上，不做屏幕拷贝。
GameCapture CaptureWindow(HWND window, bool hidden) {
    GameCapture capture;
    RECT client{};
    if (!GetClientRect(window, &client) || client.right <= 0 || client.bottom <= 0) {
        capture.problems << QObject::tr("窗口客户区为空");
        return capture;
    }
    auto pending = std::async(std::launch::async, [window] {
        std::string error;
        auto frame = War3Map::QtApp::CaptureWindowFrame(window, 3000, error);
        return std::pair{std::move(frame), std::move(error)};
    });
    while (pending.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) Pause(15);
    const auto [frame, error] = pending.get();
    if (frame.width > 0) {
        const QImage image(frame.bgra.data(), frame.width, frame.height, frame.width * 4, QImage::Format_RGB32);
        capture.image = image.convertToFormat(QImage::Format_RGB888);
        if (!Uniform(capture.image)) { capture.method = QStringLiteral("graphics_capture"); return capture; }
        capture.problems << QObject::tr("图形捕获：画面是单一颜色，游戏可能还没绘制（显示器关闭或锁屏时游戏不绘制）");
    } else {
        capture.problems << QObject::tr("图形捕获：%1").arg(QString::fromStdString(error));
    }

    const int width = client.right, height = client.bottom;
    HDC screen = GetDC(nullptr);
    HDC memory = CreateCompatibleDC(screen);
    HBITMAP bitmap = CreateCompatibleBitmap(screen, width, height);
    const auto previous = SelectObject(memory, bitmap);
    const auto grab = [&] {
        SelectObject(memory, previous);
        capture.image = QImage::fromHBITMAP(bitmap).convertToFormat(QImage::Format_RGB888);
        SelectObject(memory, bitmap);
    };
    capture.image = {};
    if (PrintWindow(window, memory, PW_CLIENTONLY | PW_RENDERFULLCONTENT)) grab();
    if (!Uniform(capture.image)) {
        capture.method = QStringLiteral("print_window");
    } else {
        capture.problems << QObject::tr("窗口自绘：画面是单一颜色");
        capture.image = {};
        POINT origin{0, 0}; ClientToScreen(window, &origin);
        if (hidden) capture.problems << QObject::tr("后台测试的游戏不在屏幕上，要看画面请用 visible: true 重新启动测试");
        else if (!Unoccluded(window, client)) capture.problems << QObject::tr("屏幕拷贝：游戏窗口被其他窗口遮挡");
        else if (BitBlt(memory, 0, 0, width, height, screen, origin.x, origin.y, SRCCOPY)) grab();
        if (!capture.image.isNull() && !Uniform(capture.image)) capture.method = QStringLiteral("screen_copy");
        else capture.image = {};
    }
    SelectObject(memory, previous);
    DeleteObject(bitmap); DeleteDC(memory); ReleaseDC(nullptr, screen);
    return capture;
}
}

QJsonObject MainWindow::MapTestTool(const QString& name, const QJsonObject& arguments) {
    if (name == QLatin1String("map_test_start")) {
        pendingMapTestScenario_.reset();
        if (arguments.contains("scenario")) {
            if (project_->luaMapTarget_)
                return Failure("MAP_TEST_SCENARIO_LUA", tr("Lua 地图请在启动后用 map_test_eval 执行步骤；测试场景用于 JASS 地图。"));
            Services::MapTestScenarioRequest request;
            request.actions = arguments.value("scenario").toString().toStdString();
            for (const auto& read : arguments.value("reads").toArray()) request.reads.push_back(read.toString().toStdString());
            request.startSeconds = arguments.value("start_seconds").toDouble(1.0);
            request.resultFile = "Maps\\Audastra\\scenario-"
                + QUuid::createUuid().toString(QUuid::Id128).left(16).toStdString() + ".txt";
            pendingMapTestScenario_ = std::move(request);
        }
        // 默认看不见，不打扰正在用电脑的人（隐身窗口）；visible 才在屏幕上显示。
        const bool visible = arguments.value("visible").toBool(false);
        const auto rejected = StartMapTest(false, !visible);
        pendingMapTestScenario_.reset();
        if (!rejected.isEmpty()) return Failure("MAP_TEST_REJECTED", rejected);
        const auto& slot = visible ? shownTest_ : unseenTest_;
        QJsonObject result{{"ok", true}, {"started", true}, {"game_verified", false},
            {"steps_supported", luaReloadController_ && luaTestLease_ == slot.lease}, {"visible", visible}};
        if (slot.scenario)
            result.insert("scenario", QJsonObject{{"result_file", QString::fromStdWString(slot.scenario->resultPath.wstring())},
                {"reads", static_cast<int>(slot.scenario->plan.reads.size())}});
        return result;
    }
    if (name == QLatin1String("map_test_prepare_warvk_link")) {
        pendingMapTestScenario_.reset();
        WarVKLiveLinkPreparedTest prepared;
        const auto rejected = StartMapTest(false, true, &prepared);
        if (!rejected.isEmpty()) return Failure("MAP_TEST_PREPARE_REJECTED", rejected);
        QJsonObject environment;
        for (const auto& [key, value] : prepared.environment)
            environment.insert(QString::fromStdWString(key), QString::fromStdWString(value));
        return {{"ok", true}, {"prepared", true}, {"started", false},
            {"test_map", QString::fromStdWString(prepared.testMap.wstring())},
            {"test_map_sha256", QString::fromStdString(prepared.testMapSha256)},
            {"game_root", QString::fromStdWString(prepared.gameRoot.wstring())},
            {"environment", environment},
            {"omitted_objects", static_cast<double>(prepared.omittedObjects)},
            {"needs_launcher", !prepared.launcherNeeds.isEmpty()},
            {"launcher_needs", QJsonArray::fromStringList(prepared.launcherNeeds)},
            {"connect_timeout_seconds", 600},
            {"warvk_live_link", WarVKLiveLinkStatusJson()}};
    }
    if (name == QLatin1String("map_test_result")) return MapTestScenarioResult(arguments);
    if (name == QLatin1String("map_test_capture")) return MapTestCapture(arguments);
    if (name == QLatin1String("map_test_stop")) {
        const auto& slot = ToolTest(arguments);
        if (!slot.Playing()) return {{"ok", true}, {"stopped", false}, {"message", ToolTestEnded(slot)}};
        // 作者自己开的那一局，没有点名就不动：助手收拾自己的测试时不能把它关掉。
        if (&slot != toolTest_ && !arguments.contains("visible")) return {{"ok", true}, {"stopped", false},
            {"message", tr("屏幕上这一局是作者自己开的，没有动它。作者要求结束它时，请带 visible: true。")}};
        const auto stopped = slot.lease->Stop();
        if (!stopped.Succeeded()) return Failure(stopped.diagnostics, "MAP_TEST_STOP_FAILED");
        return {{"ok", true}, {"stopped", true}};
    }
    return MapTestSteps(arguments);
}

MainWindow::MapTestSlot& MainWindow::ToolTest(const QJsonObject& arguments) {
    if (arguments.contains("visible")) return arguments.value("visible").toBool() ? shownTest_ : unseenTest_;
    return toolTest_ ? *toolTest_ : shownTest_;
}

void MainWindow::AuthorTookShownTest() {
    if (toolTest_ == &shownTest_) toolTest_ = unseenTest_.run.isEmpty() ? nullptr : &unseenTest_; // 助手在后台开过的话，还认那一局
}

QString MainWindow::ToolTestEnded(const MapTestSlot& slot) const {
    // slot.ended：上一局不是正常退出时，顺便说出怎么结束的。
    if (&slot == &unseenTest_ && shownTest_.Playing()) return tr("后台没有测试在运行。屏幕上还开着一局，说的是它时请带 visible: true。") + slot.ended;
    if (&slot == &shownTest_ && unseenTest_.Playing()) return tr("屏幕上没有测试在运行。后台还开着一局，说的是它时请带 visible: false。") + slot.ended;
    return tr("没有正在运行的测试游戏。") + slot.ended;
}

void MainWindow::AddHowTestEnded(const MapTestSlot& slot, QJsonObject& result) {
    const auto run = slot.run;
    if (run.isEmpty()) return;
    // 退出代码和游戏自己的出错报告在后台收尾时才读，游戏刚结束时等它一下。
    QElapsedTimer waited; waited.start();
    while (slot.run == run && !slot.settled && waited.elapsed() < 15000) Pause(100);
    if (slot.run == run && !slot.ended.isEmpty()) result.insert("game_ended", QJsonObject{{"crashed", slot.crashed}, {"message", slot.ended}});
}

QJsonObject MainWindow::MapTestScenarioResult(const QJsonObject& arguments) {
    const auto& slot = ToolTest(arguments);
    const auto readRuntime = [this, &slot](const std::shared_ptr<War3Map::Script::MapTestLaunchLease>& lease) -> QJsonObject {
        if (!lease) return Failure("MAP_TEST_NOT_RUNNING", ToolTestEnded(slot));
        const auto evidence = lease->QueryRuntimeEvidence();
        if (!evidence.Succeeded() || !evidence.value) return Failure(evidence.diagnostics, "RUNTIME_TEST_UNAVAILABLE");
        const auto& v = *evidence.value;
        return {{"state", QString::fromStdString(v.state)}, {"session_nonce", QString::fromStdString(v.sessionNonce)},
            {"map_sha256", QString::fromStdString(v.mapSha256)}, {"process_id", static_cast<double>(v.processId)},
            {"process_created", QString::number(v.processCreated)}, {"epoch", static_cast<double>(v.epoch)},
            {"module_loaded", v.moduleLoaded}, {"handshake_success", v.handshakeSuccess},
            {"runtime_sha256", QString::fromStdString(v.runtimeSha256)}, {"expected_sha256", QString::fromStdString(v.expectedSha256)},
            {"phase_started_ms", static_cast<double>(v.loadedMs)}, {"installed_ms", static_cast<double>(v.installedMs)},
            {"hello_ms", static_cast<double>(v.helloMs)}, {"report_ms", static_cast<double>(v.reportMs)},
            {"status", v.status}, {"host_deadline", v.hostDeadline}};
    };
    auto runtime = readRuntime(slot.lease);
    if (!slot.scenario) {
        QJsonObject result{{"ok", true}, {"runtime_evidence", runtime},
            {"game_running", slot.Playing()}, {"scenario_present", false},
            {"warvk_live_link", WarVKLiveLinkStatusJson()}};
        if (!slot.Playing()) AddHowTestEnded(slot, result);
        return result;
    }
    const int wait = std::clamp(arguments.value("wait_ms").toInt(30000), 0, 600000);
    // 等待期间照常处理事件，别的请求可能结束或重开测试：只看开始等待时的这一局。
    const auto scenario = *slot.scenario;
    const auto lease = slot.lease;
    const auto run = slot.run;
    QElapsedTimer clock; clock.start();
    std::optional<Services::MapTestScenarioReport> report;
    bool running = true;
    qint64 lastKey = -10000;
    for (;;) {
        running = lease && lease->IsActive();
        QFile file(QString::fromStdWString(scenario.resultPath.wstring()));
        if (file.exists() && file.size() <= 4 * 1024 * 1024 && file.open(QIODevice::ReadOnly)) {
            const auto bytes = file.readAll();
            auto parsed = Services::ParseMapTestScenarioResult(std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size())),
                scenario.plan);
            if (parsed.Succeeded() && parsed.value) report = std::move(*parsed.value);
        }
        // 载入完成后游戏可能停在“按任意键继续”：场景开始前每 2 秒给本局测试游戏发一次空格（载入中会被忽略）。
        // 先发再判断是否返回，wait_ms 为 0 的轮询也能越过这一步。
        if (running && (!report || !report->started) && clock.elapsed() - lastKey >= 2000) {
            lastKey = clock.elapsed();
            (void)lease->PressSpace();
        }
        if ((report && report->finished) || !running || clock.elapsed() >= wait) break;
        Pause(250);
    }
    runtime = readRuntime(lease);
    QJsonObject result{{"ok", true}, {"game_running", running},
        {"runtime_evidence", runtime}, {"warvk_live_link", WarVKLiveLinkStatusJson()},
        {"result_file", QString::fromStdWString(scenario.resultPath.wstring())}};
    if (!running && slot.run == run) AddHowTestEnded(slot, result);
    if (!report) {
        result.insert("started", false); result.insert("finished", false); result.insert("written", false);
        result.insert("message", running ? tr("场景还没有写出结果；游戏可能仍在载入或场景在等待。") : tr("游戏已退出，场景没有写出结果。"));
        return result;
    }
    QJsonArray lines, reads;
    for (const auto& line : report->lines) { if (lines.size() >= 400) break; lines.append(QString::fromStdString(line)); }
    for (const auto& [read, value] : report->reads)
        reads.append(QJsonObject{{"name", QString::fromStdString(read)}, {"value", QString::fromStdString(value)}});
    result.insert("written", true); result.insert("started", report->started); result.insert("finished", report->finished);
    result.insert("passed", static_cast<int>(report->passed)); result.insert("failed", static_cast<int>(report->failed));
    result.insert("lines", lines); result.insert("reads", reads);
    if (static_cast<int>(report->lines.size()) > lines.size()) result.insert("lines_total", static_cast<int>(report->lines.size()));
    // 游戏在记录期间写入的资源路径只给个数，排查载入问题时可直接打开结果文件。
    if (!report->files.empty()) result.insert("loaded_files", static_cast<int>(report->files.size()));
    return result;
}

QJsonObject MainWindow::MapTestCapture(const QJsonObject& arguments) {
    auto& slot = ToolTest(arguments);
    if (!slot.Playing()) return Failure("MAP_TEST_NOT_RUNNING", ToolTestEnded(slot));
    const auto lease = slot.lease;
    const int frames = arguments.value("frames").toInt(1);
    const int interval = arguments.value("interval_ms").toInt(100);
    if (frames < 1 || frames > 16 || interval < 20 || interval > 2000)
        return Failure("MAP_TEST_CAPTURE_ARGUMENT", tr("frames 须为 1..16，interval_ms 须为 20..2000。"));
    if (frames > 1) return MapTestCaptureBurst(slot, frames, interval);
    QImage image;
    QString method;
    QStringList problems;
    // 先让游戏自己截图：取自游戏后台缓冲，窗口被遮挡或不在前台也能截。
    // 看不见的桌面上原版 D3D9/OpenGL 建不起设备、一帧都不画，那里不请求。
    const bool hidden = lease->HiddenDesktop() != nullptr;
    // 游戏截图刚失败过（游戏还在载入、或这张图里截图键不出图）时 30 秒内不再请求，连续截图不会每张都等满超时。
    const auto now = QDateTime::currentMSecsSinceEpoch();
    const bool askGame = !hidden && now >= slot.gameShotRetryAt;
    const auto shot = askGame ? lease->RequestGameScreenshot(4000) : War3Map::Result<std::filesystem::path>{};
    if (askGame && !(shot.Succeeded() && shot.value)) slot.gameShotRetryAt = QDateTime::currentMSecsSinceEpoch() + 30000;
    if (shot.Succeeded() && shot.value) {
        image = QImage(QString::fromStdWString(shot.value->wstring()), "TGA").convertToFormat(QImage::Format_RGB888);
        // 这张 TGA 是本次请求让游戏新写的，读完即删，不留在游戏目录。
        std::error_code ignored;
        std::filesystem::remove(*shot.value, ignored);
        if (!image.isNull()) method = QStringLiteral("game_screenshot");
        else problems << tr("游戏截图：图片无法读取");
    } else if (!shot.diagnostics.empty()) {
        problems << tr("游戏截图：%1").arg(QString::fromStdString(shot.diagnostics.back().message));
    }
    if (image.isNull()) {
        const auto window = static_cast<HWND>(lease->GameWindow());
        if (!window) {
            problems << tr("没有找到本次测试游戏的可见窗口（可能仍在启动或已最小化）");
            return Failure("MAP_TEST_CAPTURE_WINDOW", tr("游戏画面没有取到：%1。").arg(problems.join(QStringLiteral("；"))));
        }
        auto capture = CaptureWindow(window, hidden);
        problems << capture.problems;
        if (capture.image.isNull())
            return Failure("MAP_TEST_CAPTURE_FAILED", tr("游戏画面没有取到：%1。").arg(problems.join(QStringLiteral("；"))));
        image = std::move(capture.image);
        method = capture.method;
    }
    const QDir root(QDir(War3Map::QtCommon::InstallationRoot()).filePath(QStringLiteral("test-captures/") + slot.run));
    if (!QDir().mkpath(root.absolutePath())) return Failure("MAP_TEST_CAPTURE_FAILED", tr("无法创建截图目录。"));
    const auto path = root.filePath(QStringLiteral("capture-%1.png").arg(++slot.captures, 3, 10, QLatin1Char('0')));
    if (!image.save(path, "PNG")) return Failure("MAP_TEST_CAPTURE_FAILED", tr("截图没有写出。"));
    QJsonObject result{{"ok", true}, {"path", QDir::toNativeSeparators(path)}, {"width", image.width()}, {"height", image.height()},
        {"method", method}};
    // 用了后备方式时说明前面的方式为什么没取到，调用方不必猜。
    if (!problems.isEmpty()) result.insert("skipped", QJsonArray::fromStringList(problems));
    return result;
}

// 连拍：一次捕获里按间隔连取多帧，看飞行中的投射物和播放中的特效。只走窗口图形捕获——
// 游戏自己的截图一次一张、间隔不可控。取帧和写文件都在工作线程，界面照常处理事件。
QJsonObject MainWindow::MapTestCaptureBurst(MapTestSlot& slot, int frames, int interval) {
    const auto window = static_cast<HWND>(slot.lease->GameWindow());
    if (!window) return Failure("MAP_TEST_CAPTURE_WINDOW",
        tr("游戏画面没有取到：没有找到本次测试游戏的可见窗口（可能仍在启动或已最小化）。"));
    const QDir root(QDir(War3Map::QtCommon::InstallationRoot()).filePath(QStringLiteral("test-captures/") + slot.run));
    if (!QDir().mkpath(root.absolutePath())) return Failure("MAP_TEST_CAPTURE_FAILED", tr("无法创建截图目录。"));
    const int firstNumber = slot.captures + 1;
    struct Outcome { QJsonArray rows; int width = 0, height = 0; bool blank = false; QString unsaved; std::string stopped; };
    auto pending = std::async(std::launch::async, [window, frames, interval, root, firstNumber] {
        Outcome outcome;
        const auto captured = War3Map::QtApp::CaptureWindowFrames(window, frames, interval, 3000, outcome.stopped);
        for (std::size_t index = 0; index < captured.size(); ++index) {
            const auto& frame = captured[index];
            const auto image = QImage(frame.bgra.data(), frame.width, frame.height, frame.width * 4, QImage::Format_RGB32)
                .convertToFormat(QImage::Format_RGB888);
            if (index == 0 && Uniform(image)) { outcome.blank = true; break; }
            const auto path = root.filePath(QStringLiteral("capture-%1.png").arg(firstNumber + static_cast<int>(index), 3, 10, QLatin1Char('0')));
            if (!image.save(path, "PNG", 70)) { outcome.unsaved = path; break; }
            outcome.rows.append(QJsonObject{{"path", QDir::toNativeSeparators(path)}, {"elapsed_ms", frame.elapsedMilliseconds}});
            outcome.width = frame.width; outcome.height = frame.height;
        }
        return outcome;
    });
    while (pending.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) Pause(15);
    const auto outcome = pending.get();
    slot.captures += static_cast<int>(outcome.rows.size());
    if (outcome.blank) return Failure("MAP_TEST_CAPTURE_FAILED",
        tr("游戏画面没有取到：画面是单一颜色，游戏可能还没绘制（显示器关闭或锁屏时游戏不绘制）。"));
    if (!outcome.unsaved.isEmpty()) return Failure("MAP_TEST_CAPTURE_FAILED", tr("截图没有写出。"));
    if (outcome.rows.isEmpty()) return Failure("MAP_TEST_CAPTURE_FAILED",
        tr("游戏画面没有取到：%1。").arg(QString::fromStdString(outcome.stopped)));
    QJsonObject result{{"ok", true}, {"frames", outcome.rows}, {"width", outcome.width}, {"height", outcome.height},
        {"method", QStringLiteral("graphics_capture")}};
    // 中途取不到新画面时交回已取到的帧，并说明在哪里停下。
    if (outcome.rows.size() < frames) result.insert("stopped_early", QString::fromStdString(outcome.stopped));
    return result;
}

// 游戏载入期间运行时还不接收代码：在等待时间内等它就绪。就绪了返回空，否则是要交回的失败。
std::optional<QJsonObject> MainWindow::LuaTestNotReady(const QElapsedTimer& clock, int wait) {
    for (;;) {
        // 等的时候界面照常响应，这一局可能中途就结束了。
        if (!luaTestLease_ || !luaTestLease_->IsActive() || !luaRuntimeMailbox_) return Failure("MAP_TEST_NOT_RUNNING", tr("本局测试游戏已退出。"));
        const auto current = Services::QueryLuaTestReload(*luaRuntimeMailbox_);
        if (!current.Succeeded() || !current.value) return Failure(current.diagnostics, "MAP_TEST_STEPS_FAILED");
        if (const auto state = current.value->state; state != Services::LuaTestReloadState::Starting) {
            if (state == Services::LuaTestReloadState::Stopped || !current.value->processActive)
                return Failure("MAP_TEST_NOT_RUNNING", tr("本局测试游戏已退出。"));
            if (state == Services::LuaTestReloadState::Idle || state == Services::LuaTestReloadState::Complete) return std::nullopt;
            return Failure("MAP_TEST_BUSY", tr("上一段代码还没有执行完。"));
        }
        if (clock.elapsed() >= wait) return Failure("MAP_TEST_NOT_READY", tr("游戏还在载入，测试运行时尚未就绪；稍后再试或加大 wait_ms。"));
        Pause(100);
    }
}

QJsonObject MainWindow::MapTestSteps(const QJsonObject& arguments) {
    const bool started = luaTestLease_ && luaTestLease_->IsActive() && luaRuntimeMailbox_;
    if (project_->luaMapTarget_ && !started) return Failure("MAP_TEST_NOT_RUNNING", tr("请先用 map_test_start 启动本图测试。"));
    if (!started || !luaReloadController_ || !LuaTestSessionCurrent())
        return Failure("MAP_TEST_STEPS_UNSUPPORTED", tr("测试步骤目前只支持脚本语言为 Lua、开启热重载的本图测试；JASS 地图还不能在游戏里执行步骤。"));
    if (project_->savingMap_) return Failure("MAP_TEST_BUSY", tr("保存或测试准备正在进行，请稍后再试。"));
    const int wait = std::clamp(arguments.value("wait_ms").toInt(10000), 0, 60000);
    QElapsedTimer clock; clock.start();
    if (auto failure = LuaTestNotReady(clock, wait)) return std::move(*failure);
    Services::LuaTestEvalRequest request;
    request.actions = arguments.value("actions").toString().toStdString();
    for (const auto& read : arguments.value("reads").toArray()) request.reads.push_back(read.toString().toStdString());

    auto task = project_->PrepareMapPreflight();
    if (!task || !task->script || !task->script->luaTarget || !task->script->triggers || !task->script->catalog)
        return Failure("MAP_TEST_STEPS_PROFILE", tr("当前 Lua 保存档案不可用，测试步骤没有发送。"));
    const auto mapObjects = project_->CaptureTriggerMapObjectReferences();
    const auto plan = Services::AddLuaTestEvalTrigger(*task->script->triggers, *task->script->catalog, request,
        mapObjects.Succeeded() && mapObjects.value ? mapObjects.value->get() : nullptr);
    if (!plan.Succeeded() || !plan.value) return Failure(plan.diagnostics, "MAP_TEST_STEPS_INVALID");
    const auto generated = RunLuaTestPreflight(*task, tr("正在生成测试步骤…"));
    if (!generated.Succeeded()) return Failure(generated.diagnostics, "MAP_TEST_STEPS_GENERATION");
    const auto chunk = Services::BuildLuaTestEvalChunk(*task->generatedLuaTestUnit, *plan.value);
    if (!chunk.Succeeded() || !chunk.value) return Failure(chunk.diagnostics, "MAP_TEST_STEPS_GENERATION");

    const auto before = Services::QueryLuaTestReload(*luaRuntimeMailbox_);
    if (!before.Succeeded() || !before.value) return Failure(before.diagnostics, "MAP_TEST_STEPS_SUBMIT");
    const auto diagnosticBefore = before.value->runtimeDiagnosticSequence;
    const auto submitted = Services::SubmitLuaTestReload(*luaRuntimeMailbox_,
        {"audastra-agent-steps", *chunk.value, before.value->generation});
    if (!submitted.Succeeded() || !submitted.value) return Failure(submitted.diagnostics, "MAP_TEST_STEPS_SUBMIT");
    const auto sequence = *submitted.value;
    std::optional<Services::LuaTestReloadSnapshot> done;
    for (;;) {
        const auto polled = Services::QueryLuaTestReload(*luaRuntimeMailbox_, sequence);
        if (!polled.Succeeded() || !polled.value) return Failure(polled.diagnostics, "MAP_TEST_STEPS_FAILED");
        if (polled.value->state == Services::LuaTestReloadState::Complete && polled.value->sequence == sequence) { done = *polled.value; break; }
        if (polled.value->state == Services::LuaTestReloadState::Stopped)
            return Failure("MAP_TEST_NOT_RUNNING", tr("测试游戏在执行步骤时退出。"));
        if (clock.elapsed() >= wait) {
            // 只撤回尚未开始执行的请求；已开始的副作用未知，如实说明。
            const bool cancelled = Services::CancelLuaTestReload(*luaRuntimeMailbox_, sequence).Succeeded();
            return Failure("MAP_TEST_STEPS_TIMEOUT", cancelled ? tr("等待超时，步骤尚未执行，已撤回。")
                : tr("等待超时；步骤可能正在执行或已执行，结果未知。"));
        }
        Pause(20);
    }
    // 回执后运行时再转发本次打印；稍等它到达。
    auto output = *done;
    for (int tries = 0; tries < 25 && output.runtimeDiagnosticSequence == diagnosticBefore; ++tries) {
        Pause(20);
        if (const auto polled = Services::QueryLuaTestReload(*luaRuntimeMailbox_); polled.Succeeded() && polled.value) output = *polled.value;
    }
    QJsonArray reads, lines;
    const auto marker = QString::fromUtf8(Services::kLuaTestEvalReadMarker.data(), static_cast<int>(Services::kLuaTestEvalReadMarker.size()));
    if (output.runtimeDiagnosticSequence != diagnosticBefore) {
        for (const auto& line : QString::fromStdString(output.runtimeMessage).split('\n', Qt::SkipEmptyParts)) {
            if (!line.startsWith(marker)) { lines.append(line); continue; }
            const auto rest = line.mid(marker.size());
            const auto tab = rest.indexOf('\t');
            const auto index = rest.left(tab).toInt();
            if (tab > 0 && index >= 0 && index < static_cast<int>(plan.value->reads.size()))
                reads.append(QJsonObject{{"name", QString::fromStdString(plan.value->reads[static_cast<std::size_t>(index)].first)},
                    {"value", rest.mid(tab + 1)}});
        }
    }
    const bool succeeded = done->resultCode == Runtime32Result::Success;
    // 失败也返回已打印的内容；运行错误时前面的步骤可能已经生效。
    return {{"ok", succeeded}, {"code", succeeded ? QString() : QStringLiteral("MAP_TEST_STEPS_RUNTIME")}, {"result", ResultName(done->resultCode)}, {"message", QString::fromStdString(done->message)},
        {"reads", reads}, {"output", lines}, {"output_truncated", output.runtimeDiagnosticTruncated},
        {"seconds", static_cast<double>(clock.elapsed()) / 1000.0}};
}
