#pragma once

#include "War3MapCore/Collab/TriggerItems.h"

namespace War3Map::Collab::Detail {

// 文档文字写进文件的原字节；写不出（含这种编码没有的字）时为空。
[[nodiscard]] std::optional<TextItem> TextOf(const Trigger::RawText& text);
// 按条目注明的编码解码；字节不符合该编码时为空。
[[nodiscard]] std::optional<Trigger::RawText> RawOf(const TextItem& item);
// 给人看的短文本。
[[nodiscard]] std::string ShownText(const TextItem& item);

} // namespace War3Map::Collab::Detail
