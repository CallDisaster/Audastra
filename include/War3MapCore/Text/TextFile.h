#pragma once

#include "War3MapCore/Types.h"

#include <string>
#include <string_view>

namespace War3Map::Text {

struct DecodedText {
    std::string text;     // UTF-8，不带开头的编码标记
    std::string encoding; // utf-8、utf-8-bom、utf-16le、utf-16be、gbk
};

// 作者电脑上的文本文件。先看开头的标记；没有标记时是 UTF-8 就按 UTF-8，不是再按中文 Windows 的 GBK（含 GB18030）。
// 里面不是文字（TEXT_NOT_TEXT）或认不出编码（TEXT_ENCODING_UNKNOWN）时失败，不拿问号顶替。
[[nodiscard]] Result<DecodedText> DecodeTextFile(std::string_view bytes);

} // namespace War3Map::Text
