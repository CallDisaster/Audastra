// WarVK 联动界面控制器的离线测试：假管道服务端扮演游戏一侧，不启动游戏。
#include "WarVKLiveLinkController.h"
#include "War3MapCore/Plugins/WarVKPackageCommands.h"
#include "../support/WarVKLiveLinkFakeServer.h"
#include "../support/WarVKLuaSource.h"

#include <QSignalSpy>
#include <QtTest>

#include <optional>
#include <string>
#include <vector>

using War3Map::QtApp::WarVKLiveLinkController;
using War3Map::Testing::WarVKCommand;
using War3Map::Testing::WarVKLiveLinkFakeServer;
using War3Map::Testing::WarVKWelcome;
using Json = nlohmann::json;
using MapState = War3Map::Services::WarVKLiveLinkMapState;

namespace {

std::vector<std::string> Commands(const Json& batch) {
    std::vector<std::string> commands;
    for (const auto& entry : batch["entries"]) {
        if (entry.contains("id")) return {"(unexpected id)"};
        commands.push_back(entry["command"].get<std::string>());
    }
    return commands;
}

} // namespace

class WarVKLiveLinkControllerTests final : public QObject {
    Q_OBJECT
private slots:
    void SendsMapSettingsAndFollowsEdits();
    void ReportsCameraThatNeverGetsAFrame();
    void ReportsGameWithoutLiveLink();
    void ReportsDayNightOverridingSun();
};

