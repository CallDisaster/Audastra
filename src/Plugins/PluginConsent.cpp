// 第三方插件确认用的目录指纹、授权记录编解码与受保护设置键。
#include "War3MapCore/Plugins/PluginConsent.h"

#include "War3MapCore/Hash.h"
#include "War3MapCore/IO/FileBytes.h"

#include <nlohmann/json.hpp>

#include <windows.h>

#include <algorithm>

namespace War3Map::Plugins {
namespace {
using Json = nlohmann::json;

std::string Lower(std::string_view text) {
    std::string result(text);
    for (auto& c : result) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return result;
}

std::vector<std::string> PermissionNames(std::span<const PluginPermission> permissions) {
    std::vector<std::string> names;
    for (const auto permission : permissions) names.emplace_back(PluginPermissionName(permission));
    std::sort(names.begin(), names.end());
    return names;
}

// 指纹和快照共用的一次遍历：只认普通文件和目录，按上限截断；keepBytes 时把算指纹用的字节留下。
Result<PluginFolderSnapshot> ScanPluginFolder(const std::filesystem::path& root, const PluginFolderLimits& limits, bool keepBytes) {
    const auto fail = [](std::string code, std::string message) {
        return Result<PluginFolderSnapshot>::Failure("Plugins", std::move(code), std::move(message));
    };
    const auto tooLarge = [&] {
        return fail("PLUGIN_FOLDER_TOO_LARGE", "插件目录超过 " + std::to_string(limits.maxFiles) + " 个文件或 "
            + std::to_string(limits.maxBytes / (1024 * 1024)) + " MiB，编辑器不读这么大的插件目录。");
    };
    struct Entry { std::string relative; std::filesystem::path path; std::uint64_t size = 0; };
    std::vector<Entry> entries;
    std::uint64_t total = 0;
    std::error_code error;
    std::filesystem::recursive_directory_iterator it(root, std::filesystem::directory_options::none, error), end;
    if (error) return fail("PLUGIN_FOLDER_READ", "读不了插件目录：" + IO::SystemErrorText(error));
    for (; it != end; it.increment(error)) {
        if (error) return fail("PLUGIN_FOLDER_READ", "读不了插件目录：" + IO::SystemErrorText(error));
        const auto relative = IO::GenericPathUtf8(it->path().lexically_relative(root));
        std::error_code status;
        const auto type = it->symlink_status(status).type();
        if (status) return fail("PLUGIN_FOLDER_READ", "插件目录里有读不了的条目：" + relative + "。");
        if (type == std::filesystem::file_type::directory) continue;
        if (type != std::filesystem::file_type::regular) {
            // 链接和目录联接可能指到插件目录外面，确认时列出的内容就不是实际运行的内容。MSVC 把 mklink /J
            // 建的联接报成单独的类型，is_symlink() 认不出，迭代器也不进去，所以只认普通文件和目录。
            // OneDrive 占位等其他重解析点按普通文件/目录报告，内容照常进指纹，不在这里拒绝。
            const auto attributes = GetFileAttributesW(it->path().c_str());
            const bool reparse = attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
            if (type == std::filesystem::file_type::symlink || reparse)
                return fail("PLUGIN_FOLDER_LINK", "插件目录里有符号链接或目录联接：" + relative + "。");
            return fail("PLUGIN_FOLDER_READ", "插件目录里有读不了的条目：" + relative + "。");
        }
        const auto size = it->file_size(status);
        if (status) return fail("PLUGIN_FOLDER_READ", "读不了文件大小：" + relative + "。");
        total += size;
        if (entries.size() + 1 > limits.maxFiles || total > limits.maxBytes) return tooLarge();
        entries.push_back({relative, it->path(), size});
    }
    std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.relative < b.relative; });
    PluginFolderSnapshot snapshot;
    std::string text;
    std::uint64_t read = 0;
    for (auto& entry : entries) {
        Result<std::string> sha;
        if (keepBytes) {
            // 指纹按实际读到的字节算：遍历之后文件变了，快照和指纹仍是同一份内容。
            auto bytes = IO::ReadFileBytes(entry.path, limits.maxBytes);
            if (!bytes.Succeeded() || !bytes.value) return fail("PLUGIN_FOLDER_READ", "读不了文件：" + entry.relative + "。");
            entry.size = bytes.value->size();
            read += entry.size;
            if (read > limits.maxBytes) return tooLarge();
            sha = Sha256(*bytes.value);
            snapshot.files.emplace(entry.relative, std::move(*bytes.value));
        } else {
            sha = Sha256File(entry.path);
        }
        if (!sha.Succeeded() || !sha.value) return fail("PLUGIN_FOLDER_READ", "读不了文件：" + entry.relative + "。");
        text += entry.relative + "\t" + std::to_string(entry.size) + "\t" + *sha.value + "\n";
        snapshot.listing.push_back({entry.relative, entry.size, *sha.value});
    }
    const auto digest = Sha256Text(text);
    if (!digest.Succeeded() || !digest.value) return fail("PLUGIN_FOLDER_READ", "无法计算插件目录指纹。");
    snapshot.fingerprint = {*digest.value, entries.size(), keepBytes ? read : total};
    return Result<PluginFolderSnapshot>::Success(std::move(snapshot));
}
} // namespace

