#pragma once
#include "War3MapCore/Types.h"
#include <filesystem>
#include <memory>
#include <vector>

namespace War3Map { class MapArchiveSession; }
namespace War3Map::Render {
// Windows 只读来源租约。读取前登记，读取后及复用前 Verify；不允许把重命名后的旧句柄
// 当成当前路径。缺失的高优先级游戏包也登记，后来新增补丁包会使来源失效。
// 不遍历游戏资源，不持有 QWidget；同一读取器/worker 串行拥有。
class AnimationSourceGuard {
public:
    AnimationSourceGuard();
    ~AnimationSourceGuard();
    AnimationSourceGuard(const AnimationSourceGuard&) = delete;
    AnimationSourceGuard& operator=(const AnimationSourceGuard&) = delete;
    [[nodiscard]] Status Watch(const std::filesystem::path& path, bool allowMissing = false);
    [[nodiscard]] Status WatchGameRoot(const std::filesystem::path& root);
    // 地图来源：从内存答的会话不看文件，不登记（登记就会占着文件，别的编辑器存不了图）；别的会话照常登记。
    [[nodiscard]] Status WatchMap(const MapArchiveSession& map);
    [[nodiscard]] Status Verify() const;
    // 已登记的文件（含登记时缺失的路径），供宿主监视其所在目录的变化。
    [[nodiscard]] std::vector<std::filesystem::path> Paths() const;
    [[nodiscard]] std::size_t Count() const noexcept;
private:
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace War3Map::Render
