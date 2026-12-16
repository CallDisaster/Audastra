// 插件清单解析与校验：字段严格、路径不能越出插件目录、id 不与编辑器已有前缀重名。
#include "War3MapCore/Plugins/PluginManifest.h"
#include "War3MapCore/Plugins/OwnedMembers.h"
#include "War3MapCore/Plugins/PluginConsent.h"
#include "War3MapCore/Plugins/ServiceTable.h"

#include "ContributionsJson.h"

#include "War3MapCore/IO/FileBytes.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>

namespace War3Map::Plugins {
namespace {
using Json = nlohmann::json;
using Output = Result<PluginManifest>;

constexpr std::string_view kSubsystem = "Plugins";

// 编辑器已经用作命令、MCP 工具、设置分组或地图成员目录的前缀，以及容易和游戏/工具链混淆的名字。
constexpr std::array<std::string_view, 58> kReservedIds{
    "agent", "ai", "archive", "asset", "assets", "audastra", "blizzard", "campaign", "code", "core",
    "doodad", "dz", "edit", "editor", "external", "feedback", "forge", "game", "hlua", "import",
    "imports", "japi", "jass", "kkwe", "lni", "lua", "manager", "map", "mcp", "minimap",
    "module", "navigation", "object", "objects", "placement", "plugin", "plugins", "project", "region", "runtime",
    "save", "script", "search", "settings", "shell", "slk", "sound", "sounds", "terrain", "test",
    "trigger", "triggers", "ui", "update", "variable", "variables", "world", "ydwe"};
static_assert(std::is_sorted(kReservedIds.begin(), kReservedIds.end()), "保留名按字典序排列，供二分查找");

Output Fail(std::string code, std::string message) {
    return Output::Failure(std::string(kSubsystem), std::move(code), std::move(message));
}

bool IsDigit(char c) { return c >= '0' && c <= '9'; }

std::optional<std::string> StringField(const Json& object, std::string_view key) {
    const auto found = object.find(std::string(key));
    if (found == object.end() || !found->is_string()) return std::nullopt;
    return found->get<std::string>();
}

bool HasField(const Json& object, std::string_view key) { return object.contains(std::string(key)); }

// 只允许列出的字段；其余字段名拼错时直接报错。
std::optional<std::string> UnknownField(const Json& object, std::span<const std::string_view> allowed) {
    for (auto item = object.begin(); item != object.end(); ++item)
        if (std::find(allowed.begin(), allowed.end(), item.key()) == allowed.end()) return item.key();
    return std::nullopt;
}

std::optional<std::vector<std::string>> StringArray(const Json& value) {
    if (!value.is_array()) return std::nullopt;
    std::vector<std::string> output;
    for (const auto& item : value) {
        if (!item.is_string()) return std::nullopt;
        output.push_back(item.get<std::string>());
    }
    return output;
}
} // namespace

std::optional<PluginVersion> ParsePluginVersion(std::string_view text) {
    PluginVersion version;
    std::array<std::uint32_t*, 3> parts{&version.major, &version.minor, &version.patch};
    std::size_t index = 0, start = 0;
    if (text.empty()) return std::nullopt;
    while (true) {
        if (index >= parts.size()) return std::nullopt;
        auto end = text.find('.', start);
        if (end == std::string_view::npos) end = text.size();
        const auto part = text.substr(start, end - start);
        if (part.empty() || part.size() > 9 || !std::all_of(part.begin(), part.end(), IsDigit)) return std::nullopt;
        if (part.size() > 1 && part.front() == '0') return std::nullopt;
        std::from_chars(part.data(), part.data() + part.size(), *parts[index]);
        ++index;
        if (end == text.size()) break;
        start = end + 1;
    }
    return version;
}

PluginVersion EditorPluginVersion(std::string_view buildVersion) {
    // 取开头的数字和点，最多三段；多出的后缀（-pre、+提交号）不算。
    std::size_t end = 0, dots = 0;
    while (end < buildVersion.size() && (IsDigit(buildVersion[end]) || (buildVersion[end] == '.' && dots < 2))) {
        if (buildVersion[end] == '.') ++dots;
        ++end;
    }
    auto prefix = buildVersion.substr(0, end);
    while (!prefix.empty() && prefix.back() == '.') prefix.remove_suffix(1);
    return ParsePluginVersion(prefix).value_or(PluginVersion{});
}

std::string FormatPluginVersion(const PluginVersion& version) {
    return std::to_string(version.major) + "." + std::to_string(version.minor) + "." + std::to_string(version.patch);
}

std::optional<VersionRange> ParseVersionRange(std::string_view text) {
    VersionRange range;
    range.text = std::string(text);
    std::size_t start = 0;
    while (start < text.size()) {
        if (text[start] == ' ') { ++start; continue; }
        auto end = text.find(' ', start);
        if (end == std::string_view::npos) end = text.size();
        auto token = text.substr(start, end - start);
        start = end;
        VersionComparator comparator;
        using Op = VersionComparator::Op;
        if (token.starts_with(">=")) { comparator.op = Op::Ge; token.remove_prefix(2); }
        else if (token.starts_with("<=")) { comparator.op = Op::Le; token.remove_prefix(2); }
        else if (token.starts_with(">")) { comparator.op = Op::Gt; token.remove_prefix(1); }
        else if (token.starts_with("<")) { comparator.op = Op::Lt; token.remove_prefix(1); }
        else if (token.starts_with("=")) { comparator.op = Op::Eq; token.remove_prefix(1); }
        else if (token.starts_with("^")) { comparator.op = Op::Caret; token.remove_prefix(1); }
        const auto version = ParsePluginVersion(token);
        if (!version) return std::nullopt;
        comparator.version = *version;
        range.all.push_back(comparator);
    }
    if (range.all.empty()) return std::nullopt;
    return range;
}

bool Satisfies(const VersionRange& range, const PluginVersion& version) {
    using Op = VersionComparator::Op;
    return std::all_of(range.all.begin(), range.all.end(), [&](const VersionComparator& item) {
        switch (item.op) {
        case Op::Eq: return version == item.version;
        case Op::Ge: return version >= item.version;
        case Op::Gt: return version > item.version;
        case Op::Le: return version <= item.version;
        case Op::Lt: return version < item.version;
        case Op::Caret: return version.major == item.version.major && version >= item.version;
        }
        return false;
    });
}

bool IsReservedPluginId(std::string_view id) {
    return std::binary_search(kReservedIds.begin(), kReservedIds.end(), id);
}

Status ValidatePluginId(std::string_view id) {
    const auto valid = id.size() >= 2 && id.size() <= 32 && id.front() >= 'a' && id.front() <= 'z'
        && std::all_of(id.begin(), id.end(), [](char c) { return (c >= 'a' && c <= 'z') || IsDigit(c); });
    if (!valid)
        return Status::Failure(std::string(kSubsystem), "PLUGIN_ID_INVALID",
            "插件 id“" + std::string(id) + "”无效：只能用小写字母和数字，以字母开头，长度 2 到 32。");
    if (IsReservedPluginId(id))
        return Status::Failure(std::string(kSubsystem), "PLUGIN_ID_RESERVED",
            "插件 id“" + std::string(id) + "”是编辑器保留的名字。");
    return Status::Ok();
}

std::optional<PluginPermission> ParsePluginPermission(std::string_view name) {
    for (const auto permission : {PluginPermission::MapRead, PluginPermission::MapEdit, PluginPermission::MapSave,
             PluginPermission::Process, PluginPermission::Network, PluginPermission::Native, PluginPermission::GameEnv})
        if (PluginPermissionName(permission) == name) return permission;
    return std::nullopt;
}

std::string_view PluginHookModeName(PluginHookMode mode) {
    switch (mode) {
    case PluginHookMode::Around: return "around";
    case PluginHookMode::Before: return "before";
    case PluginHookMode::After: return "after";
    case PluginHookMode::Replace: return "replace";
    }
    return "around";
}

std::string_view PluginPermissionName(PluginPermission permission) {
    switch (permission) {
    case PluginPermission::MapRead: return "map.read";
    case PluginPermission::MapEdit: return "map.edit";
    case PluginPermission::MapSave: return "map.save";
    case PluginPermission::Process: return "process";
    case PluginPermission::Network: return "network";
    case PluginPermission::Native: return "native";
    case PluginPermission::GameEnv: return "game.env";
    }
    return {};
}

Output ParsePluginManifest(std::span<const std::byte> bytes) {
    if (bytes.size() > kManifestMaxBytes)
        return Fail("PLUGIN_MANIFEST_TOO_LARGE", "插件清单超过 " + std::to_string(kManifestMaxBytes) + " 字节。");
    std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
    Json root;
    try {
        root = Json::parse(text);
    } catch (const Json::parse_error& error) {
        return Fail("PLUGIN_MANIFEST_JSON", std::string("插件清单不是有效的 JSON：第 ") + std::to_string(error.byte) + " 字节附近。");
    }
    if (!root.is_object()) return Fail("PLUGIN_MANIFEST_JSON", "插件清单的顶层必须是对象。");
    static constexpr std::array<std::string_view, 17> kTopLevel{"provides", "unsafe", "schema", "id", "name", "description", "version", "publisher",
        "api", "editor", "requires", "runtimes", "permissions", "legacy", "contributes", "l10n", "help"};
    if (const auto unknown = UnknownField(root, kTopLevel))
        return Fail("PLUGIN_MANIFEST_FIELD", "插件清单有不认识的字段“" + *unknown + "”。");

    PluginManifest manifest;
    const auto schema = root.find("schema");
    if (schema == root.end() || !schema->is_number_unsigned())
        return Fail("PLUGIN_MANIFEST_SCHEMA", "插件清单缺少 schema。");
    manifest.schema = schema->get<std::uint32_t>();
    if (manifest.schema != kManifestSchema)
        return Fail("PLUGIN_MANIFEST_SCHEMA", "插件清单 schema " + std::to_string(manifest.schema) + " 不受支持。");

    const auto id = StringField(root, "id");
    if (!id) return Fail("PLUGIN_MANIFEST_FIELD", "插件清单缺少 id。");
    if (const auto checked = ValidatePluginId(*id); !checked.Succeeded()) return {std::nullopt, checked.diagnostics};
    manifest.id = *id;

    const auto name = StringField(root, "name");
    if (!name || name->empty() || name->size() > 128) return Fail("PLUGIN_MANIFEST_FIELD", "插件清单的 name 为空或超过 128 字节。");
    manifest.name = *name;
    if (HasField(root, "publisher")) {
        const auto publisher = StringField(root, "publisher");
        if (!publisher || publisher->size() > 128) return Fail("PLUGIN_MANIFEST_FIELD", "插件清单的 publisher 无效。");
        manifest.publisher = *publisher;
    }
    if (HasField(root, "description")) {
        const auto description = StringField(root, "description");
        if (!description || description->size() > 256) return Fail("PLUGIN_MANIFEST_FIELD", "插件清单的 description 必须是不超过 256 字节的字符串。");
        manifest.description = *description;
    }

    const auto version = StringField(root, "version");
    const auto parsedVersion = version ? ParsePluginVersion(*version) : std::nullopt;
    if (!parsedVersion) return Fail("PLUGIN_MANIFEST_VERSION", "插件清单的 version 必须是 主.次.修订 形式。");
    manifest.version = *parsedVersion;

    const auto api = StringField(root, "api");
    const auto apiRange = api ? ParseVersionRange(*api) : std::nullopt;
    if (!apiRange) return Fail("PLUGIN_MANIFEST_VERSION", "插件清单的 api 不是有效的版本范围。");
    manifest.api = *apiRange;
    if (HasField(root, "editor")) {
        const auto editor = StringField(root, "editor");
        const auto editorRange = editor ? ParseVersionRange(*editor) : std::nullopt;
        if (!editorRange) return Fail("PLUGIN_MANIFEST_VERSION", "插件清单的 editor 不是有效的版本范围。");
        manifest.editor = *editorRange;
    }

    if (HasField(root, "requires")) {
        const auto& list = root["requires"];
        if (!list.is_array()) return Fail("PLUGIN_MANIFEST_FIELD", "插件清单的 requires 必须是数组。");
        for (const auto& item : list) {
            static constexpr std::array<std::string_view, 2> kFields{"id", "api"};
            if (!item.is_object() || UnknownField(item, kFields)) return Fail("PLUGIN_MANIFEST_FIELD", "requires 的每一项只能有 id 和 api。");
            const auto dependency = StringField(item, "id");
            const auto range = StringField(item, "api");
            const auto parsed = range ? ParseVersionRange(*range) : std::nullopt;
            if (!dependency || !parsed) return Fail("PLUGIN_MANIFEST_FIELD", "requires 的每一项都要有 id 和有效的 api 范围。");
            if (*dependency == manifest.id) return Fail("PLUGIN_MANIFEST_FIELD", "插件不能依赖自己。");
            manifest.dependencies.push_back({*dependency, *parsed});
        }
    }

    if (HasField(root, "runtimes")) {
        const auto& runtimes = root["runtimes"];
        static constexpr std::array<std::string_view, 3> kKinds{"native", "lua", "process"};
        if (!runtimes.is_object() || UnknownField(runtimes, kKinds))
            return Fail("PLUGIN_MANIFEST_FIELD", "runtimes 只能有 native、lua、process。");
        if (runtimes.contains("native")) {
            const auto& native = runtimes["native"];
            static constexpr std::array<std::string_view, 2> kFields{"dll", "abi"};
            const auto dll = native.is_object() ? StringField(native, "dll") : std::nullopt;
            if (!native.is_object() || UnknownField(native, kFields) || !dll || !IO::IsSafeManifestRelativePath(*dll)
                || !native.contains("abi") || !native["abi"].is_number_unsigned())
                return Fail("PLUGIN_MANIFEST_RUNTIME", "runtimes.native 需要插件目录内的 dll 和 abi 版本。");
            manifest.runtimes.push_back({PluginRuntimeDecl::Kind::Native, *dll, {}, native["abi"].get<std::uint32_t>()});
        }
        if (runtimes.contains("lua")) {
            const auto& lua = runtimes["lua"];
            static constexpr std::array<std::string_view, 1> kFields{"main"};
            const auto main = lua.is_object() ? StringField(lua, "main") : std::nullopt;
            if (!lua.is_object() || UnknownField(lua, kFields) || !main || !IO::IsSafeManifestRelativePath(*main))
                return Fail("PLUGIN_MANIFEST_RUNTIME", "runtimes.lua 需要插件目录内的 main 文件。");
            manifest.runtimes.push_back({PluginRuntimeDecl::Kind::Lua, *main, {}, 0});
        }
        if (runtimes.contains("process")) {
            const auto& process = runtimes["process"];
            static constexpr std::array<std::string_view, 2> kFields{"exe", "protocol"};
            const auto exe = process.is_object() ? StringField(process, "exe") : std::nullopt;
            const auto protocol = process.is_object() ? StringField(process, "protocol") : std::nullopt;
            if (!process.is_object() || UnknownField(process, kFields) || !exe || !IO::IsSafeManifestRelativePath(*exe)
                || !protocol || (*protocol != "jsonrpc" && *protocol != "mcp"))
                return Fail("PLUGIN_MANIFEST_RUNTIME", "runtimes.process 需要插件目录内的 exe，protocol 为 jsonrpc 或 mcp。");
            manifest.runtimes.push_back({PluginRuntimeDecl::Kind::Process, *exe, *protocol, 0});
        }
    }

    if (HasField(root, "permissions")) {
        const auto names = StringArray(root["permissions"]);
        if (!names) return Fail("PLUGIN_MANIFEST_FIELD", "permissions 必须是字符串数组。");
        for (const auto& item : *names) {
            const auto permission = ParsePluginPermission(item);
            if (!permission) return Fail("PLUGIN_MANIFEST_PERMISSION", "不认识的权限“" + item + "”。");
            if (std::find(manifest.permissions.begin(), manifest.permissions.end(), *permission) != manifest.permissions.end())
                return Fail("PLUGIN_MANIFEST_PERMISSION", "权限“" + item + "”重复。");
            manifest.permissions.push_back(*permission);
        }
    }

    if (HasField(root, "legacy")) {
        const auto& legacy = root["legacy"];
        static constexpr std::array<std::string_view, 3> kFields{"members", "mcpToolNames", "settingsKeys"};
        if (!legacy.is_object() || UnknownField(legacy, kFields))
            return Fail("PLUGIN_MANIFEST_FIELD", "legacy 只能有 members、mcpToolNames、settingsKeys。");
        const auto read = [&](std::string_view key, std::vector<std::string>& output) {
            if (!legacy.contains(std::string(key))) return true;
            auto values = StringArray(legacy[std::string(key)]);
            if (!values || std::any_of(values->begin(), values->end(), [](const std::string& value) { return value.empty(); })) return false;
            output = std::move(*values);
            return true;
        };
        if (!read("members", manifest.legacy.members) || !read("mcpToolNames", manifest.legacy.mcpToolNames))
            return Fail("PLUGIN_MANIFEST_FIELD", "legacy 的 members、mcpToolNames 都必须是非空字符串数组。");
        if (legacy.contains("settingsKeys")) {
            const auto& keys = legacy["settingsKeys"];
            if (!keys.is_object() || keys.size() > 32)
                return Fail("PLUGIN_MANIFEST_FIELD", "legacy.settingsKeys 是“旧键: 新键”的对象，最多 32 项。");
            for (auto item = keys.begin(); item != keys.end(); ++item) {
                const auto& old = item.key();
                // 旧键是编辑器自己的设置名：不能是插件命名空间（plugins/…）里的键，也不能有控制字符。
                auto lowered = old;
                std::transform(lowered.begin(), lowered.end(), lowered.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                const bool badOld = old.empty() || old.size() > 200 || lowered.starts_with("plugins/") || lowered.starts_with("plugins\\")
                    || std::any_of(old.begin(), old.end(), [](unsigned char c) { return c < 0x20 || c == 0x7f; });
                if (badOld || !item->is_string())
                    return Fail("PLUGIN_MANIFEST_FIELD", "legacy.settingsKeys 的“" + old + "”不能迁移：旧键要是编辑器设置名，新键要是字符串。");
                const auto next = item->get<std::string>();
                if (const auto checked = PluginSettingsKey(manifest.id, next); !checked.Succeeded()) return {std::nullopt, checked.diagnostics};
                manifest.legacy.settingsKeys.emplace_back(old, next);
            }
        }
    }

    if (HasField(root, "provides")) {
        const auto services = StringArray(root["provides"]);
        if (!services || services->size() > 16) return Fail("PLUGIN_MANIFEST_FIELD", "provides 是服务 id 的数组，最多 16 项。");
        for (const auto& service : *services) {
            if (!IsValidServiceId(service) || IsKernelReservedServiceId(service))
                return Fail("PLUGIN_MANIFEST_PROVIDES", "provides 里的“" + service + "”不是可替换的服务 id。");
            if (std::find(manifest.provides.begin(), manifest.provides.end(), service) != manifest.provides.end())
                return Fail("PLUGIN_MANIFEST_PROVIDES", "provides 里的“" + service + "”重复。");
            manifest.provides.push_back(service);
        }
    }
    if (HasField(root, "unsafe")) {
        const auto& unsafe = root["unsafe"];
        static constexpr std::array<std::string_view, 4> kFields{"hooks", "testedEditors", "compatibleWith", "conflictsWith"};
        if (!unsafe.is_object() || UnknownField(unsafe, kFields))
            return Fail("PLUGIN_MANIFEST_UNSAFE", "unsafe 只能有 hooks、testedEditors、compatibleWith、conflictsWith。");
        PluginUnsafeDecl decl;
        if (unsafe.contains("hooks")) {
            const auto& hooks = unsafe["hooks"];
            if (!hooks.is_array() || hooks.size() > 64) return Fail("PLUGIN_MANIFEST_UNSAFE", "unsafe.hooks 是数组，最多 64 项。");
            static constexpr std::array<std::string_view, 5> kHookFields{"target", "mode", "reason", "priority", "handler"};
            const bool hasLuaRuntime = std::any_of(manifest.runtimes.begin(), manifest.runtimes.end(),
                [](const PluginRuntimeDecl& runtime) { return runtime.kind == PluginRuntimeDecl::Kind::Lua; });
            for (const auto& hook : hooks) {
                const auto target = hook.is_object() ? StringField(hook, "target") : std::nullopt;
                const auto mode = hook.is_object() ? StringField(hook, "mode") : std::nullopt;
                const auto reason = hook.is_object() ? StringField(hook, "reason") : std::nullopt;
                if (!hook.is_object() || UnknownField(hook, kHookFields) || !target || !mode || !reason)
                    return Fail("PLUGIN_MANIFEST_UNSAFE", "unsafe.hooks 的每一项要有 target、mode、reason。");
                if (!IsValidServiceId(*target) || IsKernelReservedServiceId(*target))
                    return Fail("PLUGIN_MANIFEST_UNSAFE", "hook 的目标“" + *target + "”不是可以 hook 的服务 id。");
                PluginHookDecl item{*target};
                if (*mode == "around") item.mode = PluginHookMode::Around;
                else if (*mode == "before") item.mode = PluginHookMode::Before;
                else if (*mode == "after") item.mode = PluginHookMode::After;
                else if (*mode == "replace") item.mode = PluginHookMode::Replace;
                else return Fail("PLUGIN_MANIFEST_UNSAFE", "hook 的 mode 只能是 around、before、after、replace。");
                if (reason->empty() || reason->size() > 200) return Fail("PLUGIN_MANIFEST_UNSAFE", "hook 的 reason 不能为空，也不能超过 200 字节。");
                item.reason = *reason;
                if (hook.contains("priority")) {
                    const auto& priority = hook["priority"];
                    if (!priority.is_number_integer() || priority.get<long long>() < -1000 || priority.get<long long>() > 1000)
                        return Fail("PLUGIN_MANIFEST_UNSAFE", "hook 的 priority 是 -1000 到 1000 的整数。");
                    item.priority = static_cast<int>(priority.get<long long>());
                }
                if (hook.contains("handler")) {
                    const auto handler = StringField(hook, "handler");
                    if (!handler || !Detail::IsLuaHandlerName(*handler) || !hasLuaRuntime)
                        return Fail("PLUGIN_MANIFEST_UNSAFE", "hook 的 handler 是 main.lua 返回表里的函数名，清单要声明 runtimes.lua。");
                    item.handler = *handler;
                }
                if (std::any_of(decl.hooks.begin(), decl.hooks.end(), [&](const PluginHookDecl& other) { return other.target == item.target; }))
                    return Fail("PLUGIN_MANIFEST_UNSAFE", "同一个插件对“" + item.target + "”只能声明一个 hook。");
                decl.hooks.push_back(std::move(item));
            }
        }
        if (unsafe.contains("testedEditors")) {
            const auto versions = StringArray(unsafe["testedEditors"]);
            if (!versions || versions->size() > 32) return Fail("PLUGIN_MANIFEST_UNSAFE", "unsafe.testedEditors 是版本号数组，最多 32 项。");
            for (const auto& text : *versions) {
                const auto version = ParsePluginVersion(text);
                if (!version) return Fail("PLUGIN_MANIFEST_UNSAFE", "unsafe.testedEditors 里的“" + text + "”不是版本号。");
                decl.testedEditors.push_back(*version);
            }
        }
        for (const auto& [key, output] : {std::pair<const char*, std::vector<std::string>*>{"compatibleWith", &decl.compatibleWith},
                 std::pair<const char*, std::vector<std::string>*>{"conflictsWith", &decl.conflictsWith}}) {
            if (!unsafe.contains(key)) continue;
            const auto ids = StringArray(unsafe[key]);
            if (!ids || ids->size() > 64) return Fail("PLUGIN_MANIFEST_UNSAFE", std::string("unsafe.") + key + " 是插件 id 的数组，最多 64 项。");
            for (const auto& id : *ids)
                if (!ValidatePluginId(id).Succeeded() || id == manifest.id)
                    return Fail("PLUGIN_MANIFEST_UNSAFE", std::string("unsafe.") + key + " 里的“" + id + "”不是别的插件的 id。");
            *output = *ids;
        }
        manifest.unsafe = std::move(decl);
    }
    // 替换流程类服务（保存、脚本生成、资源查找、测试准备与启动）的插件算危险层，必须同时带 unsafe 块（§8.2）。
    static constexpr std::array<std::string_view, 5> kFlowServices{"save.pipeline", "script.build", "resources.resolve",
        "mapTest.prepare", "mapTest.launch"};
    for (const auto& service : manifest.provides)
        if (!manifest.unsafe && std::find(kFlowServices.begin(), kFlowServices.end(), service) != kFlowServices.end())
            return Fail("PLUGIN_MANIFEST_PROVIDES", "替换流程类服务“" + service + "”的插件属于危险层，清单要同时写 unsafe。");

    if (HasField(root, "contributes")) {
        const bool hasLua = std::any_of(manifest.runtimes.begin(), manifest.runtimes.end(),
            [](const PluginRuntimeDecl& runtime) { return runtime.kind == PluginRuntimeDecl::Kind::Lua; });
        auto contributes = Detail::ParseContributions(root["contributes"], manifest.id, hasLua);
        if (!contributes.Succeeded() || !contributes.value) return {std::nullopt, std::move(contributes.diagnostics)};
        manifest.contributes = std::move(*contributes.value);
    }
    for (const auto& settings : manifest.contributes.mapSettings) {
        if (settings.legacyMember.empty()) continue;
        const auto key = OwnedMemberKey(settings.legacyMember);
        if (std::none_of(manifest.legacy.members.begin(), manifest.legacy.members.end(),
            [&](const std::string& member) { return OwnedMemberKey(member) == key; }))
            return Fail("PLUGIN_MANIFEST_FIELD", "mapSettings 的 legacyMember“" + settings.legacyMember + "”必须列在 legacy.members 里。");
    }
    for (const auto key : {std::string_view("l10n"), std::string_view("help")}) {
        if (!HasField(root, key)) continue;
        const auto path = StringField(root, key);
        if (!path || !IO::IsSafeManifestRelativePath(*path))
            return Fail("PLUGIN_MANIFEST_FIELD", "插件清单的 " + std::string(key) + " 必须是插件目录内的相对路径。");
        (key == "l10n" ? manifest.l10n : manifest.help) = *path;
    }
    return Output::Success(std::move(manifest));
}

} // namespace War3Map::Plugins
