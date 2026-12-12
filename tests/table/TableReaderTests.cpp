#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/Table/TableReader.h"

#include <miniz.h>

#include <array>
#include <chrono>
#include <filesystem>
#include <functional>
#include <iostream>
#include <map>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

using namespace War3Map;
using namespace War3Map::Table;

namespace {

int checks = 0;

void Require(bool condition, const std::string& message) {
    ++checks;
    if (!condition) throw std::runtime_error(message);
}

using Rows = std::vector<std::vector<std::string>>;

class TempDirectory {
public:
    TempDirectory() {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path_ = std::filesystem::temp_directory_path() / ("audastra-table-tests-" + std::to_string(stamp));
        std::filesystem::create_directories(path_);
    }
    ~TempDirectory() {
        std::error_code error;
        std::filesystem::remove_all(path_, error);
    }
    [[nodiscard]] std::filesystem::path File(std::string_view utf8Name, std::string_view bytes) const {
        const auto path = path_ / IO::PathFromUtf8(utf8Name);
        const auto* data = reinterpret_cast<const std::byte*>(bytes.data());
        const auto status = IO::WriteFileBytes(path, std::span<const std::byte>(data, bytes.size()));
        if (!status.Succeeded()) throw std::runtime_error("cannot write fixture " + std::string(utf8Name));
        return path;
    }

private:
    std::filesystem::path path_;
};

std::string Zip(const std::map<std::string, std::string>& members) {
    mz_zip_archive zip{};
    if (!mz_zip_writer_init_heap(&zip, 0, 0)) throw std::runtime_error("zip init");
    for (const auto& [name, data] : members)
        if (!mz_zip_writer_add_mem(&zip, name.c_str(), data.data(), data.size(), MZ_DEFAULT_LEVEL))
            throw std::runtime_error("zip add " + name);
    void* buffer = nullptr;
    size_t size = 0;
    if (!mz_zip_writer_finalize_heap_archive(&zip, &buffer, &size)) throw std::runtime_error("zip finalize");
    std::string bytes(static_cast<const char*>(buffer), size);
    mz_free(buffer);
    (void)mz_zip_writer_end(&zip);
    return bytes;
}

const std::string kMain = R"(xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main")";
const std::string kRel = "http://schemas.openxmlformats.org/officeDocument/2006/relationships/";

std::string Relationships(const std::vector<std::array<std::string, 3>>& items) {
    std::string xml = R"(<?xml version="1.0" encoding="UTF-8" standalone="yes"?>)"
        R"(<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">)";
    for (const auto& [id, type, target] : items)
        xml += "<Relationship Id=\"" + id + "\" Type=\"" + kRel + type + "\" Target=\"" + target + "\"/>";
    return xml + "</Relationships>";
}

