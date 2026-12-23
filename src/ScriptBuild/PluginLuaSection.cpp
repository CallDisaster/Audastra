#include "PluginLuaSection.h"

#include "LuaSectionOutput.h"
#include "War3MapCore/Plugins/OwnedMembers.h"
#include "War3MapCore/Plugins/PluginDiagnostics.h"
#include "War3MapCore/Plugins/PluginMapSettings.h"
#include "War3MapCore/Script/ScriptSectionCache.h"
#include "War3MapCore/Text/SourceEncoding.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace War3Map::Script::detail {
namespace {

using Json = nlohmann::json;
using Package = std::shared_ptr<const Plugins::PluginSavePackage>;

struct SectionInfo {
    Package package;
    std::string id, handler;
    std::vector<std::string> members;  // 清单里写的相对路径，与 ScriptSection::inputs 一一对应
};

Diagnostic Failure(const SectionInfo& info, const std::string& message) {
    const auto& id = info.package->manifest.id;
    return {DiagnosticSeverity::Error, "Script.Sections", "PLUGIN_SCRIPT_SECTION_FAILED",
        Plugins::PluginMention(id) + "的脚本段“" + info.id + "”没有生成出来：" + message
            + "这次没有保存。可以先改回这个插件的设置，或者在“设置 → 插件”里停用它、重开编辑器再保存。",
        std::nullopt};
}

std::string_view Trimmed(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) text.remove_suffix(1);
    return text;
}

// 取一个 JASS 标识符，去掉它和后面的空白；不是标识符时返回空。
std::string_view TakeWord(std::string_view& text) {
    std::size_t size = 0;
    while (size < text.size() && (std::isalnum(static_cast<unsigned char>(text[size])) || text[size] == '_')) ++size;
    const auto word = text.substr(0, size);
    text = Trimmed(text.substr(size));
    return word;
}

bool OwnName(std::string_view name, std::string_view pluginId) {
    if (name.size() <= pluginId.size() + 1 || name[pluginId.size()] != '_') return false;
    return std::equal(pluginId.begin(), pluginId.end(), name.begin(),
        [](char a, char b) { return a == static_cast<char>(std::tolower(static_cast<unsigned char>(b))); });
}

// 名字是整张图共用的：第三方插件声明的全局变量和函数必须带自己的前缀，不会和作者或别的插件重名。
// 声明块由编辑器写，段里不能自己开或关 globals，也不能写预处理命令。
std::optional<std::string> CheckLines(const LuaSectionOutput& output, std::string_view pluginId) {
    std::size_t bytes = 0;
    for (std::size_t index = 0; index < kScriptAnchorCount; ++index) {
        const auto anchor = static_cast<ScriptAnchor>(index);
        std::string joined;
        for (const auto& line : output.lines[index]) {
            bytes += line.size() + 1;
            if (!Text::IsUtf8(line)) return "有一行不是 UTF-8。";
            joined += line + '\n';
        }
        // 合起来看：注释可以跨行，命令前面也可以有注释。
        if (const auto command = PreprocessorCommandIn(joined)) return "不能写预处理命令：" + *command + "。";
        for (const auto& line : output.lines[index]) {
            auto rest = Trimmed(line);
            if (rest.empty() || rest.starts_with("//")) continue;
            auto word = TakeWord(rest);
            if (word == "globals" || word == "endglobals") return "不能自己写 globals 或 endglobals。";
            if (anchor == ScriptAnchor::Globals) {
                if (word == "constant" || word == "private" || word == "public") word = TakeWord(rest);
                word = TakeWord(rest);
                if (word == "array") word = TakeWord(rest);
                if (!OwnName(word, pluginId))
                    return "全局变量“" + std::string(word) + "”的名字要以 " + std::string(pluginId) + "_ 开头。";
            } else if (anchor == ScriptAnchor::Functions) {
                if (word == "constant") word = TakeWord(rest);
                if (word == "native" || word == "type") return "不能声明 native 或 type。";
                if (word != "function") continue;
                word = TakeWord(rest);
                if (!OwnName(word, pluginId))
                    return "函数“" + std::string(word) + "”的名字要以 " + std::string(pluginId) + "_ 开头。";
            } else if (word == "function" || word == "endfunction") {
                return "main 里不能写函数声明。";
            }
        }
    }
    if (bytes > kPluginSectionMaxBytes) return "内容超过 256 KiB。";
    return std::nullopt;
}

