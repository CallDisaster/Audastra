#include "MainWindow.h"
#include "WorldRenderAdapter.h"
#include "WorldAnimationPlayer.h"
#include "ApplicationIdentity.h"
#include "../QtCommon/DiagnosticTimings.h"
#include "War3MapCore/DiagnosticTrace.h"
#include "War3MapCore/Render/ModelAnimation.h"
#include "ProgramIssueApplication.h"
#include "McpProductTools.h"
#include "EditorPlugins.h"
#include "EditorPluginReliability.h"
#include "../QtCommon/ApplicationPaths.h"
#include "../QtCommon/PluginEntrySettings.h"
#include "../QtCommon/PluginEditorSettings.h"
#include "War3MapCore/Update/UpdateInstaller.h"
#include "War3MapCore/ApplicationPaths.h"
#include "War3MapCore/Plugins/InstalledPluginPackages.h"

#include "Fonts/FontLoader.h"
#include "Widgets/InjectedText.h"
#include "Widgets/PlainToolTip.h"

#include <QApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QScopeGuard>
#include <QSettings>
#include <QCoreApplication>
#include <QLibraryInfo>
#include <QLocale>
#include <QTextStream>
#include <QTimer>
#include <QTranslator>
#include <QScreen>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QSysInfo>

#include "War3MapCore/Feedback/RunLog.h"
#include "GuiStallWatch.h"
#include "MeasurementSaveGuard.h"
#include "ProbeCamera.h"
#include "AppHelpers.h"
#include "StartupGameData.h"
#include "ErrorReportEnvironment.h"
#include "AudastraVersion.generated.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <limits>
#include <optional>
#include <vector>

namespace {
QtMessageHandler previousMessageHandler = nullptr;

// Qt 自身的警告与错误也进运行日志；调试信息不记。
void RunLogMessages(QtMsgType type, const QMessageLogContext& context, const QString& message) {
    if (type != QtDebugMsg && type != QtInfoMsg) {
        std::string text = message.toStdString();
        if (context.category && std::string_view(context.category) != "default") text += "（" + std::string(context.category) + "）";
        War3Map::RunLog::Write(type == QtWarningMsg ? War3Map::RunLog::Level::Warning : War3Map::RunLog::Level::Error, "Qt", text);
    }
    if (previousMessageHandler) previousMessageHandler(type, context, message);
}

// 运行日志：每次运行一份，放在本机数据目录 logs 下，出错时随错误报告导出。自动化探针不记。
void StartRunLog(const QStringList& arguments) {
    const auto directory = std::filesystem::path(
        QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation).toStdWString()) / L"logs";
    War3Map::RunLog::Options options;
    options.directory = directory;
    options.header = "Audastra " + std::string(War3Map::BuildInfo::Version) + "（" + std::string(War3Map::BuildInfo::Commit) + "）\n"
        + "程序：" + QCoreApplication::applicationFilePath().toStdString() + "\n"
        + "参数：" + arguments.mid(1).join(QLatin1Char(' ')).toStdString() + "\n"
        + "系统：" + QSysInfo::prettyProductName().toStdString() + "（" + QSysInfo::kernelVersion().toStdString() + "）";
    if (!War3Map::RunLog::Start(options).Succeeded()) return;
    War3Map::QtFeedback::InstallCrashCapture(directory);
    previousMessageHandler = qInstallMessageHandler(RunLogMessages);
}

// 启动预读与窗口创建并行（StartupGameData.h）：游戏目录与 UI 根按随后实际生效的来源取，命令行优先，
// 正常启动时再看本机设置。取用时还会核对，不一致就丢掉照常现读，所以这里取错只会少省时间，不会用错数据。
void StartGameDataPrefetch(const QStringList& arguments, bool readSettings) {
    const auto option = [&arguments](const QString& name) {
        const qsizetype at = arguments.indexOf(name);
        return at >= 0 && at + 1 < arguments.size() ? std::filesystem::path(arguments[at + 1].toStdWString()) : std::filesystem::path{};
    };
    auto gameRoot = option(QStringLiteral("--game-root"));
    auto toolRoot = option(QStringLiteral("--ui-root"));
    if (readSettings) {
        const QSettings settings;
        if (gameRoot.empty()) gameRoot = std::filesystem::path(settings.value(QStringLiteral("war3/gameRoot")).toString().toStdWString());
        if (toolRoot.empty()) toolRoot = std::filesystem::path(settings.value(QStringLiteral("ui/dataRoot")).toString().toStdWString());
    }
    if (!toolRoot.empty()) {
        toolRoot = AppDetail::NormalizeUiDataRoot(toolRoot);
        if (!AppDetail::HasUiCatalogConfig(toolRoot)) toolRoot.clear();
    }
    War3Map::QtProject::StartStartupGameDataPrefetch(std::move(toolRoot), std::move(gameRoot));
}

