#pragma once

#include "War3MapCore/Table/TableReader.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace War3Map::Table::Detail {

inline constexpr std::uint32_t kExcelRows = 1048576;
inline constexpr std::uint32_t kExcelColumns = 16384;
inline constexpr std::uint32_t kUnbounded = 0xFFFFFFFEU;

// ---- 极简 XML 扫描：只给工作簿部件用（元素、属性、文字、CDATA；注释/处理指令/DOCTYPE 跳过，
// 不展开自定义实体）。名字去掉命名空间前缀。
enum class XmlKind { Start, End, Text, Eof, Error };

struct XmlEvent {
    XmlKind kind = XmlKind::Eof;
    std::string_view name;        // 本地名
    std::string_view attributes;  // 原样属性区
    std::string_view text;        // 原样文字（未解实体；CDATA 为原文）
    bool selfClosing = false;
    bool cdata = false;
};

class XmlScanner {
public:
    explicit XmlScanner(std::string_view xml) noexcept : xml_(xml) {}
    [[nodiscard]] XmlEvent Next();

private:
    std::string_view xml_;
    std::size_t pos_ = 0;
};

[[nodiscard]] std::string_view XmlLocalName(std::string_view qualified) noexcept;
// 解 XML 预定义实体与数字字符引用；认不出的 & 原样保留。
[[nodiscard]] std::string DecodeXml(std::string_view raw);
// 按本地名取属性值（已解实体）；xmlns 声明不算属性；格式坏时返回空。
[[nodiscard]] std::optional<std::string> XmlAttribute(std::string_view attributes, std::string_view localName);
// OOXML 文本里的 _xHHHH_ 转义（Excel 用它存回车等控制字符）。
[[nodiscard]] std::string DecodeOoxmlEscapes(std::string text);
void AppendUtf8(std::string& out, std::uint32_t codepoint);

// ---- 一遍扫描收集单元格：记录请求区域内有内容的范围，只保存本页窗口里的单元格。
class WindowCollector {
public:
    WindowCollector(const TableReadRequest& request, CellRange requested);
    void Cell(std::uint32_t row, std::uint32_t column, std::string text);
    // 写 area / empty / areaRows / firstRow / rows / nextRowOffset / columnsTruncated / truncatedCells。
    void Finish(TableReadResult& result) const;
    [[nodiscard]] std::uint32_t UsedRows() const noexcept { return usedRows_; }
    [[nodiscard]] std::uint32_t UsedColumns() const noexcept { return usedColumns_; }
    // 本页实际覆盖的区域（Finish 之后有效；本页为空时为空）。
    [[nodiscard]] static std::optional<CellRange> PageRange(const TableReadResult& result) noexcept;

private:
    TableReadRequest request_;
    CellRange requested_;
    std::uint32_t windowFirstRow_ = 0;
    std::uint32_t windowLastRow_ = 0;
    std::uint32_t windowLastColumn_ = 0;
    bool windowEmpty_ = false;
    std::uint32_t usedRows_ = 0;
    std::uint32_t usedColumns_ = 0;
    bool anyInRequested_ = false;
    std::uint32_t lastRowInRequested_ = 0;
    std::uint32_t lastColumnInRequested_ = 0;
    std::uint32_t truncatedCells_ = 0;
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::string> cells_;
};

[[nodiscard]] Result<TableReadResult> ReadWorkbook(
    const std::vector<std::byte>& bytes, const TableReadRequest& request, CellRange requested);
[[nodiscard]] Result<TableReadResult> ReadDelimited(
    const std::vector<std::byte>& bytes, const TableReadRequest& request, CellRange requested, bool tabSeparated);

} // namespace War3Map::Table::Detail
