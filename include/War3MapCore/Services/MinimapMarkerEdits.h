#pragma once

#include "War3MapCore/MapArchiveSession.h"
#include "War3MapCore/MapData/MapMinimapMarkers.h"
#include "War3MapCore/MapData/NativeMinimapMarkers.h"

namespace War3Map::Services {

inline constexpr char kMinimapMarkerProvenance[] = "audastra\\minimap-markers.bin";

enum class MinimapMarkerOrigin { Legacy, Generated, Author };
// Reset 丢掉手动图标，全部改回按单位自动生成。
enum class MinimapMarkerOperation { Add, Remove, Move, Reset };

struct MinimapMarkerEdit {
    MinimapMarkerOperation operation;
    // Zero-based row in the exact revision returned by Read.
    std::size_t row = 0;
    MapData::MinimapMarkerRecord value;
};

struct MinimapMarkerView {
    std::string revision;
    bool legacy = false;
    std::vector<MapData::MinimapMarkerRecord> records;
    std::vector<MinimapMarkerOrigin> origins;
};

struct MinimapMarkerProjection {
    std::vector<std::byte> markers;
    std::vector<std::byte> provenance;
    std::size_t count = 0;
};

// Native MMP remains a plain v0 member. The private sidecar binds its complete
// SHA, the generated prefix, and explicit suppressions of generated rows.
// 别的编辑器存的图没有归属记录：只有整份图标和按同一张图算出来的完全一样时（Adopt）才当成自动图标，
// 不拿单条记录的类型、坐标或颜色去猜。
class MinimapMarkerEdits {
public:
    [[nodiscard]] static Result<MinimapMarkerEdits> Read(const MapArchiveSession& archive,
        std::span<const std::byte> pending = {});
    [[nodiscard]] Result<MinimapMarkerView> View() const;
    // generated 是按这张已保存的图算出来的图标，只有 Reset 用到。
    [[nodiscard]] Result<std::vector<std::byte>> Apply(std::string_view revision,
        std::span<const MinimapMarkerEdit> edits, std::span<const std::byte> generated = {}) const;
    // generated 同上。图标原来就是自动生成的，就接着自动更新；作者挪走、删掉的记成不再生成。
    [[nodiscard]] bool Adopt(std::span<const std::byte> generated);
    // 地图尺寸或可玩范围变了：手动图标和删掉的自动图标跟着地面换位置。
    void Reframe(const MapData::NativeMinimapMarkerFrame& from, const MapData::NativeMinimapMarkerFrame& to);
    [[nodiscard]] Result<MinimapMarkerProjection> Project(std::span<const std::byte> generated) const;
    [[nodiscard]] bool UsesGenerator() const noexcept { return managed_; }
    [[nodiscard]] bool Empty() const noexcept { return visibleGenerated_.empty() && author_.empty(); }
    [[nodiscard]] bool HasPending() const noexcept { return pending_; }
    [[nodiscard]] bool HasStoredProvenance() const noexcept { return stored_; }
    // 地图里有没有 war3map.mmp（空的也算有）。
    [[nodiscard]] bool HasMember() const noexcept { return member_; }

private:
    bool managed_ = false, pending_ = false, stored_ = false, member_ = false;
    int reach_ = 0; // 换过位置以后，删掉的自动图标在几格以内找
    std::string sourceIdentity_, archiveIdentity_;
    std::vector<MapData::MinimapMarkerRecord> original_, visibleGenerated_, author_, suppressed_;
};

} // namespace War3Map::Services
