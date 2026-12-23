#include "War3MapCore/MapData/MapAuxiliary.h"
#include "War3MapCore/Text/TextUtil.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <limits>
#include <new>
#include <optional>
#include <stdexcept>
#include <unordered_set>

namespace War3Map::MapData {
namespace {

// 布局依据独立格式说明核对；这里的读取、边界检查和文本语法处理为本工程实现。
// https://github.com/ChiefOfGxBxL/WC3MapSpecification/tree/master/Regions
// https://github.com/ChiefOfGxBxL/WC3MapSpecification/tree/master/Cameras
// https://github.com/ChiefOfGxBxL/WC3MapSpecification/tree/master/Strings
// W3S 字段语义交叉核对 War3Net 的 Audio/Sound 定义（MIT），没有引入其源码。
constexpr std::size_t kMaxBytes = 64u * 1024u * 1024u;
constexpr std::size_t kMaxRecords = 1000000u;
constexpr std::size_t kMaxStringBytes = 1024u * 1024u;

struct ReadFailure {
    std::string code;
    std::string message;
    std::size_t offset;
};

[[noreturn]] void Fail(std::string code, std::string message, std::size_t offset) {
    throw ReadFailure{std::move(code), std::move(message), offset};
}

class Reader {
public:
    explicit Reader(std::span<const std::byte> bytes) : bytes_(bytes) {
        if (bytes.size() > kMaxBytes) Fail("AUX_BUDGET_EXCEEDED", "成员超过 64 MiB 解析预算", 0);
    }

    std::size_t Position() const { return position_; }

    std::uint8_t Byte() {
        Require(1);
        return std::to_integer<std::uint8_t>(bytes_[position_++]);
    }

    std::uint32_t U32() {
        Require(4);
        std::uint32_t result = 0;
        for (unsigned int shift = 0; shift < 32; shift += 8) {
            result |= static_cast<std::uint32_t>(Byte()) << shift;
        }
        return result;
    }

    std::int32_t I32() { return std::bit_cast<std::int32_t>(U32()); }

    float Real() {
        const auto offset = position_;
        const auto value = std::bit_cast<float>(U32());
        if (!std::isfinite(value)) Fail("AUX_NONFINITE_REAL", "字段含非有限浮点数", offset);
        return value;
    }

    std::string String() {
        const auto begin = position_;
        while (position_ < bytes_.size() && bytes_[position_] != std::byte{0}) {
            if (position_ - begin >= kMaxStringBytes) {
                Fail("AUX_STRING_BUDGET", "单个字符串超过解析预算", begin);
            }
            ++position_;
        }
        if (position_ == bytes_.size()) Fail("AUX_STRING_UNTERMINATED", "字符串缺少结束符", begin);
        std::string result(reinterpret_cast<const char*>(bytes_.data() + begin), position_ - begin);
        ++position_;
        return result;
    }

    std::uint32_t Header(std::uint32_t expectedVersion, std::size_t minimumRecordBytes) {
        std::uint32_t version = 0;
        return HeaderBetween(expectedVersion, expectedVersion, minimumRecordBytes, version);
    }

    std::uint32_t HeaderBetween(std::uint32_t minimumVersion, std::uint32_t maximumVersion,
        std::size_t minimumRecordBytes, std::uint32_t& version) {
        version = U32();
        if (version < minimumVersion || version > maximumVersion) {
            Fail("AUX_VERSION_UNSUPPORTED", "不支持的成员版本 " + std::to_string(version) +
                "，本轮支持 " + std::to_string(minimumVersion) + ".." + std::to_string(maximumVersion), 0);
        }
        const auto count = U32();
        if (count > kMaxRecords || count > (bytes_.size() - position_) / minimumRecordBytes) {
            Fail("AUX_COUNT_INVALID", "记录数量超出剩余成员边界或解析预算", 4);
        }
        return count;
    }

