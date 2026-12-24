#include "MapTestFolder.h"

#include "../QtCommon/ApplicationPaths.h"
#include "War3MapCore/Feedback/RunLog.h"
#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/Script/MapTestToolchain.h"

#include <QCoreApplication>
#include <QDir>
#include <QSettings>
#include <QStandardPaths>
#include <QUuid>

namespace War3Map::QtApp {
namespace {
std::filesystem::path PathOf(const QString& text) { return std::filesystem::path(text.toStdWString()); }
} // namespace

Services::MapTestRequest ReadMapTestSettings() {
    const QSettings settings;
    Services::MapTestRequest request;
    request.gameRoot = PathOf(settings.value(QStringLiteral("war3/gameRoot")).toString());
    request.runtimeRoot = PathOf(settings.value(QStringLiteral("mapTest/runtimeRoot")).toString().trimmed());
    request.runtimeYdweRoot = PathOf(settings.value(QStringLiteral("ui/dataRoot")).toString().trimmed());
    request.externalDependenciesDirectory = Services::ExternalDependenciesDirectory(PathOf(QtCommon::InstallationRoot()),
        PathOf(settings.value(QStringLiteral("mapTest/externalDependenciesDirectory")).toString().trimmed()));
    const QDir program(QCoreApplication::applicationDirPath());
    request.runtimeBridge = PathOf(program.filePath(QStringLiteral("audastra-warcraft-launcher.exe")));
    request.runtimeBootstrap = PathOf(program.filePath(QStringLiteral("audastra-warcraft-bootstrap.dll")));
    // 作者手写 Lua（exec-lua 入口）由预检识别；这里只传设置中的运行环境偏好。
    request.handwrittenLuaEngine = settings.value(QStringLiteral("mapTest/luaEngine")).toString() == QLatin1String("ydwe")
        ? Services::MapTestLuaEngine::Ydwe : Services::MapTestLuaEngine::Owned;
    return request;
}

Result<MapTestFolder> OpenMapTestFolder(const Services::MapTestRequest& settings) {
    const auto fail = [](const char* code, std::string text) { return Result<MapTestFolder>::Failure("Map.Test", code, std::move(text)); };
    MapTestFolder folder;
    folder.registry = PathOf(QDir(QDir(QtCommon::InstallationRoot()).filePath(QStringLiteral("test-maps"))).absolutePath());
    auto probe = settings;
    probe.workspace = folder.registry;
    if (const auto located = Services::ResolveMapTestLocations(probe); !located.Succeeded() && !located.diagnostics.empty() && located.diagnostics.back().code == "MAP_TEST_WORKSPACE")
        folder.registry = PathOf(QDir(QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath(QStringLiteral("test-maps"))).absolutePath());
    folder.run = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
    std::error_code error;
    if (!QDir().mkpath(QString::fromStdWString(folder.registry.wstring())) || !std::filesystem::create_directory(folder.Path(), error))
        return fail("MAP_TEST_FOLDER", "无法创建独立测试目录：" + IO::PathUtf8(folder.Path()));
    auto files = Services::FreezeMapTestWorkspace(folder.Path());
    if (!files.Succeeded()) {
        files.diagnostics.push_back({DiagnosticSeverity::Error, "Map.Test", "MAP_TEST_FOLDER", "无法保护本次测试目录，请查看诊断。"});
        return {std::nullopt, std::move(files.diagnostics)};
    }
    folder.files = std::move(*files.value);
    return Result<MapTestFolder>::Success(std::move(folder));
}

void MapTestFolder::Register(Services::MapTestCopyKind kind, const std::filesystem::path& gameMapCopy, const std::vector<std::uint32_t>& processIds) const {
    Services::MapTestCopyRegistration registration;
    registration.kind = kind;
    registration.roots.push_back(Path());
    if (!gameMapCopy.empty()) registration.roots.push_back(gameMapCopy.parent_path());
    registration.processes.push_back(Services::CurrentMapTestProcess());
    for (const auto id : processIds) registration.processes.push_back(Services::DescribeMapTestProcess(id));
    const auto registered = Services::RegisterMapTestCopies(registry, run, registration);
    if (!registered.Succeeded() && !registered.diagnostics.empty()) RunLog::Warning("测试", registered.diagnostics.front().message);
}

void MapTestFolder::Register(const Script::MapTestLaunchLease& game) const {
    const auto state = game.InspectRetainedState();
    Register(Services::MapTestCopyKind::Test, state.Succeeded() ? state.value->gameMapCopy : std::filesystem::path{}, game.ProcessIds());
}

void MapTestFolder::Clean() const {
    if (files && files->Cleanup(true).Succeeded()) Services::ForgetMapTestCopies(registry, run);
}

} // namespace War3Map::QtApp
