#pragma once

#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace War3Map::Text {

// 只处理 ASCII 范围的字节；返回 view 保留输入的生命周期约束。
[[nodiscard]] std::string_view TrimHorizontal(std::string_view text) noexcept;
[[nodiscard]] std::string_view TrimLineWhitespace(std::string_view text) noexcept;
[[nodiscard]] std::string TrimLineWhitespaceCopy(std::string_view text);
[[nodiscard]] std::string_view TrimCWhitespace(std::string_view text) noexcept;
[[nodiscard]] std::string TrimCWhitespaceCopy(std::string_view text);
// YDWE 注入配置历史行为：两端所有 0x00..0x20 字节均视作空白。
[[nodiscard]] std::string TrimAsciiControlSpaceCopy(std::string_view text);
[[nodiscard]] std::string LowerAscii(std::string_view text);
[[nodiscard]] std::string UpperAscii(std::string_view text);
// 保留旧调用点的 C locale 字节大小写语义；先转 unsigned char 再调用 ctype。
[[nodiscard]] std::string LowerCType(std::string_view text);
[[nodiscard]] std::string UpperCType(std::string_view text);

// WE / YDTrigger 对象脚本名规则；触发器、整图生成与地图数据身份检查共用。
[[nodiscard]] std::string ObjectScriptName(std::string_view name);

// 把几个名字连起来给人看；多的只写前几个，再写一共多少个。
[[nodiscard]] std::string ListNames(const std::vector<std::string>& names, std::size_t most = 4);
// 一段 UTF-8 的头 limit 个字节，不切断一个字。返回 view 保留输入的生命周期约束。
[[nodiscard]] std::string_view HeadUtf8(std::string_view text, std::size_t limit) noexcept;
// 别人写的名字、原因放进一行里给人看：换行之类的控制字符写成空格，最多留 limit 个字节。
[[nodiscard]] std::string OneLine(std::string_view text, std::size_t limit);

// 一行在原文里的位置：[begin, end) 是正文，[end, next) 是它的换行（\r\n、\n 或单独的 \r；最后一行可以没有）。
struct LineSpan { std::size_t begin = 0, end = 0, next = 0; };
// 按代码编辑器显示的行切开；空文本没有行，末尾的换行不多算一行。
[[nodiscard]] std::vector<LineSpan> LineSpans(std::string_view text);
// 新写进地图的文字用这一种换行：原版编辑器的文字框不认单独的 \n，会把整段挤在一行；它自己存的也都是这样。
inline constexpr std::string_view kEditorLineBreak = "\r\n";
// 各行照旧，换行一律写成 newline。
[[nodiscard]] std::string WithLineBreaks(std::string_view text, std::string_view newline);

// 不识别引号；保留空字段（包括末尾字段）。
[[nodiscard]] std::vector<std::string_view> SplitPlain(std::string_view text, char separator);

// WE/游戏 profile 文本（[节] 与 键=值 行）：节名与键转小写、值去两端空白；
// “//” 或 “;” 开头的行是注释，节外的键归入空节名，同节同键后者覆盖。调用方负责去 BOM。
using ProfileSections = std::map<std::string, std::unordered_map<std::string, std::string>>;
// 按文件顺序访问原始字段，保留重复定义；view 仅在回调期间有效，规范化规则同 ParseProfile。
using ProfileFieldVisitor = std::function<void(std::string_view section, std::string_view key, std::string_view value)>;
void VisitProfileFields(std::string_view text, const ProfileFieldVisitor& visitor, bool foldCase = true);
[[nodiscard]] ProfileSections ParseProfile(std::string_view text);

} // namespace War3Map::Text