// 成员的内容：UTF-8 文本照给，其余给十六进制。
Json MemberValue(const std::optional<std::vector<std::byte>>& bytes) {
    if (!bytes) return nullptr;
    std::string text(reinterpret_cast<const char*>(bytes->data()), bytes->size());
    if (Text::IsUtf8(text) && text.find('\0') == std::string::npos) return text;
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string hex;
    hex.reserve(text.size() * 2);
    for (const unsigned char c : text) { hex.push_back(kDigits[c >> 4]); hex.push_back(kDigits[c & 15]); }
    return Json{{"hex", std::move(hex)}};
}

// 地图设置成员按插件自己的描述读成值，和 audastra.map_settings.get() 得到的一样；没有这个成员时只有 always 字段。
std::optional<std::string> AddSettings(const SectionInfo& info, const ScriptSectionRequest& request, Json& input) {
    const auto& manifest = info.package->manifest;
    if (manifest.contributes.mapSettings.empty()) return std::nullopt;
    const auto& decl = manifest.contributes.mapSettings.front();
    const auto member = Plugins::OwnedMemberKey(decl.member);
    const auto found = std::find_if(info.members.begin(), info.members.end(),
        [&](const std::string& name) { return Plugins::OwnedMemberKey(name) == member; });
    if (found == info.members.end()) return std::nullopt;
    const auto file = info.package->files.find(decl.schema);
    if (file == info.package->files.end()) return "插件目录里没有 " + decl.schema + "。";
    const auto schema = Plugins::ParsePluginMapSettingsSchema(manifest.id, file->second, false);
    if (!schema.Succeeded() || !schema.value) return schema.diagnostics.front().message;
    const auto& bytes = request.members[static_cast<std::size_t>(found - info.members.begin())];
    std::string value = Plugins::EmptyMapSettingsValue(*schema.value);
    if (bytes) {
        auto parsed = Plugins::ParseMapSettingsMember(*schema.value, *bytes);
        if (!parsed.Succeeded() || !parsed.value) return parsed.diagnostics.front().message;
        value = std::move(*parsed.value);
    }
    input["settings"] = Json::parse(value, nullptr, false);
    return std::nullopt;
}

std::optional<std::string> Call(const SectionInfo& info, const Json& input, LuaSectionOutput& output) {
    const auto& manifest = info.package->manifest;
    const auto result = Plugins::CallPluginSaveLuaTwice(*info.package, info.handler, input.dump());
    if (!result.Succeeded() || !result.value) {
        std::string why;
        for (const auto& diagnostic : result.diagnostics) why += diagnostic.message;
        return why.empty() ? std::string("Lua 没有返回结果。") : why;
    }
    if (*result.value == "null" || *result.value == "{}") return std::nullopt;  // 没有返回值：这次什么都不写
    if (auto why = ReadLuaSectionOutput(manifest.id, *result.value, output)) return "Lua 的结果读不懂（" + *why + "）。";
    return CheckLines(output, manifest.id);
}

bool HasLines(const LuaSectionOutput& output) {
    return std::any_of(output.lines.begin(), output.lines.end(), [](const auto& lines) { return !lines.empty(); });
}

class PluginSection final : public ScriptSectionInstance {
public:
    PluginSection(SectionInfo info, Json input, std::optional<LuaSectionOutput> ready)
        : info_(std::move(info)), input_(std::move(input)), ready_(std::move(ready)) {}