Result<PluginFolderFingerprint> FingerprintPluginFolder(const std::filesystem::path& root, const PluginFolderLimits& limits) {
    auto scanned = ScanPluginFolder(root, limits, false);
    if (!scanned.Succeeded() || !scanned.value) return Result<PluginFolderFingerprint>{std::nullopt, std::move(scanned.diagnostics)};
    return Result<PluginFolderFingerprint>::Success(scanned.value->fingerprint);
}

Result<PluginFolderSnapshot> ReadPluginFolderSnapshot(const std::filesystem::path& root, const PluginFolderLimits& limits) {
    return ScanPluginFolder(root, limits, true);
}

Result<PluginFolderSnapshot> ListPluginFolder(const std::filesystem::path& root, const PluginFolderLimits& limits) {
    return ScanPluginFolder(root, limits, false);
}

std::string EncodePluginGrant(const PluginGrant& grant) {
    auto permissions = grant.permissions;
    std::sort(permissions.begin(), permissions.end());
    return Json{{"id", grant.id}, {"fingerprint", grant.fingerprint}, {"root", grant.root}, {"permissions", permissions}}.dump();
}

std::optional<PluginGrant> DecodePluginGrant(std::string_view text) {
    try {
        const auto json = Json::parse(text);
        if (!json.is_object() || json.size() != 4) return std::nullopt;
        PluginGrant grant;
        grant.id = json.at("id").get<std::string>();
        grant.fingerprint = json.at("fingerprint").get<std::string>();
        grant.root = json.at("root").get<std::string>();
        grant.permissions = json.at("permissions").get<std::vector<std::string>>();
        std::sort(grant.permissions.begin(), grant.permissions.end());
        if (!ValidatePluginId(grant.id).Succeeded() || grant.fingerprint.size() != 64 || grant.root.empty()) return std::nullopt;
        return grant;
    } catch (const Json::exception&) {
        return std::nullopt;
    }
}

std::string PluginGrantSettingsKey(std::string_view pluginId) {
    return "plugins/grants/" + std::string(pluginId);
}

PluginGrant MakePluginGrant(std::string_view id, std::string_view fingerprint, std::string_view root,
    std::span<const PluginPermission> permissions) {
    return {std::string(id), std::string(fingerprint), std::string(root), PermissionNames(permissions)};
}

std::optional<std::string> GrantMismatch(const PluginGrant* grant, std::string_view id, std::string_view fingerprint,
    std::string_view root, std::span<const PluginPermission> permissions) {
    if (!grant || grant->id != id) return std::string("还没有确认启用这个插件。");
    // Windows 路径不分大小写；插件被挪了位置要重新确认（确认框里写的是原来的目录）。
    if (Lower(grant->root) != Lower(root)) return std::string("插件目录和确认时不同，需要重新确认。");
    if (grant->fingerprint != fingerprint) return std::string("插件文件在确认之后改动过，需要重新确认。");
    if (grant->permissions != PermissionNames(permissions)) return std::string("插件申请的权限和确认时不同，需要重新确认。");
    return std::nullopt;
}

bool IsProtectedPluginSettingsKey(std::string_view key) {
    auto normalized = Lower(key);
    std::replace(normalized.begin(), normalized.end(), '\\', '/');
    while (normalized.starts_with('/')) normalized.erase(0, 1);
    return normalized == "plugins/enabled" || normalized == "plugins/disabled" || normalized == "plugins/grants"
        || normalized == "plugins/tryuntested"
        || normalized.starts_with("plugins/grants/") || normalized == "plugins/project" || normalized.starts_with("plugins/project/");
}

Result<std::string> PluginSettingsKey(std::string_view pluginId, std::string_view key) {
    const auto fail = [&](std::string code, std::string why) {
        return Result<std::string>::Failure("Plugins", std::move(code), "插件“" + std::string(pluginId) + "”的设置键“"
            + std::string(key) + "”" + std::move(why));
    };
    if (const auto id = ValidatePluginId(pluginId); !id.Succeeded()) return Result<std::string>{std::nullopt, id.diagnostics};
    if (IsProtectedPluginSettingsKey(key))
        return fail("PLUGIN_SETTINGS_KEY_PROTECTED", "是编辑器的插件授权或启用设置，只能由用户在插件页改，已拒绝。");
    if (key.empty() || key.size() > 200) return fail("PLUGIN_SETTINGS_KEY_INVALID", "不能为空，也不能超过 200 字节。");
    std::string relative(key);
    std::replace(relative.begin(), relative.end(), '\\', '/');
    std::size_t begin = 0;
    while (begin <= relative.size()) {
        const auto slash = relative.find('/', begin);
        const auto segment = std::string_view(relative).substr(begin, slash == std::string::npos ? std::string::npos : slash - begin);
        if (segment.empty() || segment == "." || segment == "..")
            return fail("PLUGIN_SETTINGS_KEY_INVALID", "有空段、“.”或“..”；只能写插件自己的设置。");
        if (std::any_of(segment.begin(), segment.end(), [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7f; }))
            return fail("PLUGIN_SETTINGS_KEY_INVALID", "含控制字符。");
        if (slash == std::string::npos) break;
        begin = slash + 1;
    }
    auto full = "plugins/settings/" + std::string(pluginId) + "/" + relative;
    if (IsProtectedPluginSettingsKey(full))
        return fail("PLUGIN_SETTINGS_KEY_PROTECTED", "是编辑器的插件授权或启用设置，只能由用户在插件页改，已拒绝。");
    return Result<std::string>::Success(std::move(full));
}

} // namespace War3Map::Plugins
