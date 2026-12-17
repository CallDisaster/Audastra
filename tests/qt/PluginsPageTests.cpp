// 插件页与启用确认框（离屏）：列出状态和原因；选中后按钮跟着变；确认框默认按钮是“取消”，Enter 不会启用；
// 取消什么都不写；点“启用”写授权和启用列表；已启用的再点是停用，不弹确认框。
// 用户插件目录在 QStandardPaths 测试目录里，设置写进临时 ini，不碰真实设置。
#include "EditorPluginReliability.h"
#include "EditorPlugins.h"
#include "PluginConsentDialog.h"
#include "PluginPanelView.h"
#include "PluginUndoMark.h"
#include "PluginsSettingsPage.h"
#include "War3MapCore/Plugins/PluginCatalog.h"
#include "War3MapCore/Plugins/PluginConsent.h"
#include "War3MapCore/Plugins/PluginManifest.h"
#include "War3MapCore/Plugins/PluginReliability.h"
#include "../support/PluginPackageFixture.h"

#include <filesystem>
#include <span>

#include <QApplication>
#include <QCheckBox>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QListWidget>
#include <QGroupBox>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <algorithm>

using namespace War3Map;
using namespace War3Map::QtApp;

namespace {
bool WriteText(const QString& path, const QByteArray& bytes) {
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
}

// 模态确认框出现后点它的一个按钮。
void AnswerConsent(const char* button) {
    QTimer::singleShot(0, [button] {
        if (auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            dialog && dialog->objectName() == QStringLiteral("pluginConsentDialog"))
            if (auto* target = dialog->findChild<QPushButton*>(QString::fromLatin1(button))) target->click();
    });
}

QString GrantKey() { return QString::fromStdString(Plugins::PluginGrantSettingsKey("fixok")); }
QString EnabledKey() { return QString::fromLatin1(Plugins::kEnabledPluginsSettingsKey.data(), Plugins::kEnabledPluginsSettingsKey.size()); }
} // namespace

