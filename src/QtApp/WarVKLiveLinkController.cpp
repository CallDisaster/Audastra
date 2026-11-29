#include "WarVKLiveLinkController.h"

#include <QMetaObject>

namespace War3Map::QtApp {
namespace Services = War3Map::Services;

namespace {
QString Text(const std::string& text) { return QString::fromStdString(text); }
// 视口提交新镜头后要等这一帧画完才能换算：每 50 毫秒补取一次，最多 40 次（2 秒）。
constexpr int kCameraRetryMilliseconds = 50;
constexpr int kCameraRetries = 40;
} // namespace

WarVKLiveLinkController::WarVKLiveLinkController(SettingsSource settings, CameraSource camera, std::size_t omittedObjects)
    : settings_(std::move(settings)), camera_(std::move(camera)), omittedObjects_(omittedObjects) {
    cameraRetry_.setSingleShot(true);
    cameraRetry_.setInterval(kCameraRetryMilliseconds);
    connect(&cameraRetry_, &QTimer::timeout, this, [this] {
        if (state_ == State::Linked) SendCamera();
    });
}

Result<std::unique_ptr<WarVKLiveLinkController>> WarVKLiveLinkController::Start(std::wstring pipeName, SettingsSource settings,
    CameraSource camera, std::size_t omittedObjects) {
    using Output = Result<std::unique_ptr<WarVKLiveLinkController>>;
    std::unique_ptr<WarVKLiveLinkController> controller(
        new WarVKLiveLinkController(std::move(settings), std::move(camera), omittedObjects));
    Services::WarVKLiveLinkClientOptions options;
    auto* self = controller.get();
    // 工作线程里只投递一次唤醒；本对象析构时先停客户端（等工作线程结束），再由 QObject 丢弃未处理的投递。
    options.wake = [self] {
        if (!self->drainQueued_.exchange(true)) QMetaObject::invokeMethod(self, [self] { self->Drain(); }, Qt::QueuedConnection);
    };
    auto client = Services::WarVKLiveLinkClient::Start(std::move(pipeName), std::move(options));
    if (!client.Succeeded() || !client.value) return {std::nullopt, client.diagnostics};
    controller->client_ = std::move(*client.value);
    return Output::Success(std::move(controller));
}

WarVKLiveLinkController::~WarVKLiveLinkController() {
    if (client_) client_->Stop();
}

QString WarVKLiveLinkController::StatusText() const {
    switch (state_) {
    case State::Waiting: return tr("WarVK 联动：等待游戏");
    case State::Linked: return tr("WarVK 联动：已连接");
    case State::Ended: break;
    }
    return tr("WarVK 联动：已断开");
}

Services::WarVKLiveLinkClientStatus WarVKLiveLinkController::ClientStatus() const {
    return client_ ? client_->Snapshot() : Services::WarVKLiveLinkClientStatus{};
}

void WarVKLiveLinkController::SettingsChanged() {
    if (state_ == State::Linked) SendSettings(false);
}

void WarVKLiveLinkController::CameraChanged() {
    if (state_ == State::Linked) RequestCamera(true);
}

void WarVKLiveLinkController::GameEnded() {
    if (state_ == State::Ended || !client_) return;
    const bool everLinked = state_ == State::Linked;
    client_->Stop();
    Drain();
    state_ = State::Ended;
    cameraRetry_.stop();
    endReason_ = tr("测试游戏已退出。");
    // 勾了联动但整局都没连上：游戏里没有启用 WarVK 联动，或版本不支持。副本没建的点光这一局也就没有建。
    if (!everLinked)
        emit Problem(QStringLiteral("WARVK_LIVELINK_NEVER_CONNECTED"), omittedObjects_
            ? tr("这局测试没有连上 WarVK 联动（游戏里没有启用 WarVK，或 WarVK 版本不支持联动），"
                 "地图里的 %n 盏点光这一局没有建：联动测试的副本不建点光，由联动建。", nullptr, static_cast<int>(omittedObjects_))
            : tr("这局测试没有连上 WarVK 联动：游戏里没有启用 WarVK，或 WarVK 版本不支持联动。"));
    emit StatusChanged(StatusText());
}

void WarVKLiveLinkController::Drain() {
    drainQueued_ = false;
    if (!client_) return;
    for (const auto& event : client_->TakeEvents()) Handle(event);
}

void WarVKLiveLinkController::Handle(const Services::WarVKLiveLinkEvent& event) {
    using Kind = Services::WarVKLiveLinkEventKind;
    switch (event.kind) {
    case Kind::Welcome:
        state_ = State::Linked;
        sent_ = {};
        SendSettings(true);
        RequestCamera();
        emit StatusChanged(StatusText());
        return;
    case Kind::Epoch:
        // 游戏里重进了地图：此前发过的都作废，整份重发。
        sent_ = {};
        SendSettings(true);
        RequestCamera();
        return;
    case Kind::Ack:
        // 序号对不上的是旧地图代数的迟到回执，已整份重发，不再报告。
        if (event.messageType.empty()) return;
        // 回执里的昼夜开关是执行后的状态。welcome、epoch 时编辑器还没发设置，开着是常态，不在那里判断。
        if (const auto overrides = Services::WarVKLiveLinkDayNightOverrides(sent_, event.celestialMotionEnabled,
                event.timeColorGradingEnabled); overrides != Services::WarVKLiveLinkDayNightOverride{}) {
            if (overrides.sunDirection && !reportedDayNight_.sunDirection) {
                reportedDayNight_.sunDirection = true;
                emit Problem(QStringLiteral("WARVK_LIVELINK_DAY_NIGHT_ON"),
                    tr("游戏里的天体运行开着（地图脚本或游戏里的设置打开的），会每帧覆盖编辑器发去的太阳方向。"));
            }
            if (overrides.sunColor && !reportedDayNight_.sunColor) {
                reportedDayNight_.sunColor = true;
                emit Problem(QStringLiteral("WARVK_LIVELINK_DAY_NIGHT_ON"),
                    tr("游戏里的按时间调色开着（地图脚本或游戏里的设置打开的），会每帧覆盖编辑器发去的太阳颜色。"));
            }
        }
        for (const auto& result : event.results) {
            // 游戏的镜头上限（1.27a 远裁剪面与距离默认 10000）：编辑器视口看得比游戏远。
            for (const auto& field : result.clamped)
                if (reportedClamps_.insert(field).second)
                    emit Problem(QStringLiteral("WARVK_LIVELINK_CAMERA_CLAMPED"),
                        tr("游戏把镜头的 %1 夹在了上限内，游戏里看不到视口这么远；可在地图的 WarVK 设置里放宽镜头上限。").arg(Text(field)));
            if (result.ok || result.coalesced) continue;
            const auto what = result.command.empty() ? Text(event.messageType) : Text(result.command);
            emit Problem(QStringLiteral("WARVK_LIVELINK_REJECTED"),
                tr("游戏没有执行 %1：%2").arg(what, result.error.empty() ? tr("没有给出原因") : Text(result.error)));
        }
        return;
    case Kind::CameraState:
        gameCamera_ = event.cameraState;
        emit GameCameraChanged();
        return;
    case Kind::Disconnected:
        if (state_ == State::Ended) return;
        state_ = State::Ended;
        cameraRetry_.stop();
        endReason_ = Text(event.message);
        emit StatusChanged(StatusText());
        return;
    }
}

void WarVKLiveLinkController::SendSettings(bool full) {
    if (!client_) return;
    const auto current = settings_ ? settings_() : Result<Services::WarVKLiveLinkMapState>::Success({});
    if (!current.Succeeded() || !current.value) {
        for (const auto& diagnostic : current.diagnostics)
            emit Problem(Text(diagnostic.code), tr("WarVK 设置没有发给游戏：%1").arg(Text(diagnostic.message)));
        return;
    }
    const auto update = Services::PlanWarVKLiveLinkUpdate(sent_, *current.value, full);
    if (update.reset) client_->PostReset();
    if (const auto posted = client_->Post(update.entries); !posted.Succeeded()) {
        for (const auto& diagnostic : posted.diagnostics)
            emit Problem(Text(diagnostic.code), tr("WarVK 设置没有发给游戏：%1").arg(Text(diagnostic.message)));
        return;
    }
    sent_ = *current.value;
    // 复原也撤掉了联动设过的镜头，重发当前视口。
    if (update.reset) RequestCamera();
}

void WarVKLiveLinkController::RequestCamera(bool fromViewport) {
    cameraRetries_ = kCameraRetries;
    if (fromViewport) cameraFromViewport_ = true;
    SendCamera();
}

void WarVKLiveLinkController::SendCamera() {
    if (!client_ || !camera_) return;
    if (const auto camera = camera_()) {
        cameraRetry_.stop();
        cameraFromViewport_ = cameraDropReported_ = false;
        client_->PostCamera(*camera);
        sentCamera_ = *camera;
        return;
    }
    if (state_ != State::Linked) return;
    // 取不到（多半是新镜头的帧还没画完）：稍后补取。拖动时计时器在跑就不重置，拖动中照样每 50 毫秒发出最新的一份。
    if (cameraRetries_ > 0) {
        if (!cameraRetry_.isActive()) {
            --cameraRetries_;
            cameraRetry_.start();
        }
        return;
    }
    if (!cameraFromViewport_ || cameraDropReported_) return;
    cameraFromViewport_ = false;
    cameraDropReported_ = true;
    emit Problem(QStringLiteral("WARVK_LIVELINK_CAMERA_NOT_SENT"),
        tr("视口换了镜头，但 2 秒内都没有画完的帧，镜头没能发给游戏，游戏里的镜头没有跟上。"
           "世界页最小化或渲染停住时会这样；视口恢复后再动一下镜头即可。"));
}

} // namespace War3Map::QtApp
