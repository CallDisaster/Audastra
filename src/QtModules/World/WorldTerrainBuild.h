#pragma once

#include "WorldModule.h"
#include "WorldEnvironment.h"
#include "WorldTerrainAssets.h"
#include "WorldCliffLayer.h"
#include "War3MapCore/MapData/MapSettings.h"
#include "War3MapCore/MapData/ShoreWaves.h"
#include "War3MapCore/Render/SceneEnvironment.h"

#include <QString>
#include <QStringList>

#include <map>
#include <memory>
#include <optional>
#include <span>

// 世界视图的地形构建（后台线程）：完整读取与地形编辑后的快速重建共用一处实现。
namespace War3Map::Modules {

enum class WorldShadowReadState { NotObserved, ReadFailed, Present };
// 复用现公开净变化比较器，包含W3E或WPM变化，不推断源阴影bake身份。
enum class WorldShadowTerrainRelation { Unknown, TerrainAndPathingUnchanged, TerrainOrPathingEdited };

struct WorldShadowContext {
    WorldShadowTerrainRelation terrainRelation = WorldShadowTerrainRelation::Unknown;
    std::uint64_t sessionIdentity = 0, revision = 0, terrainSourceRevision = 0;
    bool pendingSourceChanges = false;
};

struct WorldShadowInput {
    // nullopt为未观测；失败仍带原诊断，成功空正文仍是Present。没有ExactMissing推断。
    std::optional<Result<std::vector<std::byte>>> read;
    // read 为空且此项为真：由地形工作线程用它已完整校验的地图读取器读 war3map.shd，结果与界面线程按名字
    // 精确捕获相同（有则正文，无则 MAP_MEMBER_UNAVAILABLE）。命名清单没有这个成员时，界面线程上的精确捕获
    // 要把整张地图重新散列一遍（大地图一秒多），挪到工作线程后与读取器打开时的那次校验合并。
    bool readInWorker = false;
    WorldShadowContext context;
};

struct WorldShadowObservation {
    WorldShadowReadState readState = WorldShadowReadState::NotObserved;
    std::string sourceArchiveSha;
    std::size_t sourceBytes = 0;
    std::vector<Diagnostic> readDiagnostics;
    WorldShadowContext context;
};

// 只格式化已有事实，不读来源、不重试、不写全局诊断；便于UI重绘复用同一次观测。
[[nodiscard]] QString WorldShadowSummary(const WorldShadowObservation& shadow, const Render::SceneEnvironment* environment);
[[nodiscard]] QString WorldShadowDetails(const WorldShadowObservation& shadow, const Render::SceneEnvironment* environment);

struct WorldCliffFailureFacts {
    std::string requestedPath; // 仅read/Parse即时失败的实际请求；Bake/前置失败不定位，不改原origin/message。
    std::optional<Resources::ResourceLocation> location; // 仅成功读取/缓存命中有证明；读取失败不猜来源。
};

// 岸边浪花：三种样子的模型和每一段的位置。
struct WorldShore {
    std::array<std::string, 3> models;
    std::vector<MapData::ShoreWave> waves;
};

struct WorldTerrainLoaded {
    WorldTerrainMesh mesh;
    std::shared_ptr<const MapData::TerrainGridSnapshot> rawTerrain; // 解析后的原始 W3E，显式水帧重建不二次抬高坡道
    std::shared_ptr<const MapData::TerrainGridSnapshot> terrain; // 显示与拾取用（含坡道抬高）
    std::shared_ptr<const WorldTerrainHeightRules> heightRules; // 同一显示任务的实际规则，不是默认层级。
    std::shared_ptr<const Render::TerrainGroundMesh> ground;
    std::shared_ptr<const Render::TerrainCliffs> cliffs; // 只与贴图地面一起使用（地面已隐藏被覆盖的格）
    std::shared_ptr<const Render::SceneEnvironment> environment; // 模型光照、雾、静态阴影
    bool unlitGround = false; // 地表按 WarVK 光照预览方式构建（颜色不含烘焙光照）
    std::shared_ptr<const WorldDayNightModels> dayNight; // 完整读取时解析的 DNC 模型；编辑重建为空（沿用已有）
    std::optional<Render::TerrainWaterStyle> selectedWater; // worker 产物；UI 成功提交完成帧后才写入缓存
    // 单位浮水用：当前地形集水面高度偏移（Water.slk height × 128）与深水阈值；资源不可用时为空。
    std::optional<float> waterSurfaceOffset, deepWaterLevel;
    std::shared_ptr<const Render::TerrainWaterAnimation> waterAnimation; // 水面的全部帧；没有水面或资源不全时为空
    std::shared_ptr<const WorldShore> shore; // 没有画出水面、没有水岸或资源不全时为空
    std::shared_ptr<const MapData::FlyerHeightMap> flyers; // 飞行单位脚下的高度，按本次地形和水面算出
    std::optional<WorldCliffLayerFrame> cliffLayer; // 请求时为新烘焙的悬崖准备的独立层
    std::vector<Diagnostic> cliffLayerDiagnostics;
    std::vector<Diagnostic> cliffDiagnostics; // 本次悬崖烘焙原诊断；失败保留高度预览，不发布部分覆盖。
    std::optional<WorldCliffFailureFacts> cliffFailure;
    QString materialNote;
    WorldShadowObservation shadowObservation;
};

// 完整读取时建立、编辑重建时复用的资源：已打开的资源读取器（不重新校验整张地图）、地表贴图、
// 水面样式、地形光照、悬崖类型与已读取的悬崖模型文件。同一时刻只能由一个线程使用。
struct WorldTerrainCache {
    std::unique_ptr<WorldResourceReader> reader;
    std::shared_ptr<const WorldTerrainHeightRules> heightRules;
    std::optional<std::uint8_t> heightRulesTileset;
    MapData::TerrainHeader header; // atlases 对应的贴图表
    std::vector<std::shared_ptr<const Render::TerrainAtlasSnapshot>> atlases;
    std::shared_ptr<const Render::TerrainAtlasSnapshot> blightAtlas;
    std::optional<Render::TerrainWaterStyle> water;
    std::optional<Render::WaterMaterialDefinition> waterDefinition;
    std::optional<float> deepWaterLevel; // UI/MiscData.txt [Water] DeepLevelPathing，完整读取时读一次
    // 水面动画：地图第一次有水面时读取，之后复用；读不到时不反复重试，水面仍按第 0 帧显示。
    std::shared_ptr<const Render::TerrainWaterAnimation> waterAnimation;
    bool waterAnimationRead = false;
    std::optional<WorldShoreRules> shoreRules; // 随水面样式一起换
    std::array<std::uint8_t, 4> waterTint{255, 255, 255, 255}; // 地图设置的水面颜色
    std::optional<MapData::FlyerMapRules> flyerRules; // 同一文件的 [FlyerMap]
    QStringList atlasNotes;
    Render::TerrainLighting lighting;
    std::vector<std::optional<Render::CliffTypeSource>> cliffTypes;
    WorldTerrainNames names; // 完整读取时的贴图表显示名（与 header 同序）
    // 仅缓存成功读取的完整正文/真实location/原诊断；读取失败不跨任务固定，下次显式重建才重新观测。
    // 复用仍受reader既有来源租约约束，不额外声称持续监视所有diskPath。
    std::map<std::string, Result<Resources::ResolvedResource>, std::less<>> modelFiles;
    QStringList notes; // 光照、环境等与地形内容无关的提示
    std::shared_ptr<const Render::SceneEnvironment> environment;
    std::shared_ptr<const WorldDayNightModels> dayNight;
    WorldShadowObservation shadowObservation; // 无raw，不因编辑重建重新读取或重复发布失败诊断。
};

// 完整读取：解析地形并读取全部地表资源。地表资源可用时 *cache 为新建的缓存，否则为空。
// blightPolicy由UI在worker开始前实际查询provider能力后传入；默认Legacy保持旧provider/minimap语义。
// unlitGround（WarVK 光照预览且插件支持 grid 格式 2）：地表顶点色不乘光照，ground->lit 为 false。
[[nodiscard]] Result<WorldTerrainLoaded> LoadWorldTerrain(std::span<const std::byte> bytes,
    const Result<WorldTerrainSources>& sources, const std::optional<WorldEnvironmentInputs>& environment,
    const WorldShadowInput& shadow, std::shared_ptr<WorldTerrainCache>* cache,
    Render::TerrainGroundBlightPolicy blightPolicy = Render::TerrainGroundBlightPolicy::Legacy,
    Render::TerrainGroundRepresentation representation = Render::TerrainGroundRepresentation::Expanded,
    bool unlitGround = false, std::shared_ptr<const WorldResourceReader> verified = {});

// 编辑后重建：复用缓存（贴图表变化时只重读贴图）。keepCliffs 非空时不重算悬崖、沿用其覆盖格
// （拖动中的快速预览）；为空时重新烘焙悬崖。selectedWaterFrame 仅选择 Water.slk 帧，
// 不推导 texRate 时间；返回 selectedWater 待宿主成功提交渲染后再切换缓存帧，
// 调用方须为成功渲染分配新场景修订。
[[nodiscard]] Result<WorldTerrainLoaded> RebuildWorldTerrain(const MapData::TerrainGridSnapshot& raw,
    WorldTerrainCache& cache, std::shared_ptr<const Render::TerrainCliffs> keepCliffs,
    std::optional<std::uint32_t> selectedWaterFrame = std::nullopt,
    Render::TerrainGroundBlightPolicy blightPolicy = Render::TerrainGroundBlightPolicy::Legacy,
    Render::TerrainGroundRepresentation representation = Render::TerrainGroundRepresentation::Expanded,
    const std::optional<WorldShadowContext>& shadowContext = std::nullopt, bool unlitGround = false);

} // namespace War3Map::Modules
