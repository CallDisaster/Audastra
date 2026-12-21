#pragma once

#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

namespace War3Map::Agent {

// 启动一个本地 MCP 服务器要给 QProcess 的内容。nativeArguments 非空时用它，不用 arguments。
struct McpLaunchCommand {
    QString program;
    QStringList arguments;
    QString nativeArguments;
    QString error; // 非空时不能启动
};

// npx、npm、uvx 这类命令在 Windows 上常是 .cmd / .bat 批处理，CreateProcess 只会补 .exe，找不到它们。
// 这里按 environment 里的 PATH 找到实际文件；是批处理时改由系统的 cmd.exe 启动，每个参数单独加引号，
// cmd 无法原样传递的字符（双引号、百分号、换行）直接报错，不改写参数。找不到时原样交回，由系统按原规则启动。
[[nodiscard]] McpLaunchCommand ResolveMcpLaunchCommand(const QString& command, const QStringList& arguments,
    const QProcessEnvironment& environment, const QString& workingDirectory);

} // namespace War3Map::Agent