void WarVKLiveLinkControllerTests::SendsMapSettingsAndFollowsEdits() {
    War3Map::Testing::UseWarVKLuaFromSource(); // 灯的命令文字由 WarVK 包里的 Lua 生成（存图、联动同一份）
    const auto pairing = War3Map::Services::CreateWarVKLiveLinkPairing();
    QVERIFY(pairing.Succeeded());
    WarVKLiveLinkFakeServer server(pairing.value->pipeName);
    const auto limits = WarVKCommand("camera.setLimits", "r:6000;r:16");
    const auto sun = WarVKCommand("sun.setDirection", "r:0;r:0;r:-1");
    std::vector<std::string> settings{limits, sun};
    std::vector<War3Map::MapData::WarVKPointLight> lights;
    bool readable = true;
    War3Map::Services::WarVKLiveLinkCamera viewport;
    viewport.targetDistance = 2400;
    int framePending = 0; // 视口新镜头的帧还没画完的次数：这几次取不到镜头
    auto started = WarVKLiveLinkController::Start(pairing.value->pipeName, [&]() -> War3Map::Result<MapState> {
        if (!readable) return War3Map::Result<MapState>::Failure("Test", "TEST_SETTINGS_UNREADABLE", "读不出");
        War3Map::MapData::WarVKMapSettings map;
        map.pointLights = lights;
        auto state = War3Map::Plugins::WarVKPackageCommandSet(map);
        if (!state.Succeeded() || !state.value) return {std::nullopt, state.diagnostics};
        return War3Map::Result<MapState>::Success({settings, std::move(state.value->pointLights)});
    }, [&]() -> std::optional<War3Map::Services::WarVKLiveLinkCamera> {
        if (framePending > 0) { --framePending; return std::nullopt; }
        return viewport;
    });
    QVERIFY(started.Succeeded());
    auto& link = **started.value;
    QSignalSpy status(&link, &WarVKLiveLinkController::StatusChanged);
    QSignalSpy problems(&link, &WarVKLiveLinkController::Problem);
    QCOMPARE(link.CurrentState(), WarVKLiveLinkController::State::Waiting);
    // 握手前改设置不发（握手后整份发）。
    link.SettingsChanged();

    server.Accept();
    QVERIFY(server.Read() == Json({{"type", "hello"}, {"version", 1}}));
    server.Write(WarVKWelcome(1));
    QTRY_COMPARE(link.CurrentState(), WarVKLiveLinkController::State::Linked);
    QCOMPARE(status.size(), 1);
    QCOMPARE(status.last().at(0).toString(), QStringLiteral("WarVK 联动：已连接"));
    auto batch = server.Read();
    QVERIFY(batch["type"] == "batch");
    QCOMPARE(Commands(batch), settings);
    // 握手后紧跟当前视口镜头。
    auto camera = server.Read();
    QVERIFY(camera["type"] == "camera" && camera["targetDistance"] == 2400.0);
    // 发出的镜头留着，map_test_result 与游戏回传的镜头一起给出。
    QVERIFY(link.SentCamera() && *link.SentCamera() == viewport);

    // 游戏拒绝的命令记成警告，写明是哪条命令和原因。
    server.Write(Json{{"type", "ack"}, {"seq", batch["seq"]}, {"mapEpoch", 1},
        {"results", Json::array({Json{{"ok", true}}, Json{{"ok", false}, {"error", "sun locked"}}})}});
    QTRY_COMPARE(problems.size(), 1);
    QCOMPARE(problems.last().at(0).toString(), QStringLiteral("WARVK_LIVELINK_REJECTED"));
    QVERIFY(problems.last().at(1).toString().contains(QString::fromStdString(sun)));
    QVERIFY(problems.last().at(1).toString().contains(QStringLiteral("sun locked")));

    // 镜头被游戏夹住：每个字段一局只报一次。游戏回传的实际镜头留着供核对。
    server.Write(Json{{"type", "ack"}, {"seq", camera["seq"]}, {"mapEpoch", 1},
        {"results", Json::array({Json{{"ok", true}, {"clamped", Json::array({"farZ"})}}})}});
    QTRY_COMPARE(problems.size(), 2);
    QCOMPARE(problems.last().at(0).toString(), QStringLiteral("WARVK_LIVELINK_CAMERA_CLAMPED"));
    QVERIFY(problems.last().at(1).toString().contains(QStringLiteral("farZ")));
    viewport.targetDistance = 2600;
    link.CameraChanged();
    camera = server.Read();
    QVERIFY(camera["type"] == "camera" && camera["targetDistance"] == 2600.0);
    server.Write(Json{{"type", "ack"}, {"seq", camera["seq"]}, {"mapEpoch", 1},
        {"results", Json::array({Json{{"ok", true}, {"clamped", Json::array({"farZ"})}}})}});
    Json state{{"type", "cameraState"}, {"targetX", 0}, {"targetY", 0}, {"targetZ", 64}, {"zOffset", 0}, {"rotation", 90},
        {"angleOfAttack", 304}, {"targetDistance", 2600}, {"roll", 0}, {"fieldOfView", 70}, {"farZ", 10000}, {"nearZ", 100},
        {"width", 1902}, {"height", 963}, {"viewport", Json::array({0, 0, 1902, 963})}};
    state["view"] = Json::array();
    state["projection"] = Json::array();
    for (int i = 0; i < 16; ++i) { state["view"].push_back(i); state["projection"].push_back(-i); }
    server.Write(state);
    QTRY_VERIFY(link.GameCamera().has_value());
    QCOMPARE(link.GameCamera()->targetZ, 64.0);
    QCOMPARE(problems.size(), 2);

    // 镜头刚提交时帧还没画完、取不到：稍后补发，不丢这次改动。
    viewport.targetDistance = 1650;
    framePending = 3;
    link.CameraChanged();
    QTRY_VERIFY(!server.Quiet(std::chrono::milliseconds(0)));
    camera = server.Read();
    QVERIFY(camera["type"] == "camera" && camera["targetDistance"] == 1650.0);
    QCOMPARE(framePending, 0);
    QVERIFY(link.SentCamera() && link.SentCamera()->targetDistance == 1650.0);
    server.Write(Json{{"type", "ack"}, {"seq", camera["seq"]}, {"mapEpoch", 1}, {"results", Json::array({Json{{"ok", true}}})}});

    // 没变就不发；只改了一条就只发这一条。
    link.SettingsChanged();
    QVERIFY(server.Quiet(std::chrono::milliseconds(150)));
    settings[1] = WarVKCommand("sun.setDirection", "r:0.5;r:0;r:-1");
    link.SettingsChanged();
    QCOMPARE(Commands(server.Read()), std::vector<std::string>{settings[1]});

    // 清掉一项设置：先复原，再整份发剩下的，复原撤掉的镜头也重发。
    settings.erase(settings.begin());
    link.SettingsChanged();
    QVERIFY(server.Read()["type"] == "reset");
    QCOMPARE(Commands(server.Read()), settings);
    QVERIFY(server.Read()["type"] == "camera");

    // 设置读不出时不发，记警告。
    readable = false;
    link.SettingsChanged();
    QCOMPARE(problems.size(), 3);
    QCOMPARE(problems.last().at(0).toString(), QStringLiteral("TEST_SETTINGS_UNREADABLE"));
    readable = true;

    // 点光：新建条目带编辑器 id，文本与存图初始化相同；改半径只发半径。
    lights.push_back(War3Map::MapData::WarVKPointLight{7, 64, 64, 120});
    link.SettingsChanged();
    batch = server.Read();
    QVERIFY(batch["entries"].size() == 1 && batch["entries"][0]["id"] == "7"
        && batch["entries"][0]["command"] == "warvk:v1;pointLight.create;r:64;r:64;r:120;r:600;r:1;r:1;r:1;r:1");
    // 前面几批没回执，在途已满（4 批）：回执这一批，下一批才会发出。
    server.Write(Json{{"type", "ack"}, {"seq", batch["seq"]}, {"mapEpoch", 1},
        {"results", Json::array({Json{{"ok", true}, {"id", "7"}, {"warvkId", 1}}})}});
    lights[0].radius = 900;
    link.SettingsChanged();
    batch = server.Read();
    QVERIFY(batch["entries"].size() == 1 && batch["entries"][0]["id"] == "7"
        && batch["entries"][0]["command"] == "warvk:v1;pointLight.setRadius;d:7;r:900");

    // 游戏里重进地图：整份重发。
    server.Write(Json{{"type", "epoch"}, {"mapEpoch", 2}, {"width", 1902}, {"height", 963}});
    // 重发由界面线程处理事件后发出：转事件循环，等游戏一侧收到数据再读。
    QTRY_VERIFY(!server.Quiet(std::chrono::milliseconds(0)));
    batch = server.Read();
    QVERIFY(batch["mapEpoch"] == 2 && batch["entries"].size() == settings.size() + 1
        && batch["entries"][0]["command"] == settings[0] && !batch["entries"][0].contains("id")
        && batch["entries"][1]["id"] == "7"
        && batch["entries"][1]["command"] == "warvk:v1;pointLight.create;r:64;r:64;r:120;r:900;r:1;r:1;r:1;r:1");
    camera = server.Read();
    QVERIFY(camera["type"] == "camera" && camera["mapEpoch"] == 2);

    // 游戏一侧断开。
    server.Close();
    QTRY_COMPARE(link.CurrentState(), WarVKLiveLinkController::State::Ended);
    QCOMPARE(status.last().at(0).toString(), QStringLiteral("WarVK 联动：已断开"));
    QVERIFY(!link.EndReason().isEmpty());
    link.GameEnded();
    QCOMPARE(problems.size(), 3);
}