    void Finish() const {
        if (position_ != bytes_.size()) {
            Fail("AUX_TRAILING_DATA", "成员尾部含未识别数据，不能声明已完整解析", position_);
        }
    }

private:
    void Require(std::size_t amount) const {
        if (amount > bytes_.size() - position_) Fail("AUX_TRUNCATED", "成员字段不完整", position_);
    }
    std::span<const std::byte> bytes_;
    std::size_t position_ = 0;
};

Diagnostic MakeDiagnostic(std::string_view member, const ReadFailure& failure,
    DiagnosticSeverity severity = DiagnosticSeverity::Error) {
    Diagnostic diagnostic{severity, "MapAuxiliary", failure.code,
        std::string(member) + "：" + failure.message, std::nullopt};
    diagnostic.origin = OriginSpan{std::filesystem::path(member), failure.offset, 0, {}};
    return diagnostic;
}

template <typename T>
Result<T> AllocationFailure(std::string_view member, bool sizeLimit) {
    return Result<T>::Failure("MapAuxiliary",
        sizeLimit ? "AUX_CONTAINER_LIMIT" : "AUX_ALLOCATION_FAILED",
        std::string(member) + (sizeLimit ? "：解析数据超过容器容量限制，未产生解析结果" :
            "：解析内存分配失败，未产生解析结果"));
}

template <typename T, typename Parse>
Result<T> ParseBinary(std::span<const std::byte> bytes, std::string_view member, Parse parse) {
    try {
        Reader reader(bytes);
        auto document = parse(reader);
        reader.Finish();
        document.originalBytes.assign(bytes.begin(), bytes.end());
        return Result<T>::Success(std::move(document));
    } catch (const ReadFailure& failure) {
        Result<T> result;
        result.diagnostics.push_back(MakeDiagnostic(member, failure));
        return result;
    } catch (const std::bad_alloc&) {
        return AllocationFailure<T>(member, false);
    } catch (const std::length_error&) {
        return AllocationFailure<T>(member, true);
    }
}

bool HorizontalSpace(char character) { return character == ' ' || character == '\t'; }
bool WhiteSpace(char character) {
    return HorizontalSpace(character) || character == '\r' || character == '\n';
}

bool ParseId(std::string_view text, std::uint32_t& id) {
    if (text.empty() || !std::all_of(text.begin(), text.end(), [](char character) {
        return character >= '0' && character <= '9';
    })) return false;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), id);
    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size();
}

// 不转码旧地图的本地编码字符串；UTF-8 BOM 仅作为原文的一部分识别并保留。
// 与 1.27a 游戏、World Editor 同一套读法：不属于任何一条的内容跳过（手工汉化的地图常有），正文读到前面没有反斜杠的 }
// 就结束，不管它在不在行首。比游戏多认两处，读出来照样能改：编号行只用 LF 换行、正文开头的空行。
class WtsReader {
public:
    explicit WtsReader(std::string_view text) : text_(text.substr(0, text.find('\0'))) {
        if (text_.starts_with("\xef\xbb\xbf")) position_ = 3;
    }

    StringTableDocument Parse(std::vector<Diagnostic>& diagnostics) {
        std::unordered_set<std::uint32_t> identifiers;
        while (position_ < text_.size()) {
            if (WhiteSpace(text_[position_])) ++position_;
            else if (At("//")) SkipLine();
            else if (At("STRING")) ReadDeclaration();
            else if (text_[position_] == '{') ReadText(diagnostics, identifiers);
            else {
                NoteStray(position_);
                position_ = (std::min)(text_.find_first_of("\r\n/S{", position_ + 1), text_.size());
            }
        }
        if (declared_) NoteStray(*declared_);
        if (strayCount_) Warn(diagnostics, "WTS_STRAY_TEXT", "第 " + Line(strayFirst_) + " 行起有 " + std::to_string(strayCount_)
            + " 处内容不属于任何一条字符串。游戏和 World Editor 都会跳过它们；保存时原样保留。", strayFirst_);
        return std::move(document_);
    }

private:
    [[nodiscard]] bool At(std::string_view token) const { return text_.substr(position_).starts_with(token); }
    [[nodiscard]] std::string Line(std::size_t offset) const {
        return std::to_string(std::count(text_.begin(), text_.begin() + static_cast<std::ptrdiff_t>(offset), '\n') + 1);
    }
    static void Warn(std::vector<Diagnostic>& diagnostics, std::string code, std::string message, std::size_t offset) {
        diagnostics.push_back(MakeDiagnostic("war3map.wts", {std::move(code), std::move(message), offset}, DiagnosticSeverity::Warning));
    }
    void SkipLine() { position_ = (std::min)(text_.find_first_of("\r\n", position_), text_.size()); }
    // 同一行只算一处。
    void NoteStray(std::size_t offset) {
        const auto newline = offset ? text_.find_last_of("\r\n", offset - 1) : std::string_view::npos;
        const auto line = newline == std::string_view::npos ? 0 : newline + 1;
        if (strayCount_ && line == strayLine_) return;
        if (!strayCount_++) strayFirst_ = offset;
        strayLine_ = line;
    }

