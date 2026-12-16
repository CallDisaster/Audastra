// 已安装官方插件包的扫描、与安装清单的逐文件核对和启动时登记（P3p）。
#include "War3MapCore/Plugins/InstalledPluginPackages.h"

#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/Plugins/OwnedMembers.h"
#include "War3MapCore/Plugins/PluginCatalog.h"
#include "War3MapCore/Plugins/PluginMapSettings.h"

#include "War3MapCore/Hash.h"

#include <nlohmann/json.hpp>

#include <windows.h>

#include <algorithm>
#include <map>
#include <optional>
#include <system_error>

namespace War3Map::Plugins {
namespace {
using Json = nlohmann::json;

constexpr std::string_view kInstallManifest = "manifest.json";
constexpr std::uint64_t kInstallManifestMaxBytes = 64ull * 1024 * 1024;

Diagnostic Error(std::string code, std::string message) {
    return Diagnostic{DiagnosticSeverity::Error, "Plugins", std::move(code), std::move(message), std::nullopt};
}

std::string Lower(std::string_view text) {
    std::string result(text);
    for (auto& c : result) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return result;
}

bool Sha256Hex(const std::string& text) {
    return text.size() == 64 && std::all_of(text.begin(), text.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

struct ListedFile {
    std::string path;  // 安装清单里的写法
    std::uint64_t bytes = 0;
    std::string sha256;
};
// 安装清单的文件表：键为小写的相对路径（“/”分隔）。
using InstallFiles = std::map<std::string, ListedFile, std::less<>>;

// 没有安装清单（开发构建）时为空；有但读不了、格式不对时失败。
Result<std::optional<InstallFiles>> ReadInstallManifest(const std::filesystem::path& installRoot) {
    using Output = Result<std::optional<InstallFiles>>;
    const auto path = installRoot / IO::PathFromUtf8(kInstallManifest);
    std::error_code error;
    if (!std::filesystem::exists(path, error) && !error) return Output::Success(std::nullopt);
    const auto bytes = IO::ReadFileBytes(path, kInstallManifestMaxBytes);
    if (!bytes.Succeeded() || !bytes.value)
        return Output::Failure("Plugins", "PLUGIN_INSTALL_MANIFEST_READ", "安装清单 manifest.json 读不了。");
    std::string_view text(reinterpret_cast<const char*>(bytes.value->data()), bytes.value->size());
    if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
    const auto document = Json::parse(text.begin(), text.end(), nullptr, false);
    const auto invalid = [] { return Output::Failure("Plugins", "PLUGIN_INSTALL_MANIFEST_INVALID", "安装清单 manifest.json 格式不对。"); };
    if (!document.is_object() || !document.contains("files") || !document["files"].is_array()) return invalid();
    InstallFiles files;
    for (const auto& entry : document["files"]) {
        if (!entry.is_object() || !entry.contains("path") || !entry["path"].is_string() || !entry.contains("bytes")
            || !entry["bytes"].is_number_unsigned() || !entry.contains("sha256") || !entry["sha256"].is_string())
            return invalid();
        ListedFile file{entry["path"].get<std::string>(), entry["bytes"].get<std::uint64_t>(), Lower(entry["sha256"].get<std::string>())};
        if (file.path.empty() || !Sha256Hex(file.sha256)) return invalid();
        auto key = Lower(file.path);
        std::replace(key.begin(), key.end(), '\\', '/');
        files.emplace(std::move(key), std::move(file));
    }
    return Output::Success(std::optional<InstallFiles>(std::move(files)));
}

struct PackageScan {
    std::optional<InstalledPluginPackage> package;
    std::optional<InstalledPluginProblem> problem;
};

PackageScan ScanPackage(std::string_view id, const std::filesystem::path& pluginsRoot, const Result<std::optional<InstallFiles>>& install,
    const PluginVersion& editorVersion, const PluginFolderLimits& limits) {
    PackageScan scan;
    const auto root = pluginsRoot / IO::PathFromUtf8(id);
    const auto prefix = "plugins/" + std::string(id) + "/";
    const InstallFiles* listed = install.Succeeded() && install.value && *install.value ? &**install.value : nullptr;
    bool inInstallManifest = false;
    if (listed)
        for (auto it = listed->lower_bound(prefix); it != listed->end() && it->first.starts_with(prefix); ++it) inInstallManifest = true;
    // 安装清单列了这个包（装坏了），或安装清单本身读不了：要让作者看见。安装清单没列的（正式版里拷进来的）安静处理。
    const bool visible = inInstallManifest || !install.Succeeded();
    const auto incomplete = [&](std::string detail) {
        while (detail.ends_with("。")) detail.resize(detail.size() - std::string_view("。").size());
        return Error("PLUGIN_PACKAGE_INCOMPLETE", PluginMention(id) + "的安装不完整或被改过（" + detail + "），请重新解压编辑器。");
    };
    // 要让作者看见的问题一律说成“装得不完整、请重新解压”（这是完整性核对，不是安全拦截），原因放括号里。
    const auto fail = [&](std::vector<Diagnostic> diagnostics) {
        if (visible && !diagnostics.empty() && diagnostics.front().code != "PLUGIN_PACKAGE_INCOMPLETE")
            diagnostics = {incomplete(diagnostics.front().message)};
        scan.problem = InstalledPluginProblem{std::string(id), root, std::move(diagnostics), visible};
        return scan;
    };
    const auto broken = [&](const std::string& detail) { return fail({incomplete(detail)}); };
    std::error_code error;
    const auto status = std::filesystem::symlink_status(root, error);
    if (error || status.type() == std::filesystem::file_type::not_found) {
        if (inInstallManifest) return broken("插件包目录不见了");
        return scan;  // 没装：不在，也不算问题
    }
    if (status.type() != std::filesystem::file_type::directory) return broken("插件包目录是链接或不是文件夹");
    if (!install.Succeeded()) return fail(install.diagnostics);
    const auto listing = ListPluginFolder(root, limits);
    if (!listing.Succeeded() || !listing.value) return fail(listing.diagnostics);
    if (listed) {
        if (!inInstallManifest)
            return fail({Error("PLUGIN_PACKAGE_NOT_INSTALLED", "安装清单里没有这个插件包（这个版本不带它），不按已安装处理。")});
        std::vector<std::string> seen;
        for (const auto& file : listing.value->listing) {
            const auto key = Lower(prefix + file.relative);
            const auto found = listed->find(key);
            if (found == listed->end()) return broken("多出文件 " + prefix + file.relative);
            if (found->second.bytes != file.bytes || found->second.sha256 != file.sha256)
                return broken(prefix + file.relative + " 和安装清单不一致");
            seen.push_back(key);
        }
        for (auto it = listed->lower_bound(prefix); it != listed->end() && it->first.starts_with(prefix); ++it)
            if (std::find(seen.begin(), seen.end(), it->first) == seen.end()) return broken("缺少文件 " + it->second.path);
    }
    const auto findFile = [&](std::string_view relative) -> const PluginFolderFile* {
        auto wanted = Lower(relative);
        std::replace(wanted.begin(), wanted.end(), '\\', '/');
        const auto found = std::find_if(listing.value->listing.begin(), listing.value->listing.end(),
            [&](const PluginFolderFile& file) { return Lower(file.relative) == wanted; });
        return found == listing.value->listing.end() ? nullptr : &*found;
    };
    const auto manifestBytes = IO::ReadFileBytes(root / IO::PathFromUtf8(kManifestFileName), kManifestMaxBytes);
    if (!manifestBytes.Succeeded() || !manifestBytes.value)
        return fail({Error("PLUGIN_MANIFEST_READ", "插件包里的清单 plugin.json 读不了。")});
    auto manifest = ParsePluginManifest(*manifestBytes.value);
    if (!manifest.Succeeded() || !manifest.value) return fail(std::move(manifest.diagnostics));
    if (manifest.value->id != id)
        return fail({Error("PLUGIN_FOLDER_MISMATCH", "插件目录名“" + std::string(id) + "”与清单 id“" + manifest.value->id + "”不一致。")});
    if (auto refused = CheckPluginLocation(*manifest.value, PluginLocation::Installed); !refused.empty()) return fail(std::move(refused));
    if (!Satisfies(manifest.value->api, kPluginApiVersion))
        return fail({Error("PLUGIN_API_INCOMPATIBLE",
            "插件要求接口 " + manifest.value->api.text + "，编辑器提供 " + FormatPluginVersion(kPluginApiVersion) + "。")});
    if (manifest.value->editor && !Satisfies(*manifest.value->editor, editorVersion))
        return fail({Error("PLUGIN_EDITOR_INCOMPATIBLE",
            "插件要求编辑器 " + manifest.value->editor->text + "，当前是 " + FormatPluginVersion(editorVersion) + "。")});
    InstalledPluginPackage package{std::string(id), FormatPluginVersion(manifest.value->version), root, {}, {}};
    for (const auto& backend : manifest.value->contributes.renderBackends) {
        const auto* file = findFile(backend.dll);
        if (!file) return fail({Error("PLUGIN_PACKAGE_FILE_MISSING", "清单声明的渲染后端文件 " + backend.dll + " 不在插件包里。")});
        // 开发构建没有安装清单，加载时不再核对 SHA-256。
        package.renderBackends.push_back({backend.id, {root / IO::PathFromUtf8(file->relative), listed ? file->sha256 : std::string{}, file->bytes}});
    }
    for (const auto& provider : manifest.value->contributes.lightingProviders) {
        const auto* file = findFile(provider.dll);
        if (!file) return fail({Error("PLUGIN_PACKAGE_FILE_MISSING", "清单声明的视口光照文件 " + provider.dll + " 不在插件包里。")});
        package.lightingProviders.push_back(
            {provider.id, {root / IO::PathFromUtf8(file->relative), listed ? file->sha256 : std::string{}, file->bytes}});
    }
    for (const auto& skill : manifest.value->contributes.skills) {
        const auto* file = findFile(skill.path);
        if (!file) return fail({Error("PLUGIN_PACKAGE_FILE_MISSING", "清单声明的 Skill 文件 " + skill.path + " 不在插件包里。")});
        package.skills.push_back(root / IO::PathFromUtf8(file->relative));
    }
    for (const auto& settings : manifest.value->contributes.mapSettings) {
        // 描述文件在包里（安装清单核对过）且合法才登记；不合法的包整个按装坏处理，不让页面和工具用半份描述。
        const auto* file = findFile(settings.schema);
        if (!file) return fail({Error("PLUGIN_PACKAGE_FILE_MISSING", "清单声明的地图设置描述 " + settings.schema + " 不在插件包里。")});
        auto bytes = IO::ReadFileBytes(root / IO::PathFromUtf8(file->relative), kPluginMapSettingsMaxBytes);
        if (!bytes.Succeeded() || !bytes.value)
            return fail({Error("PLUGIN_PACKAGE_FILE_MISSING", "插件包里的地图设置描述 " + settings.schema + " 读不了。")});
        const bool legacy = !settings.legacyMember.empty();
        if (auto schema = ParsePluginMapSettingsSchema(id, *bytes.value, legacy); !schema.Succeeded()) return fail(std::move(schema.diagnostics));
        package.mapSettings = InstalledMapSettings{settings.title, MapSettingsMemberPath(id, settings),
            std::make_shared<const std::vector<std::byte>>(std::move(*bytes.value))};
    }
    // 原生 Agent 工具（R4 第 3 项）：描述文件在包里且合法；和编辑器的处理函数清单逐项对上，对不上整包按装坏处理。
    for (const auto& declared : manifest.value->contributes.nativeTools) {
        const auto* file = findFile(declared.path);
        if (!file) return fail({Error("PLUGIN_PACKAGE_FILE_MISSING", "清单声明的 Agent 工具描述 " + declared.path + " 不在插件包里。")});
        auto bytes = IO::ReadFileBytes(root / IO::PathFromUtf8(file->relative), kNativeToolFileMaxBytes);
        if (!bytes.Succeeded() || !bytes.value)
            return fail({Error("PLUGIN_PACKAGE_FILE_MISSING", "插件包里的 Agent 工具描述 " + declared.path + " 读不了。")});
        auto tool = ParseInstalledNativeTool(*bytes.value);
        if (!tool.Succeeded() || !tool.value) return fail(std::move(tool.diagnostics));
        if (std::any_of(package.nativeTools.begin(), package.nativeTools.end(), [&](const InstalledNativeTool& item) { return item.name == tool.value->name; }))
            return fail({Error("PLUGIN_NATIVE_TOOL_DUPLICATE", "Agent 工具 " + tool.value->name + " 声明了两次。")});
        package.nativeTools.push_back(std::move(*tool.value));
    }
    const auto implemented = OfficialNativeToolNames(id);
    for (const auto& tool : package.nativeTools)
        if (std::find(implemented.begin(), implemented.end(), tool.name) == implemented.end())
            return fail({Error("PLUGIN_NATIVE_TOOL_UNKNOWN", "清单声明的 Agent 工具 " + tool.name + " 在这个编辑器里没有实现。")});
    for (const auto name : implemented)
        if (std::none_of(package.nativeTools.begin(), package.nativeTools.end(), [&](const InstalledNativeTool& item) { return item.name == name; }))
            return fail({Error("PLUGIN_NATIVE_TOOL_MISSING", "编辑器为这个插件实现的 Agent 工具 " + std::string(name) + " 清单里没有声明。")});
    for (const auto& file : listing.value->listing) {
        auto key = Lower(file.relative);
        std::replace(key.begin(), key.end(), '\\', '/');
        package.files.emplace_back(std::move(key), listed ? file.sha256 : std::string{});
    }
    package.legacySettings = manifest.value->legacy.settingsKeys;
    package.assetChecks = manifest.value->contributes.assetChecks;
    if (manifest.value->unsafe) package.hooks = manifest.value->unsafe->hooks;
    scan.package = std::move(package);
    return scan;
}
} // namespace

std::filesystem::path InstalledPluginsRoot(const std::filesystem::path& installRoot) {
    return installRoot.empty() ? std::filesystem::path{} : installRoot / L"plugins";
}

InstalledPluginPackages ScanInstalledPluginPackages(const std::filesystem::path& installRoot, const PluginVersion& editorVersion,
    const PluginFolderLimits& limits) {
    InstalledPluginPackages result;
    if (installRoot.empty()) return result;
    const auto install = ReadInstallManifest(installRoot);
    for (const auto id : kOfficialPluginIds) {
        auto scan = ScanPackage(id, InstalledPluginsRoot(installRoot), install, editorVersion, limits);
        if (scan.package) result.packages.push_back(std::move(*scan.package));
        if (scan.problem) result.problems.push_back(std::move(*scan.problem));
    }
    return result;
}

InstalledPluginPackages RegisterInstalledPluginPackages(const std::filesystem::path& installRoot, const PluginVersion& editorVersion) {
    auto scanned = ScanInstalledPluginPackages(installRoot, editorVersion);
    if (!CommitInstalledPluginPackages(scanned)) return RegisteredInstalledPluginPackages();
    return scanned;
}

Result<void*> LoadInstalledPluginModule(const InstalledPluginFile& file, const std::function<void()>& afterVerify) {
    const auto name = IO::PathUtf8(file.path.filename());
    const auto failure = [&](std::string code, std::string message) {
        return Result<void*>::Failure("Plugins", std::move(code), std::move(message));
    };
    // 只读共享：别人可以读（加载器自己也要读），不能写、不能删、不能改名。
    const HANDLE handle = CreateFileW(file.path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return failure("PLUGIN_MODULE_OPEN", "打不开插件模块 " + name + "。");
    struct Closer { HANDLE handle; ~Closer() { CloseHandle(handle); } } closer{handle};
    if (!file.sha256.empty()) {
        LARGE_INTEGER size{};
        const auto sha = Sha256Handle(handle);
        if (!GetFileSizeEx(handle, &size) || static_cast<std::uint64_t>(size.QuadPart) != file.bytes || !sha.Succeeded() || !sha.value
            || Lower(*sha.value) != file.sha256)
            return failure("PLUGIN_PACKAGE_INCOMPLETE", "插件模块 " + name + " 和安装清单不一致（安装不完整或被改过），请重新解压编辑器。");
    }
    if (afterVerify) afterVerify();
    const auto module = LoadLibraryExW(file.path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!module) return failure("PLUGIN_MODULE_LOAD", "插件模块 " + name + " 加载失败（错误 " + std::to_string(GetLastError()) + "）。");
    std::wstring loaded(32768, L'\0');
    const auto length = GetModuleFileNameW(module, loaded.data(), static_cast<DWORD>(loaded.size()));
    loaded.resize(length);
    std::error_code error;
    if (!length || length >= 32768 || !std::filesystem::equivalent(std::filesystem::path(loaded), file.path, error) || error) {
        FreeLibrary(module);
        return failure("PLUGIN_MODULE_PATH", "加载到的模块不是插件包里的 " + name + "，已卸载。");
    }
    return Result<void*>::Success(static_cast<void*>(module));
}

void ReleaseInstalledPluginModule(void* module) noexcept {
    if (module) FreeLibrary(static_cast<HMODULE>(module));
}

} // namespace War3Map::Plugins
