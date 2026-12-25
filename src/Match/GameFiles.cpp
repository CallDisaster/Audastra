#include "GameFiles.h"

#include "War3MapCore/IO/PathText.h"
#include "War3MapCore/ScriptLimits.h"
#include "War3MapCore/Text/TextUtil.h"

#include <fstream>
#include <iterator>
#include <system_error>
#include <utility>

namespace War3Map::Match {
namespace {
using Found = Result<std::optional<std::string>>;

Found ReadLoose(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    std::string text{std::istreambuf_iterator<char>(file), {}};
    if (!file) return Found::Failure("Map.Match", "MATCH_GAME_FILE", "游戏目录里的 " + IO::PathUtf8(path.filename()) + " 读不出来。");
    return Found::Success(std::move(text));
}
} // namespace

Result<GameFiles> GameFiles::Open(const std::filesystem::path& gameRoot, bool localFiles) {
    auto archives = Game::GameDataSource::MountStrict(gameRoot);
    if (!archives.Succeeded()) return {std::nullopt, std::move(archives.diagnostics)};
    GameFiles files;
    files.archives_ = std::move(*archives.value);
    files.localFiles_ = localFiles;
    return Result<GameFiles>::Success(std::move(files));
}

Result<std::optional<std::string>> GameFiles::Read(std::string_view name, std::string_view set) const {
    for (const auto prefix : {set, std::string_view{}}) {
        const auto path = prefix.empty() ? std::string(name) : std::string(prefix).append("\\").append(name);
        std::optional<Game::GameFileContents> archived;
        if (archives_.HasFile(path)) {
            auto read = archives_.ReadFileBoundedWithSource(path, kScriptBytes);
            if (!read.Succeeded()) return {std::nullopt, std::move(read.diagnostics)};
            archived = std::move(*read.value);
        }
        // 散着的文件盖得过别的归档，盖不过 war3patch.mpq：游戏打开它时说了不看散着的。
        const auto loose = archives_.Root() / path;
        std::error_code error;
        if (localFiles_ && !(archived && Text::LowerAscii(archived->archiveName) == "war3patch.mpq") && std::filesystem::is_regular_file(loose, error)) return ReadLoose(loose);
        if (archived) return Found::Success(std::string(reinterpret_cast<const char*>(archived->bytes.data()), archived->bytes.size()));
    }
    return Found::Success(std::nullopt);
}

Result<MapData::MapSettings> ReadSettings(const Mpq::MpqArchive& map) {
    const auto bytes = map.ReadFileBounded("war3map.w3i", 16u * 1024 * 1024);
    if (!bytes.Succeeded()) return {std::nullopt, bytes.diagnostics};
    return MapData::MapSettings::Parse(*bytes.value);
}

} // namespace War3Map::Match
