#pragma once
// 插件地图设置页的原生补充逻辑（R4 临时方案：描述文件还表达不了的提示和检查）。按插件 id 登记，不在页面里写插件特判。
// 只许名单里的插件；每一项都要写明删除计划。目前只有 warvk 的云海盒提示（顶高上限、盒底）——R5 把地形量做成宿主值后删除。
#include "War3MapCore/Types.h"

#include <QJsonObject>
#include <QString>

#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::QtProject { class EditorProject; }

namespace War3Map::Modules {

struct MapSettingsLogicResult {
    std::map<std::string, QString> tooltips;  // 键：字段键，或“字段键.项键”
    std::vector<Diagnostic> diagnostics;      // 不阻止修改的提醒
};
using MapSettingsLogic = MapSettingsLogicResult (*)(const QtProject::EditorProject& project, const QJsonObject& value);

// 没有登记时为空。
[[nodiscard]] MapSettingsLogic FindMapSettingsLogic(std::string_view pluginId);
// 登记了补充逻辑的插件 id（测试核对名单）。
[[nodiscard]] std::vector<std::string_view> MapSettingsLogicPluginIds();

} // namespace War3Map::Modules