std::string MainBook() {
    std::map<std::string, std::string> members;
    members["[Content_Types].xml"] = R"(<?xml version="1.0"?><Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types"/>)";
    members["_rels/.rels"] = Relationships({{"rId1", "officeDocument", "xl/workbook.xml"}});
    members["xl/workbook.xml"] = "<?xml version=\"1.0\" encoding=\"UTF-8\"?><!-- 注释 --><workbook " + kMain
        + R"( xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships"><workbookPr/><sheets>)"
          R"(<sheet name="单位" sheetId="1" r:id="rId1"/><sheet name="隐藏" sheetId="2" state="hidden" r:id="rId2"/>)"
          R"(<sheet name="图表" sheetId="3" r:id="rId5"/></sheets></workbook>)";
    members["xl/_rels/workbook.xml.rels"] = Relationships({{"rId1", "worksheet", "worksheets/sheet1.xml"},
        {"rId2", "worksheet", "/xl/worksheets/sheet2.xml"}, {"rId3", "sharedStrings", "sharedStrings.xml"},
        {"rId4", "styles", "styles.xml"}, {"rId5", "chartsheet", "chartsheets/sheet1.xml"}});
    members["xl/sharedStrings.xml"] = "<sst " + kMain + R"( count="5" uniqueCount="5">)"
        R"(<si><t>名称</t></si>)"
        R"(<si><r><rPr><b/></rPr><t>步</t></r><r><t xml:space="preserve">兵 &amp; 骑</t></r></si>)"
        R"(<si><t>行一_x000D__x000A_行二</t></si>)"
        R"(<si><t>漢字</t><rPh sb="0" eb="2"><t>かんじ</t></rPh></si>)"
        R"(<si><t>A&lt;B&gt;&#x4E2D;&#25991;</t></si></sst>)";
    members["xl/styles.xml"] = "<styleSheet " + kMain + R"(><numFmts count="1">)"
        R"(<numFmt numFmtId="164" formatCode="yyyy/mm/dd&quot;日&quot;"/></numFmts>)"
        R"(<cellStyleXfs count="1"><xf numFmtId="14"/></cellStyleXfs>)"
        R"(<cellXfs count="6"><xf numFmtId="0"/><xf numFmtId="14"/><xf numFmtId="164"/><xf numFmtId="20"/>)"
        R"(<xf numFmtId="22"/><xf numFmtId="2"/></cellXfs></styleSheet>)";
    members["xl/worksheets/sheet1.xml"] = "<worksheet " + kMain + R"(><dimension ref="A1:F6"/><sheetData>)"
        R"(<row r="1"><c r="A1" t="s"><v>0</v></c><c r="B1" t="inlineStr"><is><t>数量</t></is></c><c r="C1" t="s"><v>4</v></c></row>)"
        R"(<row r="2"><c r="A2" t="s"><v>1</v></c><c r="B2"><v>12</v></c><c r="C2" t="b"><v>1</v></c>)"
        R"(<c r="D2" t="e"><v>#DIV/0!</v></c><c r="E2" s="5"><v>3.5</v></c></row>)"
        R"(<row r="3"><c t="s"><v>2</v></c><c><v>7</v></c><c t="str"><f>A1&amp;"x"</f><v>名称x</v></c><c><f>SUM(B2:B3)</f></c></row>)"
        R"(<row r="4"><c r="A4" s="1"><v>45000</v></c><c r="B4" s="2"><v>60</v></c><c r="C4" s="3"><v>0.75</v></c>)"
        R"(<c r="D4" s="4"><v>45000.5</v></c><c r="E4" s="1"><v>1</v></c></row>)"
        R"(<row r="6"><c r="A6" t="s"><v>3</v></c><c r="F6"><v>-1.25E-3</v></c></row>)"
        R"(</sheetData><mergeCells count="1"><mergeCell ref="A6:B6"/></mergeCells></worksheet>)";
    members["xl/worksheets/sheet2.xml"] = "<worksheet " + kMain + R"(><dimension ref="A1:C9"/><sheetData>)"
        R"(<row r="1"><c r="A1"><v>1</v></c></row></sheetData></worksheet>)";
    members["xl/chartsheets/sheet1.xml"] = "<chartsheet " + kMain + "/>";
    return Zip(members);
}

// 1904 日期体系、带命名空间前缀的元素、CDATA、超长单元格，并且没有 _rels/.rels（走默认工作簿位置）。
std::string PrefixedBook() {
    std::map<std::string, std::string> members;
    const std::string ns = R"(xmlns:x="http://schemas.openxmlformats.org/spreadsheetml/2006/main")";
    members["xl/workbook.xml"] = "<x:workbook " + ns
        + R"( xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships"><x:workbookPr date1904="1"/>)"
          R"(<x:sheets><x:sheet name="Data" sheetId="1" r:id="rId1"/></x:sheets></x:workbook>)";
    members["xl/_rels/workbook.xml.rels"] = Relationships({{"rId1", "worksheet", "worksheets/data.xml"}, {"rId2", "styles", "styles.xml"}});
    members["xl/styles.xml"] = "<x:styleSheet " + ns + R"(><x:cellXfs><x:xf numFmtId="0"/><x:xf numFmtId="14"/></x:cellXfs></x:styleSheet>)";
    std::string han;
    for (int i = 0; i < 1400; ++i) han += "汉";
    members["xl/worksheets/data.xml"] = "<x:worksheet " + ns + "><x:sheetData><x:row r=\"1\">"
        R"(<x:c r="A1" s="1"><x:v>0</x:v></x:c><x:c r="B1" t="inlineStr"><x:is><x:t><![CDATA[a<b]]></x:t></x:is></x:c>)"
        "<x:c r=\"C1\" t=\"inlineStr\"><x:is><x:t>" + std::string(5000, 'x') + "</x:t></x:is></x:c>"
        "<x:c r=\"D1\" t=\"inlineStr\"><x:is><x:t>" + han + "</x:t></x:is></x:c>"
        "</x:row></x:sheetData></x:worksheet>";
    return Zip(members);
}

