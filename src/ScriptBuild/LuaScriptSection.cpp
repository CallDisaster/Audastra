#include "LuaScriptSection.h"
#include "LuaSectionOutput.h"

#include "War3MapCore/IO/PathText.h"
#include "War3MapCore/Plugins/OfficialLua.h"
#include "War3MapCore/Plugins/PluginDiagnostics.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace War3Map::Script::detail {
namespace {

using Json = nlohmann::json;

constexpr std::size_t kMaxLines = 20000;
constexpr std::size_t kMaxLineBytes = 4096;

Diagnostic Failure(const LuaSectionSource& source, std::string message) {
    Diagnostic diagnostic{DiagnosticSeverity::Error, "Script.Sections", "PLUGIN_SCRIPT_SECTION_FAILED",
        Plugins::PluginMention(source.pluginId) + "的脚本段“" + source.sectionId + "”没有生成出来：" + std::move(message)
            + "这次不能保存；按插件的设置检查一遍，或者重新解压编辑器。",
        OriginSpan{IO::PathFromUtf8(source.member), 0, 0, {}}};
    return diagnostic;
}

// 空的 Lua 表交过来是 {}，按空数组算。
const Json* ListField(const Json& object, const char* key, bool& bad) {
    const auto found = object.find(key);
    if (found == object.end()) return nullptr;
    if (found->is_array()) return &*found;
    if (found->is_object() && found->empty()) return nullptr;
    bad = true;
    return nullptr;
}

std::optional<ScriptAnchor> AnchorNamed(std::string_view name) {
    for (std::size_t i = 0; i < kScriptAnchorCount; ++i)
        if (ScriptAnchorName(static_cast<ScriptAnchor>(i)) == name) return static_cast<ScriptAnchor>(i);
    return std::nullopt;
}

} // namespace

std::optional<std::string> ReadLuaSectionOutput(std::string_view pluginId, std::string_view text, LuaSectionOutput& out) {
    const auto json = Json::parse(text.begin(), text.end(), nullptr, false);
    if (json.is_discarded() || !json.is_object()) return "结果不是对象";
    bool bad = false;
    if (const auto found = json.find("section"); found != json.end()) {
        if (!found->is_boolean()) return "section 不是布尔值";
        out.section = found->get<bool>();
    }
    if (const auto found = json.find("needs"); found != json.end() && found->is_object()) {
        if (const auto ground = found->find("terrainGround"); ground != found->end()) {
            if (!ground->is_boolean()) return "needs.terrainGround 不是布尔值";
            out.needsTerrainGround = ground->get<bool>();
        }
    }
    if (const auto found = json.find("omittedObjects"); found != json.end()) {
        if (!found->is_number_unsigned() && !(found->is_number_integer() && found->get<std::int64_t>() >= 0)) return "omittedObjects 不是非负整数";
        out.omittedObjects = static_cast<std::size_t>(found->get<std::uint64_t>());
    }
    if (const auto* list = ListField(json, "diagnostics", bad)) {
        if (auto why = Plugins::ReadReportedDiagnostics(pluginId, list->dump(), "Script.Sections", out.diagnostics)) return why;
    }
    if (bad) return "diagnostics 不是数组";
    std::size_t total = 0;
    if (const auto found = json.find("anchors"); found != json.end()) {
        if (!found->is_object()) return "anchors 不是对象";
        for (const auto& item : found->items()) {
            const auto& name = item.key();
            const auto& list = item.value();
            const auto anchor = AnchorNamed(name);
            if (!anchor) return "不认识的锚点“" + name + "”";
            if (list.is_object() && list.empty()) continue;
            if (!list.is_array()) return "锚点 " + name + " 不是行的数组";
            auto& target = out.lines[static_cast<std::size_t>(*anchor)];
            for (const auto& line : list) {
                // 行是字符串（UTF-8），或 { hex = "…" }：原字节的十六进制，给 JSON 放不下的字节（如手改过的非 UTF-8 路径）。
                std::string value;
                if (line.is_string()) {
                    value = line.get<std::string>();
                } else if (const auto hex = line.is_object() && line.size() == 1 ? line.find("hex") : line.end();
                           hex != line.end() && hex->is_string()) {
                    const auto& digits = hex->get_ref<const std::string&>();
                    if (digits.size() % 2 != 0 || digits.size() > kMaxLineBytes * 2) return "锚点 " + name + " 里的 hex 行长度不对";
                    const auto nibble = [](char c) -> int {
                        if (c >= '0' && c <= '9') return c - '0';
                        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                        return -1;
                    };
                    value.reserve(digits.size() / 2);
                    for (std::size_t i = 0; i < digits.size(); i += 2) {
                        const int high = nibble(digits[i]), low = nibble(digits[i + 1]);
                        if (high < 0 || low < 0) return "锚点 " + name + " 里的 hex 行不是十六进制";
                        value.push_back(static_cast<char>(high * 16 + low));
                    }
                } else {
                    return "锚点 " + name + " 里有不是字符串的行";
                }
                if (value.size() > kMaxLineBytes || value.find_first_of(std::string_view("\r\n\0", 3)) != std::string::npos)
                    return "锚点 " + name + " 里有过长或带换行的行";
                if (++total > kMaxLines) return "行数超过上限";
                target.push_back(value);
            }
        }
    }
    if (const auto* list = ListField(json, "textChecks", bad)) {
        for (const auto& item : *list) {
            if (!item.is_object()) return "textChecks 里有不是对象的项";
            const auto anchorField = item.find("anchor");
            const auto containsField = item.find("contains");
            if (anchorField == item.end() || !anchorField->is_string() || containsField == item.end() || !containsField->is_string())
                return "textChecks 的项缺少 anchor 或 contains";
            const auto anchor = AnchorNamed(anchorField->get<std::string>());
            const auto contains = containsField->get<std::string>();
            if (!anchor || contains.empty()) return "textChecks 的项缺少 anchor 或 contains";
            std::vector<Diagnostic> reported;
            if (auto why = Plugins::ReadReportedDiagnostics(pluginId, Json::array({item}).dump(), "Script.Sections", reported)) return why;
            out.checks.push_back({*anchor, contains, std::move(reported.front())});
        }
    }
    if (bad) return "textChecks 不是数组";
    return std::nullopt;
}

