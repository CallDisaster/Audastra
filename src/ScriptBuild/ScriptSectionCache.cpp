// 插件脚本段缓存的读写：确定的字节格式与逐项核对。
#include "War3MapCore/Script/ScriptSectionCache.h"

#include "War3MapCore/Hash.h"
#include "War3MapCore/Jass/ByteLexical.h"
#include "War3MapCore/Plugins/PluginManifest.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <set>
#include <system_error>

namespace War3Map::Script {
namespace {

using Json = nlohmann::json;

Status Invalid(std::string message) {
    return Status::Failure("Script.Sections", "PLUGIN_SCRIPT_CACHE_INVALID", "脚本段缓存格式不对：" + std::move(message));
}

bool IsDigest(const std::string& text) {
    return text.size() == 64 && std::all_of(text.begin(), text.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

bool IsLanguage(const std::string& text) { return text == "jass" || text == "lua"; }

std::optional<ScriptAnchor> AnchorByName(std::string_view name) {
    for (std::size_t index = 0; index < kScriptAnchorCount; ++index) {
        const auto anchor = static_cast<ScriptAnchor>(index);
        if (ScriptAnchorName(anchor) == name) return anchor;
    }
    return std::nullopt;
}

// 只接受列出的键，多一个少一个都不行：缓存是编辑器写的，不认识的内容不能静默忽略。
bool HasExactKeys(const Json& object, std::initializer_list<std::string_view> keys) {
    if (!object.is_object() || object.size() != keys.size()) return false;
    return std::all_of(keys.begin(), keys.end(), [&](std::string_view key) { return object.contains(std::string(key)); });
}

} // namespace

Result<std::vector<std::byte>> SerializeScriptSectionCache(const ScriptSectionCache& cache) {
    using R = Result<std::vector<std::byte>>;
    Json sections = Json::array();
    for (const auto& section : cache.sections) {
        Json inputs = Json::object();
        for (const auto& [name, digest] : section.inputs) inputs[name] = digest ? Json(*digest) : Json(nullptr);
        Json anchors = Json::object();
        for (std::size_t index = 0; index < kScriptAnchorCount; ++index) {
            const auto& text = section.anchors[index];
            if (!text.empty()) anchors[std::string(ScriptAnchorName(static_cast<ScriptAnchor>(index)))] = text;
        }
        sections.push_back(Json{{"anchors", std::move(anchors)}, {"id", section.id}, {"inputs", std::move(inputs)},
            {"language", section.language}});
    }
    const Json document{{"format", kScriptSectionCacheFormat}, {"plugin", cache.pluginId},
        {"plugin_version", cache.pluginVersion}, {"sections", std::move(sections)}};
    std::string text;
    try {
        // 键由 std::map 按字节序排好；缩进 1 个空格、LF 换行；非 ASCII 原样写 UTF-8，不合法的 UTF-8 直接失败。
        text = document.dump(1, ' ', false, Json::error_handler_t::strict);
    } catch (const Json::type_error&) {
        return R::Failure("Script.Sections", "PLUGIN_SCRIPT_CACHE_NOT_UTF8",
            "插件段写出的文本不是合法的 UTF-8，脚本段缓存这次不写。");
    }
    text += '\n';
    const auto* first = reinterpret_cast<const std::byte*>(text.data());
    return R::Success(std::vector<std::byte>(first, first + text.size()));
}

Result<ScriptSectionCache> ParseScriptSectionCache(std::span<const std::byte> bytes, std::string_view expectedPluginId) {
    using R = Result<ScriptSectionCache>;
    const auto fail = [](std::string message) { return R{std::nullopt, Invalid(std::move(message)).diagnostics}; };
    Json document;
    try {
        const auto* first = reinterpret_cast<const char*>(bytes.data());
        document = Json::parse(first, first + bytes.size());
    } catch (const Json::exception&) {
        return fail("不是合法的 JSON（或不是 UTF-8）。");
    }
    if (!HasExactKeys(document, {"format", "plugin", "plugin_version", "sections"}))
        return fail("顶层应当正好有 format、plugin、plugin_version、sections 四项。");
    if (!document["format"].is_number_integer() || document["format"].get<long long>() != kScriptSectionCacheFormat)
        return fail("format 不是 " + std::to_string(kScriptSectionCacheFormat) + "。");
    if (!document["plugin"].is_string() || document["plugin"].get<std::string>() != expectedPluginId)
        return fail("plugin 不是“" + std::string(expectedPluginId) + "”。");
    if (!document["plugin_version"].is_string() || document["plugin_version"].get<std::string>().empty())
        return fail("plugin_version 缺失。");
    if (!document["sections"].is_array()) return fail("sections 不是数组。");
    ScriptSectionCache cache;
    cache.pluginId = document["plugin"].get<std::string>();
    cache.pluginVersion = document["plugin_version"].get<std::string>();
    std::set<std::string> ids;
    for (const auto& item : document["sections"]) {
        if (!HasExactKeys(item, {"anchors", "id", "inputs", "language"}))
            return fail("每一段应当正好有 anchors、id、inputs、language 四项。");
        CachedScriptSection section;
        if (!item["id"].is_string()) return fail("段 id 不是字符串。");
        section.id = item["id"].get<std::string>();
        if (section.id.empty() || section.id.size() > 64 || !ids.insert(section.id).second)
            return fail("段 id“" + section.id + "”为空、过长或重复。");
        if (!item["language"].is_string() || !IsLanguage(item["language"].get<std::string>()))
            return fail("段“" + section.id + "”的 language 只能是 jass 或 lua。");
        section.language = item["language"].get<std::string>();
        if (!item["inputs"].is_object()) return fail("段“" + section.id + "”的 inputs 不是对象。");
        for (const auto& [name, digest] : item["inputs"].items()) {
            if (name.empty()) return fail("段“" + section.id + "”有空的输入名。");
            if (digest.is_null()) { section.inputs.emplace(name, std::nullopt); continue; }
            if (!digest.is_string() || !IsDigest(digest.get<std::string>()))
                return fail("段“" + section.id + "”的输入“" + name + "”不是 64 位小写十六进制哈希。");
            section.inputs.emplace(name, digest.get<std::string>());
        }
        if (!item["anchors"].is_object()) return fail("段“" + section.id + "”的 anchors 不是对象。");
        for (const auto& [name, text] : item["anchors"].items()) {
            const auto anchor = AnchorByName(name);
            if (!anchor) return fail("段“" + section.id + "”有不认识的锚点“" + name + "”。");
            // 段写的是整行：每个锚点的文本非空且以换行结尾，否则插回会和后面的脚本连成一行。
            if (!text.is_string() || text.get<std::string>().empty() || text.get<std::string>().back() != '\n')
                return fail("段“" + section.id + "”在锚点“" + name + "”的文本为空或没有以换行结尾。");
            section.anchors[static_cast<std::size_t>(*anchor)] = text.get<std::string>();
        }
        // Lua 生成不经过锚点，lua 段的锚点文本插不回去；编辑器自己写的 lua 段锚点总是空的。
        if (section.language == "lua"
            && std::any_of(section.anchors.begin(), section.anchors.end(), [](const std::string& text) { return !text.empty(); }))
            return fail("段“" + section.id + "”是 lua，Lua 生成不经过锚点，lua 段不能带锚点文本。");
        cache.sections.push_back(std::move(section));
    }
    return R::Success(std::move(cache));
}

std::string TerrainGroundDigest(const MapData::TerrainGround& ground) {
    std::string text;
    for (const double value : {ground.west, ground.south, ground.east, ground.north, ground.lowest}) {
        std::array<char, 64> buffer{};
        const auto [end, error] = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
        if (error != std::errc{}) return {};
        if (!text.empty()) text += ';';
        text.append(buffer.data(), end);
    }
    const auto digest = Sha256Text(text);
    return digest.Succeeded() && digest.value ? *digest.value : std::string();
}

std::size_t ScriptAnchorLineCount(const ScriptAnchorTexts& anchors) noexcept {
    std::size_t lines = 0;
    for (const auto& text : anchors) {
        lines += static_cast<std::size_t>(std::count(text.begin(), text.end(), '\n'));
        if (!text.empty() && text.back() != '\n') ++lines;
    }
    return lines;
}

std::string ScriptInputDigest(std::span<const std::byte> bytes) {
    const auto digest = Sha256(bytes);
    return digest.Succeeded() && digest.value ? *digest.value : std::string();
}

std::optional<std::string> PreprocessorCommandIn(std::string_view text) {
    bool lineStart = true; // 这一行到这里只有空白和注释
    for (std::size_t at = 0; at < text.size();) {
        const char c = text[at];
        if ((c == '#' && lineStart) || text.substr(at).starts_with("//!"))
            return std::string(text.substr(at, text.find_first_of("\r\n", at) - at));
        if (const auto opaque = Jass::ScanByteOpaque(text, at)) {
            if (c != '/') lineStart = false;
            at = std::max(opaque->end, at + 1);
            continue;
        }
        if (c == '\r' || c == '\n') lineStart = true;
        else if (c != ' ' && c != '\t' && c != '\f' && c != '\v') lineStart = false;
        ++at;
    }
    return std::nullopt;
}

} // namespace War3Map::Script