TableReadResult Read(const std::filesystem::path& path, const std::function<void(TableReadRequest&)>& adjust = {}) {
    TableReadRequest request;
    request.path = path;
    if (adjust) adjust(request);
    auto result = ReadTable(request);
    if (!result.Succeeded() || !result.value)
        throw std::runtime_error("read failed: " + (result.diagnostics.empty() ? std::string("?") : result.diagnostics.front().code + " "
            + result.diagnostics.front().message));
    return std::move(*result.value);
}

std::string FailureCode(const std::filesystem::path& path, const std::function<void(TableReadRequest&)>& adjust = {}) {
    TableReadRequest request;
    request.path = path;
    if (adjust) adjust(request);
    const auto result = ReadTable(request);
    if (result.Succeeded()) return "OK";
    return result.diagnostics.empty() ? "?" : result.diagnostics.front().code;
}

std::string FailureMessage(const std::filesystem::path& path, const std::function<void(TableReadRequest&)>& adjust) {
    TableReadRequest request;
    request.path = path;
    adjust(request);
    const auto result = ReadTable(request);
    return result.diagnostics.empty() ? std::string{} : result.diagnostics.front().message;
}

void RangeHelpers() {
    Require(ColumnName(0) == "A" && ColumnName(25) == "Z" && ColumnName(26) == "AA", "column names A Z AA");
    Require(ColumnName(701) == "ZZ" && ColumnName(702) == "AAA" && ColumnName(16383) == "XFD", "column names ZZ AAA XFD");
    Require(ParseCellRange("a1:f50") == CellRange{0, 0, 49, 5}, "lower-case range");
    Require(ParseCellRange(" $B$2 ") == CellRange{1, 1, 1, 1}, "absolute single cell");
    Require(ParseCellRange("F50:A1") == CellRange{0, 0, 49, 5}, "reversed corners are normalised");
    Require(ParseCellRange("D:A") == CellRange{0, 0, 1048575, 3}, "whole columns");
    Require(ParseCellRange("10:3") == CellRange{2, 0, 9, 16383}, "whole rows");
    for (const auto* bad : {"", "A", "1", "A0", "XFE1", "A1048577", "A1:B", "A:1", "AAAA1", "A1:B2:C3", "1A", "A-1"})
        Require(!ParseCellRange(bad).has_value(), std::string("invalid range refused: ") + bad);
    Require(RangeName({0, 0, 0, 0}) == "A1" && RangeName({1, 2, 9, 3}) == "C2:D10", "range names");
}

