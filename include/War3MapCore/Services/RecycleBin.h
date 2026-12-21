#pragma once

#include "War3MapCore/Types.h"

#include <filesystem>
#include <string_view>

namespace War3Map::Services {

inline constexpr std::string_view kRecycleBinUnavailable = "RECYCLE_BIN_UNAVAILABLE";

// 把一个文件放进系统回收站，成功时返回它在回收站里的位置。所在磁盘没有回收站（网络盘、部分移动盘，或系统设成直接删除）时
// 返回 kRecycleBinUnavailable，文件原样留着，不会变成永久删除。可以在任何线程调用；不弹窗，也不在调用线程里处理窗口消息。
[[nodiscard]] Result<std::filesystem::path> MoveFileToRecycleBin(const std::filesystem::path& file);

} // namespace War3Map::Services