    // STRING 后的一个字符不看；编号取本行后面最多九位数字，剩下的部分跳过。
    void ReadDeclaration() {
        if (declared_) NoteStray(*declared_); // 上一个编号没有正文
        declared_ = position_;
        id_ = 0;
        position_ = (std::min)(position_ + 7, text_.size());
        int digits = 0;
        for (; position_ < text_.size(); ++position_) {
            const char c = text_[position_];
            if (c >= '0' && c <= '9') {
                if (digits < 9) { id_ = id_ * 10 + static_cast<std::uint32_t>(c - '0'); ++digits; }
            } else if (digits || c == '\r' || c == '\n') break;
        }
        if (!digits) { NoteStray(*declared_); declared_.reset(); }
        SkipLine();
    }

    void ReadText(std::vector<Diagnostic>& diagnostics, std::unordered_set<std::uint32_t>& identifiers) {
        const auto open = position_++;
        // 左花括号后面只有空白时，正文从下一行开始。
        const auto after = text_.find_first_not_of(" \t", position_);
        if (after != std::string_view::npos && (text_[after] == '\r' || text_[after] == '\n')) { position_ = after; Newline(); }
        const auto begin = position_;
        auto close = text_.find('}', begin);
        while (close != std::string_view::npos && close > begin && text_[close - 1] == '\\') close = text_.find('}', close + 1);
        if (close == std::string_view::npos) {
            Warn(diagnostics, "WTS_CLOSE_BRACE_MISSING", "第 " + Line(declared_.value_or(open))
                + " 行的字符串没有右花括号，游戏读不到它。原样保留；在它后面新增字符串之前要先补上右花括号。", open);
            declared_.reset();
            position_ = text_.size();
            return;
        }
        // 右花括号独占一行时，它前面的缩进和换行不算正文；正文自己的空行和缩进保留。
        auto end = close;
        auto line = close;
        while (line > begin && HorizontalSpace(text_[line - 1])) --line;
        if (line == begin) end = begin;
        else if (text_[line - 1] == '\n' || text_[line - 1] == '\r') {
            end = line - 1;
            if (text_[end] == '\n' && end > begin && text_[end - 1] == '\r') --end;
        }
        position_ = close + 1;
        const auto rest = text_.find_first_not_of(" \t", position_);
        SkipLine();
        if (rest < position_) NoteStray(rest);
        if (!declared_) { NoteStray(open); return; }
        if (document_.entries.size() >= kMaxRecords) Fail("WTS_COUNT_EXCEEDED", "字符串记录数量超过解析预算", *declared_);
        document_.entries.push_back({id_, std::string(text_.substr(begin, end - begin)), *declared_, begin, end - begin});
        if (!identifiers.insert(id_).second)
            Warn(diagnostics, "WTS_DUPLICATE_ID", "重复字符串 ID " + std::to_string(id_) + "，引用解析将拒绝猜测", *declared_);
        declared_.reset();
    }

    void Newline() {
        if (text_[position_] == '\r') {
            ++position_;
            if (position_ < text_.size() && text_[position_] == '\n') ++position_;
        } else {
            ++position_;
        }
    }

    std::string_view text_;
    std::size_t position_ = 0;
    StringTableDocument document_;
    std::optional<std::size_t> declared_; // 读到了编号、还没有正文的那一条
    std::uint32_t id_ = 0;
    std::size_t strayCount_ = 0, strayFirst_ = 0, strayLine_ = 0;
};

} // namespace

Result<RegionsDocument> ParseRegions(std::span<const std::byte> bytes) {
    return ParseBinary<RegionsDocument>(bytes, "war3map.w3r", [](Reader& reader) {
        RegionsDocument document;
        document.version = 5;
        const auto count = reader.Header(document.version, 30);
        document.entries.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            RegionRecord record;
            record.left = reader.Real();
            record.bottom = reader.Real();
            record.right = reader.Real();
            record.top = reader.Real();
            record.name = reader.String();
            record.creationNumber = reader.I32();
            for (auto& value : record.weatherId) value = static_cast<std::byte>(reader.Byte());
            record.ambientSound = reader.String();
            for (auto& value : record.colorBgra) value = reader.Byte();
            document.entries.push_back(std::move(record));
        }
        return document;
    });
}