void Workbook(const TempDirectory& temp) {
    const auto book = temp.File("物编.xlsx", MainBook());
    const auto all = Read(book);
    Require(all.format == "xlsx" && all.encoding.empty() && all.sheetIndex == 0, "first visible worksheet is read");
    Require(all.sheets.size() == 3 && all.sheets[0].name == "单位" && all.sheets[1].hidden && all.sheets[2].chart, "sheet list");
    Require(all.sheets[0].rows == 6u && all.sheets[0].columns == 6u, "selected sheet extent from cells");
    Require(all.sheets[1].rows == 9u && all.sheets[1].columns == 3u, "other sheet extent from its dimension");
    Require(!all.sheets[2].rows.has_value(), "chart sheet has no extent");
    Require(!all.empty && all.area == CellRange{0, 0, 5, 5} && all.areaRows == 6 && all.firstRow == 0, "used area A1:F6");
    Require(!all.nextRowOffset && !all.columnsTruncated && all.truncatedCells == 0, "whole sheet fits one page");
    const Rows expected{
        {"名称", "数量", "A<B>中文", "", "", ""},
        {"步兵 & 骑", "12", "TRUE", "#DIV/0!", "3.5", ""},
        {"行一\r\n行二", "7", "名称x", "", "", ""},
        {"2023-03-15", "1900-02-29", "18:00:00", "2023-03-15 12:00:00", "1900-01-01", ""},
        {"", "", "", "", "", ""},
        {"漢字", "", "", "", "", "-1.25E-3"}};
    Require(all.rows == expected, "cell text: shared/rich/phonetic strings, inline, bool, error, numbers, dates, formulas");
    Require(all.formulasWithoutValue == 1, "formula without a cached value is counted");
    Require(all.mergedRanges == std::vector<std::string>{"A6:B6"}, "merged range on the page");

    const auto block = Read(book, [](auto& r) { r.range = "B2:C3"; });
    Require(block.area == CellRange{1, 1, 2, 2} && block.rows == Rows{{"12", "TRUE"}, {"7", "名称x"}}, "explicit range");
    Require(block.mergedRanges.empty(), "merged range outside the page is not reported");
    const auto column = Read(book, [](auto& r) { r.range = "A:A"; });
    Require(column.area == CellRange{0, 0, 5, 0} && column.rows.size() == 6 && column.rows[5] == std::vector<std::string>{"漢字"}, "whole column");
    const auto band = Read(book, [](auto& r) { r.range = "3:4"; });
    Require(band.area == CellRange{2, 0, 3, 4} && band.firstRow == 2 && band.rows.size() == 2 && band.rows[0].size() == 5, "whole rows");
    const auto nothing = Read(book, [](auto& r) { r.range = "Z1:Z9"; });
    Require(nothing.empty && nothing.rows.empty() && nothing.areaRows == 0, "range without content is empty");

    const auto first = Read(book, [](auto& r) { r.rowLimit = 2; });
    Require(first.rows.size() == 2 && first.firstRow == 0 && first.nextRowOffset == 2u, "page 1");
    const auto second = Read(book, [](auto& r) { r.rowLimit = 2; r.rowOffset = 2; });
    Require(second.rows.size() == 2 && second.firstRow == 2 && second.nextRowOffset == 4u && second.rows[1][0] == "2023-03-15", "page 2");
    const auto third = Read(book, [](auto& r) { r.rowLimit = 2; r.rowOffset = 4; });
    Require(third.rows.size() == 2 && !third.nextRowOffset && third.rows[1][0] == "漢字", "last page");
    Require(third.mergedRanges == std::vector<std::string>{"A6:B6"}, "merged range on the last page");
    const auto past = Read(book, [](auto& r) { r.rowOffset = 50; });
    Require(!past.empty && past.rows.empty() && !past.nextRowOffset && past.areaRows == 6, "offset past the end");
    const auto narrow = Read(book, [](auto& r) { r.columnLimit = 3; });
    Require(narrow.columnsTruncated && narrow.rows.size() == 6 && narrow.rows[1] == std::vector<std::string>{"步兵 & 骑", "12", "TRUE"}, "columns cut");

    const auto hidden = Read(book, [](auto& r) { r.sheetName = std::string("隐藏"); });
    Require(hidden.sheetIndex == 1 && hidden.rows == Rows{{"1"}} && hidden.sheets[1].rows == 1u, "hidden sheet by name");
    const auto byIndex = Read(book, [](auto& r) { r.sheetIndex = 1u; });
    Require(byIndex.sheetIndex == 1, "sheet by index");
    Require(FailureCode(book, [](auto& r) { r.sheetIndex = 2u; }) == "TABLE_SHEET_IS_CHART", "chart sheet refused");
    Require(FailureCode(book, [](auto& r) { r.sheetIndex = 3u; }) == "TABLE_SHEET_NOT_FOUND", "sheet index out of range");
    Require(FailureCode(book, [](auto& r) { r.sheetName = std::string("不存在"); }) == "TABLE_SHEET_NOT_FOUND", "unknown sheet");
    Require(FailureMessage(book, [](auto& r) { r.sheetName = std::string("不存在"); }).find("单位") != std::string::npos,
        "unknown sheet lists the sheets");
    Require(FailureCode(book, [](auto& r) { r.sheetName = std::string("单位"); r.sheetIndex = 0u; }) == "TABLE_ARGUMENT_INVALID", "name and index");
    Require(FailureCode(book, [](auto& r) { r.range = "A0"; }) == "TABLE_RANGE_INVALID", "bad range");
    Require(FailureCode(book, [](auto& r) { r.rowLimit = 0; }) == "TABLE_ARGUMENT_INVALID", "row limit 0");
    Require(FailureCode(book, [](auto& r) { r.rowLimit = kMaxTableRowLimit + 1; }) == "TABLE_ARGUMENT_INVALID", "row limit too big");
    Require(FailureCode(book, [](auto& r) { r.columnLimit = kMaxTableColumnLimit + 1; }) == "TABLE_ARGUMENT_INVALID", "column limit too big");

    const auto macro = temp.File("macro.xlsm", MainBook());
    Require(Read(macro).format == "xlsm", "xlsm reads the same way");

    const auto prefixed = Read(temp.File("prefixed.xlsx", PrefixedBook()));
    Require(prefixed.sheets.size() == 1 && prefixed.sheets[0].name == "Data", "prefixed workbook");
    Require(prefixed.rows.size() == 1 && prefixed.rows[0][0] == "1904-01-01" && prefixed.rows[0][1] == "a<b", "1904 dates and CDATA");
    Require(prefixed.truncatedCells == 2 && prefixed.rows[0][2] == std::string(4000, 'x'), "long ASCII cell cut at 4000 bytes");
    Require(prefixed.rows[0][3].size() == 3999 && prefixed.rows[0][3].size() % 3 == 0, "long Chinese cell cut on a character boundary");
}