void WarVKLiveLinkControllerTests::ReportsCameraThatNeverGetsAFrame() {
    const auto pairing = War3Map::Services::CreateWarVKLiveLinkPairing();
    QVERIFY(pairing.Succeeded());
    WarVKLiveLinkFakeServer server(pairing.value->pipeName);
    const std::vector<std::string> settings{WarVKCommand("camera.setLimits", "r:6000;r:16")};
    War3Map::Services::WarVKLiveLinkCamera viewport;
    viewport.targetDistance = 1650;
    bool frameReady = false; // 视口一直没有画完的帧（世界页没开、最小化或渲染停住）
    auto started = WarVKLiveLinkController::Start(pairing.value->pipeName,
        [&] { return War3Map::Result<MapState>::Success({settings, {}}); },
        [&]() -> std::optional<War3Map::Services::WarVKLiveLinkCamera> {
            if (!frameReady) return std::nullopt;
            return viewport;
        });
    QVERIFY(started.Succeeded());
    auto& link = **started.value;
    QSignalSpy problems(&link, &WarVKLiveLinkController::Problem);
    server.Accept();
    QVERIFY(server.Read()["type"] == "hello");
    server.Write(WarVKWelcome(1));
    QTRY_COMPARE(link.CurrentState(), WarVKLiveLinkController::State::Linked);
    QVERIFY(server.Read()["type"] == "batch");
    // 握手时取不到镜头（世界页可能没开）：补取 2 秒后安静放弃，不报告。
    QVERIFY(server.Quiet(std::chrono::milliseconds(0)));
    QTest::qWait(2400);
    QCOMPARE(problems.size(), 0);
    // 视口里换了镜头却一直没有完成帧：2 秒后记一条，只记一次。
    link.CameraChanged();
    QTRY_COMPARE_WITH_TIMEOUT(problems.size(), 1, 5000);
    QCOMPARE(problems.last().at(0).toString(), QStringLiteral("WARVK_LIVELINK_CAMERA_NOT_SENT"));
    QVERIFY(server.Quiet(std::chrono::milliseconds(0)) && !link.SentCamera());
    // 视口恢复后再动镜头：照常发出。
    frameReady = true;
    link.CameraChanged();
    const auto camera = server.Read();
    QVERIFY(camera["type"] == "camera" && camera["targetDistance"] == 1650.0);
    QCOMPARE(problems.size(), 1);
}

