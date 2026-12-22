#pragma once

#include "War3MapCore/Collab/TriggerItems.h"

namespace War3Map::Collab::Detail {

// 文档文字写进文件的原字节；写不出（含这种编码没有的字）时为空。
[[nodiscard]] std::optional<TextItem> TextOf(const Trigger::RawText& text);
// 按条目注明的编码解码；字节不符合该编码时为空。
[[nodiscard]] std::optional<Trigger::RawText> RawOf(const TextItem& item);
// 给人看的短文本。
[[nodiscard]] std::string ShownText(const TextItem& item);

// 只读出变量或触发器的名称，不解开后面的内容。type 是触发器的种类，变量恒为 0。
struct ItemName { TextItem name; std::int32_t type = 0; };
[[nodiscard]] std::optional<ItemName> NameOf(const ItemKey& key, std::string_view bytes);

} // namespace War3Map::Collab::Detail