    void Emit(ScriptAnchor anchor, ScriptSectionWriter& out) const override {
        // 不要地形的段在准备时就跑完了；要地形的等第一次写出（这时才有地面），地面没变就沿用上次的结果。
        std::lock_guard lock(mutex_);
        const LuaSectionOutput* output = ready_ ? &*ready_ : nullptr;
        if (!output) {
            Json ground;
            if (const auto& terrain = out.TerrainGround())
                ground = {{"west", terrain->west}, {"east", terrain->east}, {"south", terrain->south}, {"north", terrain->north},
                    {"lowest", terrain->lowest}};
            if (!ran_ || ground != ranGround_) {
                ran_ = true;
                ranGround_ = ground;
                late_ = {};
                failure_.reset();
                auto input = input_;
                input["terrain"] = std::move(ground);
                if (const auto why = Call(info_, input, late_)) {
                    failure_ = Failure(info_, *why);
                    late_ = {};
                }
            }
            output = &late_;
            // 问题只在每次生成都会写到的锚点报一次。
            if (anchor == ScriptAnchor::Functions) {
                if (failure_) out.Report(*failure_);
                for (const auto& diagnostic : late_.diagnostics) out.Report(diagnostic);
            }
        }
        for (const auto& check : output->checks)
            if (check.anchor == anchor && out.WrittenText().find(check.contains) != std::string_view::npos) out.Report(check.diagnostic);
        for (const auto& line : output->lines[static_cast<std::size_t>(anchor)]) out.Line(line);
    }

private:
    SectionInfo info_;
    Json input_;
    std::optional<LuaSectionOutput> ready_;
    mutable std::mutex mutex_;
    mutable bool ran_ = false;
    mutable Json ranGround_;
    mutable LuaSectionOutput late_;
    mutable std::optional<Diagnostic> failure_;
};

PreparedScriptSection Prepare(const SectionInfo& info, bool terrain, const ScriptSectionRequest& request) {
    PreparedScriptSection prepared;
    // 地图里还没有这个插件的数据：不调用，也就不会往每张图里写东西。
    if (std::none_of(request.members.begin(), request.members.end(), [](const auto& bytes) { return bytes.has_value(); })) return prepared;
    Json input{{"section", info.id}, {"target", request.luaTarget ? "lua" : "jass"}, {"testCopy", request.omitObjects},
        {"inputs", Json::object()}, {"terrain", nullptr}};
    for (std::size_t index = 0; index < info.members.size(); ++index)
        input["inputs"][info.members[index]] = MemberValue(request.members[index]);
    if (const auto why = AddSettings(info, request, input)) {
        prepared.diagnostics.push_back(Failure(info, *why));
        return prepared;
    }
    // Lua 地图不会走到写出那一步，在这里就要知道这一段有没有内容（有内容时编辑器拒绝保存）。
    if (terrain && !request.luaTarget) {
        prepared.needsTerrainGround = true;
        prepared.instance = std::make_shared<const PluginSection>(info, std::move(input), std::nullopt);
        return prepared;
    }
    LuaSectionOutput output;
    if (const auto why = Call(info, input, output)) {
        prepared.diagnostics.push_back(Failure(info, *why));
        return prepared;
    }
    prepared.diagnostics = output.diagnostics;
    if (HasLines(output)) prepared.instance = std::make_shared<const PluginSection>(info, std::move(input), std::move(output));
    return prepared;
}

} // namespace

ScriptSection PluginLuaSection(std::shared_ptr<const Plugins::PluginSavePackage> package, const Plugins::ScriptSectionDecl& decl) {
    ScriptSection section;
    const auto& manifest = package->manifest;
    section.pluginId = manifest.id;
    section.id = decl.id;
    section.pluginVersion = Plugins::FormatPluginVersion(manifest.version);
    bool terrain = false;
    SectionInfo info{std::move(package), decl.id, decl.handler, {}};
    for (const auto& input : decl.inputs) {
        if (input == kTerrainGroundInput) {
            terrain = true;
            continue;
        }
        section.inputs.push_back(Plugins::PluginMemberPrefix(section.pluginId) + input);
        info.members.push_back(input);
    }
    section.prepare = [info = std::move(info), terrain](const ScriptSectionRequest& request) { return Prepare(info, terrain, request); };
    return section;
}

} // namespace War3Map::Script::detail