void WorkbookFailures(const TempDirectory& temp) {
    const std::string ole("\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1" + std::string(64, '\0'));
    Require(FailureCode(temp.File("old.xlsx", ole)) == "TABLE_FORMAT_UNSUPPORTED", "OLE file named xlsx refused as old or encrypted");
    Require(FailureCode(temp.File("old.xls", ole)) == "TABLE_FORMAT_UNSUPPORTED", ".xls refused");
    Require(FailureMessage(temp.File("old2.xls", ole), [](auto&) {}).find(".xlsx") != std::string::npos, ".xls hint names .xlsx");
    Require(FailureCode(temp.File("sheet.ods", "PK")) == "TABLE_FORMAT_UNSUPPORTED", ".ods refused");
    Require(FailureCode(temp.File("notes.txt", "a,b")) == "TABLE_FORMAT_UNSUPPORTED", "other extensions refused");
    Require(FailureCode(temp.File("random.xlsx", "not a zip at all")) == "TABLE_WORKBOOK_INVALID", "not a zip");
    Require(FailureCode(temp.File("truncated.xlsx", MainBook().substr(0, 200))) == "TABLE_WORKBOOK_INVALID", "truncated zip");
    Require(FailureCode(temp.File("empty-zip.xlsx", Zip({{"readme.txt", "x"}}))) == "TABLE_WORKBOOK_INVALID", "zip without workbook");
    auto members = std::map<std::string, std::string>{
        {"xl/workbook.xml", "<workbook " + kMain + R"( xmlns:r="r"><sheets><sheet name="S" r:id="rId1"/></sheets></workbook>)"},
        {"xl/_rels/workbook.xml.rels", Relationships({{"rId1", "worksheet", "worksheets/s.xml"}})},
        {"xl/worksheets/s.xml", "<worksheet " + kMain + R"(><sheetData><row r="1"><c r="A1" t="s"><v>9</v></c></row></sheetData></worksheet>)"}};
    Require(FailureCode(temp.File("bad-shared.xlsx", Zip(members))) == "TABLE_WORKBOOK_INVALID", "shared string out of range");
    members["xl/worksheets/s.xml"] = "<worksheet " + kMain + R"(><sheetData><row r="1"><c r="A0"><v>1</v></c></row></sheetData></worksheet>)";
    Require(FailureCode(temp.File("bad-ref.xlsx", Zip(members))) == "TABLE_WORKBOOK_INVALID", "invalid cell reference");
    members["xl/worksheets/s.xml"] = "<worksheet " + kMain + R"(><sheetData><row r="1"><c r="A1"><v>1</v></c></row></sheetData)";
    Require(FailureCode(temp.File("bad-xml.xlsx", Zip(members))) == "TABLE_WORKBOOK_INVALID", "truncated sheet XML");
    Require(FailureCode(std::filesystem::path("relative.xlsx")) == "TABLE_PATH_INVALID", "relative path refused");
    Require(FailureCode(std::filesystem::temp_directory_path() / "audastra-table-missing-file.xlsx") == "TABLE_FILE_NOT_FOUND", "missing file");
}

