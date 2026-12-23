#pragma once

#include "War3MapCore/Types.h"

#include <optional>
#include <string>
#include <string_view>

namespace War3Map::Script {

// 没有 YDWE 时脚本直接调用暴雪原版函数。其中一批每调用一次就漏一个句柄，YDWE 会换成不漏的写法。
// 数出这份脚本用了哪些，保存时提一句；和原版地图编辑器存出来的一样，不是错误。一处都没用到时返回空。
[[nodiscard]] std::optional<Diagnostic> StockLeakNote(std::string_view script);

// 地图原来的脚本里有 YDWE 换上的写法（YDWE<函数名>Null）时，写明不带 YDWE 保存会改变什么，由作者决定存不存。
// 原来的脚本里没有这种写法时返回空。
[[nodiscard]] std::optional<std::string> StockReplacementQuestion(std::string_view sourceScript);

} // namespace War3Map::Script
