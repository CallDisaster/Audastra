// WarVK 联动界面控制器的离线测试：假管道服务端扮演游戏一侧，不启动游戏。
#include "WarVKLiveLinkController.h"
#include "../support/WarVKLiveLinkFakeServer.h"

#include <QSignalSpy>
#include <QtTest>

#include <string>
#include <vector>

using War3Map::QtApp::WarVKLiveLinkController;
using War3Map::Testing::WarVKCommand;
using War3Map::Testing::WarVKLiveLinkFakeServer;
using War3Map::Testing::WarVKWelcome;
using Json = nlohmann::json;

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
    void ReportsGameWithoutLiveLink();
};

void WarVKLiveLinkControllerTests::SendsMapSettingsAndFollowsEdits() {
    const auto pairing = War3Map::Services::CreateWarVKLiveLinkPairing();
    QVERIFY(pairing.Succeeded());
    WarVKLiveLinkFakeServer server(pairing.value->pipeName);
    const auto limits = WarVKCommand("camera.setLimits", "r:6000;r:16");
    const auto sun = WarVKCommand("sun.setDirection", "r:0;r:0;r:-1");
    std::vector<std::string> settings{limits, sun};
    bool readable = true;
    auto started = WarVKLiveLinkController::Start(pairing.value->pipeName, [&]() -> War3Map::Result<std::vector<std::string>> {
        if (!readable) return War3Map::Result<std::vector<std::string>>::Failure("Test", "TEST_SETTINGS_UNREADABLE", "读不出");
        return War3Map::Result<std::vector<std::string>>::Success(settings);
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

    // 游戏拒绝的命令记成警告，写明是哪条命令和原因。
    server.Write(Json{{"type", "ack"}, {"seq", batch["seq"]}, {"mapEpoch", 1},
        {"results", Json::array({Json{{"ok", true}}, Json{{"ok", false}, {"error", "sun locked"}}})}});
    QTRY_COMPARE(problems.size(), 1);
    QCOMPARE(problems.last().at(0).toString(), QStringLiteral("WARVK_LIVELINK_REJECTED"));
    QVERIFY(problems.last().at(1).toString().contains(QString::fromStdString(sun)));
    QVERIFY(problems.last().at(1).toString().contains(QStringLiteral("sun locked")));

    // 没变就不发；只改了一条就只发这一条。
    link.SettingsChanged();
    QVERIFY(server.Quiet(std::chrono::milliseconds(150)));
    settings[1] = WarVKCommand("sun.setDirection", "r:0.5;r:0;r:-1");
    link.SettingsChanged();
    QCOMPARE(Commands(server.Read()), std::vector<std::string>{settings[1]});

    // 清掉一项设置：先复原，再整份发剩下的。
    settings.erase(settings.begin());
    link.SettingsChanged();
    QVERIFY(server.Read()["type"] == "reset");
    QCOMPARE(Commands(server.Read()), settings);

    // 设置读不出时不发，记警告。
    readable = false;
    link.SettingsChanged();
    QCOMPARE(problems.size(), 2);
    QCOMPARE(problems.last().at(0).toString(), QStringLiteral("TEST_SETTINGS_UNREADABLE"));
    readable = true;

    // 游戏里重进地图：整份重发。
    server.Write(Json{{"type", "epoch"}, {"mapEpoch", 2}, {"width", 1902}, {"height", 963}});
    // 重发由界面线程处理事件后发出：转事件循环，等游戏一侧收到数据再读。
    QTRY_VERIFY(!server.Quiet(std::chrono::milliseconds(0)));
    batch = server.Read();
    QVERIFY(batch["mapEpoch"] == 2);
    QCOMPARE(Commands(batch), settings);

    // 游戏一侧断开。
    server.Close();
    QTRY_COMPARE(link.CurrentState(), WarVKLiveLinkController::State::Ended);
    QCOMPARE(status.last().at(0).toString(), QStringLiteral("WarVK 联动：已断开"));
    QVERIFY(!link.EndReason().isEmpty());
    link.GameEnded();
    QCOMPARE(problems.size(), 2);
}

void WarVKLiveLinkControllerTests::ReportsGameWithoutLiveLink() {
    const auto pairing = War3Map::Services::CreateWarVKLiveLinkPairing();
    QVERIFY(pairing.Succeeded());
    auto started = WarVKLiveLinkController::Start(pairing.value->pipeName,
        [] { return War3Map::Result<std::vector<std::string>>::Success({}); });
    QVERIFY(started.Succeeded());
    auto& link = **started.value;
    QSignalSpy problems(&link, &WarVKLiveLinkController::Problem);
    // 游戏退出时还没连上：停止等待并说明游戏里没有启用联动。
    link.GameEnded();
    QCOMPARE(link.CurrentState(), WarVKLiveLinkController::State::Ended);
    QCOMPARE(problems.size(), 1);
    QCOMPARE(problems.last().at(0).toString(), QStringLiteral("WARVK_LIVELINK_NEVER_CONNECTED"));
    QCOMPARE(link.StatusText(), QStringLiteral("WarVK 联动：已断开"));
}

QTEST_GUILESS_MAIN(WarVKLiveLinkControllerTests)
#include "WarVKLiveLinkControllerTests.moc"
