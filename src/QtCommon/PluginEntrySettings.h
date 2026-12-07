#pragma once
// 启动时决定哪些内置插件的入口关掉：设置 plugins/disabled 加上本进程的 --disable-plugin，交给 Core 的入口开关。
// 编辑器和独立 MCP 共用；只在建任何界面和工具之前调用一次。

#include "War3MapCore/PluginEntries.h"
#include "War3MapCore/Plugins/PluginCatalog.h"

#include <QRegularExpression>
#include <QSettings>
#include <QStringList>

#include <string>
#include <vector>

namespace War3Map::QtCommon {

// 参数里的 id 须是合法插件 id 写法，否则返回 false 且不改开关；设置里写坏的 id 跳过。
inline bool ConfigurePluginEntries(const QSettings& settings, const QStringList& disabledByArgument, QString* invalid = nullptr) {
    static const QRegularExpression pattern(QStringLiteral("^[a-z][a-z0-9]{1,31}$"));
    std::vector<std::string> ids;
    for (const auto& id : disabledByArgument) {
        if (!pattern.match(id).hasMatch()) {
            if (invalid) *invalid = id;
            return false;
        }
        ids.push_back(id.toStdString());
    }
    const auto key = QString::fromLatin1(Plugins::kDisabledPluginsSettingsKey.data(),
        static_cast<qsizetype>(Plugins::kDisabledPluginsSettingsKey.size()));
    for (const auto& id : settings.value(key).toStringList())
        if (pattern.match(id).hasMatch()) ids.push_back(id.toStdString());
    Plugins::SetDisabledPluginEntries(std::move(ids));
    return true;
}

} // namespace War3Map::QtCommon
