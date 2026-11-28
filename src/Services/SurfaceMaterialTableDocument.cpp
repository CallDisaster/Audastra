#include "War3MapCore/Services/SurfaceMaterialTableDocument.h"

#include <algorithm>
#include <charconv>
#include <utility>

namespace War3Map::Services {
namespace {
using Render::SurfaceMaterialKeyKind;
using Kind = Render::SurfaceMaterialLine::Kind;

Status Fail(std::string code, std::string message) {
    return Status::Failure(std::string(kSurfaceMaterialSubsystem), std::move(code), std::move(message));
}
template<class Keys> std::size_t KeyIndex(const Keys& keys, const Render::SurfaceMaterialKey& key) {
    return static_cast<std::size_t>(&key - keys.data());
}
bool CommentOnly(std::string_view text) {
    const auto first = text.find_first_not_of(" \t\r");
    return first != std::string_view::npos && (text[first] == ';' || text[first] == '#');
}
bool Blank(std::string_view text) { return text.find_first_not_of(" \t\r") == std::string_view::npos; }
std::string NumberText(float value) {
    char buffer[64];
    const auto written = std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::fixed);
    return written.ec == std::errc{} ? std::string(buffer, written.ptr) : std::to_string(value);
}
std::string RangeText(const Render::SurfaceMaterialKey& key) {
    return NumberText(key.minimum) + "–" + NumberText(key.maximum);
}
bool ValidValue(const Render::SurfaceMaterialKey& key, std::string_view value) {
    switch (key.kind) {
    case SurfaceMaterialKeyKind::Image: return true;
    case SurfaceMaterialKeyKind::Number: return Render::ParseSurfaceMaterialNumber(value, key).has_value();
    case SurfaceMaterialKeyKind::Choice: return value == key.choices[0] || value == key.choices[1];
    case SurfaceMaterialKeyKind::DetailSets: return Render::ReadSurfaceMaterialDetailSets(value).problem.empty();
    }
    return false;
}
Result<std::string> Normalize(const Render::SurfaceMaterialKey& key, std::string_view value) {
    using Return = Result<std::string>;
    const auto fail = [](std::string message) {
        return Return::Failure(std::string(kSurfaceMaterialSubsystem), "SURFACE_MATERIAL_VALUE_INVALID", std::move(message));
    };
    const std::string name(key.name);
    switch (key.kind) {
    case SurfaceMaterialKeyKind::Image: {
        if (value.empty()) return fail(name + " 的图片路径为空；不要图片时删除这个键。");
        if (value.front() == ' ' || value.front() == '\t' || value.back() == ' ' || value.back() == '\t')
            return fail(name + " 的图片路径不能以空白开头或结尾。");
        for (const char c : value) {
            const auto byte = static_cast<unsigned char>(c);
            if (byte < 0x20 || byte == 0x7F) return fail(name + " 的图片路径含控制字符。");
            if (c == ';' || c == '#') return fail(name + " 的图片路径不能含“;”或“#”，表里会读成注释。");
        }
        return Return::Success(std::string(value));
    }
    case SurfaceMaterialKeyKind::Number: {
        const auto parsed = Render::ParseSurfaceMaterialNumber(value, key);
        if (!parsed) return fail(name + " 须是 " + RangeText(key) + " 之间的数。");
        return Return::Success(NumberText(*parsed));
    }
    case SurfaceMaterialKeyKind::Choice:
        if (value != key.choices[0] && value != key.choices[1])
            return fail(name + " 只能是 " + std::string(key.choices[0]) + " 或 " + std::string(key.choices[1]) + "。");
        return Return::Success(std::string(value));
    case SurfaceMaterialKeyKind::DetailSets: {
        if (value.find_first_of(";#") != std::string_view::npos) return fail("detailSets 不能含“;”或“#”，表里会读成注释。");
        const auto read = Render::ReadSurfaceMaterialDetailSets(value);
        if (!read.problem.empty()) return fail(read.problem);
        auto text = Render::SurfaceMaterialDetailSetsText(read.channels);
        if (text.empty()) return fail("detailSets 至少要有一个细节集；不用分层细节时删去这个键。");
        return Return::Success(std::move(text));
    }
    }
    return fail("未知键 " + name + "。");
}
std::string JoinTypes(const std::vector<std::string>& codes) {
    std::string out;
    for (const auto& code : codes) { if (!out.empty()) out += "、"; out += "[" + code + "]"; }
    return out;
}
}