int RunApplication(War3Map::QtFeedback::ProgramIssueApplication& application) {
    // 预读没被取走就退出时（参数错、探针提前返回）先等它做完，不让工作线程跨进静态对象析构。
    const auto prefetchJoin = qScopeGuard([] { War3Map::QtProject::WaitStartupGameDataPrefetch(); });
    const QStringList arguments = application.arguments();
    const auto profileIndex = arguments.indexOf(QStringLiteral("--settings-profile"));
    QString settingsProfile;
    if (profileIndex >= 0) {
        if (arguments.count(QStringLiteral("--settings-profile")) != 1 || profileIndex + 1 >= arguments.size()) {
            QTextStream(stderr) << "SETTINGS_PROFILE_INVALID: --settings-profile 需要且仅允许一个名称。\n"; return 1;
        }
        settingsProfile = arguments[profileIndex + 1];
        if (!War3Map::IsValidEditorSettingsProfile(settingsProfile.toStdString())) {
            QTextStream(stderr) << "SETTINGS_PROFILE_INVALID: 名称须为1至48位ASCII字母、数字、下划线或连字符，首位须为字母或数字。\n"; return 1;
        }
    }
    // --safe-mode：第三方插件不加载，内置插件（core 除外）的入口本次也关掉；数据通路照跑。
    War3Map::QtApp::ApplyPluginSafeModeArgument(arguments.contains(QStringLiteral("--safe-mode")));
    War3Map::QtCommon::ConfigureDiagnosticTimings(arguments.contains(QStringLiteral("--diagnostic-timings")));
    // 界面卡顿超过半秒就把卡住的时长和当时所在的步骤写进运行日志（启动阶段的卡顿也算）。
    const War3Map::QtFeedback::GuiStallWatch stallWatch(&application);
    if (War3Map::QtCommon::DiagnosticTimingsEnabled())
        War3Map::DiagnosticTrace::Configure([](std::string_view event) {
            War3Map::QtCommon::DiagnosticTimingEvent(std::string(event) + ";thread="
                + std::to_string(std::hash<std::thread::id>{}(std::this_thread::get_id())));
        });
    War3Map::QtCommon::StartDiagnosticHeartbeat(&application);
    const bool saveInProcessOnly = arguments.contains(QStringLiteral("--in-process-only"));
    War3Map::QtApp::ConfigureApplicationIdentity(settingsProfile);
    // 关掉入口的内置插件：设置加本进程的 --disable-plugin（可重复，不写回设置）；须在建任何界面和工具之前。
    {
        QStringList disabledPlugins;
        for (qsizetype index = 0; index < arguments.size(); ++index) {
            if (arguments[index] != QStringLiteral("--disable-plugin")) continue;
            if (index + 1 >= arguments.size() || arguments[index + 1].startsWith(QStringLiteral("--"))) {
                QTextStream(stderr) << "PLUGIN_ARGUMENT_INVALID: --disable-plugin 需要插件 id。\n"; return 1;
            }
            disabledPlugins << arguments[++index];
        }
        QString invalid;
        if (!War3Map::QtCommon::ConfigurePluginEntries(War3Map::QtCommon::OpenEditorSettings(), disabledPlugins, &invalid)) {
            QTextStream(stderr) << "PLUGIN_ARGUMENT_INVALID: 插件 id 写法不对：" << invalid << "\n"; return 1;
        }
    }
    // 安装目录里的官方插件包（WarVK）：同样在建任何界面和工具之前登记一次，之后不再变。
    War3Map::Plugins::RegisterInstalledPluginPackages(War3Map::CurrentInstallationRoot(),
        War3Map::Plugins::EditorPluginVersion(War3Map::BuildInfo::Version));
    // 官方插件从编辑器自己的设置键搬进插件设置（清单 legacy.settingsKeys）：每个插件只迁移一次，旧键不删。
    {
        auto settings = War3Map::QtCommon::OpenEditorSettings();
        (void)War3Map::QtCommon::MigrateLegacyPluginSettings(settings, War3Map::Plugins::RegisteredInstalledPluginPackages().packages);
    }

    // Qt 自带对话框和标准按钮跟随系统中文；业务文案仍由源码中的中文 tr() 提供。
    // qt_*.qm 是元目录，覆盖 qtbase 与多媒体等模块。
    // 先找 exe 旁部署的 translations/（构建目录与发布目录都没有 qt.conf 时，
    // QLibraryInfo 的路径不一定指向这里），再退回 Qt 安装目录。
    QTranslator qtTranslator;
    for (const QString& directory : {
             QCoreApplication::applicationDirPath() + QStringLiteral("/translations"),
             QLibraryInfo::path(QLibraryInfo::TranslationsPath)}) {
        if (qtTranslator.load(QLocale::system(), QStringLiteral("qt"), QStringLiteral("_"), directory)) {
            application.installTranslator(&qtTranslator);
            break;
        }
    }

    const auto healthValue = [&](const QString& name) -> QString {
        const auto index = arguments.indexOf(name);
        return arguments.count(name) == 1 && index + 1 < arguments.size() ? arguments[index + 1] : QString{};
    };
    const QString healthTransaction = healthValue(QStringLiteral("--update-health-transaction"));
    const QString healthChallenge = healthValue(QStringLiteral("--update-health-challenge"));
    const QString healthPipeText = healthValue(QStringLiteral("--update-health-pipe"));
    const bool healthRequested = arguments.contains(QStringLiteral("--update-health-transaction"))
        || arguments.contains(QStringLiteral("--update-health-challenge")) || arguments.contains(QStringLiteral("--update-health-pipe"));
    bool healthPipeValid = false;
    const auto healthPipe = healthPipeText.toULongLong(&healthPipeValid);
    if (healthRequested && (!QRegularExpression(QStringLiteral("^[0-9a-f]{32}$")).match(healthTransaction).hasMatch()
        || !QRegularExpression(QStringLiteral("^[0-9a-f]{64}$")).match(healthChallenge).hasMatch()
        || !QRegularExpression(QStringLiteral("^[0-9]+$")).match(healthPipeText).hasMatch() || !healthPipeValid || !healthPipe)) return 1;
    const qsizetype workspaceOption = arguments.indexOf(QStringLiteral("--workspace"));
    const bool exitAfterOpen = arguments.contains(QStringLiteral("--exit-after-open"));
    const auto captureUiOption = arguments.indexOf(QStringLiteral("--capture-ui"));
    const bool captureUiRequested = captureUiOption >= 0;
    if (captureUiRequested && (arguments.count(QStringLiteral("--capture-ui")) != 1
        || captureUiOption + 1 >= arguments.size() || arguments[captureUiOption + 1].isEmpty()
        || arguments[captureUiOption + 1].startsWith(QStringLiteral("--")))) return 1;
    if (!captureUiRequested && (arguments.contains(QStringLiteral("--capture-ui-size"))
        || arguments.contains(QStringLiteral("--capture-ui-expected-dpr"))
        || arguments.contains(QStringLiteral("--capture-ui-theme")))) return 1;
    const bool requireLoadedWorkspace =
        arguments.contains(QStringLiteral("--require-loaded-workspace"));
    const bool runtimeSaveProbe = arguments.contains(QStringLiteral("--probe-runtime-save"));
    // 只读导出外壳界面结构后退出；不带输入时导出启动页状态，带 --open-map 时逐个模块导出并记下右键菜单。
    const auto dumpShellOption = arguments.indexOf(QStringLiteral("--dump-shell"));
    const bool dumpShellRequested = dumpShellOption >= 0;
    if (dumpShellRequested && (arguments.count(QStringLiteral("--dump-shell")) != 1
        || dumpShellOption + 1 >= arguments.size() || arguments[dumpShellOption + 1].isEmpty()
        || arguments[dumpShellOption + 1].startsWith(QStringLiteral("--")) || captureUiRequested)) return 1;
    const bool headlessProbe = exitAfterOpen || requireLoadedWorkspace || captureUiRequested || runtimeSaveProbe
        || dumpShellRequested;
    if (healthRequested && headlessProbe) return 1;
    // 只读导出命令面板清单后退出：不显示窗口、不打开地图、不经 MCP，也不写运行日志。
    if (const auto dumpOption = arguments.indexOf(QStringLiteral("--dump-commands")); dumpOption >= 0) {
        if (arguments.count(QStringLiteral("--dump-commands")) != 1 || dumpOption + 1 >= arguments.size()
            || arguments[dumpOption + 1].isEmpty() || arguments[dumpOption + 1].startsWith(QStringLiteral("--"))
            || headlessProbe || healthRequested || workspaceOption >= 0 || arguments.contains(QStringLiteral("--open-map"))
            || arguments.contains(QStringLiteral("--open-project")) || arguments.contains(QStringLiteral("--measure-world"))
            || arguments.contains(QStringLiteral("--probe-world"))) return 1;
        MainWindow window(MainWindow::StartupMode::StartupProbe);
        QStringList log;
        const bool dumped = window.DumpCommands(std::filesystem::path(arguments[dumpOption + 1].toStdWString()), log);
        QTextStream out(stdout);
        out.setEncoding(QStringConverter::Utf8);
        for (const QString& line : log) out << line << '\n';
        return dumped ? 0 : 4;
    }
    // 只读导出服务表后退出：不显示窗口、不打开地图、不经 MCP，也不写运行日志。
    if (const auto dumpOption = arguments.indexOf(QStringLiteral("--dump-services")); dumpOption >= 0) {
        if (arguments.count(QStringLiteral("--dump-services")) != 1 || dumpOption + 1 >= arguments.size()
            || arguments[dumpOption + 1].isEmpty() || arguments[dumpOption + 1].startsWith(QStringLiteral("--"))
            || headlessProbe || healthRequested || workspaceOption >= 0 || arguments.contains(QStringLiteral("--open-map"))
            || arguments.contains(QStringLiteral("--open-project")) || arguments.contains(QStringLiteral("--measure-world"))
            || arguments.contains(QStringLiteral("--probe-world"))) return 1;
        MainWindow window(MainWindow::StartupMode::StartupProbe);
        const QByteArray bytes = QByteArray::fromStdString(War3Map::Plugins::ServiceTableJson(window.Services()));
        QSaveFile output(arguments[dumpOption + 1]);
        QTextStream out(stdout);
        out.setEncoding(QStringConverter::Utf8);
        if (!output.open(QIODevice::WriteOnly) || output.write(bytes) != bytes.size() || !output.commit()) {
            out << "dump-services=write-failed " << output.errorString() << '\n';
            return 4;
        }
        out << "dump-services=" << window.Services().Size() << '\n';
        return 0;
    }
    // 只读导出插槽登记表（全部插槽和里面的贡献）后退出：不显示窗口、不打开地图、不经 MCP，也不写运行日志。
    if (const auto dumpOption = arguments.indexOf(QStringLiteral("--dump-slots")); dumpOption >= 0) {
        if (arguments.count(QStringLiteral("--dump-slots")) != 1 || dumpOption + 1 >= arguments.size()
            || arguments[dumpOption + 1].isEmpty() || arguments[dumpOption + 1].startsWith(QStringLiteral("--"))
            || headlessProbe || healthRequested || workspaceOption >= 0 || arguments.contains(QStringLiteral("--open-map"))
            || arguments.contains(QStringLiteral("--open-project")) || arguments.contains(QStringLiteral("--measure-world"))
            || arguments.contains(QStringLiteral("--probe-world"))) return 1;
        MainWindow window(MainWindow::StartupMode::StartupProbe);
        const QByteArray bytes = QByteArray::fromStdString(War3Map::Plugins::SlotRegistryJson(window.Slots()));
        QSaveFile output(arguments[dumpOption + 1]);
        QTextStream out(stdout);
        out.setEncoding(QStringConverter::Utf8);
        if (!output.open(QIODevice::WriteOnly) || output.write(bytes) != bytes.size() || !output.commit()) {
            out << "dump-slots=write-failed " << output.errorString() << '\n';
            return 4;
        }
        out << "dump-slots=" << window.Slots().Size() << '\n';
        return 0;
    }
    // 只读导出事件清单（每种事件的字段和订阅来源）后退出：不显示窗口、不打开地图、不经 MCP，也不写运行日志。
    if (const auto dumpOption = arguments.indexOf(QStringLiteral("--dump-events")); dumpOption >= 0) {
        if (arguments.count(QStringLiteral("--dump-events")) != 1 || dumpOption + 1 >= arguments.size()
            || arguments[dumpOption + 1].isEmpty() || arguments[dumpOption + 1].startsWith(QStringLiteral("--"))
            || headlessProbe || healthRequested || workspaceOption >= 0 || arguments.contains(QStringLiteral("--open-map"))
            || arguments.contains(QStringLiteral("--open-project")) || arguments.contains(QStringLiteral("--measure-world"))
            || arguments.contains(QStringLiteral("--probe-world"))) return 1;
        MainWindow window(MainWindow::StartupMode::StartupProbe);
        const QByteArray bytes = QByteArray::fromStdString(War3Map::Plugins::EventBusJson(window.Events()));
        QSaveFile output(arguments[dumpOption + 1]);
        QTextStream out(stdout);
        out.setEncoding(QStringConverter::Utf8);
        if (!output.open(QIODevice::WriteOnly) || output.write(bytes) != bytes.size() || !output.commit()) {
            out << "dump-events=write-failed " << output.errorString() << '\n';
            return 4;
        }
        out << "dump-events=" << window.Events().Size() << '\n';
        return 0;
    }
    // 只读导出登记的插件界面入口后退出：不建窗口、不打开地图、不经 MCP，也不写运行日志。
    if (const auto dumpOption = arguments.indexOf(QStringLiteral("--dump-ui-contributions")); dumpOption >= 0) {
        if (arguments.count(QStringLiteral("--dump-ui-contributions")) != 1 || dumpOption + 1 >= arguments.size()
            || arguments[dumpOption + 1].isEmpty() || arguments[dumpOption + 1].startsWith(QStringLiteral("--"))
            || headlessProbe || healthRequested || workspaceOption >= 0 || arguments.contains(QStringLiteral("--open-map"))
            || arguments.contains(QStringLiteral("--open-project")) || arguments.contains(QStringLiteral("--measure-world"))
            || arguments.contains(QStringLiteral("--probe-world"))) return 1;
        const auto bytes = QJsonDocument(War3Map::QtApp::UiContributionsJson()).toJson(QJsonDocument::Indented);
        QSaveFile output(arguments[dumpOption + 1]);
        QTextStream out(stdout);
        out.setEncoding(QStringConverter::Utf8);
        if (!output.open(QIODevice::WriteOnly) || output.write(bytes) != bytes.size() || !output.commit()) {
            out << "dump-ui-contributions=write-failed " << output.errorString() << '\n';
            return 4;
        }
        out << "dump-ui-contributions=" << War3Map::QtApp::UiContributionsJson().value("count").toInt() << '\n';
        return 0;
    }
    if (!headlessProbe) StartRunLog(arguments);
    // 测量、探针与对照用（须在下面的无界面探针开图之前生效）：本进程显式选显卡（显卡键、名称片段或 default），覆盖编辑器设置，不写回设置。
    if (const qsizetype adapterOption = arguments.indexOf(QStringLiteral("--render-adapter")); adapterOption >= 0) {
        if (adapterOption + 1 >= arguments.size() || arguments[adapterOption + 1].startsWith(QStringLiteral("--"))) return 1;
        War3Map::Modules::SetRenderAdapterOverride(arguments[adapterOption + 1]);
    }
    // 对照用：本进程的世界视口用指定渲染后端（d3d11 或 vulkan），覆盖编辑器设置，不写回设置。
    if (const qsizetype backendOption = arguments.indexOf(QStringLiteral("--render-backend")); backendOption >= 0) {
        const auto backend = backendOption + 1 < arguments.size()
            ? War3Map::Modules::ParseRenderBackend(arguments[backendOption + 1]) : std::nullopt;
        if (!backend) return 1;
        War3Map::Modules::SetRenderBackendOverride(*backend);
    }
    const auto worldOption = arguments.indexOf(QStringLiteral("--probe-world"));
    const auto worldTimeoutOption = arguments.indexOf(QStringLiteral("--probe-world-ready-timeout"));
    const bool passiveWorldProbe = arguments.contains(QStringLiteral("--probe-world-passive"));
    const auto worldOutputOption = arguments.indexOf(QStringLiteral("--probe-world-output"));
    const bool frameOnlyWorldProbe = arguments.contains(QStringLiteral("--probe-world-frame-only"));
    const bool modelListOnlyWorldProbe = arguments.contains(QStringLiteral("--probe-world-model-list-only"));
    // 只准备静态模型（跳过动画场景），用于验收动画失败后的静态回退显示。
    const bool staticModelsWorldProbe = arguments.contains(QStringLiteral("--probe-world-static-models"));
    if (staticModelsWorldProbe && (arguments.count(QStringLiteral("--probe-world-static-models")) != 1 || !headlessProbe
        || worldOption < 0 || !frameOnlyWorldProbe || modelListOnlyWorldProbe || passiveWorldProbe
        || arguments.contains(QStringLiteral("--probe-world-focus-host-key")))) return 1;
    const auto worldFocusOption = arguments.indexOf(QStringLiteral("--probe-world-focus-host-key"));
    QString worldFocusHostKey;
    if (worldFocusOption >= 0) {
        if (arguments.count(QStringLiteral("--probe-world-focus-host-key")) != 1 || !headlessProbe
            || !frameOnlyWorldProbe || passiveWorldProbe || worldOption < 0 || worldOutputOption < 0
            || worldFocusOption + 1 >= arguments.size()) return 1;
        worldFocusHostKey = arguments[worldFocusOption + 1];
        if (worldFocusHostKey.isEmpty() || worldFocusHostKey.size() > 512 || worldFocusHostKey.startsWith(QStringLiteral("--"))) return 1;
    }
    // 指定镜头，用于在已知位置核对显示结果，见 ProbeCamera.h。
    std::vector<double> worldCamera;
    if (const auto option = QStringLiteral("--probe-world-camera"); arguments.contains(option)) {
        const auto camera = War3Map::QtApp::ReadProbeCamera(arguments, option);
        if (!camera || !headlessProbe || !frameOnlyWorldProbe || worldOption < 0 || worldFocusOption >= 0 || modelListOnlyWorldProbe) return 1;
        worldCamera = *camera;
    }
    // WarVK 光照预览：本进程打开并定在给定时刻（0..24 时），用于逐时刻截图核对；不写入用户设置。
    std::optional<float> worldWarVKLightingHours;
    if (const auto at = arguments.indexOf(QStringLiteral("--probe-world-warvk-lighting")); at >= 0) {
        if (arguments.count(QStringLiteral("--probe-world-warvk-lighting")) != 1 || !headlessProbe || !frameOnlyWorldProbe
            || worldOption < 0 || modelListOnlyWorldProbe || at + 1 >= arguments.size()) return 1;
        bool valid = false;
        const double hours = arguments[at + 1].toDouble(&valid);
        if (!valid || !(hours >= 0.0 && hours <= 24.0)) return 1;
        worldWarVKLightingHours = static_cast<float>(hours);
    }
    // 太阳阴影：off 只关阴影，0..3 为 WarVK 的阴影调试模式（0 = 正常画面）；与光照预览一起用，不写入用户设置。
    std::optional<std::int32_t> worldWarVKShadows;
    if (const auto at = arguments.indexOf(QStringLiteral("--probe-world-warvk-shadows")); at >= 0) {
        if (arguments.count(QStringLiteral("--probe-world-warvk-shadows")) != 1 || !worldWarVKLightingHours
            || at + 1 >= arguments.size()) return 1;
        if (arguments[at + 1] == QStringLiteral("off")) worldWarVKShadows = -1;
        else {
            bool valid = false;
            const int mode = arguments[at + 1].toInt(&valid);
            if (!valid || mode < 0 || mode > 3) return 1;
            worldWarVKShadows = mode;
        }
    }
    // 截图时关掉“路径阻断器”显示（点击辅助与占地格子），只在本进程，不写设置；对照格子是否投影用。
    const bool worldHidePathingHelpers = arguments.contains(QStringLiteral("--probe-world-hide-pathing-helpers"));
    if (worldHidePathingHelpers && worldOption < 0) return 1;
    // 阴影图分辨率：0（与游戏相同，默认）、2048 或 1024；与光照预览一起用，不写入用户设置。
    std::optional<std::uint32_t> worldWarVKShadowResolution;
    if (const auto at = arguments.indexOf(QStringLiteral("--probe-world-warvk-shadow-resolution")); at >= 0) {
        if (arguments.count(QStringLiteral("--probe-world-warvk-shadow-resolution")) != 1 || !worldWarVKLightingHours
            || at + 1 >= arguments.size()) return 1;
        bool valid = false;
        const auto resolution = arguments[at + 1].toUInt(&valid);
        if (!valid || (resolution != 0 && resolution != 2048 && resolution != 1024)) return 1;
        worldWarVKShadowResolution = resolution;
    }
    // WarVK 光照命令：在地图自己的命令之后多套用几条（格式同地图设置写出的命令，如 warvk:v1;csm.setEnabled;b:0）；
    // 可重复给出，按出现顺序套用。与光照预览一起用，只在本进程，不写地图。
    std::vector<std::string> worldWarVKCommands;
    for (qsizetype at = arguments.indexOf(QStringLiteral("--probe-world-warvk-command")); at >= 0;
         at = arguments.indexOf(QStringLiteral("--probe-world-warvk-command"), at + 2)) {
        if (!worldWarVKLightingHours || at + 1 >= arguments.size() || arguments[at + 1].isEmpty()) return 1;
        worldWarVKCommands.push_back(arguments[at + 1].toStdString());
    }
    std::optional<std::uint64_t> worldSequence, worldElapsed, worldGlobal;
    const auto probeClockOption = [&](const QString& option, const char* environment,
        std::optional<std::uint64_t>& output) {
        const auto index = arguments.indexOf(option);
        QString value;
        if (index >= 0) {
            if (arguments.count(option) != 1 || index + 1 >= arguments.size()) return false;
            value = arguments[index + 1];
        } else value = QString::fromLatin1(qgetenv(environment));
        if (value.isEmpty()) return index < 0;
        if (value.size() > 10 || std::any_of(value.begin(), value.end(), [](QChar ch) {
            return ch < QLatin1Char('0') || ch > QLatin1Char('9');
        })) return false;
        bool valid = false;
        const auto number = value.toULongLong(&valid);
        if (!valid || number > std::numeric_limits<std::uint32_t>::max()) return false;
        output = number; return true;
    };
    if (!probeClockOption(QStringLiteral("--probe-world-sequence-index"), "FORGE_WORLD_PROBE_SEQUENCE_INDEX", worldSequence)
        || !probeClockOption(QStringLiteral("--probe-world-elapsed-ms"), "FORGE_WORLD_PROBE_ELAPSED_MS", worldElapsed)
        || !probeClockOption(QStringLiteral("--probe-world-global-ms"), "FORGE_WORLD_PROBE_GLOBAL_MS", worldGlobal)) return 1;
    const bool probeClockRequested = worldSequence || worldElapsed || worldGlobal;
    if (probeClockRequested && (!worldSequence || !worldElapsed || !worldGlobal || worldFocusHostKey.isEmpty()
        || !headlessProbe || !frameOnlyWorldProbe || modelListOnlyWorldProbe || passiveWorldProbe)) return 1;
    const auto worldSequenceIndex = worldSequence
        ? std::optional<std::uint32_t>(static_cast<std::uint32_t>(*worldSequence)) : std::nullopt;
    if (modelListOnlyWorldProbe && (arguments.count(QStringLiteral("--probe-world-model-list-only")) != 1
        || arguments.count(QStringLiteral("--probe-world")) != 1
        || arguments.count(QStringLiteral("--probe-world-output")) != 1 || worldOption < 0
        || worldOutputOption < 0 || passiveWorldProbe || frameOnlyWorldProbe || !headlessProbe)) return 1;
    if (frameOnlyWorldProbe && (arguments.count(QStringLiteral("--probe-world-frame-only")) != 1
        || arguments.count(QStringLiteral("--probe-world")) != 1
        || arguments.count(QStringLiteral("--probe-world-output")) != 1 || worldOption < 0
        || worldOutputOption < 0 || passiveWorldProbe || !headlessProbe)) return 1;
    if (worldOutputOption >= 0 && (worldOption < 0 || passiveWorldProbe || !headlessProbe
        || worldOutputOption + 1 >= arguments.size()
        || arguments[worldOutputOption + 1].isEmpty()
        || arguments[worldOutputOption + 1].startsWith(QStringLiteral("--")))) return 1;
    int worldSeconds = 0, worldTimeoutSeconds = 180;
    if (worldOption >= 0) {
        bool valid = false;
        if (worldOption + 1 < arguments.size()) worldSeconds = arguments[worldOption + 1].toInt(&valid);
        if (!headlessProbe || !valid || worldSeconds < 0 || worldSeconds > 3600) return 1;
    }
    if (frameOnlyWorldProbe && worldSeconds != 0) return 1;
    if (modelListOnlyWorldProbe && worldSeconds != 0) return 1;
    if (passiveWorldProbe && worldOption < 0) return 1;
    if (worldTimeoutOption >= 0) {
        bool valid = false;
        if (worldTimeoutOption + 1 < arguments.size()) worldTimeoutSeconds = arguments[worldTimeoutOption + 1].toInt(&valid);
        if (worldOption < 0 || !valid || worldTimeoutSeconds < 1 || worldTimeoutSeconds > 180) return 1;
    }
    if (headlessProbe && (arguments.contains(QStringLiteral("--measure-world")) || arguments.contains(QStringLiteral("--measure-ui")))) return 1;

    // 启动探针不显示窗口，也不进入事件循环。同步完成打开和析构可以避免
    // QCoreApplication::exit() 与工作区初始化中的 Qt 对象生命周期交叠。
    if (headlessProbe) {
        // 取 "--name value" 形式的路径参数；缺值返回空路径。
        const auto pathOption = [&arguments](QStringView name) {
            const qsizetype at = arguments.indexOf(name.toString());
            return at >= 0 && at + 1 < arguments.size()
                ? std::filesystem::path(arguments[at + 1].toStdWString()) : std::filesystem::path{};
        };
        const std::filesystem::path workspace = pathOption(u"--workspace");
        const std::filesystem::path archive = pathOption(u"--open-map");
        const std::filesystem::path editorProject = pathOption(u"--open-project");
        const int inputCount = static_cast<int>(!workspace.empty()) + static_cast<int>(!archive.empty())
            + static_cast<int>(!editorProject.empty());
        const bool startupCapture = (captureUiRequested || dumpShellRequested) && inputCount == 0
            && !requireLoadedWorkspace && worldOption < 0;
        if (inputCount != 1 && !startupCapture) {
            return 1;
        }
        if (captureUiRequested)
            War3Map::UiKit::ApplyApplicationFont(War3Map::UiKit::LoadFonts(War3Map::UiKit::DefaultFontDirectory()));
        if (!startupCapture) StartGameDataPrefetch(arguments, false);
        MainWindow probeWindow(startupCapture ? MainWindow::StartupMode::StartupProbe : MainWindow::StartupMode::HeadlessProbe);
        probeWindow.SetSaveInProcessOnly(saveInProcessOnly);
        if (staticModelsWorldProbe) probeWindow.SetWorldStaticModelsOnly(true); // 必须早于打开地图：后台预读会先启动模型准备。
        // 资源根只在本次探针内生效，不写入用户设置。
        if (const auto uiRoot = pathOption(u"--ui-root"); !uiRoot.empty() && !probeWindow.UseUiDataRoot(uiRoot)) {
            return 3;
        }
        if (const auto gameRoot = pathOption(u"--game-root"); !gameRoot.empty() && !probeWindow.OpenGameResources(gameRoot)) {
            return 3;
        }
        if (!workspace.empty()) {
            std::error_code directoryError;
            if (!std::filesystem::is_directory(workspace, directoryError) || directoryError) {
                return 1;
            }
            if (!probeWindow.OpenWorkspacePath(workspace)) {
                return 1;
            }
        } else if (!archive.empty() && !probeWindow.OpenMapArchivePath(archive)) {
            return 1;
        } else if (!editorProject.empty() && !probeWindow.OpenEditorProjectPath(editorProject)) {
            return 1;
        }
        if (arguments.contains(QStringLiteral("--print-summary"))) {
            QTextStream out(stdout);
            out.setEncoding(QStringConverter::Utf8);
            for (const QString& line : probeWindow.LoadedStateSummary()) out << line << '\n';
        }
        if (requireLoadedWorkspace &&
            !probeWindow.HasLoadedTriggerAndObjectModels()) {
            return 2;
        }
        // 验收：编辑触发器后另存副本（含游戏脚本重建与语法检查）。
        const auto saveCopy = pathOption(u"--probe-edit-save");
        const bool saveInPlace = QCoreApplication::arguments().contains(QStringLiteral("--probe-edit-save-in-place"));
        const auto mapDataCopy = pathOption(u"--probe-map-data-save");
        const auto projectSave = pathOption(u"--probe-project-save");
        const auto projectWithData = pathOption(u"--probe-map-data-project");
        const auto objectCopy = pathOption(u"--probe-object-save");
        if (runtimeSaveProbe) {
            if (arguments.count(QStringLiteral("--probe-runtime-save")) != 1 || archive.empty() || captureUiRequested || worldOption >= 0
                || !saveCopy.empty() || saveInPlace || !mapDataCopy.empty() || !projectSave.empty() || !projectWithData.empty() || !objectCopy.empty()) return 1;
            const auto textOption = [&](const QString& name) { const auto index = arguments.indexOf(name);
                return arguments.count(name) == 1 && index + 1 < arguments.size() ? arguments[index + 1] : QString{}; };
            const auto package = textOption(QStringLiteral("--runtime-package-sha256"));
            const auto source = textOption(QStringLiteral("--runtime-source-sha256"));
            if (!QRegularExpression(QStringLiteral("^[0-9a-f]{64}$")).match(package).hasMatch()
                || !QRegularExpression(QStringLiteral("^[0-9a-f]{64}$")).match(source).hasMatch()) return 1;
            QStringList log;
            const bool saved = probeWindow.ProbeRuntimeSave(pathOption(u"--probe-runtime-save"), package, source, log);
            QTextStream out(stdout); out.setEncoding(QStringConverter::Utf8);
            for (const auto& line : log) out << line << '\n';
            return saved ? 0 : 4;
        }
        if (!objectCopy.empty() && (!saveCopy.empty() || saveInPlace || !mapDataCopy.empty() || !projectSave.empty()
            || !projectWithData.empty())) return 1;
        if (!objectCopy.empty()) {
            QStringList log;
            const bool saved = probeWindow.ProbeObjectEditAndSave(objectCopy, log);
            QTextStream out(stdout);
            out.setEncoding(QStringConverter::Utf8);
            for (const QString& line : log) out << line << '\n';
            if (!saved) return 4;
        }
        if ((!mapDataCopy.empty() && (!saveCopy.empty() || saveInPlace || !projectSave.empty()))
            || (!projectSave.empty() && (!saveCopy.empty() || saveInPlace))
            || (!projectWithData.empty() && (!saveCopy.empty() || saveInPlace || !mapDataCopy.empty() || !projectSave.empty()))) return 1;
        if (!projectWithData.empty()) {
            QStringList log;
            const bool saved = probeWindow.ProbeMapDataEditAndSave(projectWithData, log, true);
            QTextStream out(stdout);
            out.setEncoding(QStringConverter::Utf8);
            for (const QString& line : log) out << line << '\n';
            if (!saved) return 4;
        }
        if (!projectSave.empty()) {
            const bool saved = probeWindow.SaveEditorProjectToPath(projectSave);
            QTextStream out(stdout);
            out.setEncoding(QStringConverter::Utf8);
            out << "probe-project-saved=" << (saved ? "true" : "false") << '\n';
            if (!saved) return 4;
        }
        if (!mapDataCopy.empty()) {
            QStringList log;
            const bool saved = probeWindow.ProbeMapDataEditAndSave(mapDataCopy, log);
            QTextStream out(stdout);
            out.setEncoding(QStringConverter::Utf8);
            for (const QString& line : log) out << line << '\n';
            if (!saved) return 4;
        }
        if (const auto captureDir = pathOption(u"--capture-ui"); !captureDir.empty()) {
            QStringList log;
            const bool captured = probeWindow.CaptureUi(captureDir, log);
            QTextStream out(stdout);
            out.setEncoding(QStringConverter::Utf8);
            for (const QString& line : log) out << line << '\n';
            if (!captured) return 4;
        }
        if (const auto shellFile = pathOption(u"--dump-shell"); !shellFile.empty()) {
            QStringList log;
            const bool dumped = probeWindow.DumpShell(shellFile, log);
            QTextStream out(stdout);
            out.setEncoding(QStringConverter::Utf8);
            for (const QString& line : log) out << line << '\n';
            if (!dumped) return 4;
        }
        if (worldOption >= 0) {
            QStringList log;
            const bool probed = probeWindow.ProbeWorldInteraction(worldSeconds, log, passiveWorldProbe, worldTimeoutSeconds,
                pathOption(u"--probe-world-output"), frameOnlyWorldProbe, modelListOnlyWorldProbe, worldFocusHostKey,
                worldSequenceIndex, worldElapsed, worldGlobal, worldCamera, worldWarVKLightingHours, worldWarVKShadows,
                std::move(worldWarVKCommands), worldWarVKShadowResolution, worldHidePathingHelpers);
            QTextStream out(stdout);
            out.setEncoding(QStringConverter::Utf8);
            for (const QString& line : log) out << line << '\n';
            if (!probed) return 4;
        }
        if (!saveCopy.empty() || saveInPlace) {
            QStringList log;
            const bool saved = probeWindow.ProbeEditAndSave(saveInPlace ? std::filesystem::path{} : saveCopy, log);
            QTextStream out(stdout);
            out.setEncoding(QStringConverter::Utf8);
            for (const QString& line : log) out << line << '\n';
            if (!saved) return 4;
        }
        return 0;
    }

    // 正常宿主先取得唯一队列，之后的主窗/字体启动异常才能同步落草稿。探针不进入这里。
    if (!arguments.contains(QStringLiteral("--measure-world")) && !arguments.contains(QStringLiteral("--measure-ui"))
        && !arguments.contains(QStringLiteral("--probe-renderer-restart"))) {
        const auto feedback = War3Map::Mcp::ApplicationFeedbackQueue();
        if (feedback.Succeeded()) {
            application.SetProgramIssueReporter(std::make_shared<War3Map::QtFeedback::ProgramIssueReporter>(*feedback.value,
                War3Map::Feedback::ApplicationInfo{std::string(War3Map::BuildInfo::Version),
                    std::string(War3Map::BuildInfo::Commit), {}, {}}));
        }
    }
    // 自带界面 / 代码字体（程序目录 fonts）；缺失时回退系统字体。启动探针不需要字体。
    War3Map::UiKit::ApplyApplicationFont(War3Map::UiKit::LoadFonts(War3Map::UiKit::DefaultFontDirectory()),
        QSettings().value(QString::fromLatin1(War3Map::UiKit::kUiFontFamilySettingsKey)).toString());

    const qsizetype measurementOption = arguments.indexOf(QStringLiteral("--measure-world"));
    const qsizetype backgroundOption = arguments.indexOf(QStringLiteral("--measure-world-background"));
    const bool cameraTour = arguments.contains(QStringLiteral("--measure-world-camera-tour"));
    const bool periodicEdits = arguments.contains(QStringLiteral("--measure-world-edits"));
    // 测量对照用：后台测量窗口放在主屏可见处（仍不激活、不抢焦点、不发送输入），Present 可成功呈现，
    // 只在成功呈现时才走的路径（如点选历史按屏幕上那一帧裁剪）才能在测量中出现。
    const bool onscreen = arguments.contains(QStringLiteral("--measure-world-onscreen"));
    // 测量对照用：打开后先停在编辑器自己选的页面这么多秒，再切到世界页，把“打开收尾”和“切到世界页”的停顿分开。
    const qsizetype delayOption = arguments.indexOf(QStringLiteral("--measure-world-delay"));
    bool delayValid = true;
    const int delaySeconds = delayOption < 0 ? 0 : delayOption + 1 < arguments.size() ? arguments[delayOption + 1].toInt(&delayValid) : -1;
    // 测量结束后停在世界页原地保存一次打开的地图，再观察 8 秒退出。会写回该文件，只能用在副本上。
    const bool saveAfterMeasurement = arguments.contains(QStringLiteral("--measure-world-save"));
    if (measurementOption >= 0 && (measurementOption + 1 >= arguments.size()
        || arguments[measurementOption + 1].startsWith(QStringLiteral("--"))
        || !arguments.contains(QStringLiteral("--open-map")))) return 1;
    if (backgroundOption >= 0 && (measurementOption < 0 || backgroundOption + 1 >= arguments.size())) return 1;
    bool backgroundValid = true;
    const int backgroundSeconds = backgroundOption >= 0 ? arguments[backgroundOption + 1].toInt(&backgroundValid) : 0;
    if (!backgroundValid || (backgroundOption >= 0 && (backgroundSeconds < 1 || backgroundSeconds > 3600))) return 1;
    if ((cameraTour || periodicEdits || onscreen || saveAfterMeasurement || delayOption >= 0) && backgroundOption < 0) return 1;
    if (!delayValid || delaySeconds < 0 || delaySeconds > 60) return 1;
    // 测量对照用：在给定的镜头下测；不显示岸边浪花。
    std::vector<double> measurementCamera;
    if (const auto option = QStringLiteral("--measure-world-camera"); arguments.contains(option)) {
        const auto camera = War3Map::QtApp::ReadProbeCamera(arguments, option);
        if (!camera || backgroundOption < 0) return 1;
        measurementCamera = *camera;
    }
    const bool withoutWaves = arguments.contains(QStringLiteral("--measure-world-no-waves"));
    if (withoutWaves && backgroundOption < 0) return 1;
    if (saveAfterMeasurement) {
        const qsizetype map = arguments.indexOf(QStringLiteral("--open-map"));
        const auto refusal = War3Map::QtApp::MeasurementSaveRefusal(
            map >= 0 && map + 1 < arguments.size() ? std::filesystem::path(arguments[map + 1].toStdWString()) : std::filesystem::path{},
            measurementOption >= 0 ? std::filesystem::path(arguments[measurementOption + 1].toStdWString()) : std::filesystem::path{});
        if (!refusal.empty()) {
            QTextStream(stderr) << "WORLD_MEASUREMENT_SAVE_REFUSED: " << QString::fromStdString(refusal) << '\n';
            return 1;
        }
    }
    // 运行时重启世界渲染的探针：--probe-renderer-restart <输出目录> --open-map <地图>
    //   [--probe-renderer-restart-round-trips 1..50（默认 5）] [--probe-renderer-restart-floats 0..10（默认 3）]
    //   [--probe-renderer-restart-onscreen] [--probe-renderer-restart-backend d3d11|vulkan（每步都按这个后端重启）]。
    //   不能和 --measure-world 同时用；渲染后端由探针按步写进本设置档，
    //   所以也不能用 --render-backend。
    const qsizetype restartProbeOption = arguments.indexOf(QStringLiteral("--probe-renderer-restart"));
    const bool restartProbeOnscreen = arguments.contains(QStringLiteral("--probe-renderer-restart-onscreen"));
    int restartProbeRoundTrips = 5;
    int restartProbeFloats = 3;
    QString restartProbeBackend;
    if (restartProbeOption >= 0) {
        if (measurementOption >= 0 || restartProbeOption + 1 >= arguments.size()
            || arguments[restartProbeOption + 1].startsWith(QStringLiteral("--"))
            || !arguments.contains(QStringLiteral("--open-map")) || arguments.contains(QStringLiteral("--render-backend"))) return 1;
        const auto readCount = [&arguments](const QString& name, int low, int high, int& value) {
            const qsizetype at = arguments.indexOf(name);
            if (at < 0) return true;
            bool valid = false;
            value = at + 1 < arguments.size() ? arguments[at + 1].toInt(&valid) : 0;
            return valid && value >= low && value <= high;
        };
        if (!readCount(QStringLiteral("--probe-renderer-restart-round-trips"), 1, 50, restartProbeRoundTrips)
            || !readCount(QStringLiteral("--probe-renderer-restart-floats"), 0, 10, restartProbeFloats)) return 1;
        if (const qsizetype at = arguments.indexOf(QStringLiteral("--probe-renderer-restart-backend")); at >= 0) {
            if (at + 1 >= arguments.size()) return 1;
            restartProbeBackend = arguments[at + 1];
        }
    } else if (restartProbeOnscreen) {
        return 1;
    }
    // 界面巡检：--measure-ui --open-map <地图>。开图后逐页切换并记录停顿，窗口放在桌面外；不能和别的探针同时用。
    const bool measureUi = arguments.contains(QStringLiteral("--measure-ui"));
    if (measureUi && (measurementOption >= 0 || restartProbeOption >= 0 || !arguments.contains(QStringLiteral("--open-map"))
        || arguments.contains(QStringLiteral("--probe-selection-events")) || arguments.contains(QStringLiteral("--probe-selection-box")))) return 1;
    const bool isolatedRun = measurementOption >= 0 || restartProbeOption >= 0 || measureUi;
    // 测量对照用：本进程动画求值的并行数（1–8，含调用线程），不写回设置。
    if (const qsizetype threadsOption = arguments.indexOf(QStringLiteral("--animation-threads")); threadsOption >= 0) {
        bool valid = false;
        const int threads = threadsOption + 1 < arguments.size() ? arguments[threadsOption + 1].toInt(&valid) : 0;
        if (!valid || threads < 1 || threads > 8) return 1;
        War3Map::Render::SetAnimationTaskParallelismOverride(static_cast<std::uint32_t>(threads));
    }
    // 测量对照用：动画帧回收处至多留几帧（1–4），默认 4，不写回设置。
    if (const qsizetype sparesOption = arguments.indexOf(QStringLiteral("--animation-spares")); sparesOption >= 0) {
        bool valid = false;
        const int frames = sparesOption + 1 < arguments.size() ? arguments[sparesOption + 1].toInt(&valid) : 0;
        if (!valid || frames < 1 || frames > 4) return 1;
        War3Map::Render::SetAnimationFramePoolSparesOverride(static_cast<std::uint32_t>(frames));
    }
    // 测量对照用：接续下一帧时允许的待接收帧数上限（1–4，含刚算完的一帧），默认 2，不写回设置。
    if (const qsizetype backlogOption = arguments.indexOf(QStringLiteral("--animation-backlog")); backlogOption >= 0) {
        bool valid = false;
        const int frames = backlogOption + 1 < arguments.size() ? arguments[backlogOption + 1].toInt(&valid) : 0;
        if (!valid || frames < 1 || frames > 4) return 1;
        War3Map::Modules::SetAnimationChainBacklogOverride(static_cast<std::uint32_t>(frames));
    }
    // 测量对照用：本进程打开 WarVK 光照预览（含太阳阴影）并定在给定时刻（0..24 时），不写入用户设置。
    std::optional<float> measureWarVKLightingHours;
    if (const qsizetype at = arguments.indexOf(QStringLiteral("--measure-world-warvk-lighting")); at >= 0) {
        bool valid = false;
        const double hours = at + 1 < arguments.size() ? arguments[at + 1].toDouble(&valid) : -1.0;
        if (measurementOption < 0 || !valid || !(hours >= 0.0 && hours <= 24.0)) return 1;
        measureWarVKLightingHours = static_cast<float>(hours);
    }
    // 正常显示主窗口的运行才读写插件状态账本：自动安全模式、崩溃后自动停用、启动标记与崩溃归属（P3 设计稿 §8）。
    // 就绪前正常返回（参数错等）时去掉启动标记，不算一次提前结束；崩溃不会走到这里的析构。
    struct PluginStartupGuard {
        bool armed = false;
        ~PluginStartupGuard() { if (armed) War3Map::QtApp::EndPluginStartup(); }
    } pluginStartup;
    if (!isolatedRun) {
        War3Map::QtApp::StartManagedPluginStartup();
        pluginStartup.armed = true;
    }
    StartGameDataPrefetch(arguments, !isolatedRun);
    MainWindow window(isolatedRun ? MainWindow::StartupMode::HeadlessProbe : MainWindow::StartupMode::Normal);
    window.SetSaveInProcessOnly(saveInProcessOnly);
    // 与探针共用会话级 UI 根；不改作者全局设置，旧版目录同样由 Catalog 解析。
    const qsizetype uiRootOption = arguments.indexOf(QStringLiteral("--ui-root"));
    if (uiRootOption >= 0 && uiRootOption + 1 < arguments.size()) {
        if (!window.UseUiDataRoot(std::filesystem::path(arguments[uiRootOption + 1].toStdWString()))) return 3;
    }
    const qsizetype gameRootOption = arguments.indexOf(QStringLiteral("--game-root"));
    if (gameRootOption >= 0 && gameRootOption + 1 < arguments.size()) {
        if (!window.OpenGameResources(std::filesystem::path(arguments[gameRootOption + 1].toStdWString()))) return 3;
    }
    if (backgroundOption >= 0 || restartProbeOption >= 0 || measureUi) {
        window.setAttribute(Qt::WA_ShowWithoutActivating);
        window.setWindowFlag(Qt::WindowDoesNotAcceptFocus);
        window.resize(1600, 1000);
        // 依据当前所有显示器边界选择桌面外位置，避免固定坐标落到作者的副屏；--measure-world-onscreen 时放主屏可见处。
        QRect desktop;
        for (const auto* screen : QGuiApplication::screens()) desktop = desktop.united(screen->geometry());
        if ((onscreen || restartProbeOnscreen) && QGuiApplication::primaryScreen())
            window.move(QGuiApplication::primaryScreen()->availableGeometry().topLeft());
        else window.move(desktop.left() - window.width() - 256, desktop.top() - window.height() - 256);
    }
    {
        War3Map::QtCommon::DiagnosticTimingScope showTiming("startup-show");
        window.show();
    }
    if (!isolatedRun)
        QTimer::singleShot(0, &window, [&window] {
            War3Map::QtApp::MarkPluginStartupReady();
            window.RefreshPluginStartupNotices();
        });
    if (!isolatedRun && !War3Map::RunLog::UncleanPreviousRunFiles().empty())
        QTimer::singleShot(800, &window, [&window]() { window.OfferErrorReportAfterUncleanExit(); });
    if (healthRequested) {
        // 真实事件循环开始后，主窗口与服务已经构造；不能在构造之前宣称启动健康。
        QTimer::singleShot(0, &window, [healthTransaction, healthChallenge, healthPipe] {
            const auto reply = War3Map::Update::ReplyUpdateHealth(static_cast<std::uintptr_t>(healthPipe),
                healthTransaction.toStdString(), healthChallenge.toStdString(), War3Map::BuildInfo::Version, War3Map::BuildInfo::Commit);
            if (!reply.Succeeded()) qWarning("UPDATE_HEALTH_REPLY_FAILED");
        });
    }

    // 选中广播的实机探针：--probe-selection-events <输出目录> --open-map <地图>。不能和 --measure-world 同时用。
    const qsizetype selectionProbeOption = arguments.indexOf(QStringLiteral("--probe-selection-events"));
    if (selectionProbeOption >= 0 && (measurementOption >= 0 || restartProbeOption >= 0 || selectionProbeOption + 1 >= arguments.size()
        || arguments[selectionProbeOption + 1].startsWith(QStringLiteral("--"))
        || !arguments.contains(QStringLiteral("--open-map")))) return 1;
    // 世界页框选计时探针：--probe-selection-box <输出目录> --open-map <地图>。不挂选区监听者；不能和别的探针同时用。
    const qsizetype boxProbeOption = arguments.indexOf(QStringLiteral("--probe-selection-box"));
    if (boxProbeOption >= 0 && (measurementOption >= 0 || selectionProbeOption >= 0 || restartProbeOption >= 0
        || boxProbeOption + 1 >= arguments.size()
        || arguments[boxProbeOption + 1].startsWith(QStringLiteral("--"))
        || !arguments.contains(QStringLiteral("--open-map")))) return 1;
    // 联机探针：--probe-room <host|guest|solo> <两台共用的目录>；host 和 solo 另给 --open-map。它会改地图并存盘，所以只认
    // 放在这个目录里的副本。
    if (const qsizetype roomProbe = arguments.indexOf(QStringLiteral("--probe-room")); roomProbe >= 0) {
        if (roomProbe + 2 >= arguments.size() || measurementOption >= 0 || selectionProbeOption >= 0 || restartProbeOption >= 0
            || boxProbeOption >= 0) return 1;
        if (const qsizetype map = arguments.indexOf(QStringLiteral("--open-map")); map >= 0 && (map + 1 >= arguments.size()
            || QFileInfo(arguments[map + 1]).canonicalPath() != QFileInfo(arguments[roomProbe + 2]).canonicalFilePath())) return 1;
        QTimer::singleShot(0, &window, [&window, role = arguments[roomProbe + 1], directory = arguments[roomProbe + 2]] {
            if (!window.EnableRoomProbe(role, directory)) QCoreApplication::exit(4);
        });
    }
    const qsizetype mapOption = arguments.indexOf(QStringLiteral("--open-map"));
    if (mapOption >= 0 && mapOption + 1 < arguments.size()) {
        const std::filesystem::path archive(
            arguments[mapOption + 1].toStdWString());
        const QString measurementDirectory = measurementOption >= 0 ? arguments[measurementOption + 1] : QString{};
        const QString selectionDirectory = selectionProbeOption >= 0 ? arguments[selectionProbeOption + 1] : QString{};
        const QString boxDirectory = boxProbeOption >= 0 ? arguments[boxProbeOption + 1] : QString{};
        const QString restartDirectory = restartProbeOption >= 0 ? arguments[restartProbeOption + 1] : QString{};
        const bool userOpen = measurementDirectory.isEmpty() && selectionDirectory.isEmpty() && boxDirectory.isEmpty()
            && restartDirectory.isEmpty() && backgroundSeconds == 0 && !healthRequested && !measureUi;
        const MainWindow::WorldMeasurement measurement{backgroundSeconds, cameraTour, periodicEdits, saveAfterMeasurement, withoutWaves, measurementCamera};
        QTimer::singleShot(0, &window, [&window, archive, measurementDirectory, measurement, userOpen,
            measureWarVKLightingHours, selectionDirectory, boxDirectory, restartDirectory, restartProbeRoundTrips, restartProbeFloats,
            restartProbeBackend, delaySeconds, measureUi]() {
            if (!(userOpen ? window.OpenUserMapArchivePath(archive) : window.OpenMapArchivePath(archive))) {
                if (!measurementDirectory.isEmpty() || !selectionDirectory.isEmpty() || !boxDirectory.isEmpty()
                    || !restartDirectory.isEmpty() || measureUi) QCoreApplication::exit(4);
                return;
            }
            if (measureUi) { window.RunUiMeasurement(); return; }
            if (!boxDirectory.isEmpty()) {
                if (!window.EnableSelectionBoxTiming(boxDirectory)) QCoreApplication::exit(4);
                return;
            }
            if (!restartDirectory.isEmpty()) {
                if (!window.EnableRendererRestartProbe(restartDirectory, restartProbeRoundTrips, restartProbeFloats, restartProbeBackend))
                    QCoreApplication::exit(4);
                return;
            }
            if (!selectionDirectory.isEmpty()) {
                if (!window.EnableSelectionEventProbe(selectionDirectory)) QCoreApplication::exit(4);
                return;
            }
            if (measurementDirectory.isEmpty()) return;
            const auto measure = [&window, measurementDirectory, measurement, measureWarVKLightingHours] {
                if (!window.EnableWorldMeasurement(measurementDirectory, measurement))
                    QCoreApplication::exit(4);
                else if (measureWarVKLightingHours) window.PreviewWarVKLighting(*measureWarVKLightingHours);
            };
            if (delaySeconds > 0) QTimer::singleShot(delaySeconds * 1000, &window, measure);
            else measure();
        });
    }
    if (workspaceOption >= 0 && workspaceOption + 1 < arguments.size()) {
        const std::filesystem::path workspace(
            arguments[workspaceOption + 1].toStdWString());
        QTimer::singleShot(0, &window, [&window, workspace]() {
            window.OpenWorkspacePath(workspace);
        });
    }
    const auto result = application.exec();
    return application.HadUnhandledException()
        ? War3Map::QtFeedback::ProgramIssueApplication::kUnhandledExceptionExitCode : result;
}
} // namespace

int main(int argc, char* argv[]) {
    try {
        std::optional<War3Map::UiKit::SmoothTextEngine> smoothText(std::in_place);
        War3Map::QtFeedback::ProgramIssueApplication application(argc, argv);
        smoothText.reset();
        War3Map::UiKit::GuardToolTips(application);
        War3Map::UiKit::AcceptInjectedText(application);
        try {
            const auto result = RunApplication(application);
            // 未处理异常退出时保留运行标记，下次启动按“上次没有正常退出”提示导出报告。
            if (application.HadUnhandledException()) War3Map::RunLog::Error("退出", "因未处理的异常退出。");
            else War3Map::RunLog::Stop("退出码 " + std::to_string(result));
            return application.HadUnhandledException() ? War3Map::QtFeedback::ProgramIssueApplication::kUnhandledExceptionExitCode : result;
        }
        catch (const std::exception&) { application.ReportStartupException(true); }
        catch (...) { application.ReportStartupException(false); }
    } catch (...) {
        // Qt 应用自身还未构造时没有安全队列；不在故障状态下另起 Qt/网络或声称报告已保存。
    }
    return War3Map::QtFeedback::ProgramIssueApplication::kUnhandledExceptionExitCode;
}
