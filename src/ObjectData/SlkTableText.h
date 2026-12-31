#pragma once

// SLK 优化共用的文本层：按原字节读取 SYLK 表与 profile TXT，换掉个别的格子和行、追加新行和新节，其余逐字节保留。
// 表格的解析规则与物编目录（ParseSlkCells 严格模式）一致；profile 按游戏自己的读法，空格也算在文字里。

#include "War3MapCore/Types.h"
#include "War3MapCore/ObjectData/ProfileList.h"

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::ObjectData::SlkText {

using SlkRow = std::map<int, std::string>;           // X → K 后的原始记号（字符串含引号）

struct RawSlkTable {
    std::string text;
    std::string newline = "\r\n";
    std::map<std::string, int> columns;              // 小写列名 → X
    std::map<std::string, int> rows;                 // 首列解码后的 ID（区分大小写） → Y
    std::map<int, SlkRow> cells;                     // Y → 一行
    int maxRow = 0;
};

[[nodiscard]] Result<RawSlkTable> ParseRawSlk(std::string text);
// 原始记号解码：带引号的去掉外层引号并把 "" 还原为 "，数字原样返回。
[[nodiscard]] std::string DecodeToken(std::string_view token);
// 字符串单元格记号；含引号、分号或换行时无法无歧义写出，返回空。
[[nodiscard]] std::optional<std::string> StringToken(std::string_view text);
// 换掉已有行里的格子（Y → X → 新记号，原来没有这一格的补上），在 E 记录前追加整行（每个单元格都写明 X/Y），并更新 B 记录的行数。
[[nodiscard]] Result<std::string> RewriteSlk(const RawSlkTable& table, const std::map<int, SlkRow>& changed,
    const std::vector<SlkRow>& newRows);

struct ProfileEntry {
    std::string key;       // 原大小写
    std::string value;     // 等号后面到行尾，一个字都不少
    std::size_t begin = 0; // 这一行在文件里的位置，到下一行开头为止
    std::size_t end = 0;
};
struct ProfileSection {
    std::string id;    // 原大小写
    std::vector<ProfileEntry> entries;
};
struct RawProfileFile {
    std::string text;
    std::string newline = "\r\n";
    std::vector<ProfileSection> sections;
    std::map<std::string, std::vector<std::size_t>> sectionsByLowerId;
};

[[nodiscard]] RawProfileFile ParseRawProfile(std::string text);
// 换掉几行（按行首位置；空的是整行去掉），再在末尾追加新的节。
[[nodiscard]] std::string RewriteProfile(const RawProfileFile& file, const std::map<std::size_t, std::string>& lines,
    const std::vector<ProfileSection>& sections);

// 游戏把等号后面的文字拆成几项：逗号分开；引号开头的到下一个引号为止，里面的逗号不算。
// 空的一行什么都没有，只有一对引号的是一项空文字。
[[nodiscard]] std::vector<std::string> SplitGameItems(std::string_view value);
// 写成游戏读回来一样的一项；写不出来（换行、引号和逗号都有等）时为空。
[[nodiscard]] std::optional<std::string> GameItemToken(std::string_view text);

} // namespace War3Map::ObjectData::SlkText
