#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace War3Map::Runtime {

// 几个窗口打一局时，要在 Game.dll 里接上的几处，都是相对它装载地址的位置（RVA）。
// 1.22 到 1.27 各个版本位置不同，写法是同一套，所以不记地址，每次按类名、文字和代码的样子现找。
// 有一处找不到，说明这份 Game.dll 和原版不是一回事，不能硬接。
struct GameLayout {
    std::uint32_t mainMenu = 0;  // 主菜单处理一件事的函数
    std::uint32_t lanScreen = 0; // “局域网”画面处理一件事的函数
    std::uint32_t list = 0;      // 那个画面里列出各局的控件，它的虚表
    std::uint32_t replayDraft = 0, replayFinal = 0; // 两个指针，指着打的时候、打完以后的录像文件名
    std::vector<std::uint32_t> sizeLimits;          // 联机时地图最大多少字节，每一处四个字节；新的版本已经放得很宽，没有这一项
};
struct GameLayoutSearch {
    std::optional<GameLayout> layout;
    std::string missing; // 没找全时，缺的是哪一样
};
// image 是装进内存以后的样子，base 是装在哪个地址。
[[nodiscard]] GameLayoutSearch FindGameLayout(std::span<const std::byte> image, std::uint32_t base);

// 助手在后台测试一张图、要一张截图时用到的两处，也都现找；找不到时为空。
// 暂停、继续游戏的函数：__thiscall，五个参数，第一个不是零就是暂停；失去焦点、菜单和单机的对话框都经过它。
[[nodiscard]] std::optional<std::uint32_t> FindPauseGame(std::span<const std::byte> image, std::uint32_t base);
// 按下截图键时写成 1 的那个数：游戏画完一帧看它，存好图再写回 0。handler 是写它的那一小段代码。
struct ScreenshotRequest {
    std::uint32_t flag = 0, handler = 0, handlerBytes = 0;
};
[[nodiscard]] std::optional<ScreenshotRequest> FindScreenshotRequest(std::span<const std::byte> image, std::uint32_t base);

// 把磁盘上的文件铺成装进内存以后的样子；不运行它。不是 32 位的程序文件时为空。
struct LaidOutImage {
    std::vector<std::byte> bytes;
    std::uint32_t base = 0;
};
[[nodiscard]] std::optional<LaidOutImage> LayOutImage(std::span<const std::byte> file);

} // namespace War3Map::Runtime
