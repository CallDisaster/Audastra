#pragma once

#include "EditorProject.h"
#include "ProjectObjectCatalog.h"

#include <filesystem>
#include <future>
#include <optional>
#include <utility>

// 启动预读：程序一启动就在后台读字符串表、声音表和游戏物编目录，与主窗口创建并行。
// 主窗口第一次挂游戏目录时取走（只取一次）；取用方再核对游戏目录与 UI 根，不一致就丢掉照常现读。
namespace War3Map::QtProject {

struct StartupGameData {
    EditorProject::PreparedWorldEditStrings strings;
    PreparedProjectObjectCatalog catalog;
};

namespace StartupGameDataDetail {
inline std::future<StartupGameData>& Pending() {
    static std::future<StartupGameData> pending;
    return pending;
}
} // namespace StartupGameDataDetail

// 只在界面线程调用；没有游戏目录时不预读。工作线程只读游戏与工具目录，不碰工程或 Qt 对象。
inline void StartStartupGameDataPrefetch(std::filesystem::path toolRoot, std::filesystem::path gameRoot) {
    if (gameRoot.empty()) return;
    auto& pending = StartupGameDataDetail::Pending();
    if (pending.valid()) return;
    pending = std::async(std::launch::async, [toolRoot = std::move(toolRoot), gameRoot = std::move(gameRoot)] {
        StartupGameData data;
        data.strings = EditorProject::PrepareWorldEditStrings(toolRoot, gameRoot);
        data.catalog = PrepareGameObjectCatalog(gameRoot, data.strings.strings);
        return data;
    });
}

// 只等预读做完、不取走：进程退出前调用，避免工作线程跨进静态对象析构。
inline void WaitStartupGameDataPrefetch() {
    auto& pending = StartupGameDataDetail::Pending();
    if (pending.valid()) pending.wait();
}

// 等预读做完并取走；没有预读或预读失败时返回空。
inline std::optional<StartupGameData> TakeStartupGameData() {
    auto& pending = StartupGameDataDetail::Pending();
    if (!pending.valid()) return std::nullopt;
    try {
        return pending.get();
    } catch (...) {
        return std::nullopt;
    }
}

} // namespace War3Map::QtProject
