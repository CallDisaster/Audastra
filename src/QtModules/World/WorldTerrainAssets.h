#pragma once

#include "War3MapCore/Render/DayNightLighting.h"
#include "War3MapCore/Render/AnimationSourceGuard.h"
#include "War3MapCore/Render/ModelAnimation.h"
#include "War3MapCore/Render/TerrainMaterials.h"
#include "War3MapCore/Render/TerrainCliffs.h"
#include "War3MapCore/Render/TerrainGroundMesh.h"
#include "War3MapCore/Render/TerrainTextureAtlas.h"
#include "War3MapCore/Render/TerrainWaterAnimation.h"
#include "War3MapCore/MapData/MapTerrain.h"
#include "War3MapCore/MapData/TerrainPathingResources.h"
#include "War3MapCore/Resources/ResourceResolver.h"
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <limits>
#include <optional>
#include <vector>

namespace War3Map::QtProject { class EditorProject; }
namespace War3Map { class MapArchiveSession; class MpqWorkspace; }
namespace War3Map::Modules {

struct WorldAssetEntry {
    std::string path, archivePath;
    std::filesystem::path diskPath;
    std::int64_t size = 0;
    bool ambiguous = false;
    std::shared_ptr<const std::vector<std::byte>> ownedPayload;
    std::uint64_t ownedPayloadVersion = 0; // 进程内受控immutable owner版本，不是正文SHA。
};
struct WorldOwnedIdentityLimits {
    // 只计本单元同时存活的identity工作vector容量，不计正文、allocator/control block或RSS。
    // 默认也是硬上限，测试/调用方只能收紧；活owner不会因容量压力被逐出。
    std::size_t maxMetadataBytes = 16 * 1024 * 1024;
};
// GUI 线程复制路径/身份并保活不可变正文；完整owned批量解析稳定weak ownership版本。
// 后台读取用独立文件租约，不借用 Project/MPQ/QObject。
struct WorldTerrainSources {
    std::filesystem::path archivePath, gameRoot;
    std::string archiveSha;
    std::vector<WorldAssetEntry> entries;
    std::optional<std::uint8_t> mainTileset;
    // 从内存答的会话，或只能看的图：地图里的文件都从它取，不打开地图文件，别的程序照常改写、替换它。
    // 两个都没有时按 archivePath 打开。
    std::shared_ptr<const MapArchiveSession> session;
    std::shared_ptr<const MpqWorkspace> readOnlyArchive;
    std::size_t ownedIdentityMetadataCapacityBytes = 0; // 本次实际identity工作vector容量峰值；不是完整内存峰值。
};
[[nodiscard]] bool SameWorldTerrainSources(const WorldTerrainSources& a, const WorldTerrainSources& b);
[[nodiscard]] Result<WorldTerrainSources> CaptureWorldTerrainSources(const QtProject::EditorProject& project,
    std::size_t maxEntries = std::numeric_limits<std::size_t>::max(), const WorldOwnedIdentityLimits& identityLimits = {});
// 捕获完成后只读共享；UI精确摆放可独立核文件身份，不借用worker资源读取器。
class WorldTerrainHeightRules {
public:
    [[nodiscard]] std::optional<std::uint8_t> HeightMaximumCliffLevel() const noexcept {
        return rules_.HeightMaximumCliffLevel();
    }
    [[nodiscard]] Status VerifyCurrentSource() const { return sources_->Verify(); }
private:
    friend class WorldResourceReader;
    WorldTerrainHeightRules(MapData::TerrainPathingResources rules,
        std::shared_ptr<const Render::AnimationSourceGuard> sources)
        : rules_(std::move(rules)), sources_(std::move(sources)) {}
    MapData::TerrainPathingResources rules_;
    std::shared_ptr<const Render::AnimationSourceGuard> sources_;
};
// worker 内打开只读解析器（来源带会话时直接用它，否则校验地图 SHA；游戏包按需挂载）。不可复制或并发读取。
// 初始场景reader后续仅作来源检查；专用实例reader可在前一资源任务结束后独占移交，
// 继续实际读取，逐项来源及任务前后租约复核不因挂载复用而省略。
class WorldResourceReader {
public:
    struct OpenTimings {
        std::uint64_t totalNs = 0, hashNs = 0, archiveNs = 0, hashedBytes = 0;
        bool verifiedArchiveReused = false;
    };
    // verifiedSource只授予其已SHA验证且仍持有拒写租约的同一归档身份；新reader仍有
    // 独立租约/MPQ/解析器。路径替换、SHA或文件身份不同直接拒绝，不静默信任缓存。
    // 不给 verifiedSource 时，进程里若还有别的读取器持有同一 SHA、同一文件的已校验租约，同样免去整图散列；
    // 没有（都已释放、文件被替换）就照常完整校验。
    [[nodiscard]] static Result<std::unique_ptr<WorldResourceReader>> Open(const WorldTerrainSources& sources,
        const WorldResourceReader* verifiedSource = nullptr, OpenTimings* timings = nullptr);
    ~WorldResourceReader();
    WorldResourceReader(const WorldResourceReader&) = delete;
    WorldResourceReader& operator=(const WorldResourceReader&) = delete;
    [[nodiscard]] Resources::ResourceResolver& Resolver() noexcept;
    // 缓存复用前确认来源路径仍指向打开时的同一文件；避免原地保存后的旧句柄被当成新地图资源。
    [[nodiscard]] Status VerifyCurrentSource() const;
    // 动画逐帧路径用：被核对的文件读取期间都以拒写方式占用，外部只能改名、删除或新建，都会触发所在目录的
    // 变化通知。自上次完整核对后这些目录都无通知且不足 1 秒时沿用通过结论，否则照常完整核对。
    // 打开、保存、安装等边界仍用 VerifyCurrentSource 当场核对。
    [[nodiscard]] Status VerifyCurrentSourceForFrame() const;
    // 只比较捕获的完整查找配置；实际文件租约仍须在每次任务前后Verify。
    [[nodiscard]] bool MatchesSources(const WorldTerrainSources& sources) const;
    // 动画缓存必须记录真实命中的游戏 MPQ 层/地图覆盖，而非笼统的 Game 来源。
    [[nodiscard]] Result<Render::AnimationResource> ReadAnimationResource(std::string_view path, std::uint64_t maxBytes);
    // 直接读已验证归档里的地图数据成员（如 war3map.j）：地图数据不在资源清单里，不经资源层查找。
    [[nodiscard]] Result<std::vector<std::byte>> ReadMapArchiveMember(std::string_view path, std::size_t maxBytes);
    // 与本reader同一会话覆盖/地图租约的坡道高度规则；仅在后台任务边界读取/复核。
    [[nodiscard]] Result<std::shared_ptr<const WorldTerrainHeightRules>> CaptureHeightRules(std::uint8_t tileset);
    [[nodiscard]] Status VerifyHeightRules(const WorldTerrainHeightRules& rules) const;
private:
    [[nodiscard]] Result<std::vector<ArchiveExactMember>> ReadHeightMembers(
        std::span<const std::string> names, const ArchiveExactMemberLimits& limits) const;
    WorldResourceReader();
    struct State;
    std::unique_ptr<State> state_;
};
// 后台任务打开读取器：verified 是仍存活、已完整校验且持有拒写租约的读取器时，按同一 SHA 与同一文件身份
// 免去整图散列（大地图每次一秒多）；身份不一致（文件被替换、换了地图）或没有时照常完整校验，结果与
// 直接 Open(sources) 相同。verified 只读取其打开后不再改变的身份字段，可与它所在线程的读取并行。
[[nodiscard]] Result<std::unique_ptr<WorldResourceReader>> OpenWorldResourceReader(
    const WorldTerrainSources& sources, const WorldResourceReader* verified);
// 模型加载并行预读贴图用的读取器工厂（AnimationLimits::loadReaderFactory）：每次调用凭 verified 免散列打开一个
// 新读取器，只交给调用线程用；verified 为空或身份不符时不预读（不为每个线程各散列一遍整张地图）。
// 会话磁盘覆盖文件要由主读取器登记变化监视，这些读取器读到时拒绝，留给主读取器照常读。
[[nodiscard]] std::function<Result<Render::AnimationResourceReader>()> WorldPrefetchReaderFactory(
    WorldTerrainSources sources, std::shared_ptr<const WorldResourceReader> verified);
// water 非空时取 Water.slk 的水面样式；blight 非空时按 UI/WorldEditData.txt 的
// [TileSets] 映射取主 tileset 的荒芜 atlas（可被地图导入覆写）；先核验局部遮罩 alpha。
// 缺失或遮罩无效时输出空值及警告，由网格显式近似。
[[nodiscard]] Result<std::vector<std::shared_ptr<const Render::TerrainAtlasSnapshot>>> LoadWorldTerrainAtlases(
    const WorldTerrainSources& sources, const MapData::TerrainHeader& terrain,
    std::optional<Render::TerrainWaterStyle>* water = nullptr,
    std::shared_ptr<const Render::TerrainAtlasSnapshot>* blight = nullptr,
    std::optional<Render::WaterMaterialDefinition>* waterDefinition = nullptr);
// 同上，使用调用方已打开的解析器（同一次加载里与光照、阴影共用一个资源租约）。
[[nodiscard]] Result<std::vector<std::shared_ptr<const Render::TerrainAtlasSnapshot>>> LoadWorldTerrainAtlases(
    Resources::ResourceResolver& resolver, const MapData::TerrainHeader& terrain,
    std::optional<Render::TerrainWaterStyle>* water = nullptr,
    std::shared_ptr<const Render::TerrainAtlasSnapshot>* blight = nullptr,
    std::optional<Render::WaterMaterialDefinition>* waterDefinition = nullptr);
// 游戏判断“深水”的水深（UI/MiscData.txt [Water] DeepLevelPathing，世界单位）：两栖单位只在深水里浮上水面。
// 取文件里的第一个值（与游戏读取相同）；读不到或不是有限非负数时为空，调用方不判断深水。
[[nodiscard]] std::optional<float> LoadWorldDeepWaterLevel(Resources::ResourceResolver& resolver);
// 岸边浪花：直线、外角、内角各用哪个模型（TerrainArt/Water.slk 当前地形集那一行），水多深才算有水
// （UI/MiscData.txt [Water] WavesDepth，缺时用 1.27a 的 25）。表里没写模型时为空。
struct WorldShoreRules {
    std::array<std::string, 3> models;
    float minimumDepth = 25;
};
[[nodiscard]] std::optional<WorldShoreRules> LoadWorldShoreRules(Resources::ResourceResolver& resolver,
    const Render::WaterMaterialDefinition& water);
// 水面按水深取色的区间（同一文件 [Water] 的 MinDepth、DeepLevel、MaxDepth）；缺哪项哪项用 1.27a 的值。
[[nodiscard]] Render::TerrainWaterDepths LoadWorldWaterDepths(Resources::ResourceResolver& resolver);
// 飞行高度图的参数（UI/MiscData.txt [FlyerMap]）；两项缺一或不是合理的整数时为空，飞行单位按普通地面显示。
[[nodiscard]] std::optional<MapData::FlyerMapRules> LoadWorldFlyerMapRules(Resources::ResourceResolver& resolver);
// 悬崖类型：与 header.cliffTilesets 同序，CliffTypes.slk 未定义的留空（由烘焙计数说明）。
[[nodiscard]] Result<std::vector<std::optional<Render::CliffTypeSource>>> LoadWorldCliffTypes(
    Resources::ResourceResolver& resolver, const MapData::TerrainHeader& terrain);
// 笔刷面板显示名：取 Terrain.slk / CliffTypes.slk 的 name（缺省取 comment）原值，与贴图表同序；
// 未定义的为空。WESTRING 键由界面按当前字符串表解析。
struct WorldTerrainNames {
    std::vector<std::string> ground, cliffs;
};
[[nodiscard]] Result<WorldTerrainNames> LoadWorldTerrainNames(Resources::ResourceResolver& resolver,
    const MapData::TerrainHeader& terrain);

// 原版昼夜光照：按 WorldEditData.txt 选地形/单位 DNC 模型并取 hours 时刻的光。读取失败的一项为空，
// 原因记入 notes（调用方对该项使用默认中性光）。
struct WorldLighting {
    std::optional<Render::SceneLight> terrain, unit;
    std::vector<Diagnostic> notes;
};
[[nodiscard]] WorldLighting LoadWorldLighting(Resources::ResourceResolver& resolver, char mainTileset,
    std::uint8_t lightEnvironment, float hours = Render::kDefaultDayNightHours);

// 同一份 DNC 模型拆成两步：读取并解析一次（完整读取时），之后按任意时刻取光（WarVK 光照预览改时刻时），不再读资源。
struct WorldDayNightModels {
    std::optional<Render::MdxModel> terrain, unit;
    std::string terrainPath, unitPath;
    std::vector<Diagnostic> notes; // 读取或解析失败的原因
};
[[nodiscard]] WorldDayNightModels LoadWorldDayNightModels(Resources::ResourceResolver& resolver, char mainTileset,
    std::uint8_t lightEnvironment);
[[nodiscard]] WorldLighting SampleWorldLighting(const WorldDayNightModels& models, float hours);

} // namespace War3Map::Modules
