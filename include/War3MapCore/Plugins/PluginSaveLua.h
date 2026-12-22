#pragma once
// 第三方插件保存时运行的 Lua：清单 contributes 里的 saveValidators（保存检查）和 scriptSections（脚本段）。
// 编辑器启动加载插件时把核对过的清单和文件登记在这里；保存在后台线程跑，每次调用都用新建的 Lua 状态，用完就扔：
// 不和界面上常驻的那个状态共用全局变量，前一次保存也影响不了后一次。这里的状态没有编辑器工具、设置、通知和选择，
// 状态区（audastra.state）是空的、只在这次调用里有效；只能读插件自己的文件；保存检查另外能读待保存的地图成员（audastra.save.read）。不依赖 Qt。

#include "War3MapCore/Plugins/PluginLuaHost.h"
#include "War3MapCore/Types.h"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Plugins {

struct PluginSavePackage {
    PluginManifest manifest;
    PluginFiles files;
};
using PluginSavePackages = std::vector<std::shared_ptr<const PluginSavePackage>>;

// 加载成功、声明了保存检查或脚本段的第三方插件（整层替换）；登记脚本段（SetRuntimePluginManifests）之前调用。
void SetLoadedPluginSavePackages(PluginSavePackages packages);
[[nodiscard]] std::shared_ptr<const PluginSavePackages> LoadedPluginSavePackages();

// 新建一个状态，跑 main.lua，调返回表里的处理函数一次。参数、结果都是 JSON 文本。
[[nodiscard]] Result<std::string> CallPluginSaveLua(const PluginSavePackage& package, std::string_view handler,
    std::string_view inputJson, PluginLuaServices services = {});
// 在两个新状态里各调一次，结果要逐字节相同；不同就失败（PLUGIN_SECTION_NONDETERMINISTIC）。写进地图的内容用这个：
// 同一张图保存两次必须得到同样的脚本。
[[nodiscard]] Result<std::string> CallPluginSaveLuaTwice(const PluginSavePackage& package, std::string_view handler,
    std::string_view inputJson);

} // namespace War3Map::Plugins
