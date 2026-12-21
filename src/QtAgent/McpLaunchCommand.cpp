#include "McpLaunchCommand.h"

#include <QDir>
#include <QFileInfo>

#include <windows.h>

namespace War3Map::Agent {
namespace {

bool IsBatchFile(const QString& path) {
    return path.endsWith(QStringLiteral(".cmd"), Qt::CaseInsensitive) || path.endsWith(QStringLiteral(".bat"), Qt::CaseInsensitive);
}

// 同一目录里先找写全的文件名，再按 cmd 的习惯补扩展名；没有扩展名的同名文件是给其他系统的脚本，不算。
QString FindIn(const QString& directory, const QString& name) {
    const QDir base(directory);
    static const QStringList extensions{QStringLiteral(".com"), QStringLiteral(".exe"), QStringLiteral(".bat"), QStringLiteral(".cmd")};
    for (const auto& extension : extensions) {
        if (!name.endsWith(extension, Qt::CaseInsensitive)) continue;
        const QFileInfo exact(base.filePath(name));
        return exact.isFile() ? exact.absoluteFilePath() : QString{};
    }
    for (const auto& extension : extensions) {
        const QFileInfo file(base.filePath(name + extension));
        if (file.isFile()) return file.absoluteFilePath();
    }
    return {};
}

QString SystemCommandInterpreter() {
    wchar_t directory[MAX_PATH]{};
    const auto length = GetSystemDirectoryW(directory, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) return {};
    return QDir(QString::fromWCharArray(directory, static_cast<qsizetype>(length))).filePath(QStringLiteral("cmd.exe"));
}

bool PassesThroughCmd(const QString& text) {
    for (const QChar ch : text)
        if (ch == QLatin1Char('"') || ch == QLatin1Char('%') || ch.unicode() < 0x20) return false;
    return true;
}

// 引号里的 & | < > ^ 都是普通字符。结尾的反斜杠要成对，否则后面的程序会把它和引号当成转义。
QString Quoted(const QString& argument) {
    qsizetype slashes = 0;
    while (slashes < argument.size() && argument[argument.size() - 1 - slashes] == QLatin1Char('\\')) ++slashes;
    return QLatin1Char('"') + argument + QString(slashes, QLatin1Char('\\')) + QLatin1Char('"');
}

} // namespace

McpLaunchCommand ResolveMcpLaunchCommand(const QString& command, const QStringList& arguments,
    const QProcessEnvironment& environment, const QString& workingDirectory) {
    McpLaunchCommand launch{command.trimmed(), arguments, {}, {}};
    const auto name = QDir::fromNativeSeparators(launch.program);
    if (name.isEmpty()) return launch;
    QString found;
    if (name.contains(QLatin1Char('/'))) {
        const QFileInfo path(QDir(workingDirectory.isEmpty() ? QDir::currentPath() : workingDirectory), name);
        found = FindIn(path.path(), path.fileName());
        if (!IsBatchFile(found)) return launch; // 写了路径的程序照原来的规则启动
    } else {
        for (auto directory : environment.value(QStringLiteral("PATH")).split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
            directory = directory.trimmed();
            if (directory.size() >= 2 && directory.startsWith(QLatin1Char('"')) && directory.endsWith(QLatin1Char('"')))
                directory = directory.mid(1, directory.size() - 2);
            if (directory.isEmpty() || !QDir::isAbsolutePath(QDir::fromNativeSeparators(directory))) continue; // 不从相对目录里找程序
            found = FindIn(directory, name);
            if (!found.isEmpty()) break;
        }
        if (found.isEmpty()) return launch;
        if (!IsBatchFile(found)) { launch.program = QDir::toNativeSeparators(found); return launch; }
    }
    const auto script = QDir::toNativeSeparators(found);
    bool passes = PassesThroughCmd(script);
    for (const auto& argument : arguments) passes = passes && PassesThroughCmd(argument);
    if (!passes) {
        launch.error = QStringLiteral("“%1”是批处理文件，启动参数或路径里不能含双引号、百分号或换行；请改为直接启动它调用的程序。").arg(launch.program);
        return launch;
    }
    launch.program = SystemCommandInterpreter();
    if (launch.program.isEmpty()) { launch.error = QStringLiteral("找不到系统的 cmd.exe，不能启动批处理。"); return launch; }
    launch.arguments.clear();
    QString line = Quoted(script);
    for (const auto& argument : arguments) line += QLatin1Char(' ') + Quoted(argument);
    launch.nativeArguments = QStringLiteral("/d /v:off /s /c \"") + line + QLatin1Char('"'); // /s：只去掉最外层这一对引号
    return launch;
}

} // namespace War3Map::Agent
