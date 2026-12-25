#pragma once

#include "War3MapCore/MapData/TerrainEditing.h"
#include "War3MapCore/MapData/MapPlacements.h"

#include <utility>

namespace War3Map::MapData {

enum class TerrainWaterBrushKind { Shallow, Deep };
enum class TerrainWaterAlgorithm : std::uint8_t { LegacyFlat = 1, NativeRamps = 2 };

// 外部有序笔划只指定选项；锚点由可信服务在本笔第一点从当前地形捕获。
// 与只调已有水面的TerrainBrushKind::WaterHeight保持独立。
struct TerrainWaterStrokeOptions {
    TerrainWaterBrushKind kind = TerrainWaterBrushKind::Shallow;
    TerrainBrushShape shape = TerrainBrushShape::Circle;
    std::uint32_t size = 1;
    std::uint8_t cliffTexture = 0;
    std::uint32_t randomSeed = 0;
    bool enforceWaterLimits = true;
    // FTJ1/2恢复固定为LegacyFlat；新产品落笔使用完整原版坡道地高。
    TerrainWaterAlgorithm algorithm = TerrainWaterAlgorithm::NativeRamps;
};

struct TerrainWaterGroundRule {
    std::string rawcode;
    bool permitsBlight;
};

// 必须由当前地图最终加载的 Terrain 配置、Water 与地形资源提供；没有兼容默认值。
struct TerrainWaterLoadedRules {
    float maxSlopeDegrees, minHeight, maxHeight, waterLayerOffset, deepWaterThreshold;
    std::uint8_t maximumCliffLevel;
    bool enforceWaterLimits;
    std::vector<TerrainWaterGroundRule> groundRules;
    std::vector<std::string> availableCliffTilesets;

    TerrainWaterLoadedRules(float slope, float minimum, float maximum, float waterOffset,
        float deepThreshold, std::uint8_t maximumLevel, bool enforce,
        std::vector<TerrainWaterGroundRule> ground, std::vector<std::string> cliffs)
        : maxSlopeDegrees(slope), minHeight(minimum), maxHeight(maximum), waterLayerOffset(waterOffset),
          deepWaterThreshold(deepThreshold), maximumCliffLevel(maximumLevel), enforceWaterLimits(enforce),
          groundRules(std::move(ground)), availableCliffTilesets(std::move(cliffs)) {}
};

// 一笔开始时捕获；后续落点复用原始 B/R/L，不从已改动的地形重新取样。
struct TerrainWaterStrokeAnchor {
    std::uint16_t groundHeightRaw, waterHeightRaw;
    std::uint8_t cliffLevel;
    bool hasWater;
    std::uint8_t rampHeightOffset = 0; // 原始B另存，G额外使用已验证的0/32/64/96偏移。
};

struct TerrainWaterBrush {
    TerrainWaterBrushKind kind;
    TerrainBrushShape shape;
    std::uint32_t size; // 经典尺寸 1..8，顶点半径 size-1；平台阶段使用 size+2。
    std::uint8_t cliffTexture;
    std::uint32_t randomSeed; // 明确的单笔 MSVCRT 序列起始状态，不使用进程全局 rand。
    TerrainWaterStrokeAnchor anchor;
    TerrainWaterAlgorithm algorithm = TerrainWaterAlgorithm::NativeRamps;
};

// 由实际解析的 DOO special 记录及其已加载资源生成。范围是地格半开区间；
// relativeCliffLevels 是 (width+1)*(height+1) 个顶点的行优先相对层级。
// 先核对全部实际源形状；原版删除阶段按当前顺序扫描完整已加载集合，不扩大地形处理区。
struct TerrainWaterSpecialDoodadShape {
    std::uint32_t sourceRecordIndex;
    std::string rawcode;
    std::int32_t variation;
    std::array<std::int32_t, 2> position;
    std::uint32_t x0, y0, x1, y1;
    std::vector<std::int8_t> relativeCliffLevels;
    bool hasFootprint = true;
};

struct TerrainWaterBrushLimits {
    // 只能收紧；候选副本、marker/访问位、DFS 栈与脏块列表均在分配前计量。
    // 工作量是保守计数（跟着地面升降的每个地物预收4096），只防失控，不该挡住正常的一笔。
    std::size_t maximumCandidateBytes = 256u * 1024u * 1024u;
    std::size_t maximumWork = 512u * 1024u * 1024u;
    std::size_t maximumPoints = 65536;
    // 原版改高低的两段不限层数，只有顶点上的标记截成一个字节；换悬崖类型那一段进门先看标记，传到第 256 层就停。
    // 这里照做。每进一层都改了一个点，所以实际再按全图点数封顶；游戏能开的最大地图（480×480）也不到这个数。
    std::uint32_t maximumRecursionDepth = 1u << 19;
};

struct TerrainWaterBrushResult {
    TerrainStrokeResult changed;
    TerrainStrokeResult processed; // 实际读取/处理范围，可能大于 changed 和原始笔刷。
    std::size_t changedVertices = 0, work = 0;
    std::uint32_t finalRandomState = 0;
    std::vector<std::uint32_t> removedSpecialSourceRecords;
    // 结构性后续工作；本纯 Core 返回值不授予 WPM/DOO/对象或整图保存资格。
    bool requiresPathingRebuild = false;
    bool requiresObjectValidityRefresh = false;
};

struct TerrainWaterStrokeCandidate {
    TerrainGridSnapshot terrain;
    TerrainWaterBrushResult result;
    DoodadPlacements doodads;
};

[[nodiscard]] Result<TerrainWaterStrokeAnchor> CaptureTerrainWaterStrokeAnchor(
    const TerrainGridSnapshot& terrain, const TerrainStrokePoint& point);

// 新水算法：actual max来自本笔实际规则；查询前核固定512工作预算，不猜默认值。
[[nodiscard]] Result<TerrainWaterStrokeAnchor> CaptureTerrainWaterStrokeAnchor(
    const TerrainGridSnapshot& terrain, const TerrainStrokePoint& point, std::uint8_t maximumCliffLevel,
    std::size_t maximumWork = 512);

// owned W3E 候选内依原顺序执行水面、扩大平台、层级/palette/variation、岸线、
// 荒芜、越界地高衰减和 palette 传播。v2允许已验证的旧坡道；v1仍在实际访问区拒绝。
// specialShapes 必须与实际解析的 special 记录一一对应；形状失配项依原阶段删除，
// 同时返回完整DOO候选和实际源记录回执；空占地记录不进入删除运行时集合，原字保留。
// 地形source只复制一次；成功或失败均不修改输入地形或DOO。
[[nodiscard]] Result<TerrainWaterStrokeCandidate> PrepareTerrainWaterStroke(
    const TerrainGridSnapshot& source, const TerrainWaterLoadedRules& rules, const TerrainWaterBrush& brush,
    std::span<const TerrainStrokePoint> points, const DoodadPlacements& doodads,
    std::span<const TerrainWaterSpecialDoodadShape> specialShapes = {}, const TerrainWaterBrushLimits& limits = {});

// 复用纯候选入口；所有失败（含预算与分配失败）都不修改terrain，成功后一次性移动候选。
[[nodiscard]] Result<TerrainWaterBrushResult> ApplyTerrainWaterStroke(
    TerrainGridSnapshot& terrain, const TerrainWaterLoadedRules& rules, const TerrainWaterBrush& brush,
    std::span<const TerrainStrokePoint> points, const DoodadPlacements& doodads,
    std::span<const TerrainWaterSpecialDoodadShape> specialShapes = {}, const TerrainWaterBrushLimits& limits = {});

} // namespace War3Map::MapData
