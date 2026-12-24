#pragma once

#include "War3MapCore/Game/GameDataSource.h"
#include "War3MapCore/MapData/MapSettings.h"

#include <optional>
#include <string>
#include <string_view>

namespace War3Map::Match {

// 游戏按名字读自己的文件时，读到的是哪一份。地图里有的永远先用地图的，那一份不归这里管。
class GameFiles final {
public:
    // localFiles：见 ReadsLocalFiles。
    [[nodiscard]] static Result<GameFiles> Open(const std::filesystem::path& gameRoot, bool localFiles);
    // set：盖在上面的那一套资料，例如 Custom_V1，没有时空着。没有这个文件时得到空的。
    [[nodiscard]] Result<std::optional<std::string>> Read(std::string_view name, std::string_view set = {}) const;

private:
    Game::GameDataSource archives_;
    bool localFiles_ = false;
};

[[nodiscard]] Result<MapData::MapSettings> ReadSettings(const Mpq::MpqArchive& map);

} // namespace War3Map::Match