bool SurfaceMaterialDetailSet::HasImages() const noexcept {
    for (std::size_t i = 0; i < Render::kSurfaceMaterialDetailKeys.size(); ++i)
        if (Render::kSurfaceMaterialDetailKeys[i].kind == SurfaceMaterialKeyKind::Image && values[i] && !values[i]->empty()) return true;
    return false;
}

SurfaceMaterialDetailResolution ResolveSurfaceMaterialDetails(const SurfaceMaterialSection& section,
    const std::vector<SurfaceMaterialDetailSet>& sets) {
    SurfaceMaterialDetailResolution out;
    const auto index = [](std::string_view name) {
        return static_cast<std::size_t>(Render::FindSurfaceMaterialKey(name) - Render::kSurfaceMaterialKeys.data());
    };
    const auto& mask = section.values[index("mask")];
    out.mask = mask && !mask->empty();
    const auto& written = section.values[index("detailSets")];
    if (written) {
        auto read = Render::ReadSurfaceMaterialDetailSets(*written);
        if (read.problem.empty()) { out.written = true; out.names = std::move(read.channels); }
    }
    std::array<bool, Render::kSurfaceMaterialDetailChannels> resolved{};
    for (std::size_t c = 0; c < out.names.size(); ++c) {
        if (out.names[c].empty()) continue;
        const auto set = std::find_if(sets.begin(), sets.end(), [&](const auto& item) { return item.name == out.names[c]; });
        out.found[c] = set != sets.end();
        out.hasImages[c] = out.found[c] && set->HasImages();
        resolved[c] = out.hasImages[c];
    }
    out.use = Render::SurfaceMaterialDetailUsage(resolved, out.mask);
    return out;
}

Result<std::string> NormalizeSurfaceMaterialValue(std::string_view keyName, std::string_view value) {
    const auto* key = Render::FindSurfaceMaterialKey(keyName);
    if (!key) return Result<std::string>::Failure(std::string(kSurfaceMaterialSubsystem), "SURFACE_MATERIAL_KEY_UNKNOWN",
        "未知键 " + std::string(keyName) + "。");
    return Normalize(*key, value);
}

Result<std::string> NormalizeSurfaceMaterialDetailValue(std::string_view keyName, std::string_view value) {
    const auto* key = Render::FindSurfaceMaterialDetailKey(keyName);
    if (!key) return Result<std::string>::Failure(std::string(kSurfaceMaterialSubsystem), "SURFACE_MATERIAL_KEY_UNKNOWN",
        "细节集没有键 " + std::string(keyName) + "（只有 normal、orm、albedo、scale）。");
    return Normalize(*key, value);
}

int SurfaceMaterialTableDocument::Scan::Find(std::string_view rawcode) const {
    for (std::size_t i = 0; i < order.size(); ++i) if (order[i] == rawcode) return static_cast<int>(i);
    return -1;
}

int SurfaceMaterialTableDocument::Scan::FindDetail(std::string_view name) const {
    for (std::size_t i = 0; i < details.size(); ++i) if (details[i] == name) return static_cast<int>(i);
    return -1;
}

SurfaceMaterialTableDocument SurfaceMaterialTableDocument::Parse(std::string_view text) {
    SurfaceMaterialTableDocument document;
    if (text.starts_with("\xEF\xBB\xBF")) { document.bom_ = "\xEF\xBB\xBF"; text.remove_prefix(3); }
    bool eolKnown = false;
    // 与读表相同按“\n”切行，行号一致；“\r\n”整体记作行尾。
    while (!text.empty()) {
        const auto end = text.find('\n');
        Line line;
        if (end == std::string_view::npos) {
            line.text = std::string(text);
            text = {};
        } else {
            const bool crlf = end > 0 && text[end - 1] == '\r';
            line.text = std::string(text.substr(0, crlf ? end - 1 : end));
            line.end = crlf ? "\r\n" : "\n";
            text.remove_prefix(end + 1);
            if (!eolKnown) { document.eol_ = line.end; eolKnown = true; }
        }
        document.lines_.push_back(std::move(line));
    }
    return document;
}

std::string SurfaceMaterialTableDocument::Text() const {
    std::string out = bom_;
    for (const auto& line : lines_) { out += line.text; out += line.end; }
    return out;
}

Render::SurfaceMaterialTable SurfaceMaterialTableDocument::Table() const {
    return Render::ParseSurfaceMaterialTable(Text());
}

