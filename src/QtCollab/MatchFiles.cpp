#include "MatchFiles.h"

#include "War3MapCore/Hash.h"

namespace War3Map::QtCollab::MatchFiles {
namespace {
constexpr wchar_t kPrefix[] = L"match-";
} // namespace

std::filesystem::path FileOf(const std::filesystem::path& folder, const std::string& sha256) {
    const auto part = sha256.substr(0, 16);
    return folder / (kPrefix + std::wstring(part.begin(), part.end()) + L".w3x");
}
bool Here(const std::filesystem::path& folder, const std::string& sha256) {
    const auto file = FileOf(folder, sha256);
    std::error_code error;
    if (!std::filesystem::is_regular_file(file, error)) return false;
    const auto hash = Sha256File(file);
    return hash.Succeeded() && *hash.value == sha256;
}
void DropOthers(const std::filesystem::path& folder, const std::string& sha256) {
    const auto keep = FileOf(folder, sha256).filename();
    std::error_code error;
    for (const auto& one : std::filesystem::directory_iterator(folder, error))
        if (const auto name = one.path().filename(); name != keep && name.wstring().starts_with(kPrefix)) std::filesystem::remove(one.path(), error);
}

} // namespace War3Map::QtCollab::MatchFiles
