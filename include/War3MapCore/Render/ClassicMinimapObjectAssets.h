#pragma once

#include "War3MapCore/Render/ClassicMinimapCandidate.h"
#include "War3MapCore/Render/TerrainMinimapAssets.h"
#include "War3MapCore/MapData/MapPlacements.h"
#include "War3MapCore/Render/ClassicMinimapObjectLayer.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace War3Map::Render {

struct ClassicMinimapObjectAssetLimits {
    // 只收紧：此账包含已有Terrain快照载荷和本次新增捕获/快照/解析/SHA预留。
    // 不含已存在的edits历史、MapArchiveSession/MPQ/Game挂载内部、allocator或进程RSS。
    std::size_t maxWorkingBytes = 128u * 1024u * 1024u;
    std::size_t maxObjectMemberBytes = 8u * 1024u * 1024u;
    std::size_t maxCurrentSnapshotBytes = 8u * 1024u * 1024u;
    std::size_t maxCurrentTerrainBytes = 4u * 1024u * 1024u;
    // 解析后的实例仍受界限约束；这是对象图层的输入容量，不是地图编辑器的通用上限。
    std::size_t maxPlacements = 65536;
    std::size_t maxNestedRecords = 262144;
    // 只给实时小地图用，见 ClassicMinimapObjectLayerLimits::approximateUnreadable。
    bool approximateUnreadableObjects = false;
};

enum class ClassicMinimapCapturedObjectState { Missing, ParsedEmpty, Parsed };

struct ClassicMinimapObjectMemberFacts {
    std::string memberName;
    ClassicMinimapCapturedObjectState state = ClassicMinimapCapturedObjectState::Missing;
    std::size_t sourceBytes = 0, currentBytes = 0;
    bool sourcePresent = false, currentPresent = false;
    std::string sourceSha256, currentSha256;
    std::int32_t version = 0, subversion = 0;
    MapData::PlacementRecordLayout recordLayout = MapData::PlacementRecordLayout::Undetermined;
    std::int32_t specialVersion = 0;
    std::size_t ordinaryPlacements = 0, specialPlacements = 0;
    bool parserFullyConsumed = false;
    bool sourceAndCurrentBytesEqual = false;
};

struct ClassicMinimapObjectAssetFacts {
    static constexpr const char* capturePolicy = "source-capture-parsed-objects-v2/native=false";
    // classic最短wire：unit91、doodad42、item/inventory8、ability12、itemset4；
    // W3I player33/force9/random-unit-table13/random-row4/random-item-set4。
    // 每类vector reserve(count)无几何倍增，string额外正文<=wire；固定MapDocument/
    // MapSettings、空string/vector头放入捕获固定预留。16倍覆盖这些typed载荷，调用处
    // 另外加4倍收Snapshot成员原字、W3I原字与当前DOO复制/散列，不是allocator/RSS帽。
    static constexpr std::size_t snapshotScratchBytesPerWireByte = 16;
    std::array<ClassicMinimapObjectMemberFacts, 2> members; // units、doodads
    std::size_t retainedTerrainCapacityBytes = 0;
    std::size_t estimatedExtraPeakBytes = 0, estimatedPeakBytes = 0;
    std::size_t retainedAuxiliaryCapacityBytes = 0;
    // 只对这次源DOO与当前edits相等作证明。输入Terrain的game资源未再捕获/解码。
    bool resourcesCurrentReverified = false;
    bool nativeEditorOrGameVerified = false;
    bool formalSaveAuthorized = false;
};

class ClassicMinimapObjectAssets;

// 调用者串行排除edits写入。仅接受既有真实Terrain快照；源/当前两DOO必须存在性和
// 字节逐项相同，且Missing或唯一有界parser完整读取。非空记录会保留为sealed快照供
// 小地图对象层消费；不会把单位记录误当作装饰物层。失败不move terrain。
// 本接口未提供Current/FrozenOutput/Readback生命周期，只供一次只读冻结候选，不接保存。
[[nodiscard]] Result<ClassicMinimapObjectAssets> CaptureClassicMinimapObjectAssets(
    TerrainMinimapAssetSnapshot&& terrain, const MapArchiveSession& source,
    const MapData::MapDataEditSession& edits, const ClassicMinimapObjectAssetLimits& limits = {},
    std::span<const MemberReplacement> replacements = {}, std::span<const std::string> removals = {});

