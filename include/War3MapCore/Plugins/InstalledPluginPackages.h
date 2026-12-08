#pragma once
// 已安装官方插件包的扫描与登记（P3p）：<安装根>/plugins/<id>，id 只认官方插件（PluginEntries.h 的名单）。
// 清单有效、接口版本和编辑器版本对得上才算在；<安装根>/manifest.json 存在时（便携包，预览版和正式版都有），
// 包里每个文件都要和安装清单逐个对上（字节数、SHA-256），不多不少。没有安装清单的开发构建直接信任。
// 这是完整性核对，不是安全边界：能写安装目录的人也能换掉 exe。对不上时按不在处理，提示“请重新解压”。
// 不依赖 Qt，不加载任何插件代码；编辑器、war3-map-mcp、war3-map-cli 共用。

#include "War3MapCore/PluginEntries.h"
#include "War3MapCore/Plugins/PluginConsent.h"
#include "War3MapCore/Plugins/PluginManifest.h"

#include <filesystem>
#include <functional>

namespace War3Map::Plugins {

// <安装根>/plugins：官方插件包与安装目录插件的根目录。
[[nodiscard]] std::filesystem::path InstalledPluginsRoot(const std::filesystem::path& installRoot);

// 只扫描、核对，不登记（测试和启动共用）。包目录用插件目录那份遍历（ListPluginFolder）列，
// 有链接、联接、超限的包同样判为不在。
[[nodiscard]] InstalledPluginPackages ScanInstalledPluginPackages(const std::filesystem::path& installRoot,
    const PluginVersion& editorVersion, const PluginFolderLimits& limits = {});

// 启动时、建任何工具之前调一次：扫描并登记（CommitInstalledPluginPackages）。已登记过时不再扫描，返回已登记的结果。
InstalledPluginPackages RegisterInstalledPluginPackages(const std::filesystem::path& installRoot, const PluginVersion& editorVersion);

// 加载官方插件包里的原生模块（渲染后端 DLL）：完整路径 + LoadLibraryExW(LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR |
// LOAD_LIBRARY_SEARCH_DEFAULT_DIRS)，依赖只从模块所在目录和系统默认目录找。有安装清单（file.sha256 非空）时，
// 先以拒绝写入和删除的方式打开文件，在这个句柄上核对字节数和 SHA-256，拿着句柄直到加载完，挡住核对之后被换；
// 加载后用 GetModuleFileNameW 确认加载的就是这个文件，对不上就卸载并失败。
// 成功返回模块句柄（HMODULE），调用方负责 FreeLibrary。afterVerify 只给测试用：核对完、加载前调用。
[[nodiscard]] Result<void*> LoadInstalledPluginModule(const InstalledPluginFile& file, const std::function<void()>& afterVerify = {});
// 放掉 LoadInstalledPluginModule 给的那一份引用（FreeLibrary）。
void ReleaseInstalledPluginModule(void* module) noexcept;

} // namespace War3Map::Plugins