SurfaceMaterialTableDocument::Scan SurfaceMaterialTableDocument::Read() const {
    Scan scan;
    scan.lines.reserve(lines_.size());
    int current = -1, detail = -1;
    for (const auto& line : lines_) {
        ScannedLine scanned{Render::ReadSurfaceMaterialLine(line.text), -1, -1};
        if (scanned.read.Header()) {
            current = -1;
            detail = -1;
            if (scanned.read.kind == Kind::Section) {
                current = scan.Find(scanned.read.rawcode);
                if (current < 0 && scan.order.size() < Render::kSurfaceMaterialTableMaxTypes) {
                    scan.order.emplace_back(scanned.read.rawcode);
                    current = static_cast<int>(scan.order.size() - 1);
                }
            } else if (scanned.read.kind == Kind::DetailSection) {
                detail = scan.FindDetail(scanned.read.detail);
                if (detail < 0 && scan.details.size() < Render::kSurfaceMaterialMaxDetailSets) {
                    scan.details.emplace_back(scanned.read.detail);
                    detail = static_cast<int>(scan.details.size() - 1);
                }
            }
        }
        scanned.section = current;
        scanned.detail = detail;
        scan.lines.push_back(scanned);
    }
    return scan;
}

std::vector<SurfaceMaterialSection> SurfaceMaterialTableDocument::Sections() const {
    const auto scan = Read();
    std::vector<SurfaceMaterialSection> sections(scan.order.size());
    for (std::size_t i = 0; i < scan.order.size(); ++i) sections[i].rawcode = scan.order[i];
    for (std::size_t i = 0; i < scan.lines.size(); ++i) {
        const auto& line = scan.lines[i];
        if (line.section < 0) continue;
        auto& section = sections[static_cast<std::size_t>(line.section)];
        if (line.read.kind == Kind::Section) {
            if (!section.headers++) section.line = i + 1;
            continue;
        }
        if (line.read.kind != Kind::KeyValue) continue;
        const auto* key = Render::FindSurfaceMaterialKey(line.read.key);
        if (!key) {
            const std::string name(line.read.key);
            if (std::find(section.unknownKeys.begin(), section.unknownKeys.end(), name) == section.unknownKeys.end())
                section.unknownKeys.push_back(name);
            continue;
        }
        const auto index = KeyIndex(Render::kSurfaceMaterialKeys, *key);
        const bool valid = ValidValue(*key, line.read.value);
        section.invalid[index] = !valid;
        if (valid) section.values[index] = std::string(line.read.value);
    }
    return sections;
}

std::optional<SurfaceMaterialSection> SurfaceMaterialTableDocument::Section(std::string_view rawcode) const {
    for (auto& section : Sections()) if (section.rawcode == rawcode) return std::move(section);
    return std::nullopt;
}

std::vector<SurfaceMaterialDetailSet> SurfaceMaterialTableDocument::DetailSets() const {
    const auto scan = Read();
    std::vector<SurfaceMaterialDetailSet> sets(scan.details.size());
    for (std::size_t i = 0; i < scan.details.size(); ++i) sets[i].name = scan.details[i];
    for (std::size_t i = 0; i < scan.lines.size(); ++i) {
        const auto& line = scan.lines[i];
        if (line.detail < 0) continue;
        auto& set = sets[static_cast<std::size_t>(line.detail)];
        if (line.read.kind == Kind::DetailSection) {
            if (!set.headers++) set.line = i + 1;
            continue;
        }
        if (line.read.kind != Kind::KeyValue) continue;
        const auto* key = Render::FindSurfaceMaterialDetailKey(line.read.key);
        if (!key) {
            const std::string name(line.read.key);
            if (std::find(set.unknownKeys.begin(), set.unknownKeys.end(), name) == set.unknownKeys.end()) set.unknownKeys.push_back(name);
            continue;
        }
        const auto index = KeyIndex(Render::kSurfaceMaterialDetailKeys, *key);
        const bool valid = ValidValue(*key, line.read.value);
        set.invalid[index] = !valid;
        if (valid) set.values[index] = std::string(line.read.value);
    }
    return sets;
}

std::optional<SurfaceMaterialDetailSet> SurfaceMaterialTableDocument::DetailSet(std::string_view name) const {
    for (auto& set : DetailSets()) if (set.name == name) return std::move(set);
    return std::nullopt;
}