class ClassicMinimapObjectAssets {
public:
    ClassicMinimapObjectAssets(ClassicMinimapObjectAssets&& other) noexcept
        : terrain_(std::move(other.terrain_)), domain_(std::move(other.domain_)), facts_(std::move(other.facts_)),
          sourceMembers_(std::move(other.sourceMembers_)), identitySha256_(std::move(other.identitySha256_)),
          units_(std::move(other.units_)), doodads_(std::move(other.doodads_)),
          objectLayer_(std::move(other.objectLayer_)),
          captured_(std::exchange(other.captured_, false)) {}
    ClassicMinimapObjectAssets& operator=(ClassicMinimapObjectAssets&& other) noexcept {
        if (this != &other) {
            terrain_ = std::move(other.terrain_); domain_ = std::move(other.domain_); facts_ = std::move(other.facts_);
            sourceMembers_ = std::move(other.sourceMembers_); identitySha256_ = std::move(other.identitySha256_);
            units_ = std::move(other.units_); doodads_ = std::move(other.doodads_);
            objectLayer_ = std::move(other.objectLayer_);
            captured_ = std::exchange(other.captured_, false);
        }
        return *this;
    }
    ClassicMinimapObjectAssets(const ClassicMinimapObjectAssets&) = delete;
    ClassicMinimapObjectAssets& operator=(const ClassicMinimapObjectAssets&) = delete;

    [[nodiscard]] const TerrainMinimapAssetSnapshot& TerrainAssets() const noexcept { return terrain_; }
    // ParsedEmpty事实只能从本sealed对象取得；不转换为旧caller-declared Empty。
    [[nodiscard]] const std::array<ClassicMinimapObjectMemberFacts, 2>& CapturedMembers() const noexcept { return facts_.members; }
    // 解析后的原始摆放记录，生命周期绑定到本次sealed捕获。调用者不得修改或把它们
    // 重新序列化为保存正文；对象类型、showInMM、useMMColor和pathing footprint仍须
    // 由同源物编目录按rawcode解析，缺失时应拒绝绘制而不是猜颜色。
    [[nodiscard]] const MapData::UnitPlacements& Units() const noexcept { return units_; }
    [[nodiscard]] const MapData::DoodadPlacements& Doodads() const noexcept { return doodads_; }
    [[nodiscard]] const ClassicMinimapObjectLayer& ObjectLayer() const noexcept { return objectLayer_; }
    [[nodiscard]] const ClassicMinimapObjectAssetFacts& Facts() const noexcept { return facts_; }
    [[nodiscard]] const std::string& IdentitySha256() const noexcept { return identitySha256_; }

private:
    explicit ClassicMinimapObjectAssets(TerrainMinimapAssetSnapshot&& terrain) : terrain_(std::move(terrain)) {}
    TerrainMinimapAssetSnapshot terrain_;
    ClassicMinimapObjectDomain domain_;
    ClassicMinimapObjectAssetFacts facts_;
    std::array<std::vector<std::byte>, 2> sourceMembers_;
    MapData::UnitPlacements units_;
    MapData::DoodadPlacements doodads_;
    ClassicMinimapObjectLayer objectLayer_;
    std::string identitySha256_;
    bool captured_ = true; // move后源对象不能再次消费捕获资格，不依赖容器的未指定状态。
    friend Result<ClassicMinimapObjectAssets> CaptureClassicMinimapObjectAssets(
        TerrainMinimapAssetSnapshot&&, const MapArchiveSession&, const MapData::MapDataEditSession&,
        const ClassicMinimapObjectAssetLimits&, std::span<const MemberReplacement>, std::span<const std::string>);
    friend Result<ClassicMinimapCandidate> BuildClassicMinimapCandidate(
        const ClassicMinimapObjectAssets&, const TerrainMinimapPostprocessSettings&,
        const ClassicMinimapCandidateLimits&);
    friend Result<ClassicMinimapCandidate> BuildClassicMinimapView(const ClassicMinimapObjectAssets&,
                                                                   const ClassicMinimapViewOptions&,
                                                                   const TerrainMinimapPostprocessSettings&,
                                                                   const ClassicMinimapCandidateLimits&);
};

[[nodiscard]] Status VerifyClassicMinimapObjectAssetsCurrent(const ClassicMinimapObjectAssets& snapshot,
    const MapArchiveSession& source, const MapData::MapDataEditSession& edits, const std::filesystem::path& gameRoot,
    const TerrainMinimapAssetCaptureLimits& terrainLimits = {}, const ClassicMinimapObjectAssetLimits& objectLimits = {},
    std::span<const MemberReplacement> replacements = {}, std::span<const std::string> removals = {});
[[nodiscard]] Status VerifyClassicMinimapObjectAssetsFrozenOutput(const ClassicMinimapObjectAssets& snapshot,
    const MapArchiveSession& source, std::span<const MemberReplacement> replacements,
    std::span<const std::string> removals = {}, const TerrainMinimapAssetCaptureLimits& terrainLimits = {},
    const ClassicMinimapObjectAssetLimits& objectLimits = {});
[[nodiscard]] Status VerifyClassicMinimapObjectAssetsReadback(const ClassicMinimapObjectAssets& snapshot,
    const MapArchiveSession& saved, const TerrainMinimapAssetCaptureLimits& terrainLimits = {},
    const ClassicMinimapObjectAssetLimits& objectLimits = {});

} // namespace War3Map::Render
