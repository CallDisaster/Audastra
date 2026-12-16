// 插件目录扫描：读取每个子目录的 plugin.json，判断有效性、版本兼容、来源权限与重名。
#include "War3MapCore/Plugins/PluginCatalog.h"

#include "War3MapCore/IO/FileBytes.h"

#include "War3MapCore/Plugins/HookChain.h"

#include <algorithm>
#include <system_error>

namespace War3Map::Plugins {
namespace {
Diagnostic Error(std::string code, std::string message) {
    return Diagnostic{DiagnosticSeverity::Error, "Plugins", std::move(code), std::move(message), std::nullopt};
}

// 清单里声明了这一版不开放的挂点：整个插件不加载（渲染会话 12-16 意见 1：流程类服务本版不开放）。
std::vector<Diagnostic> ClosedHook(const PluginManifest& manifest) {
    std::vector<Diagnostic> refused;
    if (!manifest.unsafe) return refused;
    for (const auto& hook : manifest.unsafe->hooks) {
        auto checked = CheckHookDeclaration(hook, manifest.id);
        refused.insert(refused.end(), checked.diagnostics.begin(), checked.diagnostics.end());
    }
    return refused;
}

PluginRecord Builtin(std::string_view id, std::string name, const PluginVersion& editorVersion) {
    PluginRecord record;
    record.id = std::string(id);
    record.name = std::move(name);
    record.version = FormatPluginVersion(editorVersion);
    record.publisher = "Audastra";
    record.location = PluginLocation::Builtin;
    record.state = PluginState::Active;
    return record;
}

const PluginGrant* FindGrant(const std::vector<PluginGrant>& grants, std::string_view id) {
    const auto found = std::find_if(grants.begin(), grants.end(), [&](const PluginGrant& grant) { return grant.id == id; });
    return found == grants.end() ? nullptr : &*found;
}

bool Loadable(PluginState state) {
    return state == PluginState::Active || state == PluginState::NotLoaded || state == PluginState::NeedsConsent
        || state == PluginState::Disabled || state == PluginState::SafeMode || state == PluginState::AutoDisabled;
}

// requires：依赖的插件要在（清单有效、版本兼容、没被同名顶掉），版本满足范围；否则本插件记为版本不兼容。
void CheckDependencies(std::vector<PluginRecord>& records) {
    for (auto& record : records) {
        if (!record.manifest || !Loadable(record.state)) continue;
        for (const auto& dependency : record.manifest->dependencies) {
            const auto found = std::find_if(records.begin(), records.end(), [&](const PluginRecord& other) {
                return other.id == dependency.id && Loadable(other.state); });
            const auto version = found == records.end() ? std::nullopt : ParsePluginVersion(found->version);
            if (found != records.end() && version && Satisfies(dependency.api, *version)) continue;
            record.state = PluginState::Incompatible;
            record.diagnostics.push_back(Error("PLUGIN_REQUIRES_UNMET", found == records.end()
                ? "需要插件“" + dependency.id + "”，但没有找到。"
                : "需要插件“" + dependency.id + "” " + dependency.api.text + "，当前是 " + found->version + "。"));
            break;
        }
    }
}

PluginRecord ReadCandidate(PluginLocation location, const std::filesystem::path& root, const PluginCatalogOptions& options) {
    PluginRecord record;
    record.location = location;
    record.root = root;
    record.id = IO::PathUtf8(root.filename());
    const auto bytes = IO::ReadFileBytes(root / IO::PathFromUtf8(kManifestFileName), kManifestMaxBytes);
    if (!bytes.Succeeded() || !bytes.value) {
        record.state = PluginState::Invalid;
        record.diagnostics = bytes.diagnostics;
        if (record.diagnostics.empty()) record.diagnostics.push_back(Error("PLUGIN_MANIFEST_READ", "无法读取插件清单。"));
        return record;
    }
    auto manifest = ParsePluginManifest(*bytes.value);
    if (!manifest.Succeeded() || !manifest.value) {
        record.state = PluginState::Invalid;
        record.diagnostics = std::move(manifest.diagnostics);
        return record;
    }
    record.name = manifest.value->name;
    record.version = FormatPluginVersion(manifest.value->version);
    record.publisher = manifest.value->publisher;
    if (manifest.value->id != record.id) {
        record.state = PluginState::Invalid;
        record.diagnostics.push_back(Error("PLUGIN_FOLDER_MISMATCH",
            "插件目录名“" + record.id + "”与清单 id“" + manifest.value->id + "”不一致。"));
        return record;
    }
    if (auto refused = CheckPluginLocation(*manifest.value, location); !refused.empty()) {
        record.state = PluginState::Invalid;
        record.diagnostics = std::move(refused);
        return record;
    }
    const bool needsConsent = location == PluginLocation::User || location == PluginLocation::Project;
    if (needsConsent) {
        auto fingerprint = FingerprintPluginFolder(root, options.folderLimits);
        if (!fingerprint.Succeeded() || !fingerprint.value) {
            record.state = PluginState::Invalid;
            record.diagnostics = std::move(fingerprint.diagnostics);
            return record;
        }
        record.fingerprint = fingerprint.value->sha256;
    }
    const auto& enabledList = location == PluginLocation::Project ? options.projectEnabled : options.enabled;
    if (!Satisfies(manifest.value->api, kPluginApiVersion)) {
        record.state = PluginState::Incompatible;
        record.diagnostics.push_back(Error("PLUGIN_API_INCOMPATIBLE",
            "插件要求接口 " + manifest.value->api.text + "，编辑器提供 " + FormatPluginVersion(kPluginApiVersion) + "。"));
    } else if (manifest.value->editor && !Satisfies(*manifest.value->editor, options.editorVersion)) {
        record.state = PluginState::Incompatible;
        record.diagnostics.push_back(Error("PLUGIN_EDITOR_INCOMPATIBLE",
            "插件要求编辑器 " + manifest.value->editor->text + "，当前是 " + FormatPluginVersion(options.editorVersion) + "。"));
    } else if (const auto closed = ClosedHook(*manifest.value); !closed.empty()) {
        record.state = PluginState::Incompatible;
        record.diagnostics = closed;
    } else if (options.safeMode || (options.safeModeUnsafe && ChangesEditorInternals(*manifest.value))) {
        record.state = PluginState::SafeMode;
    } else if (UsesUnsafeLayer(*manifest.value) && !TestedOnEditor(*manifest.value, options.editorVersion)
        && std::find(options.tryUntested.begin(), options.tryUntested.end(), record.id) == options.tryUntested.end()) {
        record.state = PluginState::Incompatible;
        record.diagnostics.push_back(Error("PLUGIN_UNSAFE_UNTESTED",
            "这个插件改动编辑器底层，作者没有在编辑器 " + FormatPluginVersion(options.editorVersion) + " 上测过；可以在插件页选“仍然尝试”。"));
    } else if (std::find(options.autoDisabled.begin(), options.autoDisabled.end(), record.id) != options.autoDisabled.end()) {
        record.state = PluginState::AutoDisabled;
    } else if (std::find(enabledList.begin(), enabledList.end(), record.id) == enabledList.end()) {
        record.state = PluginState::Disabled;
    } else if (const auto mismatch = needsConsent ? GrantMismatch(FindGrant(options.grants, record.id), record.id,
                   record.fingerprint, IO::PathUtf8(root), manifest.value->permissions) : std::nullopt) {
        record.state = PluginState::NeedsConsent;
        record.diagnostics.push_back(Diagnostic{DiagnosticSeverity::Warning, "Plugins", "PLUGIN_NEEDS_CONSENT", *mismatch, std::nullopt});
    } else {
        record.state = PluginState::NotLoaded;
    }
    record.manifest = std::move(*manifest.value);
    return record;
}
} // namespace

bool UsesUnsafeLayer(const PluginManifest& manifest) noexcept { return manifest.unsafe.has_value(); }

bool ChangesEditorInternals(const PluginManifest& manifest) noexcept {
    return manifest.unsafe.has_value() || !manifest.provides.empty();
}

bool TestedOnEditor(const PluginManifest& manifest, const PluginVersion& editorVersion) {
    if (!manifest.unsafe) return true;
    const auto& tested = manifest.unsafe->testedEditors;
    return std::find(tested.begin(), tested.end(), editorVersion) != tested.end();
}

std::vector<Diagnostic> CheckPluginLocation(const PluginManifest& manifest, PluginLocation location) {
    std::vector<Diagnostic> refused;
    const auto refuse = [&](std::string code, std::string message) { refused.push_back(Error(std::move(code), std::move(message))); };
    const bool installed = location == PluginLocation::Installed || location == PluginLocation::Builtin;
    if (!installed && !manifest.legacy.Empty()) refuse("PLUGIN_LEGACY_NOT_ALLOWED", "只有随编辑器发布的插件可以声明 legacy。");
    for (const auto& runtime : manifest.runtimes) {
        if (runtime.kind == PluginRuntimeDecl::Kind::Process)
            refuse("PLUGIN_RUNTIME_UNSUPPORTED", "本版本不支持外部程序插件（runtimes.process）。");
        else if (runtime.kind == PluginRuntimeDecl::Kind::Native && !installed)
            refuse("PLUGIN_RUNTIME_UNSUPPORTED", "第三方原生插件（runtimes.native）要等插件签名以后才支持。");
    }
    if (!installed) {
        // game.env 只给危险层插件（清单有 unsafe）：它的 mapTest.prepare hook 写测试环境变量，确认框会单独列出。
        for (const auto permission : manifest.permissions)
            if (permission != PluginPermission::MapRead && permission != PluginPermission::MapEdit && permission != PluginPermission::MapSave
                && !(permission == PluginPermission::GameEnv && manifest.unsafe))
                refuse("PLUGIN_PERMISSION_UNSUPPORTED", "第三方插件本版本只能申请 map.read、map.edit、map.save（危险层插件另可申请 game.env），"
                    "不能申请“" + std::string(PluginPermissionName(permission)) + "”。");
        if (!manifest.contributes.renderBackends.empty())
            refuse("PLUGIN_CONTRIBUTION_NOT_ALLOWED", "只有随编辑器发布的插件可以提供渲染后端。");
        if (!manifest.contributes.lightingProviders.empty())
            refuse("PLUGIN_CONTRIBUTION_NOT_ALLOWED", "只有随编辑器发布的插件可以提供视口光照（lightingProviders）。");
        if (!manifest.contributes.nativeTools.empty())
            refuse("PLUGIN_CONTRIBUTION_NOT_ALLOWED", "只有随编辑器发布的插件可以声明由编辑器实现的 Agent 工具（nativeTools）。");
    }
    // 危险层和替换层只能来自安装目录或用户目录（§8.5 不变量 2、3）。
    if (location == PluginLocation::Project && (manifest.unsafe || !manifest.provides.empty()))
        refuse("PLUGIN_PROJECT_DECLARATIVE_ONLY", "项目目录插件不能声明 provides 或 unsafe。");
    if (location == PluginLocation::Project) {
        // 项目目录随地图文件夹一起被下载、复制；这里的插件不能运行代码，也不能带函数库包（会写进工具链目录、
        // 把 JASS 带进以后保存的图）和 Skill（给 AI 助手看的指令，是提示注入的入口）。
        if (!manifest.runtimes.empty())
            refuse("PLUGIN_PROJECT_DECLARATIVE_ONLY", "项目目录插件只能是纯声明；要运行代码，请把它装到用户插件目录。");
        for (const auto& key : manifest.contributes.Keys())
            if (key != "ownedMembers" && key != "mapSettings" && key != "settings" && key != "strings")
                refuse("PLUGIN_PROJECT_DECLARATIVE_ONLY", "项目目录插件只能声明 ownedMembers、mapSettings、settings、strings，不能声明“" + key + "”。");
    }
    return refused;
}

std::string_view PluginLocationName(PluginLocation location) {
    switch (location) {
    case PluginLocation::Builtin: return "builtin";
    case PluginLocation::Installed: return "installed";
    case PluginLocation::User: return "user";
    case PluginLocation::Project: return "project";
    }
    return {};
}

std::string_view PluginStateName(PluginState state) {
    switch (state) {
    case PluginState::Active: return "active";
    case PluginState::NotLoaded: return "not_loaded";
    case PluginState::Disabled: return "disabled";
    case PluginState::NeedsConsent: return "needs_consent";
    case PluginState::SafeMode: return "safe_mode";
    case PluginState::AutoDisabled: return "auto_disabled";
    case PluginState::Incompatible: return "incompatible";
    case PluginState::Invalid: return "invalid";
    case PluginState::Duplicate: return "duplicate";
    }
    return {};
}

std::vector<PluginRecord> BuiltinPluginRecords(const PluginVersion& editorVersion) {
    return {Builtin(kCorePluginId, "Audastra", editorVersion)};
}

bool IsFirstPartyRecord(const PluginRecord& record) noexcept {
    return record.location == PluginLocation::Builtin || (record.location == PluginLocation::Installed && IsOfficialPlugin(record.id));
}

std::vector<PluginRecord> ScanPluginCatalog(const PluginCatalogOptions& options) {
    auto records = BuiltinPluginRecords(options.editorVersion);
    // 官方插件包按启动时的登记列：核对通过的照内置插件的规则（作者关掉入口记为未启用，数据通路照常）；
    // 没通过的列为清单无效并写原因。没装的不列（不存在，不是“未启用”）。安装目录里的同名文件夹不再另读。
    const auto installed = RegisteredInstalledPluginPackages();
    for (const auto& package : installed.packages) {
        auto record = ReadCandidate(PluginLocation::Installed, package.root, options);
        record.version = package.version;
        const bool valid = record.manifest && record.state != PluginState::Invalid;
        record.state = valid ? (PluginEntriesDisabledByUser(package.id) ? PluginState::Disabled : PluginState::Active) : PluginState::Invalid;
        // 第三方插件的门槛（启用名单、授权、危险层没测过本版）不管官方插件包：状态按上面定，只去掉这几道门槛留下的说明
        // （PLUGIN_UNSAFE_UNTESTED、PLUGIN_NEEDS_CONSENT），不在插件页和插件列表里显示成原因；其余说明（接口或编辑器版本
        // 不符、挂在关闭的点上等）是包本身的问题，照旧保留。
        if (valid)
            std::erase_if(record.diagnostics, [](const Diagnostic& diagnostic) {
                return diagnostic.code == "PLUGIN_UNSAFE_UNTESTED" || diagnostic.code == "PLUGIN_NEEDS_CONSENT";
            });
        records.push_back(std::move(record));
    }
    for (const auto& problem : installed.problems) {
        PluginRecord record;
        record.id = problem.id;
        record.location = PluginLocation::Installed;
        record.root = problem.root;
        record.state = PluginState::Invalid;
        record.diagnostics = problem.diagnostics;
        records.push_back(std::move(record));
    }
    // 安全模式和崩溃后自动停用也管内置插件（core 除外）：入口由启动时的挂起开关关掉，这里只写状态。
    for (auto& record : records) {
        if (record.id == kCorePluginId) continue;
        if (options.safeMode) record.state = PluginState::SafeMode;
        else if (std::find(options.autoDisabled.begin(), options.autoDisabled.end(), record.id) != options.autoDisabled.end())
            record.state = PluginState::AutoDisabled;
    }
    const auto taken = [&](std::string_view id) {
        return std::any_of(records.begin(), records.end(), [&](const PluginRecord& record) {
            return record.id == id && record.state != PluginState::Invalid && record.state != PluginState::Duplicate;
        });
    };
    std::size_t found = 0;
    for (const auto& [location, root] : options.roots) {
        std::error_code error;
        if (root.empty() || !std::filesystem::is_directory(root, error)) continue;
        std::vector<std::filesystem::path> folders;
        for (std::filesystem::directory_iterator item(root, std::filesystem::directory_options::skip_permission_denied, error), end;
             !error && item != end; item.increment(error)) {
            std::error_code typeError;
            if (item->is_directory(typeError) && !typeError) folders.push_back(item->path());
        }
        std::sort(folders.begin(), folders.end());
        for (const auto& folder : folders) {
            if (found >= options.maxPlugins) break;
            std::error_code existsError;
            if (!std::filesystem::is_regular_file(folder / IO::PathFromUtf8(kManifestFileName), existsError)) continue;
            // 安装目录里的官方插件包只按启动时的登记列（上面），不在这里重读一遍。
            if (location == PluginLocation::Installed && IsOfficialPlugin(IO::PathUtf8(folder.filename()))) continue;
            ++found;
            auto record = ReadCandidate(location, folder, options);
            if (record.state != PluginState::Invalid && taken(record.id)) {
                record.state = PluginState::Duplicate;
                record.diagnostics.push_back(Error("PLUGIN_DUPLICATE_ID", "已有同名插件“" + record.id + "”生效，此份被忽略。"));
            }
            records.push_back(std::move(record));
        }
    }
    CheckDependencies(records);
    return records;
}

} // namespace War3Map::Plugins
