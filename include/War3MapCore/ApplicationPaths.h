#pragma once
#include <filesystem>
#include <string>
#include <string_view>

namespace War3Map {
inline constexpr char kEditorSettingsOrganization[] = "CallDisaster";
inline constexpr char kEditorSettingsApplication[] = "Audastra";
inline constexpr char kExternalDependenciesSettingsKey[] = "mapTest/externalDependenciesDirectory";
// 设置档：空为默认（CallDisaster/Audastra），否则读写 CallDisaster/Audastra-<档名>。
// 编辑器和独立 MCP 进程都按启动参数 --settings-profile 设一次，进程里所有读设置的地方都走同一个档。
// 档名 1 至 48 位 ASCII 字母、数字、下划线或连字符，首位须为字母或数字。
[[nodiscard]] bool IsValidEditorSettingsProfile(std::string_view profile) noexcept;
// 档名不合法时不改动并返回 false。
[[nodiscard]] bool SetEditorSettingsProfile(std::string_view profile);
[[nodiscard]] std::string EditorSettingsProfile();
[[nodiscard]] std::string EditorSettingsApplicationName();
[[nodiscard]] std::filesystem::path ReadEditorExternalDependenciesSetting();
// 安装根的唯一规则：便携包bin旁有发布清单时取父目录，否则取可执行文件目录。
[[nodiscard]] std::filesystem::path InstallationRootFromExecutableDirectory(const std::filesystem::path& directory);
[[nodiscard]] std::filesystem::path CurrentInstallationRoot();
} // namespace War3Map
