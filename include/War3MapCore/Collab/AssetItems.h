#pragma once

#include "War3MapCore/Collab/SharedItems.h"

// 导入文件（模型、贴图、声音、Lua……）的条目：一个归档路径一条，内容整份放在里面。
// 只有房间里动过的路径才有条目；原来就在地图里、没人动过的不算，所以“没有条目”不等于“没有文件”。
namespace War3Map::Collab {

inline constexpr std::size_t kMaximumAssetBytes = 16u * 1024u * 1024u; // 更大的文件只留在本机

struct AssetItem {
    bool present = false; // false：这个路径上现在没有文件（删掉或移走了）
    bool draft = false;   // 还没确认运行环境的 Lua 草稿
    std::string_view path;  // 作者写的大小写
    std::string_view bytes; // 都借用编码后的缓冲
};
[[nodiscard]] std::optional<ItemKey> MakeAssetItemKey(std::string_view path); // 不能用作导入路径时为空
[[nodiscard]] ItemValue EncodeAssetItem(const AssetItem& item);
[[nodiscard]] std::optional<AssetItem> DecodeAssetItem(std::string_view bytes);
[[nodiscard]] bool ReadableAssetItem(const ItemKey& key, const ItemValue& value);
// 0.8.3 和更早的编辑器也收得下：不是文件，或者文件名里没有中文。收不下的条目会让它断开连接。
[[nodiscard]] bool PlainlyNamed(const ItemKey& key) noexcept;
// 三份都是文本源码时按行合并，都是界面描述时按部件合并；其余的以先到的为准。
[[nodiscard]] MergedItem MergeAssetSide(const ItemKey& key, const std::string& base, const std::string& theirs, const std::string& mine);

} // namespace War3Map::Collab
