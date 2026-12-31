#include "War3MapCore/Services/MinimapMarkerEdits.h"

#include "War3MapCore/Hash.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <new>
#include <optional>
#include <ranges>

namespace War3Map::Services {
namespace {
using Bytes = std::vector<std::byte>;
using Rows = std::vector<MapData::MinimapMarkerRecord>;
constexpr std::size_t kMaximumRows = 65536;
constexpr std::size_t kMmpBytes = 8 + kMaximumRows * 16;
constexpr std::size_t kHeaderBytes = 80;
constexpr std::size_t kSidecarBytes = kHeaderBytes + 3 * kMmpBytes;
constexpr auto kArea = "Minimap.MarkerEdits";
constexpr auto kConflict = "MINIMAP_MARKER_PROVENANCE";
struct Error { std::vector<Diagnostic> diagnostics; };

[[noreturn]] void Fail(const char* code, const char* message) {
    throw Error{Status::Failure(kArea, code, message).diagnostics};
}
template<class T> T Take(Result<T> result) {
    if (!result.Succeeded() || !result.value) throw Error{std::move(result.diagnostics)};
    return std::move(*result.value);
}
template<class T, class F> Result<T> Checked(F work) {
    try { return Result<T>::Success(work()); }
    catch (Error& error) { return {{}, std::move(error.diagnostics)}; }
    catch (const std::bad_alloc&) {
        return Result<T>::Failure(kArea, "MINIMAP_MARKER_BUDGET", "小地图图标分配失败。");
    }
}
void Append(Bytes& target, std::string_view text) {
    const auto input = std::as_bytes(std::span(text));
    target.insert(target.end(), input.begin(), input.end());
}
void Put32(Bytes& target, std::size_t value) {
    for (unsigned i = 0; i < 4; ++i) target.push_back(static_cast<std::byte>((value >> (i * 8)) & 255));
}
std::size_t Get32(std::span<const std::byte> data, std::size_t offset) {
    std::size_t value = 0;
    for (unsigned i = 0; i < 4; ++i)
        value |= std::to_integer<std::size_t>(data[offset + i]) << (8 * i);
    return value;
}
Bytes Mmp(const Rows& rows) {
    return Take(MapData::SerializeMapMinimapMarkers({0, rows}, {kMmpBytes, kMaximumRows}));
}
Rows ParseMmp(std::span<const std::byte> bytes) {
    return Take(MapData::ParseMapMinimapMarkers(bytes, {kMmpBytes, kMaximumRows})).records;
}
struct Document {
    bool managed = false;
    std::string identity;
    Rows visible, author, suppressed;
};
Bytes Encode(const Document& document, bool pending) {
    const auto visible = Mmp(document.visible);
    const auto author = Mmp(document.author);
    const auto suppressed = Mmp(document.suppressed);
    Bytes data;
    data.reserve(kHeaderBytes + visible.size() + author.size() + suppressed.size());
    Append(data, pending ? "AME1" : "AMM1");
    Append(data, document.identity);
    Put32(data, document.managed ? 1 : 0);
    Put32(data, visible.size());
    Put32(data, author.size());
    for (const auto* part : {&visible, &author, &suppressed}) data.insert(data.end(), part->begin(), part->end());
    return data;
}
Document Decode(std::span<const std::byte> bytes, bool pending) {
    if (bytes.size() < kHeaderBytes || bytes.size() > kSidecarBytes ||
        std::memcmp(bytes.data(), pending ? "AME1" : "AMM1", 4) != 0)
        Fail(kConflict, "小地图图标归属记录版本或长度无效。");
    Document output;
    output.identity.assign(reinterpret_cast<const char*>(bytes.data() + 4), 64);
    const auto flags = Get32(bytes, 68), visible = Get32(bytes, 72), author = Get32(bytes, 76);
    bytes = bytes.subspan(kHeaderBytes);
    if (flags > 1 || visible > bytes.size() || author > bytes.size() - visible)
        Fail(kConflict, "小地图图标归属记录长度无效。");
    output.managed = flags != 0;
    output.visible = ParseMmp(bytes.first(visible));
    output.author = ParseMmp(bytes.subspan(visible, author));
    output.suppressed = ParseMmp(bytes.subspan(visible + author));
    if ((!output.managed && !output.suppressed.empty()) ||
        output.visible.size() + output.author.size() > kMaximumRows)
        Fail(kConflict, "小地图图标归属记录互相矛盾。");
    return output;
}
Rows Join(const Rows& prefix, const Rows& author) {
    if (prefix.size() + author.size() > kMaximumRows)
        Fail("MINIMAP_MARKER_BUDGET", "生成与手动图标总数超过上限。");
    Rows rows = prefix;
    rows.insert(rows.end(), author.begin(), author.end());
    return rows;
}
// 颜色每个通道差 1 以内算同一个：0.8.4 和更早的版本解码玩家颜色贴图时会差 1。
bool SameLook(const MapData::MinimapMarkerRecord& left, const MapData::MinimapMarkerRecord& right) {
    if (left.typeRaw != right.typeRaw) return false;
    for (std::size_t channel = 0; channel < left.colorBgra.size(); ++channel)
        if (std::abs(int(left.colorBgra[channel]) - int(right.colorBgra[channel])) > 1) return false;
    return true;
}
// 从 rows 里拿掉 wanted 说的那些，每条最多拿一次，先找正好的位置再往外找 reach 格。
// 返回值和 wanted 一一对应：真正拿掉的那条；没找到的原样留着。
Rows TakeOut(Rows& rows, const Rows& wanted, int reach) {
    if (wanted.empty()) return {};
    std::multimap<std::array<std::int32_t, 2>, std::size_t> places;
    for (std::size_t i = 0; i < rows.size(); ++i) places.emplace(rows[i].positionRaw, i);
    std::vector<bool> taken(rows.size());
    const auto find = [&](const MapData::MinimapMarkerRecord& row) -> std::optional<std::size_t> {
        for (int distance = 0; distance <= reach; ++distance)
            for (int dy = -distance; dy <= distance; ++dy)
                for (int dx = -distance; dx <= distance; ++dx) {
                    if (std::max(std::abs(dx), std::abs(dy)) != distance) continue;
                    const auto [first, last] = places.equal_range({row.positionRaw[0] + dx, row.positionRaw[1] + dy});
                    for (auto at = first; at != last; ++at)
                        if (!taken[at->second] && SameLook(rows[at->second], row)) return at->second;
                }
        return std::nullopt;
    };
    Rows result;
    result.reserve(wanted.size());
    for (const auto& row : wanted) {
        const auto index = find(row);
        if (index) taken[*index] = true;
        result.push_back(index ? rows[*index] : row);
    }
    Rows left;
    left.reserve(rows.size());
    for (std::size_t i = 0; i < rows.size(); ++i) if (!taken[i]) left.push_back(rows[i]);
    rows = std::move(left);
    return result;
}
bool ValidPosition(const MapData::MinimapMarkerRecord& value) {
    return std::ranges::all_of(value.positionRaw, [](auto coordinate) { return coordinate >= 0 && coordinate <= 255; });
}
} // namespace

Result<MinimapMarkerEdits> MinimapMarkerEdits::Read(const MapArchiveSession& archive,
    std::span<const std::byte> pending) {
    return Checked<MinimapMarkerEdits>([&] {
        const std::array<std::string, 2> names{"war3map.mmp", kMinimapMarkerProvenance};
        ArchiveExactMemberLimits limits;
        limits.memberCount = names.size(); limits.memberBytes = kSidecarBytes;
        limits.totalBytes = kMmpBytes + kSidecarBytes;
        const auto files = Take(archive.CaptureExactMembers(names, limits));
        const auto& native = files[0];
        const auto& metadata = files[1];
        // A missing or empty member contains no records to reclassify. A
        // nonempty member must still pass the native codec before any edit.
        auto original = native.present && !native.bytes.empty() ? ParseMmp(native.bytes) : Rows{};
        MinimapMarkerEdits output;
        output.member_ = native.present && !native.bytes.empty(); // 空文件和没有一样，保存时补上
        output.original_ = original;
        output.archiveIdentity_ = archive.SourceSha256();
        output.sourceIdentity_ = Take(Sha256(native.bytes));
        Document state{original.empty(), output.sourceIdentity_, std::move(original), {}, {}};
        if (metadata.present) {
            auto loaded = Decode(metadata.bytes, false);
            if (!native.present || loaded.identity != state.identity ||
                Join(loaded.visible, loaded.author) != state.visible)
                Fail(kConflict, "当前图标与归属记录不符；保留地图中的原图标。");
            state = std::move(loaded);
            output.stored_ = true;
        }
        if (!pending.empty()) {
            auto staged = Decode(pending, true);
            // 作者点过“恢复自动图标”以后，暂存的一份会比地图里的多一个“自动”。
            if (staged.identity != state.identity || (state.managed && !staged.managed))
                Fail("MINIMAP_MARKER_STALE", "图标编辑来源已变化，请重新读取。");
            state = std::move(staged);
            output.pending_ = true;
        }
        output.managed_ = state.managed;
        output.visibleGenerated_ = std::move(state.visible);
        output.author_ = std::move(state.author);
        output.suppressed_ = std::move(state.suppressed);
        return output;
    });
}

Result<MinimapMarkerView> MinimapMarkerEdits::View() const {
    return Checked<MinimapMarkerView>([&] {
        MinimapMarkerView view;
        view.legacy = !managed_;
        view.records = Join(visibleGenerated_, author_);
        view.origins.assign(visibleGenerated_.size(), managed_ ? MinimapMarkerOrigin::Generated : MinimapMarkerOrigin::Legacy);
        view.origins.resize(view.records.size(), MinimapMarkerOrigin::Author);
        auto bytes = Encode({managed_, sourceIdentity_, visibleGenerated_, author_, suppressed_}, true);
        Append(bytes, archiveIdentity_);
        view.revision = Take(Sha256(bytes));
        return view;
    });
}

bool MinimapMarkerEdits::Adopt(std::span<const std::byte> generated) {
    if (managed_) return true;
    auto parsed = MapData::ParseMapMinimapMarkers(generated, {kMmpBytes, kMaximumRows});
    if (!parsed.Succeeded() || !parsed.value) return false;
    auto rows = std::move(parsed.value->records);
    const auto same = [](const auto& left, const auto& right) {
        return left.positionRaw == right.positionRaw && SameLook(left, right);
    };
    if (!stored_ && !std::ranges::equal(rows, original_, same)) return false;
    // 以前存过归属、旧图标又一个不剩：看不出原来是不是自动的，就当作者不要自动图标。
    if (stored_ && visibleGenerated_.empty()) return false;
    // 列着的旧图标都是自动的，少掉的就是作者挪走、删掉的。
    const auto total = rows.size();
    (void)TakeOut(rows, visibleGenerated_, 0);
    if (total - rows.size() != visibleGenerated_.size()) return false;
    suppressed_ = std::move(rows);
    managed_ = true;
    return true;
}

void MinimapMarkerEdits::Reframe(const MapData::NativeMinimapMarkerFrame& from,
    const MapData::NativeMinimapMarkerFrame& to) {
    if (from == to) return;
    for (auto* rows : {&visibleGenerated_, &author_, &suppressed_})
        for (auto& row : *rows) row.positionRaw = MapData::MoveNativeMinimapMarker(from, to, row.positionRaw);
    double scale = 1;
    for (std::size_t axis = 0; axis < 2; ++axis) {
        const auto pixelsPerWorld = [axis](const MapData::NativeMinimapMarkerFrame& frame) {
            return (frame.pixelRectangle[axis + 2] - frame.pixelRectangle[axis])
                / (double(frame.worldRectangle[axis + 2]) - frame.worldRectangle[axis]);
        };
        scale = std::max(scale, pixelsPerWorld(to) / pixelsPerWorld(from));
    }
    reach_ = std::isfinite(scale) ? static_cast<int>(std::clamp(std::ceil(scale / 2), 1.0, 16.0)) : 1;
}

Result<std::vector<std::byte>> MinimapMarkerEdits::Apply(std::string_view revision,
    std::span<const MinimapMarkerEdit> edits, std::span<const std::byte> generated) const {
    return Checked<Bytes>([&] {
        if (Take(View()).revision != revision)
            Fail("MINIMAP_MARKER_STALE", "图标行已变化，请重新读取。");
        if (edits.empty() || edits.size() > 1024)
            Fail("MINIMAP_MARKER_BUDGET", "一次编辑须包含 1 至 1024 条图标操作。");
        Document result{managed_, sourceIdentity_, visibleGenerated_, author_, suppressed_};
        for (const auto& edit : edits) {
            if (edit.operation == MinimapMarkerOperation::Add) {
                if (edit.value.typeRaw < 0 || edit.value.typeRaw > 2 || !ValidPosition(edit.value))
                    Fail("MINIMAP_MARKER_VALUE", "新图标类型须为 0 至 2，坐标须为 0 至 255。");
                result.author.push_back(edit.value);
            } else if (edit.operation == MinimapMarkerOperation::Move || edit.operation == MinimapMarkerOperation::Remove) {
                const auto count = result.visible.size();
                const bool move = edit.operation == MinimapMarkerOperation::Move;
                if (edit.row >= count + result.author.size() || (move && !ValidPosition(edit.value)))
                    Fail("MINIMAP_MARKER_VALUE", "图标行不存在，或坐标超出 0 至 255。");
                if (edit.row < count) {
                    auto position = result.visible.begin() + edit.row;
                    auto moved = *position;
                    if (move && moved.positionRaw == edit.value.positionRaw) continue;
                    if (result.managed) result.suppressed.push_back(moved);
                    result.visible.erase(position);
                    if (move) {
                        moved.positionRaw = edit.value.positionRaw;
                        result.author.push_back(moved);
                    }
                } else {
                    auto position = result.author.begin() + (edit.row - count);
                    if (move) position->positionRaw = edit.value.positionRaw;
                    else result.author.erase(position);
                }
            } else if (edit.operation == MinimapMarkerOperation::Reset) {
                if (generated.empty()) Fail("MINIMAP_MARKER_VALUE", "没有按单位算出来的图标，恢复不了。");
                result.managed = true;
                result.visible = ParseMmp(generated);
                result.author.clear();
                result.suppressed.clear();
            } else {
                Fail("MINIMAP_MARKER_VALUE", "未知图标操作。");
            }
            if (result.visible.size() + result.author.size() > kMaximumRows || result.suppressed.size() > kMaximumRows)
                Fail("MINIMAP_MARKER_BUDGET", "小地图图标超过记录预算。");
        }
        return Encode(result, true);
    });
}

Result<MinimapMarkerProjection> MinimapMarkerEdits::Project(std::span<const std::byte> generated) const {
    return Checked<MinimapMarkerProjection>([&] {
        const bool automatic = managed_ && !generated.empty();
        auto prefix = automatic ? ParseMmp(generated) : visibleGenerated_;
        auto hidden = automatic ? TakeOut(prefix, suppressed_, reach_) : suppressed_;
        const auto rows = Join(prefix, author_);
        auto markers = Mmp(rows);
        auto sidecar = Encode({managed_, Take(Sha256(markers)), std::move(prefix), author_, std::move(hidden)}, false);
        return MinimapMarkerProjection{std::move(markers), std::move(sidecar), rows.size()};
    });
}

} // namespace War3Map::Services