std::vector<std::string> SurfaceMaterialTableDocument::DetailSetUsers(std::string_view name) const {
    std::vector<std::string> users;
    for (const auto& section : Sections()) {
        const auto resolution = ResolveSurfaceMaterialDetails(section, {});
        if (std::find(resolution.names.begin(), resolution.names.end(), name) != resolution.names.end())
            users.push_back(section.rawcode);
    }
    return users;
}

void SurfaceMaterialTableDocument::Insert(std::size_t at, std::string text) {
    // 插在没有换行的最后一行之后时，先给它补上换行。
    if (at > 0 && at == lines_.size() && lines_.back().end.empty()) lines_.back().end = eol_;
    lines_.insert(lines_.begin() + static_cast<std::ptrdiff_t>(at), Line{std::move(text), eol_});
}

void SurfaceMaterialTableDocument::Erase(const std::vector<bool>& remove) {
    // 原文件末尾没有换行时，删除后新的最后一行也不加换行。
    const bool lastHadEnd = !lines_.empty() && !lines_.back().end.empty();
    std::vector<Line> kept;
    kept.reserve(lines_.size());
    for (std::size_t i = 0; i < lines_.size(); ++i) if (!remove[i]) kept.push_back(std::move(lines_[i]));
    lines_ = std::move(kept);
    if (!lines_.empty() && !lastHadEnd) lines_.back().end.clear();
}

void SurfaceMaterialTableDocument::SetKey(const Scan& scan, Owner owner, std::string_view keyName, const std::string& text) {
    const auto known = [&](std::string_view key) {
        return owner.detail ? Render::FindSurfaceMaterialDetailKey(key) != nullptr : Render::FindSurfaceMaterialKey(key) != nullptr;
    };
    // 已写过：改最后一次出现的那一行。
    for (std::size_t i = scan.lines.size(); i-- > 0;) {
        const auto& line = scan.lines[i];
        if (!owner.Owns(line) || line.read.kind != Kind::KeyValue || line.read.key != keyName) continue;
        lines_[i].text.replace(line.read.valueBegin, line.read.valueEnd - line.read.valueBegin, text);
        return;
    }
    // 没写过：最后一节的最后一个已知键之后，沿用那一行的缩进与“=”两侧空白。
    std::size_t header = 0;
    for (std::size_t i = 0; i < scan.lines.size(); ++i)
        if (owner.Owns(scan.lines[i]) && scan.lines[i].read.Header()) header = i;
    std::size_t after = header;
    for (std::size_t i = header + 1; i < scan.lines.size() && owner.Owns(scan.lines[i]) && !scan.lines[i].read.Header(); ++i)
        if (scan.lines[i].read.kind == Kind::KeyValue && known(scan.lines[i].read.key)) after = i;
    std::string newLine = std::string(keyName) + "=" + text;
    if (after != header) {
        const auto& reference = lines_[after].text;
        const auto& read = scan.lines[after].read;
        const auto keyBegin = static_cast<std::size_t>(read.key.data() - reference.data());
        const auto keyEnd = keyBegin + read.key.size();
        newLine = reference.substr(0, keyBegin) + std::string(keyName) + reference.substr(keyEnd, read.valueBegin - keyEnd) + text;
    }
    Insert(after + 1, std::move(newLine));
}

void SurfaceMaterialTableDocument::UnsetKey(const Scan& scan, Owner owner, std::string_view keyName) {
    std::vector<bool> remove(lines_.size(), false);
    for (std::size_t i = 0; i < scan.lines.size(); ++i) {
        const auto& line = scan.lines[i];
        if (!owner.Owns(line) || line.read.kind != Kind::KeyValue || line.read.key != keyName) continue;
        const auto& original = lines_[i].text;
        const auto comment = original.find_first_of(";#");
        if (comment == std::string::npos) { remove[i] = true; continue; }
        const auto indent = original.find_first_not_of(" \t");
        lines_[i].text = original.substr(0, std::min(indent, comment)) + original.substr(comment);
    }
    Erase(remove);
}

void SurfaceMaterialTableDocument::RemoveOwner(const Scan& scan, Owner owner) {
    std::vector<bool> remove(lines_.size(), false);
    for (std::size_t i = 0; i < scan.lines.size(); ++i) {
        if (!owner.Owns(scan.lines[i]) || !scan.lines[i].read.Header()) continue;
        std::size_t end = i + 1;
        while (end < scan.lines.size() && !scan.lines[end].read.Header()) ++end;
        // 紧挨下一节头的注释行属于下一节。
        if (end < scan.lines.size()) while (end > i + 1 && CommentOnly(lines_[end - 1].text)) --end;
        for (std::size_t j = i; j < end; ++j) remove[j] = true;
    }
    Erase(remove);
}

