#pragma once

#include "War3MapCore/Types.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Services {

// 测试副本登记。每次测试在 test-maps 和游戏的 Maps/Audastra 里各放一份地图副本，平时等游戏结束由编辑器清理；
// 编辑器先关掉时没人清理，几百 MB 的副本会一直留着。登记文件记下副本的身份和用着它们的进程，
// 编辑器下次启动或下次测试时在后台把已经没人用的删掉。没有登记的旧副本一律不动。
struct MapTestCopyProcess {
    std::uint32_t id = 0;
    std::uint64_t created = 0; // 进程创建时间；编号会被系统重用，两样都相同才算同一个进程
    bool operator==(const MapTestCopyProcess&) const = default;
};
enum class MapTestCopyKind {
    Test,     // 编辑器自己启动的测试：登记的进程都结束后可清理
    Prepared, // 只准备、由别处启动游戏的副本：编辑器不认识那个游戏进程，登记满 kPreparedCopyGrace 后才清理
};
inline constexpr std::chrono::hours kPreparedCopyGrace{12};
struct MapTestCopyRegistration {
    MapTestCopyKind kind = MapTestCopyKind::Test;
    // 本次独占的目录：<登记目录>/<run>，以及 <游戏目录>/Maps/Audastra/<16 位十六进制>。其他位置拒绝登记，也拒绝清理。
    std::vector<std::filesystem::path> roots;
    std::vector<MapTestCopyProcess> processes;
};

// 进程不存在或没有查询权限时 created 为 0。
[[nodiscard]] MapTestCopyProcess DescribeMapTestProcess(std::uint32_t processId) noexcept;
[[nodiscard]] MapTestCopyProcess CurrentMapTestProcess() noexcept;

// 写 <directory>/<run>.copies：只枚举目录、记下每个文件的身份（卷、文件编号、大小、修改时间），不读正文。
// 同一 run 重复登记以最后一次为准（游戏进程起来后补记）。run 只允许字母、数字和连字符。
[[nodiscard]] Status RegisterMapTestCopies(const std::filesystem::path& directory, std::string_view run,
    const MapTestCopyRegistration& registration);
// 副本已由正常流程清理：去掉登记。
void ForgetMapTestCopies(const std::filesystem::path& directory, std::string_view run) noexcept;

struct MapTestCopySweep {
    std::size_t registrations = 0, removedRuns = 0, removedFiles = 0;
    std::uint64_t removedBytes = 0;
    std::size_t inUse = 0;   // 进程还在、文件被占用或还没到时间：留到下次
    std::size_t changed = 0; // 内容或身份与登记不同：保留文件和登记
};
// 只删登记过且身份没变的文件和随后变空的登记目录；不递归删除、不跟随重解析点、不散列正文。在后台线程调用。
[[nodiscard]] MapTestCopySweep SweepMapTestCopies(const std::filesystem::path& directory,
    std::chrono::system_clock::time_point now = std::chrono::system_clock::now());

} // namespace War3Map::Services
