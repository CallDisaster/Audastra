// 清单 contributes 的解析与校验：只认接口 1.0 的贡献键，字段严格，路径不能越出插件目录或插件的成员目录。
#include "ContributionsJson.h"

#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/Plugins/OwnedMembers.h"
#include "War3MapCore/Plugins/PluginManifest.h"
#include "War3MapCore/Script/ScriptSectionCache.h"

#include <algorithm>
#include <array>
#include <optional>
#include <set>

namespace War3Map::Plugins {
namespace {
using Json = nlohmann::json;
using Output = Result<PluginContributions>;

constexpr std::size_t kDefaultOwnedMemberBytes = 1024 * 1024;
constexpr std::size_t kMaxOwnedMemberBytes = 16 * 1024 * 1024;
constexpr std::size_t kMaxItems = 256;

// 清单 schema 里贡献键的固定顺序；Keys() 和未知键检查都用它。
constexpr std::array<std::string_view, 14> kKeys{"ownedMembers", "settings", "mapSettings", "commands", "mcpTools",
    "saveValidators", "scriptSections", "uiLibraries", "strings", "skills", "renderBackends", "assetChecks", "nativeTools",
    "lightingProviders"};
constexpr std::array<std::string_view, 1> kAssetConditions{kAssetConditionGeosetOverGameLimit};

struct Failure {
    std::string message;
};

Output Fail(std::string message) {
    return Output::Failure("Plugins", "PLUGIN_MANIFEST_CONTRIBUTES", "contributes：" + std::move(message));
}

std::string Lower(std::string text) {
    for (auto& c : text) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return text;
}

// 成员路径的比较键：小写、斜杠统一，和 OwnedMemberKey 的规则相同（这里只比较插件自己目录下的相对路径）。
std::string MemberKey(std::string text) {
    std::replace(text.begin(), text.end(), '/', '\\');
    return Lower(std::move(text));
}

bool LocalId(std::string_view text) {
    if (text.empty() || text.size() > 48 || text.front() < 'a' || text.front() > 'z') return false;
    return std::all_of(text.begin(), text.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-'; });
}

bool LuaName(std::string_view text) {
    if (text.empty() || text.size() > 64 || (text.front() >= '0' && text.front() <= '9')) return false;
    return std::all_of(text.begin(), text.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; });
}

bool ToolName(std::string_view text, std::string_view pluginId) {
    if (text.size() > 64 || !text.starts_with(std::string(pluginId) + "_") || text.size() == pluginId.size() + 1) return false;
    return std::all_of(text.begin(), text.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'; });
}

// 逐项读一个对象：只许列出的字段，缺必填字段或类型不对时给出原因。
class Fields {
public:
    Fields(const Json& object, std::string where) : object_(object), where_(std::move(where)) {}
    template <std::size_t N>
    [[nodiscard]] std::optional<Failure> Only(const std::array<std::string_view, N>& allowed) const {
        if (!object_.is_object()) return Failure{where_ + " 必须是对象。"};
        for (auto item = object_.begin(); item != object_.end(); ++item)
            if (std::find(allowed.begin(), allowed.end(), item.key()) == allowed.end())
                return Failure{where_ + " 有不认识的字段“" + item.key() + "”。"};
        return std::nullopt;
    }
    [[nodiscard]] std::optional<std::string> Text(std::string_view key, std::size_t maxBytes = 1024) const {
        const auto found = object_.find(std::string(key));
        if (found == object_.end() || !found->is_string()) return std::nullopt;
        auto text = found->get<std::string>();
        if (text.empty() || text.size() > maxBytes) return std::nullopt;
        return text;
    }
    [[nodiscard]] bool Has(std::string_view key) const { return object_.contains(std::string(key)); }
    [[nodiscard]] const Json& Get(std::string_view key) const { return object_.at(std::string(key)); }
    [[nodiscard]] const std::string& Where() const { return where_; }

private:
    const Json& object_;
    std::string where_;
};

std::string Item(std::string_view key, std::size_t index) { return std::string(key) + "[" + std::to_string(index) + "]"; }

// 数组型贡献：每项一个对象，局部 id（若有）在本数组内唯一。
template <typename Parse>
std::optional<Failure> EachItem(const Json& list, std::string_view key, Parse parse) {
    if (!list.is_array()) return Failure{std::string(key) + " 必须是数组。"};
    if (list.size() > kMaxItems) return Failure{std::string(key) + " 超过 " + std::to_string(kMaxItems) + " 项。"};
    for (std::size_t index = 0; index < list.size(); ++index)
        if (auto failure = parse(Fields(list[index], Item(key, index)))) return failure;
    return std::nullopt;
}

std::optional<Failure> Unique(std::set<std::string>& seen, const std::string& value, const std::string& where, std::string_view what) {
    if (!seen.insert(value).second) return Failure{where + " 的 " + std::string(what) + "“" + value + "”重复。"};
    return std::nullopt;
}

std::optional<std::string> PluginFile(const Fields& fields, std::string_view key) {
    auto path = fields.Text(key, 260);
    if (!path || !IO::IsSafeManifestRelativePath(*path)) return std::nullopt;
    return path;
}

} // namespace

bool PluginContributions::Empty() const noexcept {
    return ownedMembers.empty() && settings.empty() && mapSettings.empty() && commands.empty() && mcpTools.empty()
        && saveValidators.empty() && scriptSections.empty() && uiLibraries.empty() && strings.empty() && skills.empty()
        && renderBackends.empty() && assetChecks.empty() && nativeTools.empty() && lightingProviders.empty();
}

bool PluginContributions::NeedsLua() const noexcept {
    return !commands.empty() || !mcpTools.empty() || !saveValidators.empty() || !scriptSections.empty();
}

std::vector<std::string> PluginContributions::Keys() const {
    const std::array<bool, kKeys.size()> present{!ownedMembers.empty(), !settings.empty(), !mapSettings.empty(),
        !commands.empty(), !mcpTools.empty(), !saveValidators.empty(), !scriptSections.empty(), !uiLibraries.empty(),
        !strings.empty(), !skills.empty(), !renderBackends.empty(), !assetChecks.empty(), !nativeTools.empty(),
        !lightingProviders.empty()};
    std::vector<std::string> keys;
    for (std::size_t index = 0; index < kKeys.size(); ++index)
        if (present[index]) keys.emplace_back(kKeys[index]);
    return keys;
}

namespace Detail {

bool IsLuaHandlerName(std::string_view text) { return LuaName(text); }

Result<PluginContributions> ParseContributions(const Json& contributes, std::string_view pluginId, bool hasLua) {
    if (!contributes.is_object()) return Fail("必须是对象。");
    for (auto item = contributes.begin(); item != contributes.end(); ++item)
        if (std::find(kKeys.begin(), kKeys.end(), item.key()) == kKeys.end()) return Fail("不认识的贡献“" + item.key() + "”。");
    PluginContributions output;
    std::optional<Failure> failure;
    std::set<std::string> memberKeys;  // 自有成员（含地图设置成员）的比较键，脚本段输入要引用它们
    const auto get = [&](std::string_view key) -> const Json* {
        const auto found = contributes.find(std::string(key));
        return found == contributes.end() ? nullptr : &*found;
    };
    const auto addMember = [&](const std::string& path, const std::string& where) -> std::optional<Failure> {
        if (!IO::IsSafeManifestRelativePath(path)) return Failure{where + " 的成员路径必须是插件成员目录内的相对路径。"};
        const auto key = MemberKey(path);
        if (key == MemberKey(std::string(kScriptSectionCacheFileName)))
            return Failure{where + " 不能使用编辑器的脚本段缓存成员 " + std::string(kScriptSectionCacheFileName) + "。"};
        if (!memberKeys.insert(key).second) return Failure{where + " 的成员“" + path + "”重复。"};
        return std::nullopt;
    };

    if (const auto* list = get("ownedMembers")) {
        std::set<std::string> ids;
        failure = EachItem(*list, "ownedMembers", [&](const Fields& fields) -> std::optional<Failure> {
            static constexpr std::array<std::string_view, 4> kFields{"id", "path", "format", "maxBytes"};
            if (auto bad = fields.Only(kFields)) return bad;
            OwnedMemberDecl decl;
            const auto id = fields.Text("id", 48);
            const auto path = fields.Text("path", 260);
            if (!id || !LocalId(*id) || !path) return Failure{fields.Where() + " 需要 id（小写字母开头）和 path。"};
            if (auto bad = Unique(ids, *id, fields.Where(), "id")) return bad;
            if (auto bad = addMember(*path, fields.Where())) return bad;
            decl.id = *id;
            decl.path = *path;
            decl.maxBytes = kDefaultOwnedMemberBytes;
            if (fields.Has("maxBytes")) {
                const auto& bytes = fields.Get("maxBytes");
                if (!bytes.is_number_unsigned() || bytes.get<std::uint64_t>() == 0 || bytes.get<std::uint64_t>() > kMaxOwnedMemberBytes)
                    return Failure{fields.Where() + " 的 maxBytes 必须在 1 到 " + std::to_string(kMaxOwnedMemberBytes) + " 之间。"};
                decl.maxBytes = static_cast<std::size_t>(bytes.get<std::uint64_t>());
            }
            if (fields.Has("format")) {
                const auto format = fields.Text("format", 16);
                if (format == "json") decl.format = OwnedMemberDecl::Format::Json;
                else if (format == "ini") decl.format = OwnedMemberDecl::Format::Ini;
                else if (format == "opaque") decl.format = OwnedMemberDecl::Format::Opaque;
                else return Failure{fields.Where() + " 的 format 只能是 json、ini 或 opaque。"};
            }
            output.ownedMembers.push_back(std::move(decl));
            return std::nullopt;
        });
        if (failure) return Fail(failure->message);
    }

    if (const auto* object = get("settings")) {
        const Fields fields(*object, "settings");
        static constexpr std::array<std::string_view, 1> kFields{"schema"};
        if (auto bad = fields.Only(kFields)) return Fail(bad->message);
        const auto schema = PluginFile(fields, "schema");
        if (!schema) return Fail("settings 需要插件目录内的 schema 文件。");
        output.settings.push_back({*schema});
    }

    if (const auto* object = get("mapSettings")) {
        const Fields fields(*object, "mapSettings");
        static constexpr std::array<std::string_view, 4> kFields{"schema", "member", "title", "legacyMember"};
        if (auto bad = fields.Only(kFields)) return Fail(bad->message);
        const auto schema = PluginFile(fields, "schema");
        const auto title = fields.Text("title", 64);
        if (!schema || !title) return Fail("mapSettings 需要插件目录内的 schema 文件和不超过 64 字节的 title。");
        std::string member = "settings.json", legacyMember;
        if (fields.Has("legacyMember")) {
            // 旧成员是归档内完整路径；是否列在 legacy.members、插件是否在安装目录，由清单和目录扫描核对。
            const auto declared = fields.Text("legacyMember", 260);
            if (!declared || fields.Has("member")) return Fail("mapSettings 的 legacyMember 必须是非空字符串，并且不能和 member 同时写。");
            legacyMember = *declared;
            member.clear();
        } else if (fields.Has("member")) {
            const auto declared = fields.Text("member", 260);
            if (!declared) return Fail("mapSettings 的 member 必须是非空字符串。");
            member = *declared;
        }
        if (!member.empty())
            if (auto bad = addMember(member, "mapSettings")) return Fail(bad->message);
        output.mapSettings.push_back({*schema, member, *title, legacyMember});
    }
    // 编辑器替插件登记地图设置和脚本段缓存时用这两个 id；清单也用的话后登记的会失败，插件的脚本段就不生效了。
    const auto reserved = [&](std::string_view id, const char* key) -> std::optional<Failure> {
        const bool taken = get(key) && std::any_of(output.ownedMembers.begin(), output.ownedMembers.end(),
            [&](const OwnedMemberDecl& decl) { return decl.id == id; });
        if (!taken) return std::nullopt;
        return Failure{"ownedMembers 的 id“" + std::string(id) + "”是编辑器给 " + key + " 用的，请换一个。"};
    };
    if (auto bad = reserved(kMapSettingsOwnedId, "mapSettings")) return Fail(bad->message);
    if (auto bad = reserved(kScriptSectionCacheOwnedId, "scriptSections")) return Fail(bad->message);

    const auto handler = [&](const Fields& fields, std::string& out) -> std::optional<Failure> {
        const auto name = fields.Text("handler", 64);
        if (!name || !LuaName(*name)) return Failure{fields.Where() + " 需要 handler（Lua 函数名）。"};
        out = *name;
        return std::nullopt;
    };

    if (const auto* list = get("commands")) {
        std::set<std::string> ids;
        failure = EachItem(*list, "commands", [&](const Fields& fields) -> std::optional<Failure> {
            static constexpr std::array<std::string_view, 3> kFields{"id", "title", "handler"};
            if (auto bad = fields.Only(kFields)) return bad;
            CommandDecl decl;
            const auto id = fields.Text("id", 48);
            const auto title = fields.Text("title", 128);
            if (!id || !LocalId(*id) || !title) return Failure{fields.Where() + " 需要 id（小写字母开头）和 title。"};
            if (auto bad = Unique(ids, *id, fields.Where(), "id")) return bad;
            if (auto bad = handler(fields, decl.handler)) return bad;
            decl.id = *id;
            decl.title = *title;
            output.commands.push_back(std::move(decl));
            return std::nullopt;
        });
        if (failure) return Fail(failure->message);
    }

    if (const auto* list = get("mcpTools")) {
        std::set<std::string> names;
        failure = EachItem(*list, "mcpTools", [&](const Fields& fields) -> std::optional<Failure> {
            static constexpr std::array<std::string_view, 5> kFields{"name", "description", "inputSchema", "permission", "handler"};
            if (auto bad = fields.Only(kFields)) return bad;
            McpToolDecl decl;
            const auto name = fields.Text("name", 64);
            if (!name || !ToolName(*name, pluginId))
                return Failure{fields.Where() + " 的 name 必须以“" + std::string(pluginId) + "_”开头，只用小写字母、数字和下划线。"};
            if (auto bad = Unique(names, *name, fields.Where(), "name")) return bad;
            const auto description = fields.Text("description", 1024);
            const auto schema = PluginFile(fields, "inputSchema");
            if (!description || !schema) return Failure{fields.Where() + " 需要 description 和插件目录内的 inputSchema 文件。"};
            const auto permission = fields.Text("permission", 16);
            if (permission == "query") decl.tier = PluginPermission::MapRead;
            else if (permission == "edit") decl.tier = PluginPermission::MapEdit;
            else return Failure{fields.Where() + " 的 permission 只能是 query 或 edit。"};
            if (auto bad = handler(fields, decl.handler)) return bad;
            decl.name = *name;
            decl.description = *description;
            decl.inputSchema = *schema;
            output.mcpTools.push_back(std::move(decl));
            return std::nullopt;
        });
        if (failure) return Fail(failure->message);
    }

    if (const auto* list = get("saveValidators")) {
        std::set<std::string> ids;
        failure = EachItem(*list, "saveValidators", [&](const Fields& fields) -> std::optional<Failure> {
            static constexpr std::array<std::string_view, 2> kFields{"id", "handler"};
            if (auto bad = fields.Only(kFields)) return bad;
            SaveValidatorDecl decl;
            const auto id = fields.Text("id", 48);
            if (!id || !LocalId(*id)) return Failure{fields.Where() + " 需要 id（小写字母开头）。"};
            if (auto bad = Unique(ids, *id, fields.Where(), "id")) return bad;
            if (auto bad = handler(fields, decl.handler)) return bad;
            decl.id = *id;
            output.saveValidators.push_back(std::move(decl));
            return std::nullopt;
        });
        if (failure) return Fail(failure->message);
    }

    if (const auto* list = get("scriptSections")) {
        std::set<std::string> ids;
        failure = EachItem(*list, "scriptSections", [&](const Fields& fields) -> std::optional<Failure> {
            static constexpr std::array<std::string_view, 3> kFields{"id", "inputs", "handler"};
            if (auto bad = fields.Only(kFields)) return bad;
            ScriptSectionDecl decl;
            const auto id = fields.Text("id", 48);
            if (!id || !LocalId(*id)) return Failure{fields.Where() + " 需要 id（小写字母开头）。"};
            if (auto bad = Unique(ids, *id, fields.Where(), "id")) return bad;
            if (auto bad = handler(fields, decl.handler)) return bad;
            if (!fields.Has("inputs") || !fields.Get("inputs").is_array())
                return Failure{fields.Where() + " 需要 inputs 数组。"};
            std::set<std::string> seen;
            bool ownInput = false;
            for (const auto& input : fields.Get("inputs")) {
                if (!input.is_string()) return Failure{fields.Where() + " 的 inputs 只能是字符串。"};
                const auto name = input.get<std::string>();
                const bool terrain = name == Script::kTerrainGroundInput;
                if (!terrain && !memberKeys.contains(MemberKey(name)))
                    return Failure{fields.Where() + " 的输入“" + name + "”既不是本插件声明的成员，也不是 "
                        + std::string(Script::kTerrainGroundInput) + "。"};
                ownInput = ownInput || !terrain;
                if (!seen.insert(MemberKey(name)).second) return Failure{fields.Where() + " 的输入“" + name + "”重复。"};
                decl.inputs.push_back(name);
            }
            // 插件不在时靠“有段就有它的成员”找缓存；不依赖任何自有成员的段没有这个保证。
            if (!ownInput) return Failure{fields.Where() + " 至少要依赖一个本插件的成员。"};
            decl.id = *id;
            output.scriptSections.push_back(std::move(decl));
            return std::nullopt;
        });
        if (failure) return Fail(failure->message);
    }

    if (const auto* list = get("uiLibraries")) {
        std::set<std::string> ids;
        failure = EachItem(*list, "uiLibraries", [&](const Fields& fields) -> std::optional<Failure> {
            static constexpr std::array<std::string_view, 2> kFields{"id", "path"};
            if (auto bad = fields.Only(kFields)) return bad;
            const auto id = fields.Text("id", 48);
            const auto path = PluginFile(fields, "path");
            if (!id || !LocalId(*id) || !path) return Failure{fields.Where() + " 需要 id 和插件目录内的 path。"};
            if (auto bad = Unique(ids, *id, fields.Where(), "id")) return bad;
            output.uiLibraries.push_back({*id, *path});
            return std::nullopt;
        });
        if (failure) return Fail(failure->message);
    }

    for (const auto key : {std::string_view("strings"), std::string_view("skills"), std::string_view("nativeTools")}) {
        const auto* list = get(key);
        if (!list) continue;
        auto& out = key == "strings" ? output.strings : key == "skills" ? output.skills : output.nativeTools;
        std::set<std::string> paths;
        failure = EachItem(*list, key, [&](const Fields& fields) -> std::optional<Failure> {
            static constexpr std::array<std::string_view, 1> kFields{"path"};
            if (auto bad = fields.Only(kFields)) return bad;
            const auto path = PluginFile(fields, "path");
            if (!path) return Failure{fields.Where() + " 需要插件目录内的 path。"};
            if (auto bad = Unique(paths, MemberKey(*path), fields.Where(), "path")) return bad;
            out.push_back({*path});
            return std::nullopt;
        });
        if (failure) return Fail(failure->message);
    }

    if (const auto* list = get("renderBackends")) {
        std::set<std::string> ids;
        failure = EachItem(*list, "renderBackends", [&](const Fields& fields) -> std::optional<Failure> {
            static constexpr std::array<std::string_view, 3> kFields{"id", "dll", "abi"};
            if (auto bad = fields.Only(kFields)) return bad;
            const auto id = fields.Text("id", 48);
            const auto dll = PluginFile(fields, "dll");
            const auto abi = fields.Text("abi", 32);
            if (!id || !LocalId(*id) || !dll || !Lower(*dll).ends_with(".dll"))
                return Failure{fields.Where() + " 需要 id 和插件目录内的 dll 文件。"};
            if (abi != "War3RenderV2") return Failure{fields.Where() + " 的 abi 目前只能是 War3RenderV2。"};
            if (auto bad = Unique(ids, *id, fields.Where(), "id")) return bad;
            output.renderBackends.push_back({*id, *dll, *abi});
            return std::nullopt;
        });
        if (failure) return Fail(failure->message);
    }

    if (const auto* list = get("lightingProviders")) {
        std::set<std::string> ids;
        failure = EachItem(*list, "lightingProviders", [&](const Fields& fields) -> std::optional<Failure> {
            static constexpr std::array<std::string_view, 3> kFields{"id", "dll", "abi"};
            if (auto bad = fields.Only(kFields)) return bad;
            const auto id = fields.Text("id", 48);
            const auto dll = PluginFile(fields, "dll");
            const auto abi = fields.Text("abi", 32);
            if (!id || !LocalId(*id) || !dll || !Lower(*dll).ends_with(".dll"))
                return Failure{fields.Where() + " 需要 id 和插件目录内的 dll 文件。"};
            if (abi != "AudastraLightingV1") return Failure{fields.Where() + " 的 abi 目前只能是 AudastraLightingV1。"};
            if (auto bad = Unique(ids, *id, fields.Where(), "id")) return bad;
            output.lightingProviders.push_back({*id, *dll, *abi});
            return std::nullopt;
        });
        if (failure) return Fail(failure->message);
    }

    if (const auto* list = get("assetChecks")) {
        std::set<std::string> codes;
        std::string prefix(pluginId);
        for (auto& c : prefix) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        prefix += '_';
        failure = EachItem(*list, "assetChecks", [&](const Fields& fields) -> std::optional<Failure> {
            static constexpr std::array<std::string_view, 4> kFields{"condition", "severity", "code", "message"};
            if (auto bad = fields.Only(kFields)) return bad;
            const auto condition = fields.Text("condition", 64);
            if (!condition || std::find(kAssetConditions.begin(), kAssetConditions.end(), *condition) == kAssetConditions.end())
                return Failure{fields.Where() + " 的 condition 只能是 " + std::string(kAssetConditionGeosetOverGameLimit) + "。"};
            const auto severity = fields.Has("severity") ? fields.Text("severity", 16) : std::optional<std::string>("info");
            if (!severity || (*severity != "info" && *severity != "warning"))
                return Failure{fields.Where() + " 的 severity 只能是 info 或 warning。"};
            const auto code = fields.Text("code", 64);
            if (!code || !code->starts_with(prefix) || code->size() == prefix.size()
                || !std::all_of(code->begin(), code->end(), [](char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }))
                return Failure{fields.Where() + " 的 code 要以 " + prefix + " 开头，只用大写字母、数字和下划线。"};
            const auto message = fields.Text("message", 512);
            if (!message) return Failure{fields.Where() + " 需要 message（不超过 512 字节）。"};
            if (auto bad = Unique(codes, *code, fields.Where(), "code")) return bad;
            output.assetChecks.push_back({*condition, *code, *message, *severity == "warning"});
            return std::nullopt;
        });
        if (failure) return Fail(failure->message);
    }

    if (output.NeedsLua() && !hasLua)
        return Fail("命令、MCP 工具、保存检查和脚本段的处理函数写在 Lua 里，清单需要声明 runtimes.lua。");
    return Output::Success(std::move(output));
}

} // namespace Detail
} // namespace War3Map::Plugins
