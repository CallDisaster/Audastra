#pragma once

#include <QCoreApplication>
#include <QString>

#include <algorithm>
#include <array>
#include <utility>

namespace War3Map::QtCommon {

// 诊断来源是内部名字（ClassicMinimapObjectLayer、MapEdit.Save……），直接当标题看不出是哪里出的问题。
// 换成界面上叫得出的地方；本来就是中文的照用，认不出的叫“错误”。先匹配到的优先，具体的写在前面。
[[nodiscard]] inline QString DiagnosticArea(const QString& subsystem) {
    if (std::any_of(subsystem.begin(), subsystem.end(), [](QChar ch) { return ch.unicode() > 0x7f; })) return subsystem;
    static constexpr std::array<std::pair<const char*, const char*>, 34> areas{{
        {"mcp", QT_TRANSLATE_NOOP("DiagnosticArea", "助手")}, {"agent", QT_TRANSLATE_NOOP("DiagnosticArea", "助手")},
        {"minimap", QT_TRANSLATE_NOOP("DiagnosticArea", "小地图")},
        {"map.test", QT_TRANSLATE_NOOP("DiagnosticArea", "测试地图")}, {"lua.test", QT_TRANSLATE_NOOP("DiagnosticArea", "测试地图")},
        {"runtime", QT_TRANSLATE_NOOP("DiagnosticArea", "地图运行库")},
        {"plugin", QT_TRANSLATE_NOOP("DiagnosticArea", "插件")}, {"update", QT_TRANSLATE_NOOP("DiagnosticArea", "更新")},
        {"feedback", QT_TRANSLATE_NOOP("DiagnosticArea", "错误报告")}, {"campaign", QT_TRANSLATE_NOOP("DiagnosticArea", "战役")},
        {"gameui", QT_TRANSLATE_NOOP("DiagnosticArea", "界面编辑器")}, {"sound", QT_TRANSLATE_NOOP("DiagnosticArea", "声音")},
        {"mapsettings", QT_TRANSLATE_NOOP("DiagnosticArea", "地图设置")}, {"customsettings", QT_TRANSLATE_NOOP("DiagnosticArea", "地图设置")},
        {"trigger", QT_TRANSLATE_NOOP("DiagnosticArea", "触发器")},
        {"script", QT_TRANSLATE_NOOP("DiagnosticArea", "脚本")}, {"jass", QT_TRANSLATE_NOOP("DiagnosticArea", "脚本")},
        {"lua", QT_TRANSLATE_NOOP("DiagnosticArea", "脚本")},
        {"terrain", QT_TRANSLATE_NOOP("DiagnosticArea", "世界")}, {"world", QT_TRANSLATE_NOOP("DiagnosticArea", "世界")},
        {"render", QT_TRANSLATE_NOOP("DiagnosticArea", "世界")}, {"pathing", QT_TRANSLATE_NOOP("DiagnosticArea", "世界")},
        {"placement", QT_TRANSLATE_NOOP("DiagnosticArea", "世界")}, {"shadow", QT_TRANSLATE_NOOP("DiagnosticArea", "世界")},
        {"mdx", QT_TRANSLATE_NOOP("DiagnosticArea", "模型")}, {"model", QT_TRANSLATE_NOOP("DiagnosticArea", "模型")},
        {"object", QT_TRANSLATE_NOOP("DiagnosticArea", "物体编辑器")},
        {"import", QT_TRANSLATE_NOOP("DiagnosticArea", "资源")}, {"resource", QT_TRANSLATE_NOOP("DiagnosticArea", "资源")},
        {"asset", QT_TRANSLATE_NOOP("DiagnosticArea", "资源")}, {"image", QT_TRANSLATE_NOOP("DiagnosticArea", "资源")},
        {"save", QT_TRANSLATE_NOOP("DiagnosticArea", "保存")},
        {"archive", QT_TRANSLATE_NOOP("DiagnosticArea", "地图文件")}, {"mpq", QT_TRANSLATE_NOOP("DiagnosticArea", "地图文件")},
    }};
    const auto lower = subsystem.toLower();
    for (const auto& [part, area] : areas)
        if (lower.contains(QLatin1String(part))) return QCoreApplication::translate("DiagnosticArea", area);
    return QCoreApplication::translate("DiagnosticArea", "错误");
}

} // namespace War3Map::QtCommon
