#pragma once

#include <chrono>
#include <cstddef>

// 地图脚本（JASS、vJass、Lua）的上限。读取、生成、预处理、检查、保存和测试都用这一份，
// 免得同一份脚本过了这一步又卡在下一步。正常地图碰不到，它只用来拦住损坏的文件和写坏的宏。
namespace War3Map {

inline constexpr std::size_t kScriptBytes = std::size_t{128} * 1024 * 1024; // 一份脚本、一个来源文件或一段代码
inline constexpr std::size_t kScriptTotalBytes = 4 * kScriptBytes;          // 一次处理里几份文本合计
inline constexpr std::size_t kScriptTokens = kScriptBytes;                  // 记号、行、节点：不会比字节多
inline constexpr std::size_t kScriptNames = 1024 * 1024;                    // 函数、变量、触发器这类有名字的东西
inline constexpr std::chrono::milliseconds kScriptCheckTime{600'000};       // 大脚本在慢电脑上也够用；取消不用等它

} // namespace War3Map