void Delimited(const TempDirectory& temp) {
    const auto bom = Read(temp.File("单位表.csv",
        "\xEF\xBB\xBF名称,数量\r\n步兵,\"1,200\"\r\n\"说\"\"明\"\"\",\"多\n行\"\r\n"));
    Require(bom.format == "csv" && bom.encoding == "utf-8-bom" && bom.delimiter == ",", "UTF-8 BOM csv");
    Require(bom.sheets.size() == 1 && bom.sheets[0].name == "单位表" && bom.sheets[0].rows == 3u && bom.sheets[0].columns == 2u, "csv sheet");
    Require(bom.rows == Rows{{"名称", "数量"}, {"步兵", "1,200"}, {"说\"明\"", "多\n行"}}, "quotes, escaped quotes and newlines");
    const auto semicolon = Read(temp.File("semi.csv", "a;b;c\n1;2;3\n"));
    Require(semicolon.delimiter == ";" && semicolon.encoding == "utf-8" && semicolon.rows == Rows{{"a", "b", "c"}, {"1", "2", "3"}}, "semicolons");
    const auto tsv = Read(temp.File("tab.tsv", "a\tb,c\r1\t2"));
    Require(tsv.format == "tsv" && tsv.delimiter == "\t" && tsv.rows == Rows{{"a", "b,c"}, {"1", "2"}}, "tsv with CR line ending, no final newline");
    const auto ragged = Read(temp.File("ragged.csv", "a\n1,2,3\n\n4\n"));
    Require(ragged.rows == Rows{{"a", "", ""}, {"1", "2", "3"}, {"", "", ""}, {"4", "", ""}}, "ragged rows padded");
    const auto gbk = Read(temp.File("gbk.csv", "\xB5\xA5\xCE\xBB,\xC9\xFA\xC3\xFC\r\n\xB2\xBD\xB1\xF8,100\r\n"));
    Require(gbk.encoding == "gbk" && gbk.rows == Rows{{"单位", "生命"}, {"步兵", "100"}}, "GBK csv");
    const std::string utf16("\xFF\xFE" "a\0,\0\x2D\x4E\n\0" "1\0,\0" "2\0", 16);
    const auto wide = Read(temp.File("wide.csv", utf16));
    Require(wide.encoding == "utf-16le" && wide.rows == Rows{{"a", "中"}, {"1", "2"}}, "UTF-16LE csv");
    const std::string utf16be("\xFE\xFF\0a\0,\x4E\x2D", 8);
    Require(Read(temp.File("wide-be.csv", utf16be)).rows == Rows{{"a", "中"}}, "UTF-16BE csv");
    const auto empty = Read(temp.File("empty.csv", ""));
    Require(empty.empty && empty.rows.empty() && empty.sheets[0].rows == 0u, "empty csv");
    Require(FailureCode(temp.File("open.csv", "a,\"b\nc")) == "TABLE_CSV_INVALID", "unclosed quote");
    Require(FailureCode(temp.File("binary.csv", "a,\xFF\xFF")) == "TABLE_ENCODING_UNKNOWN", "unknown encoding");
    Require(FailureCode(temp.File("bad-bom.csv", "\xEF\xBB\xBF\xFF")) == "TABLE_ENCODING_UNKNOWN", "BOM with invalid UTF-8");
    const auto single = temp.File("single.csv", "a\n");
    Require(FailureCode(single, [](auto& r) { r.sheetIndex = 1u; }) == "TABLE_SHEET_NOT_FOUND", "csv has one sheet");
    Require(Read(single, [](auto& r) { r.sheetName = std::string("single"); }).rows == Rows{{"a"}}, "csv sheet by its stem");

    std::string lines;
    for (int i = 0; i < 10; ++i) lines += "xxxxxxxxxx\n";
    const auto budget = Read(temp.File("budget.csv", lines), [](auto& r) { r.textBudgetBytes = 30; });
    Require(budget.rows.size() == 2 && budget.nextRowOffset == 2u && budget.areaRows == 10, "text budget ends the page early");
    const auto tiny = Read(temp.File("tiny.csv", lines), [](auto& r) { r.textBudgetBytes = 1; });
    Require(tiny.rows.size() == 1 && tiny.nextRowOffset == 1u, "a page always has at least one row");
}

} // namespace

int main() {
    try {
        TempDirectory temp;
        RangeHelpers();
        Workbook(temp);
        WorkbookFailures(temp);
        Delimited(temp);
        std::cout << "table reader checks=" << checks << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "table reader failure: " << error.what() << '\n';
        return 1;
    }
}