void WarVKLiveLinkControllerTests::ReportsGameWithoutLiveLink() {
    const auto pairing = War3Map::Services::CreateWarVKLiveLinkPairing();
    QVERIFY(pairing.Succeeded());
    auto started = WarVKLiveLinkController::Start(pairing.value->pipeName,
        [] { return War3Map::Result<MapState>::Success({}); }, {}, 2);
    QVERIFY(started.Succeeded());
    auto& link = **started.value;
    QSignalSpy problems(&link, &WarVKLiveLinkController::Problem);
    // 游戏退出时还没连上：停止等待并说明游戏里没有启用联动。
    link.GameEnded();
    QCOMPARE(link.CurrentState(), WarVKLiveLinkController::State::Ended);
    QCOMPARE(problems.size(), 1);
    QCOMPARE(problems.last().at(0).toString(), QStringLiteral("WARVK_LIVELINK_NEVER_CONNECTED"));
    // 副本没建的点光这一局也没有建，要说清楚。
    QVERIFY(problems.last().at(1).toString().contains(QStringLiteral("2 盏点光这一局没有建")));
    QCOMPARE(link.OmittedObjects(), std::size_t{2});
    QCOMPARE(link.StatusText(), QStringLiteral("WarVK 联动：已断开"));
}

void WarVKLiveLinkControllerTests::ReportsDayNightOverridingSun() {
    const auto pairing = War3Map::Services::CreateWarVKLiveLinkPairing();
    QVERIFY(pairing.Succeeded());
    WarVKLiveLinkFakeServer server(pairing.value->pipeName);
    std::vector<std::string> settings{WarVKCommand("lightingCycle.setCelestialMotionEnabled", "b:0"),
        WarVKCommand("sun.setDirection", "r:0;r:0;r:-1")};
    auto started = WarVKLiveLinkController::Start(pairing.value->pipeName,
        [&] { return War3Map::Result<MapState>::Success({settings, {}}); });
    QVERIFY(started.Succeeded());
    auto& link = **started.value;
    QSignalSpy problems(&link, &WarVKLiveLinkController::Problem);
    server.Accept();
    QVERIFY(server.Read()["type"] == "hello");
    // welcome 里天体运行开着是常态（编辑器还没发设置），不提示。
    server.Write(WarVKWelcome(1));
    QTRY_COMPARE(link.CurrentState(), WarVKLiveLinkController::State::Linked);
    auto batch = server.Read();
    QVERIFY(batch["type"] == "batch");
    // 回执报天体运行已关：不提示；按时间调色开着，但编辑器没发太阳颜色，也不提示。
    server.Write(Json{{"type", "ack"}, {"seq", batch["seq"]}, {"mapEpoch", 1}, {"celestialMotionEnabled", false},
        {"timeColorGradingEnabled", true}, {"results", Json::array({Json{{"ok", true}}, Json{{"ok", true}}})}});
    // 之后地图脚本又打开了天体运行：下一条回执报开，提示一次，再报不重复。
    settings.push_back(WarVKCommand("camera.setLimits", "r:6000;r:16"));
    link.SettingsChanged();
    batch = server.Read();
    QVERIFY(batch["type"] == "batch");
    QCOMPARE(problems.size(), 0);
    server.Write(Json{{"type", "ack"}, {"seq", batch["seq"]}, {"mapEpoch", 1}, {"celestialMotionEnabled", true},
        {"timeColorGradingEnabled", true}, {"results", Json::array({Json{{"ok", true}}})}});
    QTRY_COMPARE(problems.size(), 1);
    QCOMPARE(problems.last().at(0).toString(), QStringLiteral("WARVK_LIVELINK_DAY_NIGHT_ON"));
    QVERIFY(problems.last().at(1).toString().contains(QStringLiteral("太阳方向")));
    settings.back() = WarVKCommand("camera.setLimits", "r:7000;r:16");
    link.SettingsChanged();
    batch = server.Read();
    server.Write(Json{{"type", "ack"}, {"seq", batch["seq"]}, {"mapEpoch", 1}, {"celestialMotionEnabled", true},
        {"results", Json::array({Json{{"ok", true}}})}});
    QTest::qWait(200);
    QCOMPARE(problems.size(), 1);
}

QTEST_GUILESS_MAIN(WarVKLiveLinkControllerTests)
#include "WarVKLiveLinkControllerTests.moc"
