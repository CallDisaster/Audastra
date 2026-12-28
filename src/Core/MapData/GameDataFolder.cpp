#include "War3MapCore/MapData/GameDataFolder.h"

#include "War3MapCore/MapArchiveSession.h"
#include "War3MapCore/MapData/MapSettings.h"

namespace War3Map::MapData {

bool UsesCustomGameData(const MapSettings& settings) noexcept {
    constexpr std::uint32_t melee = 0x4; // W3I 的地图选项
    return settings.gameDataSet == 1 || (settings.gameDataSet != 2 && !(settings.flags & melee));
}

std::string GameDataFolder(const MapSettings& settings) { return UsesCustomGameData(settings) ? "Custom_V1" : "Melee_V1"; }

std::string GameDataFolder(std::span<const std::byte> w3i) {
    const auto settings = MapSettings::Parse(w3i);
    return settings.value ? GameDataFolder(*settings.value) : std::string();
}

std::string GameDataFolder(const MapArchiveSession& archive) {
    const auto settings = archive.ReadMember("war3map.w3i");
    return settings.value ? GameDataFolder(*settings.value) : std::string();
}

} // namespace War3Map::MapData