namespace {
Result<CamerasDocument> ParseCameraLayout(std::span<const std::byte> bytes, bool extended) {
    return ParseBinary<CamerasDocument>(bytes, "war3map.w3c", [extended](Reader& reader) {
        CamerasDocument document;
        document.version = 0;
        document.layout = extended ? CameraLayout::Extended : CameraLayout::Classic;
        const auto count = reader.Header(document.version, extended ? 53 : 41);
        document.entries.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            CameraRecord record;
            record.targetX = reader.Real();
            record.targetY = reader.Real();
            record.zOffset = reader.Real();
            record.rotation = reader.Real();
            record.angleOfAttack = reader.Real();
            record.targetDistance = reader.Real();
            record.roll = reader.Real();
            record.fieldOfView = reader.Real();
            record.farClippingPlane = reader.Real();
            record.nearClippingPlane = reader.Real();
            if (extended) {
                std::array<float, 3> local{};
                for (auto& value : local) value = reader.Real();
                record.localRotation = local;
            }
            record.name = reader.String();
            document.entries.push_back(std::move(record));
        }
        return document;
    });
}
} // namespace

Result<CamerasDocument> ParseCameras(std::span<const std::byte> bytes) {
    return ParseCameraLayout(bytes, false);
}

Result<CamerasDocument> ReadCamerasVersioned(std::span<const std::byte> bytes) {
    auto classic = ParseCameraLayout(bytes, false);
    auto extended = ParseCameraLayout(bytes, true);
    if (classic.Succeeded() && extended.Succeeded()) {
        if (!classic.value->entries.empty()) {
            return Result<CamerasDocument>::Failure("MapAuxiliary", "W3C_LAYOUT_AMBIGUOUS",
                "war3map.w3c：经典与扩展镜头布局均完整消费成员，不能选择其一；原字节留在地图成员中。");
        }
        classic.value->layout = CameraLayout::UnknownEmpty;
        classic.diagnostics.push_back({DiagnosticSeverity::Warning, "MapAuxiliary", "W3C_LAYOUT_UNKNOWN_EMPTY",
            "war3map.w3c：空表没有记录布局证据，只允许原字节透传；新增镜头须先确定目标格式。"});
        return classic;
    }
    if (extended.Succeeded()) {
        extended.diagnostics.push_back({DiagnosticSeverity::Warning, "MapAuxiliary", "W3C_EXTENDED_READ_ONLY",
            "war3map.w3c：扩展镜头布局已只读解析并保留原字节，写出仍拒绝。"});
        return extended;
    }
    if (classic.Succeeded()) return classic;
    classic.diagnostics.push_back({DiagnosticSeverity::Error, "MapAuxiliary", "W3C_LAYOUT_UNRECOGNIZED",
        "war3map.w3c：经典与扩展镜头布局均未完整解析，未猜测记录边界。"});
    classic.diagnostics.insert(classic.diagnostics.end(), extended.diagnostics.begin(), extended.diagnostics.end());
    return classic;
}