class PluginsPageTests final : public QObject {
    Q_OBJECT
    QTemporaryDir settingsRoot_;
    QString userPlugins_;
    QSettings::Format oldFormat_ = QSettings::NativeFormat;

private slots:
    void initTestCase() {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("AudastraTests"));
        QCoreApplication::setApplicationName(QStringLiteral("plugins-page-tests"));
        QVERIFY(settingsRoot_.isValid());
        oldFormat_ = QSettings::defaultFormat();
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsRoot_.path());
        userPlugins_ = UserPluginsDirectory();
        QVERIFY(!userPlugins_.isEmpty());
        QVERIFY(QDir(userPlugins_).removeRecursively());
        const QByteArray head = R"("schema":1,"name":"Fixture","version":"1.0.0","publisher":"Test")";
        QVERIFY(WriteText(userPlugins_ + QStringLiteral("/fixapi/plugin.json"), "{" + head + R"(,"id":"fixapi","api":"^2.0"})"));
        QVERIFY(WriteText(userPlugins_ + QStringLiteral("/fixok/plugin.json"), "{" + head
            + R"(,"id":"fixok","api":"^1.0","description":"合法的用户目录插件。","permissions":["map.read"],)"
              R"("runtimes":{"lua":{"main":"lua/main.lua"}},"contributes":{"commands":[{"id":"hello","title":"打个招呼","handler":"hello"}]}})"));
        QVERIFY(WriteText(userPlugins_ + QStringLiteral("/fixok/lua/main.lua"), "return {}\n"));
    }
    void cleanupTestCase() {
        QDir(userPlugins_).removeRecursively();
        QSettings::setDefaultFormat(oldFormat_);
    }
    void init() { QSettings().clear(); }

    void ConsentDialogDefaultsToCancel() {
        const auto records = ScanEditorPlugins();
        const auto found = std::find_if(records.begin(), records.end(), [](const Plugins::PluginRecord& record) { return record.id == "fixok"; });
        QVERIFY(found != records.end());
        QCOMPARE(found->state, Plugins::PluginState::Disabled);
        QCOMPARE(found->fingerprint.size(), std::size_t{64});

        PluginConsentDialog dialog(*found);
        auto* cancel = dialog.findChild<QPushButton*>(QStringLiteral("pluginConsentCancel"));
        auto* enable = dialog.findChild<QPushButton*>(QStringLiteral("pluginConsentEnable"));
        auto* details = dialog.findChild<QPlainTextEdit*>(QStringLiteral("pluginConsentDetails"));
        QVERIFY(cancel && enable && details);
        QVERIFY(cancel->isDefault());
        QVERIFY(!enable->isDefault() && !enable->autoDefault());
        QVERIFY(details->toPlainText().contains(QStringLiteral("map.read")));
        QVERIFY(details->toPlainText().contains(QString::fromStdString(found->fingerprint)));
        QVERIFY(details->toPlainText().contains(QStringLiteral("打个招呼")));
        dialog.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dialog));
        QVERIFY(cancel->isDefault() && !enable->isDefault());
        // Enter 落在“取消”上。
        QTest::keyClick(&dialog, Qt::Key_Return);
        QCOMPARE(dialog.result(), static_cast<int>(QDialog::Rejected));

        PluginConsentDialog second(*found);
        second.show();
        QTest::mouseClick(second.findChild<QPushButton*>(QStringLiteral("pluginConsentEnable")), Qt::LeftButton);
        QCOMPARE(second.result(), static_cast<int>(QDialog::Accepted));
        // 确认框本身不写设置；写授权和启用列表的是插件页确认之后。
        QVERIFY(!QSettings().contains(GrantKey()));
    }

    // 改动编辑器底层的插件：确认框换标题、加提醒，逐项列出 hook；默认仍是取消。普通插件没有这条提醒。
    void UnsafeConsentDialogWarns() {
        const std::string text = R"({"schema":1,"id":"riskdemo","name":"底层示例","version":"1.0.0","api":"^1.0",
"runtimes":{"lua":{"main":"lua/main.lua"}},"permissions":["game.env"],
"unsafe":{"hooks":[{"target":"mapTest.prepare","mode":"before","reason":"写测试环境变量","handler":"onPrepare"}]}})";
        auto manifest = Plugins::ParsePluginManifest(std::as_bytes(std::span(text.data(), text.size())));
        QVERIFY(manifest.Succeeded() && manifest.value);
        Plugins::PluginRecord record;
        record.id = "riskdemo";
        record.name = "底层示例";
        record.location = Plugins::PluginLocation::User;
        record.manifest = std::move(*manifest.value);
        PluginConsentDialog dialog(record);
        QVERIFY(dialog.windowTitle().contains(QStringLiteral("改动编辑器底层")));
        auto* warning = dialog.findChild<QLabel*>(QStringLiteral("pluginConsentUnsafeWarning"));
        QVERIFY(warning && warning->text().contains(QStringLiteral("任何事")));
        auto* details = dialog.findChild<QPlainTextEdit*>(QStringLiteral("pluginConsentDetails"));
        QVERIFY(details && details->toPlainText().contains(QStringLiteral("底层改动：mapTest.prepare（调用前）：写测试环境变量")));
        QVERIFY(dialog.findChild<QPushButton*>(QStringLiteral("pluginConsentCancel"))->isDefault());
        const auto records = ScanEditorPlugins();
        const auto plain = std::find_if(records.begin(), records.end(), [](const Plugins::PluginRecord& item) { return item.id == "fixok"; });
        QVERIFY(plain != records.end());
        PluginConsentDialog standard(*plain);
        QVERIFY(!standard.findChild<QLabel*>(QStringLiteral("pluginConsentUnsafeWarning")) && standard.windowTitle() == QStringLiteral("启用插件"));
    }

    // 性能出口：插件面板的列表一次放 5000 行（地图的全部对象），1 秒内建好，行数不被控件上限截掉。
    void PanelListsFiveThousandRows() {
        QJsonArray rows;
        for (int i = 0; i < 5000; ++i)
            rows.append(QJsonObject{{"text", QStringLiteral("单位 %1").arg(i)}, {"operator", "pick"}, {"args", QJsonObject{{"i", i}}}});
        const QJsonObject layout{{"kind", "column"}, {"items", QJsonArray{QJsonObject{{"kind", "list"}, {"rows", rows}, {"height", 300}}}}};
        PluginPanelView view([](const QString&) { return QJsonValue(QJsonValue::Undefined); });
        view.resize(400, 400);
        view.show();
        QElapsedTimer timer;
        timer.start();
        view.SetLayout(layout);
        QCoreApplication::processEvents();
        const auto elapsed = timer.elapsed();
        auto* list = view.findChild<QListWidget*>(QStringLiteral("pluginList"));
        QVERIFY(list);
        QCOMPARE(list->count(), 5000);
        QVERIFY2(elapsed < 1000, qPrintable(QStringLiteral("%1 毫秒").arg(elapsed)));
        // 双击一行：发出操作请求，参数原样带回。
        QString requested;
        QJsonValue args;
        connect(&view, &PluginPanelView::OperatorRequested, this, [&](const QString& op, const QJsonValue& value) { requested = op; args = value; });
        emit list->itemActivated(list->item(4999));
        QCOMPARE(requested, QStringLiteral("pick"));
        QCOMPARE(args.toObject().value("i").toInt(), 4999);
    }

    // 画布：按形状列表画，点击时按矩形从后往前命中，坐标和命中的 id 交给插件的操作；没点中时不带 id。
    // 插件执行前后的撤销栈：撤销栈满了（加一条丢最老一条、位置不变）也能数清这次加了几条，撤回和标注都只动这几条。
    void UndoMarkCountsPushesAtTheLimit() {
        struct Step : QUndoCommand {
            explicit Step(QString text, int* value) : value_(value) { setText(std::move(text)); }
            void redo() override { ++*value_; }
            void undo() override { --*value_; }
            int* value_;
        };
        int value = 0;
        QUndoStack stack;
        stack.setUndoLimit(4);
        for (int i = 0; i < 4; ++i) stack.push(new Step(QStringLiteral("用户%1").arg(i), &value));
        QCOMPARE(stack.index(), 4);
        {
            // 满栈加两条：位置不变，仍数出 2；撤回后只剩用户自己的修改。
            War3Map::QtApp::PluginUndoMark mark({&stack});
            stack.push(new Step(QStringLiteral("a"), &value));
            stack.push(new Step(QStringLiteral("b"), &value));
            QCOMPARE(stack.index(), 4);
            QCOMPARE(mark.Added(0), 2);
            QVERIFY(!mark.Unrecoverable());
            QVERIFY(mark.Label(QStringLiteral("插件")));
            QCOMPARE(stack.text(3), QStringLiteral("插件：b"));
            QCOMPARE(stack.text(1), QStringLiteral("用户3"));
            QVERIFY(mark.Rollback());
            QCOMPARE(stack.index(), 2);
            QCOMPARE(value, 4);
            // 撤回的项不留作重做。
            QCOMPARE(stack.count(), 2);
            QVERIFY(!stack.canRedo());
        }
        {
            // 加的次数超过上限：栈里全是这次的，能撤的全撤，并报告最早的撤不回。
            War3Map::QtApp::PluginUndoMark mark({&stack});
            for (int i = 0; i < 6; ++i) stack.push(new Step(QStringLiteral("x%1").arg(i), &value));
            QCOMPARE(mark.Added(0), 4);
            QVERIFY(mark.Unrecoverable());
        }
        {
            // 没有新增、只是往回撤：不算这次的修改。
            War3Map::QtApp::PluginUndoMark mark({&stack});
            stack.undo();
            QCOMPARE(mark.Added(0), 0);
            QVERIFY(!mark.Rollback());
        }
    }

    void CanvasDrawsAndHitTests() {
        const QJsonArray shapes{
            QJsonObject{{"kind", "rect"}, {"x", 10}, {"y", 10}, {"w", 100}, {"h", 50}, {"fill", "#335577"}, {"id", "back"}},
            QJsonObject{{"kind", "rect"}, {"x", 40}, {"y", 20}, {"w", 20}, {"h", 20}, {"stroke", "#ffffff"}, {"id", 7}},
            QJsonObject{{"kind", "line"}, {"x1", 0}, {"y1", 0}, {"x2", 200}, {"y2", 100}, {"color", "#ff0000"}, {"width", 2}},
            QJsonObject{{"kind", "text"}, {"x", 12}, {"y", 90}, {"text", "画布"}}};
        const QJsonObject layout{{"kind", "column"}, {"items", QJsonArray{QJsonObject{{"kind", "canvas"}, {"width", 200}, {"height", 100},
            {"shapes", shapes}, {"operator", "clicked"}, {"background", "#202020"}}}}};
        PluginPanelView view([](const QString&) { return QJsonValue(QJsonValue::Undefined); });
        view.resize(300, 200);
        view.show();
        view.SetLayout(layout);
        auto* canvas = view.findChild<QWidget*>(QStringLiteral("pluginCanvas"));
        QVERIFY(canvas);
        QCOMPARE(canvas->size(), QSize(200, 100));
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        const auto image = canvas->grab().toImage();
        QCOMPARE(image.pixelColor(150 * image.width() / 200, 80 * image.height() / 100).name(), QStringLiteral("#202020"));
        QCOMPARE(image.pixelColor(20 * image.width() / 200, 50 * image.height() / 100).name(), QStringLiteral("#335577"));
        QList<QJsonObject> clicks;
        connect(&view, &PluginPanelView::OperatorRequested, this, [&](const QString& op, const QJsonValue& args) {
            QCOMPARE(op, QStringLiteral("clicked"));
            clicks << args.toObject();
        });
        QTest::mouseClick(canvas, Qt::LeftButton, {}, QPoint(50, 30));   // 两个矩形重叠处：后画的（id 7）在上面
        QTest::mouseClick(canvas, Qt::LeftButton, {}, QPoint(20, 50));   // 只有底下的矩形
        QTest::mouseClick(canvas, Qt::LeftButton, {}, QPoint(150, 80));  // 空白处
        QCOMPARE(clicks.size(), 3);
        QCOMPARE(clicks[0].value("id").toInt(), 7);
        QCOMPARE(clicks[0].value("x").toInt(), 50);
        QCOMPARE(clicks[1].value("id").toString(), QStringLiteral("back"));
        QVERIFY(!clicks[2].contains("id"));
        QCOMPARE(clicks[2].value("y").toInt(), 80);
    }

    // 改动编辑器底层、没在这一版测过的插件：列为不兼容，“底层改动”一栏写出挂点，按钮是“仍然尝试…”；
    // 记下“仍然尝试”以后照常走“启用…”确认；停用时一并去掉。
    void UntestedDangerousPluginCanBeTried() {
        const QByteArray head = R"("schema":1,"name":"Risk","version":"1.0.0","publisher":"Test")";
        QVERIFY(WriteText(userPlugins_ + QStringLiteral("/fixrisk/plugin.json"), "{" + head
            + R"(,"id":"fixrisk","api":"^1.0","runtimes":{"lua":{"main":"lua/main.lua"}},)"
              R"("unsafe":{"hooks":[{"target":"mapTest.prepare","mode":"before","reason":"r","handler":"onPrepare"}],"testedEditors":["99.0.0"]}})"));
        QVERIFY(WriteText(userPlugins_ + QStringLiteral("/fixrisk/lua/main.lua"), "return { onPrepare = function() end }\n"));
        struct Remove {
            QString path;
            ~Remove() { QDir(path).removeRecursively(); }
        } remove{userPlugins_ + QStringLiteral("/fixrisk")};
        PluginsSettingsPage page;
        auto* table = page.findChild<QTableWidget*>(QStringLiteral("pluginsTable"));
        auto* toggle = page.findChild<QPushButton*>(QStringLiteral("pluginsToggle"));
        QVERIFY(table && toggle);
        const auto rowOf = [table](const QString& id) {
            for (int row = 0; row < table->rowCount(); ++row)
                if (table->item(row, 1) && table->item(row, 1)->text() == id) return row;
            return -1;
        };
        auto row = rowOf(QStringLiteral("fixrisk"));
        QVERIFY(row >= 0);
        QCOMPARE(table->item(row, 4)->text(), PluginStateLabel(Plugins::PluginState::Incompatible));
        QVERIFY(table->item(row, 6)->text().contains(QStringLiteral("mapTest.prepare（调用前）")));
        QVERIFY(table->item(rowOf(QStringLiteral("fixok")), 6)->text().isEmpty());
        table->setCurrentCell(row, 0);
        QCOMPARE(toggle->text(), QStringLiteral("仍然尝试…"));
        QVERIFY(toggle->isEnabled());
        SetPluginTryUntested(QStringLiteral("fixrisk"), true);
        page.Refresh();
        row = rowOf(QStringLiteral("fixrisk"));
        QCOMPARE(table->item(row, 4)->text(), PluginStateLabel(Plugins::PluginState::Disabled));
        table->setCurrentCell(row, 0);
        QCOMPARE(toggle->text(), QStringLiteral("启用…"));
        DisableThirdPartyPlugin(QStringLiteral("fixrisk"));
        QVERIFY(!QSettings().contains(QString::fromStdString(std::string(Plugins::kTryUntestedPluginsSettingsKey))));
    }

    void PageShowsStatesAndEnablesOnlyAfterConsent() {
        PluginsSettingsPage page;
        page.resize(900, 600);
        page.show();
        auto* table = page.findChild<QTableWidget*>(QStringLiteral("pluginsTable"));
        auto* toggle = page.findChild<QPushButton*>(QStringLiteral("pluginsToggle"));
        auto* details = page.findChild<QPlainTextEdit*>(QStringLiteral("pluginsDetails"));
        QVERIFY(table && toggle && details);
        const auto rowOf = [table](const QString& id) {
            for (int row = 0; row < table->rowCount(); ++row)
                if (table->item(row, 1) && table->item(row, 1)->text() == id) return row;
            return -1;
        };
        QVERIFY(rowOf(QStringLiteral("fixapi")) >= 0 && rowOf(QStringLiteral("fixok")) >= 0);
        // 不兼容的插件：状态和原因都写出来，不能启用。
        QCOMPARE(table->item(rowOf(QStringLiteral("fixapi")), 4)->text(), PluginStateLabel(Plugins::PluginState::Incompatible));
        QVERIFY(table->item(rowOf(QStringLiteral("fixapi")), 5)->text().contains(QStringLiteral("^2.0")));
        table->setCurrentCell(rowOf(QStringLiteral("fixapi")), 0);
        QVERIFY(!toggle->isEnabled());
        // 合法但没启用的插件：可以“启用…”，详情里有说明。
        table->setCurrentCell(rowOf(QStringLiteral("fixok")), 0);
        QVERIFY(toggle->isEnabled());
        QCOMPARE(toggle->text(), QStringLiteral("启用…"));
        QVERIFY(details->toPlainText().contains(QStringLiteral("合法的用户目录插件")));

        // 确认框里取消：什么都不写。
        AnswerConsent("pluginConsentCancel");
        toggle->click();
        QVERIFY(!QSettings().contains(GrantKey()));
        QVERIFY(!QSettings().value(EnabledKey()).toStringList().contains(QStringLiteral("fixok")));
        QCOMPARE(table->item(rowOf(QStringLiteral("fixok")), 4)->text(), PluginStateLabel(Plugins::PluginState::Disabled));

        // 点“启用”：写授权和启用列表，状态是已启用（重启后加载）。
        AnswerConsent("pluginConsentEnable");
        toggle->click();
        QVERIFY(QSettings().contains(GrantKey()));
        QVERIFY(QSettings().value(EnabledKey()).toStringList().contains(QStringLiteral("fixok")));
        QCOMPARE(table->item(rowOf(QStringLiteral("fixok")), 4)->text(), PluginStateLabel(Plugins::PluginState::NotLoaded));
        QCOMPARE(toggle->text(), QStringLiteral("停用"));

        // 已启用的再点：停用，不弹确认框；授权留着。
        toggle->click();
        QVERIFY(!QSettings().value(EnabledKey()).toStringList().contains(QStringLiteral("fixok")));
        QVERIFY(QSettings().contains(GrantKey()));
        QCOMPARE(toggle->text(), QStringLiteral("启用…"));

        // 这次运行加载成功、清单有设置描述的插件：下方显示它的设置；改了写进插件自己的设置，并通知运行时重画面板。
        SetPluginSettingsLayout(QStringLiteral("fixok"),
            QStringLiteral(R"({"kind":"column","items":[{"kind":"prop","key":"loud","type":"bool","text":"大声","default":false}]})"));
        QStringList notified;
        SetPluginSettingChangedHandler([&notified](const QString& id) { notified << id; });
        auto* box = page.findChild<QGroupBox*>(QStringLiteral("pluginsSettingsBox"));
        QVERIFY(box);
        table->setCurrentCell(rowOf(QStringLiteral("fixapi")), 0);
        QVERIFY(box->isHidden());
        table->setCurrentCell(rowOf(QStringLiteral("fixok")), 0);
        QVERIFY(!box->isHidden());
        auto* loud = page.findChild<QCheckBox*>(QStringLiteral("pluginProp_loud"));
        QVERIFY(loud && !loud->isChecked());
        loud->setChecked(true);
        QCOMPARE(QSettings().value(QStringLiteral("plugins/settings/fixok/loud")).toString(), QStringLiteral("true"));
        QCOMPARE(notified, QStringList{QStringLiteral("fixok")});
        // 再选回来，勾选框按存下的值显示（旧的控件延后删除，先让它删掉再找）。
        table->setCurrentCell(rowOf(QStringLiteral("fixapi")), 0);
        table->setCurrentCell(rowOf(QStringLiteral("fixok")), 0);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCOMPARE(page.findChildren<QCheckBox*>(QStringLiteral("pluginProp_loud")).size(), 1);
        loud = page.findChild<QCheckBox*>(QStringLiteral("pluginProp_loud"));
        QVERIFY(loud && loud->isChecked());
        SetPluginSettingChangedHandler({});
        SetPluginSettingsLayout(QStringLiteral("fixok"), {});
        QSettings().remove(QStringLiteral("plugins/settings/fixok"));
    }

    // 启动提示（P3p）：安装清单列了却对不上的官方插件包进问题列表；安装清单没列的不提示。
    // 上次渲染后端崩溃：这次启动把设置改回 D3D11、账本里清掉、给一条提示，warvk 不自动停用。放在最后：会改本进程的插件状态。
    void StartupNoticesForBrokenPackageAndRenderFallback() {
        Plugins::InstalledPluginPackages broken;
        broken.problems.push_back({"warvk", {}, {{DiagnosticSeverity::Error, "Plugins", "PLUGIN_PACKAGE_INCOMPLETE",
            "插件“WarVK”的安装不完整或被改过（缺少文件 plugins/warvk/plugin.json），请重新解压编辑器。", std::nullopt}}, true});
        const auto codes = [] {
            QStringList list;
            for (const auto& notice : PluginStartupNotices()) list << notice.code;
            return list;
        };
        {
            const War3Map::Testing::PluginPackageFixture fixture(broken);
            QVERIFY(codes().contains(QStringLiteral("PLUGIN_PACKAGE_INCOMPLETE")));
            const auto notices = PluginStartupNotices();
            QVERIFY(std::any_of(notices.begin(), notices.end(), [](const PluginStartupNotice& notice) {
                return notice.text.contains(QStringLiteral("请重新解压编辑器")) && notice.text.contains(QStringLiteral("插件“WarVK”"));
            }));
        }
        broken.problems[0].visible = false;
        {
            const War3Map::Testing::PluginPackageFixture fixture(broken);
            QVERIFY(!codes().contains(QStringLiteral("PLUGIN_PACKAGE_INCOMPLETE")));
        }

        const War3Map::Testing::PluginPackageFixture installed(War3Map::Testing::WarVKPackage::Present);
        const auto ledgerPath = std::filesystem::path(PluginLedgerPath().toStdWString());
        QVERIFY(!ledgerPath.empty());
        Plugins::PluginLedger ledger;
        Plugins::PluginCrash crash;
        crash.pluginId = "warvk"; crash.contribution = std::string(Plugins::kRenderBackendsContribution); crash.contributionId = "vulkan";
        crash.source = "module"; crash.location = "war3-render-vulkan.dll+0x1234"; crash.code = "0xC0000005"; crash.at = "2026-12-08 23:00:00";
        Plugins::RecordPluginCrash(ledger, crash);
        QVERIFY(ledger.autoDisabled.empty() && ledger.renderFallbacks.size() == 1);
        QVERIFY(Plugins::WritePluginLedger(ledgerPath, ledger).Succeeded());
        QSettings().setValue(QStringLiteral("world/renderBackend"), QStringLiteral("vulkan"));

        StartManagedPluginStartup();
        QCOMPARE(QSettings().value(QStringLiteral("world/renderBackend")).toString(), QStringLiteral("d3d11"));
        QVERIFY(codes().contains(QStringLiteral("PLUGIN_RENDER_BACKEND_FALLBACK")));
        QVERIFY(!codes().contains(QStringLiteral("PLUGIN_AUTO_DISABLED")));
        const auto notices = PluginStartupNotices();
        QVERIFY(std::any_of(notices.begin(), notices.end(), [](const PluginStartupNotice& notice) {
            return notice.code == QStringLiteral("PLUGIN_RENDER_BACKEND_FALLBACK") && notice.text.contains(QStringLiteral("D3D11"))
                && notice.text.contains(QStringLiteral("设置 → 世界特效"));
        }));
        const auto reread = Plugins::ReadPluginLedger(ledgerPath);
        QVERIFY(reread.Succeeded() && reread.value && reread.value->renderFallbacks.empty() && reread.value->autoDisabled.empty());
        QVERIFY(Plugins::PluginEntriesShown(Plugins::kWarVKPluginId));
        MarkPluginStartupReady();
    }
};

QTEST_MAIN(PluginsPageTests)
#include "PluginsPageTests.moc"
