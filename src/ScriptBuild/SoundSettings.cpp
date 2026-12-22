#include "SoundSettings.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>

namespace War3Map::Script::detail {
namespace {

using MapData::IsSoundDefaultInteger;
using MapData::IsSoundDefaultReal;

constexpr float kSame = 0.00000023841858f; // 原版比较两个数值是否相同的界限

SoundSettings KeepExplicit(const MapData::SoundRecord& sound, bool hasLabel) {
    SoundSettings result{sound};
    const auto explicitGroup = [&](std::initializer_list<bool> defaults, std::string_view name) {
        const bool first = *defaults.begin();
        if (std::any_of(defaults.begin(), defaults.end(), [first](bool value) { return value != first; })) {
            if (!result.unknownGroup) result.unknownGroup = name;
            return false;
        }
        return !first;
    };
    result.channel = !IsSoundDefaultInteger(sound.channel);
    result.volume = !IsSoundDefaultInteger(sound.volume);
    result.pitch = !IsSoundDefaultReal(sound.pitch);
    if (sound.Is3D()) {
        result.distances = explicitGroup({IsSoundDefaultReal(sound.minDistance), IsSoundDefaultReal(sound.maxDistance)}, "距离参数");
        result.distanceCutoff = !IsSoundDefaultReal(sound.distanceCutoff);
        result.coneAngles = explicitGroup({IsSoundDefaultReal(sound.coneAngleInside), IsSoundDefaultReal(sound.coneAngleOutside),
            IsSoundDefaultInteger(sound.coneOutsideVolume)}, "锥体角度参数");
        result.coneOrientation = explicitGroup({IsSoundDefaultReal(sound.coneOrientation[0]), IsSoundDefaultReal(sound.coneOrientation[1]),
            IsSoundDefaultReal(sound.coneOrientation[2])}, "锥体朝向参数");
    }
    const bool spatialDefaults = IsSoundDefaultReal(sound.minDistance) || IsSoundDefaultReal(sound.maxDistance) || IsSoundDefaultReal(sound.distanceCutoff)
        || IsSoundDefaultReal(sound.coneAngleInside) || IsSoundDefaultReal(sound.coneAngleOutside) || IsSoundDefaultInteger(sound.coneOutsideVolume)
        || std::any_of(sound.coneOrientation.begin(), sound.coneOrientation.end(), IsSoundDefaultReal);
    result.fromLabel = hasLabel && (!result.channel || !result.volume || !result.pitch || spatialDefaults
        || IsSoundDefaultInteger(sound.priority) || IsSoundDefaultReal(sound.pitchVariance));
    return result;
}

} // namespace

SoundSettings ResolveSoundSettings(const MapData::SoundRecord& source, bool hasLabel, const std::optional<SoundDefaults>& defaults) {
    if (!defaults) return KeepExplicit(source, hasLabel);
    SoundSettings result{source};
    result.fromLabel = hasLabel;
    auto& sound = result.sound;
    // 填上默认值，并返回这一项要不要写。
    const auto integer = [hasLabel](std::int32_t& value, std::int32_t standard) {
        if (IsSoundDefaultInteger(value)) value = standard;
        return !hasLabel || value != standard;
    };
    const auto real = [hasLabel](float& value, float standard) {
        if (IsSoundDefaultReal(value)) value = standard;
        return !hasLabel || std::fabs(value - standard) >= kSame;
    };
    // 同组每一项都要先填好，所以用不短路的 |。
    result.channel = integer(sound.channel, defaults->channel);
    result.volume = integer(sound.volume, defaults->volume);
    result.pitch = real(sound.pitch, defaults->pitch);
    if (!sound.Is3D()) return result;
    result.distances = real(sound.minDistance, defaults->minDistance) | real(sound.maxDistance, defaults->maxDistance);
    result.distanceCutoff = real(sound.distanceCutoff, defaults->distanceCutoff);
    result.coneAngles = real(sound.coneAngleInside, defaults->coneAngleInside) | real(sound.coneAngleOutside, defaults->coneAngleOutside)
        | integer(sound.coneOutsideVolume, defaults->coneOutsideVolume);
    result.coneOrientation = real(sound.coneOrientation[0], defaults->coneOrientation[0])
        | real(sound.coneOrientation[1], defaults->coneOrientation[1]) | real(sound.coneOrientation[2], defaults->coneOrientation[2]);
    return result;
}

} // namespace War3Map::Script::detail
