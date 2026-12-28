#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace War3Map::Mpq {

// 归档里文件名的统一写法，两个名字是不是同一个文件就看它：英文字母大写，斜杠一律反斜杠，别的字按 UTF-8 原样留着。
// 游戏算文件名的哈希时也只改英文字母，所以中文名在游戏里找得到。
// 空名、绝对路径、. 和 ..、空的或以点和空格结尾的一段、设备名、控制字符、: " < > | ? *，还有不是 UTF-8 的字节，都不收。
[[nodiscard]] std::optional<std::string> NormalizeMemberName(std::string_view name);

} // namespace War3Map::Mpq
