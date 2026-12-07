#include "War3MapCore/ApplicationPaths.h"
#include <Windows.h>
#include <array>
#include <algorithm>
#include <iterator>
#include <mutex>
#include <string_view>

namespace War3Map {
namespace {
std::mutex profileMutex;
std::string& ProfileStorage() {
    static std::string profile;
    return profile;
}
} // namespace

bool IsValidEditorSettingsProfile(std::string_view profile) noexcept {
    if (profile.empty() || profile.size() > 48) return false;
    const auto alnum = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); };
    if (!alnum(profile.front())) return false;
    return std::all_of(profile.begin(), profile.end(), [&](char c) { return alnum(c) || c == '_' || c == '-'; });
}

bool SetEditorSettingsProfile(std::string_view profile) {
    if (!profile.empty() && !IsValidEditorSettingsProfile(profile)) return false;
    std::lock_guard lock(profileMutex);
    ProfileStorage() = std::string(profile);
    return true;
}

std::string EditorSettingsProfile() {
    std::lock_guard lock(profileMutex);
    return ProfileStorage();
}

std::string EditorSettingsApplicationName() {
    const auto profile = EditorSettingsProfile();
    return profile.empty() ? std::string(kEditorSettingsApplication) : std::string(kEditorSettingsApplication) + "-" + profile;
}

std::filesystem::path ReadEditorExternalDependenciesSetting() {
    // Qt NativeFormat 使用当前用户 Software 下的产品键（随设置档）。
    std::wstring product = L"Software\\";
    product.append(std::begin(kEditorSettingsOrganization), std::end(kEditorSettingsOrganization) - 1);
    product += L'\\';
    const auto application = EditorSettingsApplicationName();
    product.append(application.begin(), application.end());
    std::wstring key(std::begin(kExternalDependenciesSettingsKey), std::end(kExternalDependenciesSettingsKey) - 1);
    std::replace(key.begin(), key.end(), L'/', L'\\');
    const auto slash = key.rfind(L'\\');
    product += L'\\' + key.substr(0, slash);
    std::array<wchar_t, 4096> value{};
    DWORD bytes = static_cast<DWORD>(sizeof(value));
    if (RegGetValueW(HKEY_CURRENT_USER, product.c_str(), key.c_str() + slash + 1,
        RRF_RT_REG_SZ, nullptr, value.data(), &bytes) != ERROR_SUCCESS) return {};
    std::wstring_view text(value.data());
    const auto first = text.find_first_not_of(L" \t\r\n");
    if (first == std::wstring_view::npos) return {};
    return std::filesystem::path(text.substr(first, text.find_last_not_of(L" \t\r\n") - first + 1));
}

std::filesystem::path InstallationRootFromExecutableDirectory(const std::filesystem::path& directory) {
    std::error_code error;
    const auto canonical = std::filesystem::canonical(directory, error);
    if (error) return {};
    if (canonical.filename() == L"bin" && std::filesystem::is_regular_file(canonical.parent_path() / "manifest.json", error) && !error)
        return canonical.parent_path();
    return canonical;
}
std::filesystem::path CurrentInstallationRoot() {
    std::array<wchar_t, 32768> buffer{};
    const auto size = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (!size || size >= buffer.size()) return {};
    return InstallationRootFromExecutableDirectory(std::filesystem::path(std::wstring(buffer.data(), size)).parent_path());
}
} // namespace War3Map
