#pragma once

#include "McpServer.h"
#include "War3MapCore/PluginEntries.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>

#include <functional>
#include <string_view>
#include <vector>

namespace War3Map::QtProject { class EditorProject; }

namespace War3Map::QtApp {

// 参数转换型的地图工具（插件地图设置的通用工具用它）；身份/修订核对与写锁由活动编辑器工具宿主统一处理，这里只做参数与结果转换。
struct LiveWarVKTool {
    QString name, description;
    Mcp::ToolPermission permission = Mcp::ToolPermission::Query;
    QJsonObject properties; // 不含 project_identity / expected_revision，由宿主补上。
    QJsonArray required;
    std::function<QJsonObject(QtProject::EditorProject&, const QJsonObject&)> query;
    std::function<QJsonObject(QtProject::EditorProject&, const QJsonObject&)> handler;
};

// 官方插件包的原生 Agent 工具的处理函数（R4 第 3 项）。名字、说明和参数在包里的 tools/*.json（清单 contributes.nativeTools），
// 工具宿主按（插件 id，工具名）在这张表里查；表里的名字和 Plugins::OfficialNativeParts 的允许清单一致（测试核对），
// R5 处理函数搬进 WarVK 的原生 DLL 后删除。query 只读，核对身份后直接调；handler 写地图，走统一写锁；
// invoke 由工具宿主自己登记，整段自己处理（身份核对、忙判断、转给别的服务）。三者给一个。
struct NativeToolHandler {
    std::string_view pluginId;
    QString name;
    std::function<QJsonObject(QtProject::EditorProject&, const QJsonObject&)> query;
    std::function<QJsonObject(QtProject::EditorProject&, const QJsonObject&)> handler;
    std::function<QJsonObject(const QJsonObject&)> invoke;
};
// WarVK 地图设置的 map_warvk_* 和表面材质的 world_surface_material_*；map_test_prepare_warvk_link 要转给测试服务，由工具宿主自己登记。
[[nodiscard]] std::vector<NativeToolHandler> WarVKNativeToolHandlers();
// 表面材质表（WarVK\materials.ini）的 world_surface_material_*（LiveEditorSurfaceMaterialTools.cpp）。
void AppendSurfaceMaterialHandlers(std::vector<NativeToolHandler>& handlers);

} // namespace War3Map::QtApp