Result<SoundsDocument> ParseSounds(std::span<const std::byte> bytes) {
    auto result = ParseBinary<SoundsDocument>(bytes, "war3map.w3s", [](Reader& reader) {
        SoundsDocument document;
        const auto count = reader.HeaderBetween(1, 3, 71, document.version);
        document.entries.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            SoundRecord record;
            record.name = reader.String();
            record.filePath = reader.String();
            record.eaxSetting = reader.String();
            record.flags = reader.U32();
            record.fadeInRate = reader.I32();
            record.fadeOutRate = reader.I32();
            record.volume = reader.I32();
            record.pitch = reader.Real();
            record.pitchVariance = reader.Real();
            record.priority = reader.I32();
            record.channel = reader.I32();
            record.minDistance = reader.Real();
            record.maxDistance = reader.Real();
            record.distanceCutoff = reader.Real();
            record.coneAngleInside = reader.Real();
            record.coneAngleOutside = reader.Real();
            record.coneOutsideVolume = reader.I32();
            for (auto& value : record.coneOrientation) value = reader.Real();
            if (document.version >= 2) {
                SoundExtendedRecord extended;
                extended.repeatVariableName = reader.String();
                extended.soundName = reader.String();
                extended.repeatSoundPath = reader.String();
                extended.dialogueTextKey = reader.I32();
                extended.unknown2 = reader.String();
                extended.dialogueSpeakerNameKey = reader.I32();
                extended.unknown4 = reader.I32();
                if (extended.unknown4 != 0) extended.unknown5 = reader.String();
                extended.unknown6 = reader.String();
                extended.unknown7 = reader.String();
                extended.facialAnimationLabel = reader.String();
                extended.facialAnimationGroupLabel = reader.String();
                extended.facialAnimationSetFilepath = reader.String();
                if (document.version >= 3) extended.unknown11 = reader.I32();
                record.extended = std::move(extended);
            }
            document.entries.push_back(std::move(record));
        }
        return document;
    });
    if (result.value && result.value->version >= 2) {
        result.diagnostics.push_back({DiagnosticSeverity::Warning, "MapAuxiliary", "W3S_EXTENDED_READ_ONLY",
            "war3map.w3s：v2/v3 扩展已只读解析并保留原字节，写出仍拒绝。"});
        for (std::size_t index = 0; index < result.value->entries.size(); ++index) {
            const auto& record = result.value->entries[index];
            const auto& extended = *record.extended;
            if (extended.repeatVariableName != record.name || extended.repeatSoundPath != record.filePath) {
                result.diagnostics.push_back({DiagnosticSeverity::Warning, "MapAuxiliary", "W3S_REPEAT_MISMATCH",
                    "war3map.w3s：声音 #" + std::to_string(index) + " 的重复变量名或路径与前缀不一致；原值保留。"});
            }
        }
    }
    return result;
}

Result<StringTableDocument> ParseStringTable(std::span<const std::byte> bytes) {
    Result<StringTableDocument> result;
    try {
        if (bytes.size() > kMaxBytes) Fail("WTS_BUDGET_EXCEEDED", "字符串表超过 64 MiB 解析预算", 0);
        const std::string_view text = bytes.empty() ? std::string_view{} :
            std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        WtsReader reader(text);
        auto document = reader.Parse(result.diagnostics);
        if (const auto zero = text.find('\0'); zero != std::string_view::npos)
            result.diagnostics.push_back(MakeDiagnostic("war3map.wts", {"WTS_NUL_INVALID",
                "字符串表中间有 NUL 字节，游戏只读到那里；后面的内容原样保留。", zero}, DiagnosticSeverity::Warning));
        document.originalBytes.assign(bytes.begin(), bytes.end());
        result.value.emplace(std::move(document));
    } catch (const ReadFailure& failure) {
        result.diagnostics.push_back(MakeDiagnostic("war3map.wts", failure));
    } catch (const std::bad_alloc&) {
        return AllocationFailure<StringTableDocument>("war3map.wts", false);
    } catch (const std::length_error&) {
        return AllocationFailure<StringTableDocument>("war3map.wts", true);
    }
    return result;
}

Result<std::string> StringTableDocument::Resolve(std::string_view value) const {
    try {
        if (!value.starts_with("TRIGSTR_")) return Result<std::string>::Success(std::string(value));
        std::uint32_t id;
        if (!ParseId(value.substr(8), id)) {
            return Result<std::string>::Failure("MapAuxiliary", "WTS_REFERENCE_INVALID",
                "war3map.wts：TRIGSTR 引用必须包含完整十进制 ID");
        }
        const StringTableEntry* matched = nullptr;
        for (const auto& entry : entries) {
            if (entry.id != id) continue;
            if (matched) {
                return Result<std::string>::Failure("MapAuxiliary", "WTS_REFERENCE_AMBIGUOUS",
                    "war3map.wts：字符串 ID 存在多个定义：" + std::to_string(id));
            }
            matched = &entry;
        }
        if (!matched) {
            return Result<std::string>::Failure("MapAuxiliary", "WTS_REFERENCE_MISSING",
                "war3map.wts：字符串 ID 不存在：" + std::to_string(id));
        }
        return Result<std::string>::Success(matched->value);
    } catch (const std::bad_alloc&) {
        return AllocationFailure<std::string>("war3map.wts", false);
    } catch (const std::length_error&) {
        return AllocationFailure<std::string>("war3map.wts", true);
    }
}

} // namespace War3Map::MapData
