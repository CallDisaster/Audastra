#pragma once

#include "War3MapCore/MapData/DestructableGrid.h"
#include "War3MapCore/MapData/PlacementEditing.h"
#include "War3MapCore/Render/SurfaceMaterialTable.h"
#include "War3MapCore/Render/WorldModelScene.h"
#include "War3MapCore/Services/BuildingSplatService.h"
#include "War3MapCore/Services/PlacementPresentationService.h"

#include "War3MapCore/ObjectData/ObjectTypes.h"
#include "War3MapCore/Resources/ResourceResolver.h"

#include <QStringList>

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace War3Map { class MapDocument; }
namespace War3Map::MapData { struct TerrainGridSnapshot; }
namespace War3Map::QtProject { class EditorProject; }
namespace War3Map::Modules {

// 物编写的路径贴图 → 像素宽高；读过但不可用的为 0。
using PathTextureSizes = std::map<std::string, MapData::PathTextureSize, std::less<>>;
// 摆放落地所需的当前显示事实。terrain 只借用，调用期间须有效；不跨线程保存。
struct WorldPlacementGround {
    const MapData::TerrainGridSnapshot* terrain = nullptr;
    std::optional<float> waterSurfaceOffset; // Water.slk 当前地形集 height × 128；缺时不判断水面
    std::optional<float> deepWaterLevel;     // UI/MiscData.txt [Water] DeepLevelPathing；缺时两栖单位不上浮
    // 地图的物体类型表面材质（WarVK\materials.ini）；空=不附加。只给装饰物与可破坏物，拖放预览不带。
    std::shared_ptr<const Render::SurfaceMaterialTable> surfaceMaterials;
    std::shared_ptr<const MapData::FlyerHeightMap> flyers; // 飞行单位脚下的高度；缺时按普通地面
    std::shared_ptr<const MapData::GroundSurface> surfaces; // 桥面这类单位可以站上去的表面；空=没有
    std::shared_ptr<const PathTextureSizes> pathTextures;   // 已读过的路径贴图；没读到的可破坏物按存的位置显示
};
// 与游戏相同：取离 (x, y) 最近的地形顶点，有水标记且水面高于该点地面时返回水面高度。
// deepOnly 另要求水深不小于 DeepLevelPathing（两栖单位只在深水里浮在水面）。
[[nodiscard]] std::optional<float> WorldPlacementWaterSurface(const WorldPlacementGround& ground,
    double x, double y, bool deepOnly = false);

// GUI仅捕获有效字段与实际父链来源；TGA和原创辅助资产由同一资源worker准备。
struct WorldPlacementPresentationCandidate {
    std::uint32_t requestIndex = 0;
    ObjectData::ObjectKey object;
    std::optional<MapData::PlacementId> owner;
    std::shared_ptr<const Services::PlacementPresentationFields> fields;
};

// 未解析行仍保留原摆放身份/坐标；不是模型请求，不能按rawcode猜一个替代实例。
struct WorldUnresolvedPlacement {
    MapData::PlacementId owner;
    std::array<float, 3> position{};
    std::optional<ObjectData::ObjectType> objectType;
    std::string modelPath, reasonCode, reason;
    std::vector<Services::PlacementFieldOrigin> origins;
};

// 要看文件在不在才能定下来的模型：variant 是先找的文件，它不存在时用 base。
// 有几种变化的装饰物/可破坏物：地图自带的模型常照抄原版的变化数，却没有带编号的文件。
// 带冰封王座版本标记的单位：没有 _V1 文件时用原来的模型（Render/UnitModelFile.h）。
struct WorldModelVariant {
    static constexpr std::uint32_t kNoRequest = UINT32_MAX; // 只为提前判定而列（同一类型的其余几种变化）
    std::uint32_t request = 0;
    std::string variant, base;
};
// 地图摆放（war3map.doo / war3mapUnits.doo）到模型请求的只读适配。GUI 线程调用：
// 读取物编父链与原版目录后只输出自有数据，后台线程再按路径读取、解析模型。
struct WorldPlacementCapture {
    std::vector<Render::ModelInstanceRequest> requests;
    std::vector<MapData::PlacementId> ids; // 与 requests 平行：来源摆放的稳定标识
    std::vector<WorldPlacementPresentationCandidate> presentations; // 原requestIndex，不新建点选身份。
    std::size_t doodads = 0, destructibles = 0, units = 0, items = 0;
    std::size_t unresolved = 0;   // 未定义对象、模型字段为空或随机单位/物品
    std::size_t flightHeightPreviewUnits = 0; // 显示近似；原始doo坐标不变。
    QStringList unresolvedCodes;  // 去重后的前若干个 rawcode
    std::vector<WorldUnresolvedPlacement> unresolvedRows; // 完整逐项，不随摘要截断。
    std::vector<WorldModelVariant> variantFallbacks;
};
// document 为当前地图文档（含未保存的摆放编辑）；物编字段取自 project。
// file非空时只捕获该成员，计数也只覆盖该成员。复用另一个成员的宿主仍须通过
// 同来源/物编修订与WorldInstanceRegistry::Prepare的完整成员SHA、谱系检查。
// 单位和物品按当前显示的地形落地（见 WorldPlacementDisplayPosition）；默认空值退回摆放文件里存的 Z。
// 先找的模型路径 → 判定结果：改用的模型路径，或空串表示就用先找的那个。
// 只在“先找的文件确实不存在、另一个存在”时改用；其他读取错误保持原路径与原错误。
using ModelVariantFallbacks = std::map<std::string, std::string, std::less<>>;
// 后台线程按实际来源逐个判定，结果并入 known。
void ResolveModelVariantFallbacks(std::span<const WorldModelVariant> variants, const Resources::ResourceResolver& resolver,
    ModelVariantFallbacks& known);
// 按已判定的表替换请求路径（主线程增量捕获复用后台判定）。返回替换数；undecided 非空时收下表里还没有的。
std::size_t ApplyModelVariantFallbacks(std::span<Render::ModelInstanceRequest> requests, std::span<const WorldModelVariant> variants,
    const ModelVariantFallbacks& fallbacks, std::vector<WorldModelVariant>* undecided = nullptr);
inline void ResolveModelVariantFallbacks(const WorldPlacementCapture& capture, const Resources::ResourceResolver& resolver,
    ModelVariantFallbacks& known) { ResolveModelVariantFallbacks(capture.variantFallbacks, resolver, known); }
inline std::size_t ApplyModelVariantFallbacks(WorldPlacementCapture& capture, const ModelVariantFallbacks& fallbacks,
    std::vector<WorldModelVariant>* undecided = nullptr) {
    return ApplyModelVariantFallbacks(capture.requests, capture.variantFallbacks, fallbacks, undecided);
}
[[nodiscard]] WorldPlacementCapture CaptureWorldPlacements(const QtProject::EditorProject& project, const MapDocument& document,
    std::optional<MapData::PlacementFile> file = std::nullopt, const WorldPlacementGround& ground = {});
// 独立于模型可用性的有效建筑贴画输入。继承规则仍由ObjectNames解析；目录字段
// 来源是实际sourceFiles集合，不伪造逐字段唯一文件/偏移。身份绑定owned有效值与来源。
struct WorldBuildingSplatCapture {
    Services::WorldSelectionVersion version;
    std::vector<Services::BuildingSplatUnitInput> units;
    std::string inputIdentity;
    struct FieldDiagnostic {
        std::string rawcode;
        Services::PlacementTextFact uubs;
        std::vector<Services::PlacementFieldOrigin> origins;
        std::size_t placements = 0;
        Services::BuildingSplatConfiguration configuration = Services::BuildingSplatConfiguration::EffectiveField;
        std::string applicabilityReason;
        std::vector<Services::PlacementFieldOrigin> applicabilityOrigins;
    };
    std::vector<FieldDiagnostic> fieldDiagnostics; // 一rawcode一行，原始presence和空值均保留。
};
[[nodiscard]] Result<WorldBuildingSplatCapture> CaptureWorldBuildingSplats(
    const QtProject::EditorProject& project, const MapDocument& document,
    const Services::WorldSelectionVersion& version);
// 有界指定行查询，复用全场景相同字段规则，不扫描其它摆放。retainUnresolved仅为
// 正式创建占位保留真实落点，空modelPath明确表示未知模型/占地，不进入主模型提交。
[[nodiscard]] Result<WorldPlacementCapture> CapturePlacementRows(const QtProject::EditorProject& project,
    const MapDocument& document, std::span<const MapData::PlacementId> rows, bool retainUnresolved = false,
    const WorldPlacementGround& ground = {});
// 与正式摆放读取同一物编父链；仅生成模型请求，不创建地图行。
// variants 非空时收下要看文件在不在的模型：这一个（request 为 0），以及同一类型的其余几种变化。
[[nodiscard]] std::optional<Render::ModelInstanceRequest> CapturePlacementPreview(
    const QtProject::EditorProject& project, ObjectData::ObjectType type,
    const MapData::PlacementTransform& placement, std::int32_t owner,
    WorldPlacementPresentationCandidate* presentation = nullptr, const WorldPlacementGround& ground = {},
    std::vector<WorldModelVariant>* variants = nullptr);
// 装饰物/可破坏物类型有几种变化（物编 numVar，同一父链）；类型不存在时为 1，最多 64。
[[nodiscard]] std::uint32_t PlacementVariationCount(const QtProject::EditorProject& project, ObjectData::ObjectType type,
    const std::string& rawcode);
// 已有/新放置/拖动预览共享：rawPosition属于地图事务，返回值只用于渲染。
// 单位和物品（groundAnchor 不是 Stored）在有地形且该点有地面时按地面高度显示，不看 rawPosition 的 Z：
// 游戏只按 (x, y) 创建它们，摆放文件里的 Z 常为 0，照它画会把单位埋到地面以下。
// 单位按物编的取样点数、半径和移动类型取地面（MapData::UnitGroundHeight），所以也要用到 request.angle。
// 站在可通行的可破坏物（桥）上时取它的表面；飞行单位不看桥面，由飞行高度图抬高。
// 船和悬浮单位取地面与水面的高者，两栖单位只在深水里取水面（游戏同一规则）。
// 其余摆放保持原 Z。有路径贴图的可破坏物按游戏的格子对齐 (x, y)。不把selZ当模型高度；仅显式fly的有效moveHeight作为预览偏移。
[[nodiscard]] std::array<float, 3> WorldPlacementDisplayPosition(
    const Render::ModelInstanceRequest& request, const std::array<float, 3>& rawPosition,
    const WorldPlacementGround& ground = {});

// 按 position 和 angle 处的地面算出倾斜（朝向修正、俯仰、横滚）；没有 groundTilt 时全 0。
// 与游戏相同：取身后与左右前方三点的地面得到坡面，再把俯仰、横滚限制到物编上限；没有地形时按平地。
// 装饰物、可破坏物取真实地面；单位取每格平均的粗高度图，飞行单位取飞行高度图，两者都再与桥面取高者。
[[nodiscard]] std::array<float, 3> WorldPlacementTilt(
    const Render::ModelInstanceRequest& request, const WorldPlacementGround& ground);
// 单位和物品按 ground 重新落地并重算倾斜（桥、树、地形变了以后）；其它摆放不动。返回变了几个。
std::size_t RegroundPlacements(std::span<Render::ModelInstanceRequest> requests, const WorldPlacementGround& ground);
// 可破坏物按 ground.pathTextures 对齐到游戏的格子并重算倾斜；其它摆放不动。返回变了几个。
std::size_t SnapDestructables(std::span<Render::ModelInstanceRequest> requests, const WorldPlacementGround& ground);
// 放置和移动时用：离 point 最近的合法位置。不受格子限制或还没读到路径贴图时原样返回。
[[nodiscard]] std::array<float, 2> NearestPlacementPoint(const Render::ModelInstanceRequest& request,
    std::array<float, 2> point, const WorldPlacementGround& ground);

// 单位的移动类型（umvt/movetp，例如 foot、horse、fly、hover、float、amph）；rawcode 不是单位时为空。
[[nodiscard]] std::optional<std::string> WorldUnitMovementType(const QtProject::EditorProject& project, const std::string& rawcode);

// 新摆放的默认字段，与原版编辑器写出的一致（实测经典地图）：flags 2、朝向 270°、缩放 1、
// 生命/魔法/掉落表 -1、金矿储量 12500、警戒范围默认、英雄等级 1、非随机（级别 1）；
// 物品固定属于中立被动（玩家 16），装饰物生命 100%。坐标由调用方给出（已贴地）。
[[nodiscard]] std::variant<MapData::UnitPlacement, MapData::DoodadPlacement> MakeNewPlacement(
    ObjectData::ObjectType type, const std::string& rawcode, std::int32_t owner, const std::array<float, 3>& position);

} // namespace War3Map::Modules
