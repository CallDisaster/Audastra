#pragma once

#include "War3MapCore/Services/MapTestCopyRegistry.h"
#include "War3MapCore/Services/MapTestService.h"
#include "War3MapCore/Services/MapTestWorkspace.h"

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace War3Map::Script { class MapTestLaunchLease; }

// 几种地图测试（普通的、几个窗口的、和房间里的人一起的）都要先做的事：读设置，占一个自己的文件夹。
namespace War3Map::QtApp {

// 应用设置里给地图测试用的：游戏目录、运行库、YDWE、外部依赖、启动组件、手写 Lua 的引擎。没选游戏目录时 gameRoot 为空。
[[nodiscard]] Services::MapTestRequest ReadMapTestSettings();

// 一次测试独占的文件夹。用着期间 files 持有它，用完经 files 清理。
struct MapTestFolder {
    std::string run;                // 这一次的编号，也是文件夹的名字
    std::filesystem::path registry; // 建在哪个目录里，登记也写在那里
    std::shared_ptr<Services::MapTestWorkspaceLease> files;

    [[nodiscard]] std::filesystem::path Path() const { return registry / run; }
    // 登记本轮副本的身份和用着它的进程：编辑器在游戏结束前关掉时，下次启动或测试时在后台清理。
    void Register(Services::MapTestCopyKind kind, const std::filesystem::path& gameMapCopy = {}, const std::vector<std::uint32_t>& processIds = {}) const;
    void Register(const Script::MapTestLaunchLease& game) const; // 游戏开起来以后：连放进游戏目录的那份、它的进程一起
    void Clean() const; // 删掉这一次的副本和登记。要核对整份地图，放在后台做；有被改动过的就留着，等下次启动时再看
};
// 默认建在安装目录的 test-maps 里。编辑器装在游戏或 YDWE 目录里时，测试服务不许独占目录落在那些安装内，
// 改用本用户应用数据目录下的 test-maps；判定与准备测试共用同一条规则。
[[nodiscard]] Result<MapTestFolder> OpenMapTestFolder(const Services::MapTestRequest& settings);

} // namespace War3Map::QtApp
