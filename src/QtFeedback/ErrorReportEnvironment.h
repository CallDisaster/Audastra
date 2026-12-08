#pragma once

#include "War3MapCore/Feedback/ErrorReport.h"
#include "War3MapCore/Plugins/PluginReliability.h"

#include <QString>

#include <filesystem>
#include <string>
#include <vector>

namespace War3Map::QtFeedback {

// 程序、系统、处理器、内存、显卡、显示器、磁盘。只读查询，不改系统设置。
[[nodiscard]] std::vector<Feedback::ErrorReportSection> CollectErrorReportEnvironment(const QString& buildStamp);
// 第一块显卡的型号、显存和驱动（只查显卡，不枚举磁盘等）；查不到时为空。
[[nodiscard]] std::string PrimaryGraphicsAdapter();
// 文件的版本号（如 war3.exe 的 1.27.0.52240）；没有版本信息时为空。
[[nodiscard]] QString FileVersion(const std::filesystem::path& path);
// 最近的崩溃转储（新的在前），最多 count 个。
[[nodiscard]] std::vector<std::filesystem::path> RecentCrashDumps(const std::filesystem::path& directory, std::size_t count);
// 崩溃时写转储和日志：未处理的结构化异常与 std::terminate。只装一次。
void InstallCrashCapture(const std::filesystem::path& directory);
// 崩溃归到插件（P3 设计稿 §8）：先看出事线程正在进行的插件调用，再看异常地址所在模块是不是在某个插件目录根的
// <id>\bin\ 下；归到了就写进运行日志并追加到插件状态账本 ledger（下次启动该插件自动停用）。modules 是已知用途的
// 插件模块（官方插件包登记的渲染后端 DLL）：崩在里面时只让世界页下次改用 D3D11，不停用插件。
// 在调用任何插件之前设置；可以再设（换插件目录根时），旧设置不释放。
void ConfigureCrashPluginAttribution(std::filesystem::path ledger, std::vector<std::filesystem::path> pluginRoots,
    std::vector<Plugins::PluginModuleTag> modules = {});

} // namespace War3Map::QtFeedback
