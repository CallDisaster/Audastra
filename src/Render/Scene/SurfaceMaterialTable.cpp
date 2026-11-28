#include "War3MapCore/Render/SurfaceMaterialTable.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <optional>
#include <utility>

namespace War3Map::Render {
namespace {
constexpr std::string_view kSpace = " \t\r\n";
constexpr std::string_view kSubsystem = "Render.SurfaceMaterials";

std::string_view Trim(std::string_view text) {
    const auto first = text.find_first_not_of(kSpace);
    if (first == std::string_view::npos) return {};
    return text.substr(first, text.find_last_not_of(kSpace) - first + 1);
}
struct Section {
    std::string rawcode;
    ModelSurfaceMaterial material;
    std::string mask;
    std::size_t maskLine = 0;
    std::optional<SurfaceMaterialDetailChannelNames> sets; // 最后一行有效的 detailSets
    std::size_t setsLine = 0;
};
struct DetailSection {
    std::string name;
    std::string normal, orm, albedo;
    float scale = 256;
    [[nodiscard]] bool HasImages() const { return !normal.empty() || !orm.empty() || !albedo.empty(); }
};
bool HasImages(const ModelSurfaceMaterial& m) {
    return !m.normalPath.empty() || !m.ormPath.empty() || !m.detailNormalPath.empty() || !m.detailOrmPath.empty()
        || !m.detailAlbedoPath.empty();
}
std::string* ImagePath(ModelSurfaceMaterial& m, std::string_view key) {
    if (key == "normal") return &m.normalPath;
    if (key == "orm") return &m.ormPath;
    if (key == "detailNormal") return &m.detailNormalPath;
    if (key == "detailOrm") return &m.detailOrmPath;
    if (key == "detailAlbedo") return &m.detailAlbedoPath;
    return nullptr;
}
std::string* DetailImagePath(DetailSection& set, std::string_view key) {
    if (key == "normal") return &set.normal;
    if (key == "orm") return &set.orm;
    if (key == "albedo") return &set.albedo;
    return nullptr;
}
float* NumberField(ModelSurfaceMaterial& m, std::string_view key) {
    if (key == "normalScale") return &m.normalScale;
    if (key == "roughness") return &m.roughness;
    if (key == "metallic") return &m.metallic;
    if (key == "occlusion") return &m.occlusion;
    if (key == "specular") return &m.specular;
    if (key == "detailScale") return &m.detailScale;
    if (key == "detailStrength") return &m.detailStrength;
    return nullptr;
}
}

const SurfaceMaterialKey* FindSurfaceMaterialKey(std::string_view name) noexcept {
    for (const auto& key : kSurfaceMaterialKeys) if (key.name == name) return &key;
    return nullptr;
}

const SurfaceMaterialKey* FindSurfaceMaterialDetailKey(std::string_view name) noexcept {
    for (const auto& key : kSurfaceMaterialDetailKeys) if (key.name == name) return &key;
    return nullptr;
}

std::string_view SurfaceMaterialDetailImageKey(std::string_view detailKey) noexcept {
    if (detailKey == "normal") return "detailNormal";
    if (detailKey == "orm") return "detailOrm";
    if (detailKey == "albedo") return "detailAlbedo";
    return {};
}

std::optional<float> ParseSurfaceMaterialNumber(std::string_view text, const SurfaceMaterialKey& key) {
    if (key.kind != SurfaceMaterialKeyKind::Number) return std::nullopt;
    if (!text.empty() && text.front() == '+') text.remove_prefix(1);
    float value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (text.empty() || error != std::errc{} || end != text.data() + text.size() || !std::isfinite(value)
        || value < key.minimum || value > key.maximum) return std::nullopt;
    return value;
}

bool SurfaceMaterialRawcode(std::string_view text) noexcept {
    if (text.size() != 4) return false;
    for (const char c : text) if (c <= ' ' || c > '~') return false;
    return true;
}

bool SurfaceMaterialDetailName(std::string_view text) noexcept {
    if (text.empty() || text.size() > kSurfaceMaterialDetailNameMax) return false;
    for (const char c : text)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.'))
            return false;
    return true;
}

SurfaceMaterialDetailSetsRead ReadSurfaceMaterialDetailSets(std::string_view text) {
    SurfaceMaterialDetailSetsRead out;
    text = Trim(text);
    if (text.empty()) {
        out.problem = "detailSets 是空的，整行无效；不用分层细节时删去这一行。";
        return out;
    }
    // 与 WarVK 相同：按“,”切开，每项去首尾空白；第 5 项、空项或不合规的名字都让整行无效。
    std::size_t count = 0;
    while (true) {
        const auto comma = text.find(',');
        const auto item = Trim(text.substr(0, comma));
        if (count >= kSurfaceMaterialDetailChannels) { out.problem = "detailSets 超过 4 项，整行无效。"; break; }
        if (item.empty()) { out.problem = "detailSets 有空项（空通道写 -，末尾也不能多一个逗号），整行无效。"; break; }
        if (item != "-" && !SurfaceMaterialDetailName(item)) {
            out.problem = "detailSets 里的 " + std::string(item) + " 不是合规的细节集名（字母、数字和 _ - .，1–64 个字符），整行无效。";
            break;
        }
        if (item != "-") out.channels[count] = std::string(item);
        ++count;
        if (comma == std::string_view::npos) break;
        text = text.substr(comma + 1);
    }
    if (!out.problem.empty()) out.channels = {};
    return out;
}

std::string SurfaceMaterialDetailSetsText(const SurfaceMaterialDetailChannelNames& channels) {
    std::size_t count = channels.size();
    while (count > 0 && channels[count - 1].empty()) --count;
    std::string out;
    for (std::size_t i = 0; i < count; ++i) {
        if (i) out += ", ";
        out += channels[i].empty() ? std::string("-") : channels[i];
    }
    return out;
}

std::string_view SurfaceMaterialDetailChannelName(std::size_t channel) noexcept {
    constexpr std::array<std::string_view, kSurfaceMaterialDetailChannels> kNames{"R", "G", "B", "A"};
    return channel < kNames.size() ? kNames[channel] : std::string_view{};
}

std::optional<std::size_t> SurfaceMaterialDetailUse::Single() const noexcept {
    if (!layered || masked) return std::nullopt;
    for (std::size_t c = 0; c < used.size(); ++c) if (used[c]) return c;
    return std::nullopt;
}

SurfaceMaterialDetailUse SurfaceMaterialDetailUsage(const std::array<bool, kSurfaceMaterialDetailChannels>& resolved,
    bool hasMask) noexcept {
    SurfaceMaterialDetailUse use;
    std::size_t count = 0;
    std::optional<std::size_t> first;
    for (std::size_t c = 0; c < resolved.size(); ++c)
        if (resolved[c]) { ++count; if (!first) first = c; }
    if (!count) return use;
    use.layered = true;
    if (hasMask) { use.masked = true; use.used = resolved; return use; }
    // 一套细节集不需要遮罩；两套以上没有遮罩时只用第一套。
    use.used[*first] = true;
    use.firstOnly = count > 1;
    return use;
}

SurfaceMaterialLine ReadSurfaceMaterialLine(std::string_view line) noexcept {
    SurfaceMaterialLine out;
    const auto content = line.substr(0, line.find_first_of(";#"));
    const auto trimmed = Trim(content);
    if (trimmed.empty()) return out;
    if (trimmed.front() == '[') {
        const auto close = trimmed.find(']');
        const auto code = close == std::string_view::npos ? std::string_view{} : Trim(trimmed.substr(1, close - 1));
        if (code.starts_with(kSurfaceMaterialDetailPrefix)) {
            const auto name = Trim(code.substr(kSurfaceMaterialDetailPrefix.size()));
            out.kind = SurfaceMaterialDetailName(name) ? SurfaceMaterialLine::Kind::DetailSection : SurfaceMaterialLine::Kind::BadSection;
            out.detail = name;
            out.detailHeader = true;
            return out;
        }
        out.kind = SurfaceMaterialRawcode(code) ? SurfaceMaterialLine::Kind::Section : SurfaceMaterialLine::Kind::BadSection;
        out.rawcode = code;
        return out;
    }
    const auto equals = content.find('=');
    if (equals == std::string_view::npos) { out.kind = SurfaceMaterialLine::Kind::Bad; return out; }
    out.kind = SurfaceMaterialLine::Kind::KeyValue;
    out.key = Trim(content.substr(0, equals));
    const auto first = content.find_first_not_of(kSpace, equals + 1);
    if (first == std::string_view::npos) {
        out.valueBegin = out.valueEnd = equals + 1;
    } else {
        out.valueBegin = first;
        out.valueEnd = content.find_last_not_of(kSpace) + 1;
    }
    out.value = content.substr(out.valueBegin, out.valueEnd - out.valueBegin);
    return out;
}

std::shared_ptr<const ModelSurfaceMaterial> SurfaceMaterialTable::Find(std::string_view rawcode) const {
    const auto found = byRawcode.find(rawcode);
    return found == byRawcode.end() ? nullptr : found->second;
}

SurfaceMaterialTable ParseSurfaceMaterialTable(std::string_view text) {
    SurfaceMaterialTable table;
    std::vector<Section> sections;
    std::vector<DetailSection> details;
    Section* current = nullptr;
    DetailSection* detail = nullptr;
    const auto add = [&](Diagnostic item) { if (table.warnings.size() < 64) table.warnings.push_back(std::move(item)); };
    const auto warn = [&](std::size_t line, std::string message, DiagnosticSeverity severity = DiagnosticSeverity::Warning,
                          std::string code = "SURFACE_MATERIAL_LINE_INVALID") {
        add({severity, std::string(kSubsystem), std::move(code),
            std::string(kSurfaceMaterialTablePath) + " 第 " + std::to_string(line) + " 行：" + std::move(message), std::nullopt});
    };
    if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
    std::size_t lineNumber = 0;
    while (!text.empty()) {
        ++lineNumber;
        const auto end = text.find('\n');
        const auto read = ReadSurfaceMaterialLine(text.substr(0, end));
        text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
        using Kind = SurfaceMaterialLine::Kind;
        if (read.kind == Kind::Blank) continue;
        if (read.Header()) {
            current = nullptr;
            detail = nullptr;
            if (read.kind == Kind::BadSection) {
                warn(lineNumber, read.detailHeader ? "细节集名字只能用字母、数字和 _ - .，1–64 个字符。" : "节名不是四字符物体类型。");
                continue;
            }
            if (read.kind == Kind::DetailSection) {
                for (auto& set : details) if (set.name == read.detail) detail = &set;
                if (!detail) {
                    if (details.size() >= kSurfaceMaterialMaxDetailSets) { warn(lineNumber, "细节集超过 64 套，本节忽略。"); continue; }
                    detail = &details.emplace_back(DetailSection{std::string(read.detail)});
                }
                continue;
            }
            for (auto& section : sections) if (section.rawcode == read.rawcode) current = &section;
            if (!current) {
                if (sections.size() >= kSurfaceMaterialTableMaxTypes) { warn(lineNumber, "物体类型超过 256 种，本节忽略。"); continue; }
                current = &sections.emplace_back(Section{std::string(read.rawcode), {}});
            }
            continue;
        }
        if ((!current && !detail) || read.kind == Kind::Bad) { warn(lineNumber, "不在任何节内，或缺少“=”。"); continue; }
        if (detail) {
            const auto* key = FindSurfaceMaterialDetailKey(read.key);
            if (!key) { warn(lineNumber, "未知键 " + std::string(read.key) + "。"); continue; }
            if (key->kind == SurfaceMaterialKeyKind::Image) { *DetailImagePath(*detail, key->name) = std::string(read.value); continue; }
            if (const auto parsed = ParseSurfaceMaterialNumber(read.value, *key)) detail->scale = *parsed;
            else warn(lineNumber, std::string(key->name) + " 的值无效或超出范围，保留原值。");
            continue;
        }
        const auto* key = FindSurfaceMaterialKey(read.key);
        if (!key) { warn(lineNumber, "未知键 " + std::string(read.key) + "。"); continue; }
        auto& m = current->material;
        if (key->kind == SurfaceMaterialKeyKind::Image) {
            if (key->name == "mask") { current->mask = std::string(read.value); current->maskLine = lineNumber; }
            else *ImagePath(m, key->name) = std::string(read.value);
            continue;
        }
        if (key->kind == SurfaceMaterialKeyKind::DetailSets) {
            auto sets = ReadSurfaceMaterialDetailSets(read.value);
            if (!sets.problem.empty()) {
                warn(lineNumber, "[" + current->rawcode + "] 的 " + sets.problem + "WarVK 按没写这一行处理。",
                    DiagnosticSeverity::Error, "SURFACE_MATERIAL_DETAIL_SETS_INVALID");
                continue;
            }
            current->sets = std::move(sets.channels);
            current->setsLine = lineNumber;
            continue;
        }
        if (key->kind == SurfaceMaterialKeyKind::Number) {
            if (const auto parsed = ParseSurfaceMaterialNumber(read.value, *key)) *NumberField(m, key->name) = *parsed;
            else warn(lineNumber, std::string(key->name) + " 的值无效或超出范围，保留原值。");
            continue;
        }
        if (read.value != key->choices[0] && read.value != key->choices[1]) {
            warn(lineNumber, std::string(key->name) + " 只能是 " + std::string(key->choices[0]) + " 或 "
                + std::string(key->choices[1]) + "，保留原值。");
            continue;
        }
        if (key->name == "shader") m.shader = read.value == "water" ? ModelSurfaceShader::Water : ModelSurfaceShader::Surface;
        else m.normalYSign = read.value == "gl" ? -1.0f : 1.0f;
    }
    // 读完整张表后按名字找细节集。
    for (auto& section : sections) {
        auto& m = section.material;
        const auto tag = "[" + section.rawcode + "] ";
        bool layered = false;
        if (!section.sets) {
            if (!section.mask.empty())
                warn(section.maskLine, tag + "写了 mask 却没有有效的 detailSets，mask 不起作用。", DiagnosticSeverity::Warning,
                    "SURFACE_MATERIAL_MASK_UNUSED");
        } else {
            std::array<bool, kSurfaceMaterialDetailChannels> resolved{};
            std::array<const DetailSection*, kSurfaceMaterialDetailChannels> found{};
            for (std::size_t c = 0; c < kSurfaceMaterialDetailChannels; ++c) {
                const auto& name = (*section.sets)[c];
                if (name.empty()) continue;
                const auto set = std::find_if(details.begin(), details.end(), [&](const DetailSection& item) { return item.name == name; });
                const auto channel = std::string(SurfaceMaterialDetailChannelName(c));
                if (set == details.end()) {
                    warn(section.setsLine, tag + "没有细节集 " + name + "，" + channel + " 通道不用。", DiagnosticSeverity::Warning,
                        "SURFACE_MATERIAL_DETAIL_SET_MISSING");
                    continue;
                }
                if (!set->HasImages()) {
                    warn(section.setsLine, tag + "细节集 " + name + " 没有图片，" + channel + " 通道不用。", DiagnosticSeverity::Warning,
                        "SURFACE_MATERIAL_DETAIL_SET_EMPTY");
                    continue;
                }
                resolved[c] = true;
                found[c] = &*set;
            }
            const auto use = SurfaceMaterialDetailUsage(resolved, !section.mask.empty());
            layered = use.layered;
            if (!use.layered && !section.mask.empty())
                warn(section.maskLine, tag + "detailSets 没有用上任何细节集，mask 不起作用。", DiagnosticSeverity::Warning,
                    "SURFACE_MATERIAL_MASK_UNUSED");
            if (use.firstOnly)
                warn(section.setsLine, tag + "解析到两个以上细节集却没有 mask，只用第一个 " + found[*use.Single()]->name + "。",
                    DiagnosticSeverity::Warning, "SURFACE_MATERIAL_DETAIL_SETS_NEED_MASK");
            if (use.layered && (!m.detailNormalPath.empty() || !m.detailOrmPath.empty() || !m.detailAlbedoPath.empty()))
                warn(section.setsLine, tag + "写了 detailSets，detailNormal、detailOrm、detailAlbedo 与 detailScale 不起作用。",
                    DiagnosticSeverity::Warning, "SURFACE_MATERIAL_DETAIL_REPLACED");
            if (use.layered) {
                // 视口只画单套细节：不按遮罩时就是用到的那一套；按遮罩混合时不带细节图。
                const auto single = use.Single();
                const auto* set = single ? found[*single] : nullptr;
                m.detailNormalPath = set ? set->normal : std::string{};
                m.detailOrmPath = set ? set->orm : std::string{};
                m.detailAlbedoPath = set ? set->albedo : std::string{};
                if (set) m.detailScale = set->scale;
            }
        }
        if (m.shader == ModelSurfaceShader::Surface && !HasImages(m) && !layered) {
            add({DiagnosticSeverity::Warning, std::string(kSubsystem), "SURFACE_MATERIAL_NO_IMAGES",
                std::string(kSurfaceMaterialTablePath) + " 的 [" + section.rawcode + "] 没有任何图片，已忽略。", std::nullopt});
            continue;
        }
        table.byRawcode.emplace(section.rawcode, std::make_shared<const ModelSurfaceMaterial>(std::move(m)));
    }
    return table;
}
}