std::size_t SurfaceMaterialTableDocument::DetailInsertPoint(const Scan& scan) const {
    std::optional<std::size_t> last, firstType;
    for (std::size_t i = 0; i < scan.lines.size(); ++i) {
        if (scan.lines[i].read.kind == Kind::DetailSection && scan.lines[i].detail >= 0) last = i;
        if (scan.lines[i].read.kind == Kind::Section && scan.lines[i].section >= 0 && !firstType) firstType = i;
    }
    if (last) {
        // 最后一个细节集节的末尾：不含紧挨下一节头的注释，也不含末尾的空行。
        std::size_t end = *last + 1;
        while (end < scan.lines.size() && !scan.lines[end].read.Header()) ++end;
        if (end < scan.lines.size()) while (end > *last + 1 && CommentOnly(lines_[end - 1].text)) --end;
        while (end > *last + 1 && Blank(lines_[end - 1].text)) --end;
        return end;
    }
    if (firstType) {
        std::size_t start = *firstType;
        while (start > 0 && CommentOnly(lines_[start - 1].text)) --start;
        return start;
    }
    return lines_.size();
}

Status SurfaceMaterialTableDocument::Set(std::string_view rawcode, std::string_view keyName, std::string_view value) {
    if (!Render::SurfaceMaterialRawcode(rawcode))
        return Fail("SURFACE_MATERIAL_RAWCODE_INVALID", "物体类型须是四个可打印字符：" + std::string(rawcode) + "。");
    auto normalized = NormalizeSurfaceMaterialValue(keyName, value);
    if (!normalized.Succeeded() || !normalized.value) return {std::move(normalized.diagnostics)};
    const auto scan = Read();
    const int section = scan.Find(rawcode);
    if (section < 0) {
        if (scan.order.size() >= Render::kSurfaceMaterialTableMaxTypes)
            return Fail("SURFACE_MATERIAL_TABLE_FULL", "材质表已有 256 种物体类型，不能再加 " + std::string(rawcode) + "。");
        if (!lines_.empty() && !Blank(lines_.back().text)) Insert(lines_.size(), {});
        Insert(lines_.size(), "[" + std::string(rawcode) + "]");
        Insert(lines_.size(), std::string(keyName) + "=" + *normalized.value);
        return Status::Ok();
    }
    SetKey(scan, {false, section}, keyName, *normalized.value);
    return Status::Ok();
}

Status SurfaceMaterialTableDocument::Unset(std::string_view rawcode, std::string_view keyName) {
    if (!Render::FindSurfaceMaterialKey(keyName)) return Fail("SURFACE_MATERIAL_KEY_UNKNOWN", "未知键 " + std::string(keyName) + "。");
    const auto scan = Read();
    const int section = scan.Find(rawcode);
    if (section >= 0) UnsetKey(scan, {false, section}, keyName);
    return Status::Ok();
}

Status SurfaceMaterialTableDocument::RemoveSection(std::string_view rawcode) {
    const auto scan = Read();
    const int section = scan.Find(rawcode);
    if (section < 0) return Fail("SURFACE_MATERIAL_SECTION_MISSING", "材质表里没有 " + std::string(rawcode) + "。");
    RemoveOwner(scan, {false, section});
    return Status::Ok();
}

Status SurfaceMaterialTableDocument::AddDetailSet(std::string_view name) {
    if (!Render::SurfaceMaterialDetailName(name))
        return Fail("SURFACE_MATERIAL_DETAIL_NAME_INVALID", "细节集名字只能用字母、数字和 _ - .，1–64 个字符：" + std::string(name) + "。");
    const auto scan = Read();
    if (scan.FindDetail(name) >= 0) return Fail("SURFACE_MATERIAL_DETAIL_SET_EXISTS", "已有细节集 " + std::string(name) + "。");
    if (scan.details.size() >= Render::kSurfaceMaterialMaxDetailSets)
        return Fail("SURFACE_MATERIAL_DETAIL_SETS_FULL", "材质表已有 64 套细节集，不能再加 " + std::string(name) + "。");
    const auto at = DetailInsertPoint(scan);
    // 前后各留一个空行与相邻的节分开（已是空行或在表头表尾时不加）。
    const bool blankBefore = at > 0 && !Blank(lines_[at - 1].text);
    const bool blankAfter = at < lines_.size() && !Blank(lines_[at].text);
    if (blankAfter) Insert(at, {});
    Insert(at, "[" + std::string(Render::kSurfaceMaterialDetailPrefix) + std::string(name) + "]");
    if (blankBefore) Insert(at, {});
    return Status::Ok();
}

