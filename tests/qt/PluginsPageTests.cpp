// 插件页与启用确认框（离屏）：列出状态和原因；选中后按钮跟着变；确认框默认按钮是“取消”，Enter 不会启用；
// 取消什么都不写；点“启用”写授权和启用列表；已启用的再点是停用，不弹确认框。
// 用户插件目录在 QStandardPaths 测试目录里，设置写进临时 ini，不碰真实设置。
#include "EditorPluginReliability.h"
#include "EditorPlugins.h"
#include "PluginConsentDialog.h"
#include "PluginsSettingsPage.h"
#include "War3MapCore/Plugins/PluginCatalog.h"
#include "War3MapCore/Plugins/PluginConsent.h"
#include "War3MapCore/Plugins/PluginReliability.h"
#include "../support/PluginPackageFixture.h"

#include <filesystem>

#include <QApplication>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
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

        // 点“启用”：写授权和启用列表；本版本不加载外部插件，状态是已确认、未加载。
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
    }

    // 启动提示（P3p）：安装清单列了却对不上的官方插件包进问题列表；安装清单没列的不提示。
    // 上次渲染后端崩溃：这次启动把设置改回 D3D11、账本里清掉、给一条提示，warvk 不自动停用。放在最后：会改本进程的插件状态。
    void StartupNoticesForBrokenPackageAndRenderFallback() {
        Plugins::InstalledPluginPackages broken;
        broken.problems.push_back({"warvk", {}, {{DiagnosticSeverity::Error, "Plugins", "PLUGIN_PACKAGE_INCOMPLETE",
            "预览版插件的安装不完整或被改过（缺少文件 plugins/warvk/plugin.json），请重新解压编辑器。", std::nullopt}}, true});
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
                return notice.text.contains(QStringLiteral("请重新解压编辑器")) && !notice.text.contains(QStringLiteral("WarVK"));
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
