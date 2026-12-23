#pragma once
// 插件脚本段缓存（audastra\<插件 id>\script-sections.json）：插件在时，编辑器把它的段在各锚点写出的原始文本
// 和依赖输入的哈希记下来；插件不在时按锚点原样插回，生成的脚本与插件在时逐字节相同。
// 格式：UTF-8、LF、键按字节序排序、末尾一个换行，不带时间戳或编辑器版本；同样的内容写出的字节相同。
//   {"format":1,"plugin":"<id>","plugin_version":"builtin",
//    "sections":[{"id":"<段 id>","language":"jass","inputs":{"<成员或编辑器输入>":"<sha256>"|null},
//                 "anchors":{"globals":"…","functions":"…","main_begin":"…","main_end":"…"}}]}
// anchors 只列写了东西的锚点；本图这一段一条指令都没有时 anchors 为空对象，表示"这个插件这次什么都不写"。
// inputs 的键是插件自己的成员路径（值为字节的 SHA-256，成员不存在为 null），或编辑器输入名（目前只有 terrain.ground）。

#include "War3MapCore/MapData/MapTerrain.h"
#include "War3MapCore/Script/ScriptSections.h"
#include "War3MapCore/Types.h"

#include <cstddef>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Script {

inline constexpr int kScriptSectionCacheFormat = 1;
// 内置插件的版本号就是编辑器版本，写进去会让每一版的缓存字节都变；插回只认原始字节和输入哈希，所以固定写 builtin。
inline constexpr std::string_view kBuiltinPluginVersion = "builtin";
// 编辑器给段的地形地面（云海范围等用）：五个数按最短往返文本拼起来取 SHA-256。
inline constexpr std::string_view kTerrainGroundInput = "terrain.ground";

struct CachedScriptSection {
    std::string id;
    std::string language;  // jass 或 lua
    std::map<std::string, std::optional<std::string>> inputs;
    ScriptAnchorTexts anchors;
};

struct ScriptSectionCache {
    std::string pluginId;
    std::string pluginVersion;
    std::vector<CachedScriptSection> sections;
};

// 写出缓存字节。段文本不是合法 UTF-8 时失败（PLUGIN_SCRIPT_CACHE_NOT_UTF8），调用方这次不写缓存并给警告。
[[nodiscard]] Result<std::vector<std::byte>> SerializeScriptSectionCache(const ScriptSectionCache& cache);
// 读缓存并逐项核对格式；插件 id 必须是 expectedPluginId。格式不对时失败（PLUGIN_SCRIPT_CACHE_INVALID）。
[[nodiscard]] Result<ScriptSectionCache> ParseScriptSectionCache(std::span<const std::byte> bytes, std::string_view expectedPluginId);

// 地形地面的输入哈希：west、south、east、north、lowest 依次用 std::to_chars 最短往返形式写成文本（与区域设置无关），
// 以 ; 分隔，取 SHA-256 小写十六进制。
[[nodiscard]] std::string TerrainGroundDigest(const MapData::TerrainGround& ground);
// 段在各锚点写出的行数合计（开图提示与插回诊断里告诉作者会插入多少行）。
[[nodiscard]] std::size_t ScriptAnchorLineCount(const ScriptAnchorTexts& anchors) noexcept;
// 成员字节的输入哈希（SHA-256 小写十六进制）。
[[nodiscard]] std::string ScriptInputDigest(std::span<const std::byte> bytes);
// 段里第一条预处理命令（行首的 # 或任何位置的 //!），给出从它开始到行尾的文字；没有时返回空。
// 这种命令会影响整份地图脚本，还能读本机文件，插件写的和按缓存插回的都不允许。
[[nodiscard]] std::optional<std::string> PreprocessorCommandIn(std::string_view text);

} // namespace War3Map::Script