namespace {

Json Input(const LuaSectionSource& source, std::string_view phase, bool luaTarget, bool omitObjects) {
    Json input;
    input["phase"] = phase;
    input["target"] = luaTarget ? "lua" : "jass";
    input["omitObjects"] = omitObjects;
    input["member"] = source.member;
    input["settings"] = Json::parse(source.settingsJson, nullptr, false);
    return input;
}

std::optional<std::string> Call(const LuaSectionSource& source, const Json& input, LuaSectionOutput& out) {
    auto result = Plugins::CallOfficialLua(source.pluginId, source.handler, input.dump());
    if (!result.Succeeded() || !result.value) {
        std::string why;
        for (const auto& diagnostic : result.diagnostics) why += diagnostic.message;
        return why.empty() ? std::string("Lua 没有返回结果。") : why;
    }
    if (auto why = ReadLuaSectionOutput(source.pluginId, *result.value, out)) return "Lua 的结果读不懂（" + *why + "）。";
    return std::nullopt;
}

class LuaSection final : public ScriptSectionInstance {
public:
    LuaSection(LuaSectionSource source, bool omitObjects, bool needsGround)
        : source_(std::move(source)), omitObjects_(omitObjects), needsGround_(needsGround) {}

    void Emit(ScriptAnchor anchor, ScriptSectionWriter& out) const override {
        // 结果只取决于设置（实例里定死）和地形地面：第一次写出时调一次 Lua（这时才有地形地面），之后各锚点照它的
        // 结果写；同一个实例用于下一次生成、地面变了（例如这次读到了地形）时重调。加锁：实例可能被几个线程共用。
        std::lock_guard lock(mutex_);
        std::optional<MapData::TerrainGround> ground;
        if (needsGround_) ground = out.TerrainGround();
        if (!ran_ || !SameGround(ground, ranGround_)) {
            ran_ = true;
            ranGround_ = ground;
            failure_.reset();
            output_ = {};
            auto input = Input(source_, "emit", false, omitObjects_);
            if (ground)
                input["terrainGround"] = {{"west", ground->west}, {"east", ground->east}, {"south", ground->south},
                    {"north", ground->north}, {"lowest", ground->lowest}};
            if (auto why = Call(source_, input, output_)) {
                failure_ = Failure(source_, std::move(*why));
                output_ = {};
            }
        }
        if (anchor == ScriptAnchor::Functions) {
            if (failure_) out.Report(*failure_);
            for (const auto& diagnostic : output_.diagnostics) out.Report(diagnostic);
        }
        if (failure_) return;
        for (const auto& check : output_.checks)
            if (check.anchor == anchor && out.WrittenText().find(check.contains) != std::string_view::npos) out.Report(check.diagnostic);
        for (const auto& line : output_.lines[static_cast<std::size_t>(anchor)]) out.Line(line);
    }

private:
    static bool SameGround(const std::optional<MapData::TerrainGround>& a, const std::optional<MapData::TerrainGround>& b) {
        if (a.has_value() != b.has_value()) return false;
        return !a || (a->west == b->west && a->east == b->east && a->south == b->south && a->north == b->north && a->lowest == b->lowest);
    }

    LuaSectionSource source_;
    bool omitObjects_ = false;
    bool needsGround_ = false;
    mutable std::mutex mutex_;
    mutable bool ran_ = false;
    mutable std::optional<MapData::TerrainGround> ranGround_;
    mutable LuaSectionOutput output_;
    mutable std::optional<Diagnostic> failure_;
};

} // namespace

PreparedScriptSection PrepareLuaScriptSection(const LuaSectionSource& source, const ScriptSectionRequest& request) {
    PreparedScriptSection prepared;
    LuaSectionOutput output;
    if (auto why = Call(source, Input(source, "prepare", request.luaTarget, request.omitObjects), output)) {
        prepared.diagnostics.push_back(Failure(source, std::move(*why)));
        return prepared;
    }
    prepared.diagnostics = std::move(output.diagnostics);
    prepared.omittedObjects = output.omittedObjects;
    if (!output.section) return prepared;
    prepared.needsTerrainGround = output.needsTerrainGround;
    prepared.instance = std::make_shared<const LuaSection>(source, request.omitObjects, output.needsTerrainGround);
    return prepared;
}

ScriptSectionUse LuaScriptSectionUse(const LuaSectionSource& source) {
    ScriptSectionUse use{source.pluginId, nullptr, source.sectionId, nullptr};
    std::vector<std::optional<std::vector<std::byte>>> none;
    auto prepared = PrepareLuaScriptSection(source, ScriptSectionRequest{none, false, false});
    // 准备就失败时也给一个实例，让写出时把原因报出来（测试里不至于静默少一段）。
    const bool failed = std::any_of(prepared.diagnostics.begin(), prepared.diagnostics.end(),
        [](const Diagnostic& diagnostic) { return diagnostic.code == "PLUGIN_SCRIPT_SECTION_FAILED"; });
    if (failed)
        use.instance = std::make_shared<const LuaSection>(source, false, true);
    else
        use.instance = std::move(prepared.instance);
    return use;
}

} // namespace War3Map::Script::detail
