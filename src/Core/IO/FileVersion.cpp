#include "War3MapCore/IO/FileVersion.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include <cstddef>
#include <vector>

namespace War3Map::IO {

std::optional<FileVersion> ReadFileVersion([[maybe_unused]] const std::filesystem::path& file) {
#ifdef _WIN32
    DWORD ignored = 0;
    const auto bytes = GetFileVersionInfoSizeW(file.c_str(), &ignored);
    if (!bytes) return std::nullopt;
    std::vector<std::byte> data(bytes);
    if (!GetFileVersionInfoW(file.c_str(), 0, bytes, data.data())) return std::nullopt;
    VS_FIXEDFILEINFO* info = nullptr;
    UINT length = 0;
    if (!VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &length) || !info || length < sizeof(*info)) return std::nullopt;
    return FileVersion{HIWORD(info->dwFileVersionMS), LOWORD(info->dwFileVersionMS), HIWORD(info->dwFileVersionLS), LOWORD(info->dwFileVersionLS)};
#else
    return std::nullopt;
#endif
}

std::string VersionText(const FileVersion& version) {
    return std::to_string(version.first) + "." + std::to_string(version.second) + "." + std::to_string(version.third) + "." + std::to_string(version.fourth);
}

} // namespace War3Map::IO
