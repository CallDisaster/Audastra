#pragma once
// 第三方插件的确认：目录指纹、授权记录、受保护的设置键。用户目录和项目目录里的插件，
// 只有用户在插件页确认过、且目录内容（指纹）和确认时一样，才可能运行。只读数据，不执行任何插件代码。

#include "War3MapCore/Plugins/PluginManifest.h"
#include "War3MapCore/Types.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Plugins {

// 算指纹的成本上限（渲染会话审定 H）：超过就判清单无效，免得启动时读大目录。
struct PluginFolderLimits {
    std::size_t maxFiles = 4096;
    std::uint64_t maxBytes = 64ull * 1024 * 1024;
};

struct PluginFolderFingerprint {
    std::string sha256;  // 全部文件按相对路径排序后，每行“路径\t字节数\tSHA-256”拼起来的 SHA-256
    std::size_t files = 0;
    std::uint64_t bytes = 0;
};

// 目录里有符号链接或重解析点、文件读不了、超过上限时失败并写明原因（PLUGIN_FOLDER_*）。
[[nodiscard]] Result<PluginFolderFingerprint> FingerprintPluginFolder(const std::filesystem::path& root,
    const PluginFolderLimits& limits = {});

// 用户确认时记下的授权：指纹、权限和目录。三样都对得上才算已确认。
struct PluginGrant {
    std::string id, fingerprint, root;  // root 为 UTF-8 绝对路径
    std::vector<std::string> permissions;
    auto operator<=>(const PluginGrant&) const = default;
};
// 用户在确认框点“启用”时记下的授权：权限名排好序，和 GrantMismatch 的比对口径一致。
[[nodiscard]] PluginGrant MakePluginGrant(std::string_view id, std::string_view fingerprint, std::string_view root,
    std::span<const PluginPermission> permissions);
[[nodiscard]] std::string EncodePluginGrant(const PluginGrant& grant);
[[nodiscard]] std::optional<PluginGrant> DecodePluginGrant(std::string_view json);

// 授权记录存在设置键 plugins/grants/<id>。
[[nodiscard]] std::string PluginGrantSettingsKey(std::string_view pluginId);
// 对比授权与当前插件：对不上时返回原因（给插件页显示），对得上返回空。
[[nodiscard]] std::optional<std::string> GrantMismatch(const PluginGrant* grant, std::string_view id,
    std::string_view fingerprint, std::string_view root, std::span<const PluginPermission> permissions);

// 只能由用户在插件页改的设置键：plugins/grants/*、plugins/enabled、plugins/project/*（渲染会话审定 E）。
// MCP、CLI、命令行参数都不得写这些键；以后增加写编辑器设置的工具时，必须先用它拒绝。
[[nodiscard]] bool IsProtectedPluginSettingsKey(std::string_view key);

} // namespace War3Map::Plugins
