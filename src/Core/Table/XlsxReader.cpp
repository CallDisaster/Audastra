#include "TableInternal.h"

#include "War3MapCore/IO/FileBytes.h"

#include <miniz.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <unordered_map>

namespace War3Map::Table::Detail {
namespace {

constexpr const char* kSubsystem = "Table";
// 工作簿是压缩包：单个部件和合计解压字节都设上限，防止异常文件撑爆内存。
constexpr std::uint64_t kMaxPartBytes = 160ULL * 1024 * 1024;
constexpr std::uint64_t kMaxExtractedBytes = 400ULL * 1024 * 1024;
constexpr std::size_t kMaxSharedStrings = 4'000'000;
constexpr std::size_t kMaxMergedKept = 20'000;
constexpr std::size_t kMaxMergedReported = 64;
constexpr std::size_t kSheetHeadBytes = 16 * 1024;

Result<TableReadResult> Fail(const char* code, std::string message) {
    return Result<TableReadResult>::Failure(kSubsystem, code, std::move(message));
}

struct Zip {
    mz_zip_archive archive{};
    std::uint64_t extracted = 0;
    bool open = false;
    Zip() = default;
    Zip(const Zip&) = delete;
    Zip& operator=(const Zip&) = delete;
    ~Zip() {
        if (open) (void)mz_zip_reader_end(&archive);
    }
};

enum class PartStatus { Ok, Missing, Error };

struct Part {
    PartStatus status = PartStatus::Missing;
    std::string bytes;
    std::string error;
};

Part ExtractPart(Zip& zip, const std::string& name) {
    Part part;
    const int index = mz_zip_reader_locate_file(&zip.archive, name.c_str(), nullptr, 0);
    if (index < 0) return part;
    part.status = PartStatus::Error;
    mz_zip_archive_file_stat stat{};
    if (!mz_zip_reader_file_stat(&zip.archive, static_cast<mz_uint>(index), &stat)) {
        part.error = "读不到压缩包成员 " + name + " 的信息";
        return part;
    }
    if (stat.m_is_encrypted) {
        part.error = "压缩包成员 " + name + " 加了密码";
        return part;
    }
    if (!stat.m_is_supported) {
        part.error = "压缩包成员 " + name + " 的压缩方式不支持";
        return part;
    }
    if (stat.m_uncomp_size > kMaxPartBytes || zip.extracted + stat.m_uncomp_size > kMaxExtractedBytes) {
        part.error = "压缩包成员 " + name + " 解压后太大";
        return part;
    }
    part.bytes.resize(static_cast<std::size_t>(stat.m_uncomp_size));
    if (!part.bytes.empty()
        && !mz_zip_reader_extract_to_mem(&zip.archive, static_cast<mz_uint>(index), part.bytes.data(), part.bytes.size(), 0)) {
        part.error = "解压成员 " + name + " 失败";
        part.bytes.clear();
        return part;
    }
    zip.extracted += stat.m_uncomp_size;
    part.status = PartStatus::Ok;
    return part;
}

// 只解压开头一段（读工作表登记的范围用）；失败时返回空。
std::string ExtractHead(Zip& zip, const std::string& name) {
    const int index = mz_zip_reader_locate_file(&zip.archive, name.c_str(), nullptr, 0);
    if (index < 0) return {};
    auto* iterator = mz_zip_reader_extract_iter_new(&zip.archive, static_cast<mz_uint>(index), 0);
    if (iterator == nullptr) return {};
    std::string head(kSheetHeadBytes, '\0');
    const auto read = mz_zip_reader_extract_iter_read(iterator, head.data(), head.size());
    (void)mz_zip_reader_extract_iter_free(iterator);
    head.resize(read);
    return head;
}

std::string Directory(std::string_view part) {
    const auto slash = part.rfind('/');
    return slash == std::string_view::npos ? std::string{} : std::string(part.substr(0, slash + 1));
}

std::string RelationshipsFor(std::string_view part) {
    const auto directory = Directory(part);
    return directory + "_rels/" + std::string(part.substr(directory.size())) + ".rels";
}

std::string ResolveTarget(std::string_view baseDirectory, std::string target) {
    std::replace(target.begin(), target.end(), '\\', '/');
    const std::string combined = !target.empty() && target.front() == '/' ? target.substr(1) : std::string(baseDirectory) + target;
    std::vector<std::string> segments;
    std::size_t start = 0;
    while (start <= combined.size()) {
        auto slash = combined.find('/', start);
        if (slash == std::string::npos) slash = combined.size();
        const auto segment = combined.substr(start, slash - start);
        if (segment == "..") {
            if (!segments.empty()) segments.pop_back();
        } else if (!segment.empty() && segment != ".") {
            segments.push_back(segment);
        }
        start = slash + 1;
    }
    std::string resolved;
    for (const auto& segment : segments) {
        if (!resolved.empty()) resolved.push_back('/');
        resolved += segment;
    }
    return resolved;
}

struct Relationship {
    std::string id;
    std::string type;
    std::string target;
    bool external = false;
};

std::optional<std::vector<Relationship>> ParseRelationships(std::string_view xml) {
    std::vector<Relationship> relationships;
    XmlScanner scanner(xml);
    while (true) {
        const auto event = scanner.Next();
        if (event.kind == XmlKind::Eof) break;
        if (event.kind == XmlKind::Error) return std::nullopt;
        if (event.kind != XmlKind::Start || event.name != "Relationship") continue;
        Relationship relationship;
        relationship.id = XmlAttribute(event.attributes, "Id").value_or("");
        relationship.type = XmlAttribute(event.attributes, "Type").value_or("");
        relationship.target = XmlAttribute(event.attributes, "Target").value_or("");
        relationship.external = XmlAttribute(event.attributes, "TargetMode").value_or("") == "External";
        relationships.push_back(std::move(relationship));
    }
    return relationships;
}

bool TypeIs(const std::string& type, std::string_view kind) {
    return type.size() > kind.size() && type.ends_with(kind) && type[type.size() - kind.size() - 1] == '/';
}

struct SheetEntry {
    std::string name;
    std::string relationship;
    std::string part;
    bool hidden = false;
    bool worksheet = false;
};

struct Styles {
    std::vector<std::uint32_t> cellFormats;
    std::unordered_map<std::uint32_t, std::string> customFormats;
};

std::optional<std::uint32_t> Unsigned(std::string_view text) {
    std::uint32_t value = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (text.empty() || parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) return std::nullopt;
    return value;
}

std::optional<Styles> ParseStyles(std::string_view xml) {
    Styles styles;
    bool inCellFormats = false;
    bool inNumberFormats = false;  // 只认 numFmts 里的格式；dxfs 里的条件格式不影响单元格显示
    XmlScanner scanner(xml);
    while (true) {
        const auto event = scanner.Next();
        if (event.kind == XmlKind::Eof) break;
        if (event.kind == XmlKind::Error) return std::nullopt;
        if (event.kind == XmlKind::Start && event.name == "numFmts") {
            inNumberFormats = !event.selfClosing;
        } else if (event.kind == XmlKind::End && event.name == "numFmts") {
            inNumberFormats = false;
        } else if (event.kind == XmlKind::Start && event.name == "numFmt" && inNumberFormats) {
            const auto id = Unsigned(XmlAttribute(event.attributes, "numFmtId").value_or(""));
            if (id) styles.customFormats[*id] = XmlAttribute(event.attributes, "formatCode").value_or("");
        } else if (event.kind == XmlKind::Start && event.name == "cellXfs") {
            inCellFormats = !event.selfClosing;
        } else if (event.kind == XmlKind::End && event.name == "cellXfs") {
            inCellFormats = false;
        } else if (event.kind == XmlKind::Start && event.name == "xf" && inCellFormats) {
            styles.cellFormats.push_back(Unsigned(XmlAttribute(event.attributes, "numFmtId").value_or("0")).value_or(0));
        }
    }
    return styles;
}

std::optional<std::vector<std::string>> ParseSharedStrings(std::string_view xml) {
    std::vector<std::string> strings;
    std::string current;
    bool inItem = false;
    bool inText = false;
    int phonetic = 0;
    XmlScanner scanner(xml);
    while (true) {
        const auto event = scanner.Next();
        if (event.kind == XmlKind::Eof) break;
        if (event.kind == XmlKind::Error) return std::nullopt;
        if (event.kind == XmlKind::Start && event.name == "si") {
            if (event.selfClosing) {
                strings.emplace_back();
            } else {
                inItem = true;
                current.clear();
            }
        } else if (event.kind == XmlKind::End && event.name == "si") {
            strings.push_back(DecodeOoxmlEscapes(std::move(current)));
            current.clear();
            inItem = false;
            inText = false;
        } else if (event.kind == XmlKind::Start && event.name == "rPh") {
            if (!event.selfClosing) ++phonetic;
        } else if (event.kind == XmlKind::End && event.name == "rPh") {
            if (phonetic > 0) --phonetic;
        } else if (event.kind == XmlKind::Start && event.name == "t") {
            inText = inItem && phonetic == 0 && !event.selfClosing;
        } else if (event.kind == XmlKind::End && event.name == "t") {
            inText = false;
        } else if (event.kind == XmlKind::Text && inText) {
            current += event.cdata ? std::string(event.text) : DecodeXml(event.text);
        }
        if (strings.size() > kMaxSharedStrings) return std::nullopt;
    }
    return strings;
}

enum class DateKind { None, Date, Time, DateTime };

// 内置格式号；27–36、50–58 是随区域变化的东亚格式，这里按简体中文（32–35、55–56 为时间）。
DateKind BuiltinDateKind(std::uint32_t id) {
    switch (id) {
    case 14: case 15: case 16: case 17: case 27: case 28: case 29: case 30: case 31:
    case 36: case 50: case 51: case 52: case 53: case 54: case 57: case 58:
        return DateKind::Date;
    case 18: case 19: case 20: case 21: case 32: case 33: case 34: case 35: case 45: case 46: case 47: case 55: case 56:
        return DateKind::Time;
    case 22:
        return DateKind::DateTime;
    default:
        return DateKind::None;
    }
}

// 自定义格式：只看第一节；去掉引号里的文字、反斜杠转义、[颜色/区域] 和占位符后，含 y/d 算日期，含 h/s 算时间。
DateKind CustomDateKind(std::string_view code) {
    std::string cleaned;
    bool elapsed = false;
    for (std::size_t i = 0; i < code.size(); ++i) {
        const char c = code[i];
        if (c == ';') break;
        if (c == '"') {
            const auto close = code.find('"', i + 1);
            if (close == std::string_view::npos) break;
            i = close;
            continue;
        }
        if (c == '\\' || c == '_' || c == '*') {
            ++i;
            continue;
        }
        if (c == '[') {
            const auto close = code.find(']', i + 1);
            if (close == std::string_view::npos) break;
            const auto inner = code.substr(i + 1, close - i - 1);
            if (!inner.empty() && inner.find_first_not_of("hHmMsS") == std::string_view::npos) elapsed = true;
            i = close;
            continue;
        }
        cleaned.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c);
    }
    if (cleaned.find("general") != std::string::npos) return DateKind::None;
    const auto has = [&](char c) { return cleaned.find(c) != std::string::npos; };
    bool date = has('y') || has('d');
    const bool time = has('h') || has('s') || elapsed;
    if (has('m') && !date && !time) date = true;
    if (date && time) return DateKind::DateTime;
    if (date) return DateKind::Date;
    if (time) return DateKind::Time;
    return DateKind::None;
}

DateKind StyleDateKind(const Styles& styles, std::optional<std::uint32_t> style) {
    if (!style || *style >= styles.cellFormats.size()) return DateKind::None;
    const auto id = styles.cellFormats[*style];
    const auto custom = styles.customFormats.find(id);
    if (custom != styles.customFormats.end()) return CustomDateKind(custom->second);
    return BuiltinDateKind(id);
}

void CivilFromDays(long long z, int& year, unsigned& month, unsigned& day) {
    z += 719468;
    const long long era = (z >= 0 ? z : z - 146096) / 146097;
    const auto doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    day = doy - (153 * mp + 2) / 5 + 1;
    month = mp < 10 ? mp + 3 : mp - 9;
    year = static_cast<int>(static_cast<long long>(yoe) + era * 400 + (month <= 2 ? 1 : 0));
}

// Excel 日期序号转 ISO 文本：1900 体系保留 Excel 的 1900-02-29；1904 体系从 1904-01-01 起。
std::optional<std::string> SerialText(double serial, DateKind kind, bool date1904) {
    if (!std::isfinite(serial) || serial < 0 || serial >= 2958466) return std::nullopt;
    const double whole = std::floor(serial);
    long long days = static_cast<long long>(whole);
    long long seconds = std::llround((serial - whole) * 86400.0);
    if (seconds >= 86400) {
        seconds -= 86400;
        ++days;
    }
    char buffer[48];
    std::string datePart;
    if (kind != DateKind::Time) {
        if (!date1904 && days == 60) {
            datePart = "1900-02-29";
        } else {
            long long epochDays = 0;
            if (date1904) {
                epochDays = days - 24107;
            } else {
                epochDays = (days < 60 ? days + 1 : days) - 25569;
            }
            int year = 0;
            unsigned month = 0;
            unsigned day = 0;
            CivilFromDays(epochDays, year, month, day);
            std::snprintf(buffer, sizeof(buffer), "%04d-%02u-%02u", year, month, day);
            datePart = buffer;
        }
    }
    std::snprintf(buffer, sizeof(buffer), "%02lld:%02lld:%02lld", seconds / 3600, (seconds / 60) % 60, seconds % 60);
    const std::string timePart = buffer;
    if (kind == DateKind::Date) return datePart;
    if (kind == DateKind::Time) return timePart;
    return datePart + " " + timePart;
}

struct CellState {
    std::uint32_t row = 0;
    std::uint32_t column = 0;
    std::string type;
    std::optional<std::uint32_t> style;
    std::string value;
    bool hasValue = false;
    bool hasFormula = false;
    std::string inlineText;
};

struct SheetContext {
    const std::vector<std::string>* shared = nullptr;
    const Styles* styles = nullptr;
    bool date1904 = false;
};

// 返回空表示单元格内容和工作簿不一致（共享字符串序号越界）。
std::optional<std::string> CellText(const CellState& cell, const SheetContext& context) {
    if (cell.type == "s") {
        if (!cell.hasValue) return std::string{};
        const auto index = Unsigned(cell.value);
        if (!index || *index >= context.shared->size()) return std::nullopt;
        return (*context.shared)[*index];
    }
    if (cell.type == "inlineStr") return DecodeOoxmlEscapes(cell.inlineText);
    if (cell.type == "str") return DecodeOoxmlEscapes(cell.value);
    if (cell.type == "b") return cell.hasValue ? std::string(cell.value == "1" ? "TRUE" : "FALSE") : std::string{};
    if (cell.type == "e" || cell.type == "d") return cell.value;
    if (!cell.hasValue) return std::string{};
    const auto kind = StyleDateKind(*context.styles, cell.style);
    if (kind != DateKind::None) {
        double serial = 0;
        const auto parsed = std::from_chars(cell.value.data(), cell.value.data() + cell.value.size(), serial);
        if (parsed.ec == std::errc{} && parsed.ptr == cell.value.data() + cell.value.size()) {
            if (auto text = SerialText(serial, kind, context.date1904)) return text;
        }
    }
    return cell.value;
}

struct SheetOutcome {
    bool ok = true;
    std::string error;
    std::uint32_t formulasWithoutValue = 0;
    std::vector<CellRange> merged;
};

SheetOutcome ParseSheet(std::string_view xml, const SheetContext& context, WindowCollector& collector) {
    SheetOutcome outcome;
    XmlScanner scanner(xml);
    std::uint32_t nextRow = 0;
    std::uint32_t row = 0;
    std::uint32_t nextColumn = 0;
    bool inCell = false;
    bool inValue = false;
    bool inInline = false;
    bool inText = false;
    int phonetic = 0;
    CellState cell;
    while (true) {
        const auto event = scanner.Next();
        if (event.kind == XmlKind::Eof) break;
        if (event.kind == XmlKind::Error) {
            outcome.ok = false;
            outcome.error = "工作表 XML 不完整";
            return outcome;
        }
        if (event.kind == XmlKind::Start) {
            if (event.name == "row") {
                const auto index = Unsigned(XmlAttribute(event.attributes, "r").value_or(""));
                row = index && *index > 0 ? *index - 1 : nextRow;
                nextRow = row + 1;
                nextColumn = 0;
            } else if (event.name == "c") {
                cell = CellState{};
                cell.row = row;
                cell.column = nextColumn;
                if (const auto reference = XmlAttribute(event.attributes, "r")) {
                    const auto parsed = ParseCellRange(*reference);
                    if (!parsed || parsed->firstRow != parsed->lastRow || parsed->firstColumn != parsed->lastColumn) {
                        outcome.ok = false;
                        outcome.error = "单元格位置“" + *reference + "”无效";
                        return outcome;
                    }
                    cell.row = parsed->firstRow;
                    cell.column = parsed->firstColumn;
                }
                nextColumn = cell.column + 1;
                cell.type = XmlAttribute(event.attributes, "t").value_or("n");
                if (const auto style = XmlAttribute(event.attributes, "s")) cell.style = Unsigned(*style);
                inCell = !event.selfClosing;
            } else if (inCell && event.name == "v") {
                inValue = !event.selfClosing;
                cell.hasValue = true;
            } else if (inCell && event.name == "f") {
                cell.hasFormula = true;
            } else if (inCell && event.name == "is") {
                inInline = !event.selfClosing;
            } else if (inInline && event.name == "rPh") {
                if (!event.selfClosing) ++phonetic;
            } else if (inInline && event.name == "t") {
                inText = phonetic == 0 && !event.selfClosing;
            } else if (event.name == "mergeCell" && outcome.merged.size() < kMaxMergedKept) {
                if (const auto reference = XmlAttribute(event.attributes, "ref"))
                    if (const auto parsed = ParseCellRange(*reference)) outcome.merged.push_back(*parsed);
            }
            continue;
        }
        if (event.kind == XmlKind::Text) {
            if (inValue) cell.value += event.cdata ? std::string(event.text) : DecodeXml(event.text);
            else if (inText) cell.inlineText += event.cdata ? std::string(event.text) : DecodeXml(event.text);
            continue;
        }
        // End
        if (event.name == "v") {
            inValue = false;
        } else if (event.name == "t") {
            inText = false;
        } else if (event.name == "rPh") {
            if (phonetic > 0) --phonetic;
        } else if (event.name == "is") {
            inInline = false;
        } else if (event.name == "c" && inCell) {
            inCell = false;
            inValue = inInline = inText = false;
            phonetic = 0;
            if (cell.hasFormula && !cell.hasValue && cell.type != "inlineStr") ++outcome.formulasWithoutValue;
            auto text = CellText(cell, context);
            if (!text) {
                outcome.ok = false;
                outcome.error = "单元格 " + RangeName({cell.row, cell.column, cell.row, cell.column}) + " 引用的共享文字不存在";
                return outcome;
            }
            collector.Cell(cell.row, cell.column, std::move(*text));
        }
    }
    return outcome;
}

std::optional<CellRange> DeclaredDimension(std::string_view head) {
    XmlScanner scanner(head);
    while (true) {
        const auto event = scanner.Next();
        if (event.kind != XmlKind::Start && event.kind != XmlKind::Text && event.kind != XmlKind::End) return std::nullopt;
        if (event.kind != XmlKind::Start) continue;
        if (event.name == "sheetData") return std::nullopt;
        if (event.name == "dimension") {
            const auto reference = XmlAttribute(event.attributes, "ref");
            return reference ? ParseCellRange(*reference) : std::nullopt;
        }
    }
}

bool Intersects(const CellRange& a, const CellRange& b) noexcept {
    return a.firstRow <= b.lastRow && b.firstRow <= a.lastRow && a.firstColumn <= b.lastColumn && b.firstColumn <= a.lastColumn;
}

std::string AsciiLower(std::string text) {
    for (auto& c : text)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return text;
}

std::string SheetNames(const std::vector<SheetEntry>& sheets) {
    std::string names;
    for (std::size_t i = 0; i < sheets.size(); ++i) {
        if (i > 0) names += "、";
        names += std::to_string(i) + "“" + sheets[i].name + "”";
    }
    return names;
}

} // namespace