Status SurfaceMaterialTableDocument::SetDetail(std::string_view name, std::string_view keyName, std::string_view value) {
    auto normalized = NormalizeSurfaceMaterialDetailValue(keyName, value);
    if (!normalized.Succeeded() || !normalized.value) return {std::move(normalized.diagnostics)};
    if (Read().FindDetail(name) < 0)
        if (auto added = AddDetailSet(name); !added.Succeeded()) return added;
    const auto scan = Read();
    SetKey(scan, {true, scan.FindDetail(name)}, keyName, *normalized.value);
    return Status::Ok();
}

Status SurfaceMaterialTableDocument::UnsetDetail(std::string_view name, std::string_view keyName) {
    if (!Render::FindSurfaceMaterialDetailKey(keyName))
        return Fail("SURFACE_MATERIAL_KEY_UNKNOWN", "细节集没有键 " + std::string(keyName) + "（只有 normal、orm、albedo、scale）。");
    const auto scan = Read();
    const int detail = scan.FindDetail(name);
    if (detail >= 0) UnsetKey(scan, {true, detail}, keyName);
    return Status::Ok();
}

Status SurfaceMaterialTableDocument::RemoveDetailSet(std::string_view name) {
    const auto scan = Read();
    const int detail = scan.FindDetail(name);
    if (detail < 0) return Fail("SURFACE_MATERIAL_DETAIL_SET_MISSING", "材质表里没有细节集 " + std::string(name) + "。");
    if (const auto users = DetailSetUsers(name); !users.empty())
        return Fail("SURFACE_MATERIAL_DETAIL_SET_IN_USE", "细节集 " + std::string(name) + " 还写在 " + JoinTypes(users)
            + " 的 detailSets 里；先从这些类型里去掉它再删。");
    RemoveOwner(scan, {true, detail});
    return Status::Ok();
}

bool SurfaceMaterialSectionApplies(const SurfaceMaterialSection& section, const std::vector<SurfaceMaterialDetailSet>& sets) {
    for (std::size_t i = 0; i < Render::kSurfaceMaterialKeys.size(); ++i) {
        const auto& key = Render::kSurfaceMaterialKeys[i];
        if (key.name == "shader" && section.values[i] && *section.values[i] == "water") return true;
        if (key.kind == SurfaceMaterialKeyKind::Image && key.name != "mask" && section.values[i] && !section.values[i]->empty())
            return true;
    }
    return ResolveSurfaceMaterialDetails(section, sets).use.layered;
}

std::optional<Diagnostic> SurfaceMaterialStopsApplying(const SurfaceMaterialTableDocument& before,
    const SurfaceMaterialTableDocument& after, std::string_view rawcode) {
    const auto oldSets = before.DetailSets(), newSets = after.DetailSets();
    const auto nowSections = after.Sections();
    std::vector<std::string> stopped;
    for (const auto& old : before.Sections()) {
        if (!rawcode.empty() && old.rawcode != rawcode) continue;
        const auto now = std::find_if(nowSections.begin(), nowSections.end(), [&](const auto& item) { return item.rawcode == old.rawcode; });
        if (now == nowSections.end() || !SurfaceMaterialSectionApplies(old, oldSets) || SurfaceMaterialSectionApplies(*now, newSets))
            continue;
        stopped.push_back(old.rawcode);
    }
    if (stopped.empty()) return std::nullopt;
    return Diagnostic{DiagnosticSeverity::Warning, std::string(kSurfaceMaterialSubsystem), "SURFACE_MATERIAL_SECTION_STOPS_APPLYING",
        JoinTypes(stopped) + " 改后没有任何图片，" + (stopped.size() > 1 ? "这些类型" : "这一类型")
            + "的材质将不再生效：表面着色没有图片（也没有用上的细节集）时 WarVK 和编辑器都忽略整节，其余数值也不起作用。",
        std::nullopt};
}
}