Result<TableReadResult> ReadWorkbook(const std::vector<std::byte>& bytes, const TableReadRequest& request, CellRange requested) {
    const auto display = IO::PathUtf8(request.path);
    Zip zip;
    if (!mz_zip_reader_init_mem(&zip.archive, bytes.data(), bytes.size(), 0))
        return Fail("TABLE_WORKBOOK_INVALID", "不是有效的 Excel 工作簿（压缩包损坏或不完整）：" + display);
    zip.open = true;
    const auto invalid = [&](const std::string& reason) {
        return Fail("TABLE_WORKBOOK_INVALID", "工作簿内容不完整（" + reason + "）：" + display);
    };

    std::string workbookPart = "xl/workbook.xml";
    const auto rootRelationships = ExtractPart(zip, "_rels/.rels");
    if (rootRelationships.status == PartStatus::Error) return invalid(rootRelationships.error);
    if (rootRelationships.status == PartStatus::Ok) {
        const auto parsed = ParseRelationships(rootRelationships.bytes);
        if (!parsed) return invalid("_rels/.rels 不是有效的 XML");
        for (const auto& relationship : *parsed)
            if (TypeIs(relationship.type, "officeDocument") && !relationship.external) workbookPart = ResolveTarget("", relationship.target);
    }
    const auto workbook = ExtractPart(zip, workbookPart);
    if (workbook.status == PartStatus::Missing) return invalid("缺少 " + workbookPart);
    if (workbook.status == PartStatus::Error) return invalid(workbook.error);

    std::vector<SheetEntry> sheets;
    bool date1904 = false;
    {
        XmlScanner scanner(workbook.bytes);
        while (true) {
            const auto event = scanner.Next();
            if (event.kind == XmlKind::Eof) break;
            if (event.kind == XmlKind::Error) return invalid(workbookPart + " 不是有效的 XML");
            if (event.kind != XmlKind::Start) continue;
            if (event.name == "workbookPr") {
                const auto flag = XmlAttribute(event.attributes, "date1904").value_or("");
                date1904 = flag == "1" || flag == "true";
            } else if (event.name == "sheet") {
                SheetEntry sheet;
                sheet.name = XmlAttribute(event.attributes, "name").value_or("");
                sheet.relationship = XmlAttribute(event.attributes, "id").value_or("");
                const auto state = XmlAttribute(event.attributes, "state").value_or("");
                sheet.hidden = state == "hidden" || state == "veryHidden";
                sheets.push_back(std::move(sheet));
            }
        }
    }
    if (sheets.empty()) return invalid("工作簿里没有工作表");

    std::string sharedPart;
    std::string stylesPart;
    {
        const auto relationshipsPart = RelationshipsFor(workbookPart);
        const auto relationshipsBytes = ExtractPart(zip, relationshipsPart);
        if (relationshipsBytes.status == PartStatus::Missing) return invalid("缺少 " + relationshipsPart);
        if (relationshipsBytes.status == PartStatus::Error) return invalid(relationshipsBytes.error);
        const auto parsed = ParseRelationships(relationshipsBytes.bytes);
        if (!parsed) return invalid(relationshipsPart + " 不是有效的 XML");
        const auto directory = Directory(workbookPart);
        for (const auto& relationship : *parsed) {
            if (relationship.external) continue;
            const auto target = ResolveTarget(directory, relationship.target);
            if (TypeIs(relationship.type, "sharedStrings")) sharedPart = target;
            else if (TypeIs(relationship.type, "styles")) stylesPart = target;
            for (auto& sheet : sheets) {
                if (sheet.relationship != relationship.id) continue;
                sheet.part = target;
                sheet.worksheet = TypeIs(relationship.type, "worksheet");
            }
        }
    }

    std::size_t selected = sheets.size();
    if (request.sheetName) {
        for (std::size_t i = 0; i < sheets.size() && selected == sheets.size(); ++i)
            if (sheets[i].name == *request.sheetName) selected = i;
        const auto wanted = AsciiLower(*request.sheetName);
        for (std::size_t i = 0; i < sheets.size() && selected == sheets.size(); ++i)
            if (AsciiLower(sheets[i].name) == wanted) selected = i;
        if (selected == sheets.size())
            return Fail("TABLE_SHEET_NOT_FOUND", "没有名为“" + *request.sheetName + "”的工作表；可选：" + SheetNames(sheets) + "。");
    } else if (request.sheetIndex) {
        if (*request.sheetIndex >= sheets.size())
            return Fail("TABLE_SHEET_NOT_FOUND", "工作表序号 " + std::to_string(*request.sheetIndex) + " 超出范围；可选：" + SheetNames(sheets) + "。");
        selected = *request.sheetIndex;
    } else {
        for (std::size_t i = 0; i < sheets.size() && selected == sheets.size(); ++i)
            if (sheets[i].worksheet && !sheets[i].hidden && !sheets[i].part.empty()) selected = i;
        for (std::size_t i = 0; i < sheets.size() && selected == sheets.size(); ++i)
            if (sheets[i].worksheet && !sheets[i].part.empty()) selected = i;
        if (selected == sheets.size()) return Fail("TABLE_SHEET_NOT_FOUND", "工作簿里没有可读取的普通工作表；共有：" + SheetNames(sheets) + "。");
    }
    const auto& target = sheets[selected];
    if (!target.worksheet)
        return Fail("TABLE_SHEET_IS_CHART", "工作表“" + target.name + "”是图表页或其他非数据页，没有单元格可读。");
    if (target.part.empty()) return invalid("工作表“" + target.name + "”找不到对应的部件");

    Styles styles;
    if (!stylesPart.empty()) {
        const auto part = ExtractPart(zip, stylesPart);
        if (part.status == PartStatus::Error) return invalid(part.error);
        if (part.status == PartStatus::Ok) {
            auto parsed = ParseStyles(part.bytes);
            if (!parsed) return invalid(stylesPart + " 不是有效的 XML");
            styles = std::move(*parsed);
        }
    }
    std::vector<std::string> shared;
    if (!sharedPart.empty()) {
        const auto part = ExtractPart(zip, sharedPart);
        if (part.status == PartStatus::Error) return invalid(part.error);
        if (part.status == PartStatus::Ok) {
            auto parsed = ParseSharedStrings(part.bytes);
            if (!parsed) return invalid(sharedPart + " 不是有效的 XML 或文字条目过多");
            shared = std::move(*parsed);
        }
    }
    const auto sheetBytes = ExtractPart(zip, target.part);
    if (sheetBytes.status == PartStatus::Missing) return invalid("缺少 " + target.part);
    if (sheetBytes.status == PartStatus::Error) return invalid(sheetBytes.error);

    WindowCollector collector(request, requested);
    const SheetContext context{&shared, &styles, date1904};
    const auto outcome = ParseSheet(sheetBytes.bytes, context, collector);
    if (!outcome.ok) return invalid("工作表“" + target.name + "”：" + outcome.error);

    TableReadResult result;
    const auto extension = AsciiLower(IO::PathUtf8(request.path.extension()));
    result.format = extension == ".xlsm" ? "xlsm" : "xlsx";
    result.sheetIndex = static_cast<std::uint32_t>(selected);
    for (std::size_t i = 0; i < sheets.size(); ++i) {
        SheetSummary summary;
        summary.name = sheets[i].name;
        summary.hidden = sheets[i].hidden;
        summary.chart = !sheets[i].worksheet;
        if (i == selected) {
            summary.rows = collector.UsedRows();
            summary.columns = collector.UsedColumns();
        } else if (sheets[i].worksheet && !sheets[i].part.empty()) {
            if (const auto dimension = DeclaredDimension(ExtractHead(zip, sheets[i].part))) {
                summary.rows = dimension->lastRow + 1;
                summary.columns = dimension->lastColumn + 1;
            }
        }
        result.sheets.push_back(std::move(summary));
    }
    result.formulasWithoutValue = outcome.formulasWithoutValue;
    collector.Finish(result);
    if (const auto page = WindowCollector::PageRange(result)) {
        for (const auto& merged : outcome.merged) {
            if (result.mergedRanges.size() >= kMaxMergedReported) break;
            if (Intersects(merged, *page)) result.mergedRanges.push_back(RangeName(merged));
        }
    }
    return Result<TableReadResult>::Success(std::move(result));
}

} // namespace War3Map::Table::Detail
