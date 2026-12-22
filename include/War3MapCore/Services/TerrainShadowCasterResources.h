#pragma once

#include "War3MapCore/MapArchiveSession.h"
#include "War3MapCore/MapData/MapPlacements.h"
#include "War3MapCore/MapData/MapTerrain.h"

#include <array>
#include <memory>
#include <stop_token>
#include <utility>

namespace War3Map::Services {

struct TerrainShadowCasterLimits {
    std::size_t maximumSourceBytes = 64u * 1024u * 1024u;
    std::size_t maximumFileBytes = 32u * 1024u * 1024u;
    std::size_t maximumWorkingBytes = 512u * 1024u * 1024u;
    std::size_t maximumPlacements = 65536;
    std::size_t maximumModels = 4096;
};

// 仅复核事实的读取/临时存储上限；调用方传入扣除所有驻留owner后的剩余额。
// 默认仍受捕获时总工作预算约束，不允许在旧owner旁再建立一个完整副本。
// source计依赖解压正文，working计本服务正文双缓冲/索引；MPQ挂载元数据沿用
// 底层读取器独立硬限，这不是全进程RSS或源归档散列I/O总量的限制。
struct TerrainShadowCasterVerificationLimits {
    std::size_t maximumSourceBytes = 64u * 1024u * 1024u;
    std::size_t maximumFileBytes = 32u * 1024u * 1024u;
    std::size_t maximumWorkingBytes = 512u * 1024u * 1024u;
};

enum class TerrainShadowCasterSource { Missing, Map, Game };
struct TerrainShadowCasterDependency {
    std::string name;
    TerrainShadowCasterSource source = TerrainShadowCasterSource::Missing;
    std::string gameContainer, sha256;
    std::size_t bytes = 0;
    [[nodiscard]] bool operator==(const TerrainShadowCasterDependency&) const = default;
};

struct TerrainShadowCasterModel {
    std::string path;
    // 每个实际路径只持有一份原字节；实例通过modelIndex共享。不提供预览替代模型。
    std::vector<std::byte> bytes;
    std::string sha256;
};
struct TerrainShadowCasterInstance {
    std::size_t sourceRow = 0, modelIndex = 0;
    MapData::DoodadPlacement placement;
    // 标准表叠加 war3map.w3d 后的变换参数。位置、角度、缩放取摆放文件里实际写着的值（游戏按它们放置），
    // 固定角和漂浮只记录，不再改写摆放；倾斜按同一份地形的坡面算。
    float defaultScale = 0, maximumPitch = 0, maximumRoll = 0, visibleRadius = 0, fixedRotation = 0;
    bool floating = false;
    // 摆放变换（含坡面倾斜），行主序3x4。
    std::array<float, 12> nativeMatrix{};
};

// 捕获原版显式SHD计算的普通DOO模型集合：DestructableData存在优先排除，
// 剩余对象须在Doodads表中唯一存在，shadow非零才读取实际file/numVar模型。
// 字段取标准表叠加war3map.w3d的有效值；war3map.w3b只用来认出地图新建的可破坏物，它们不投影。
// 模型路径与世界页用同一规则（MdxModelFile，变体文件不存在时退到不带编号的文件），numVar限1..10。
// 本owner不授予几何/姿势资格。调用者还须通过原生静态模型验证，不能
// 以成功读取MDX或UI模型预览代替阴影完整性。特殊DOO另供接收面owner验证。
class TerrainShadowCasterResources {
public:
    [[nodiscard]] static Result<std::shared_ptr<const TerrainShadowCasterResources>> Capture(
        const MapArchiveSession& source, const std::filesystem::path& gameRoot,
        std::span<const MemberReplacement> replacements = {}, std::span<const std::string> removals = {},
        const TerrainShadowCasterLimits& limits = {}, std::stop_token cancellation = {});
    [[nodiscard]] std::span<const TerrainShadowCasterInstance> Casters() const noexcept { return casters_; }
    [[nodiscard]] std::span<const TerrainShadowCasterModel> Models() const noexcept { return models_; }
    [[nodiscard]] const MapData::TerrainGridSnapshot& Terrain() const noexcept { return *terrain_; }
    // 捕获时从实际目录固定的规范身份。只读，不由调用方补一个已验证标记；
    // 空路径只表示本owner未配置游戏来源，不能与另一目录的receiver混用。
    [[nodiscard]] const std::filesystem::path& GameRoot() const noexcept { return gameRootIdentity_; }
    [[nodiscard]] std::span<const MapData::SpecialDoodadPlacement> SpecialDoodads() const noexcept { return special_; }
    [[nodiscard]] std::span<const TerrainShadowCasterDependency> Dependencies() const noexcept { return inputs_; }
    // 没有参与计算的投影装饰物（模型文件找不到），每个模型一条警告。
    [[nodiscard]] std::span<const Diagnostic> Warnings() const noexcept { return warnings_; }
    [[nodiscard]] std::size_t DestructableCount() const noexcept { return destructableCount_; }
    [[nodiscard]] std::size_t NonShadowDoodadCount() const noexcept { return nonShadowCount_; }
    // 累计捕获的解压正文。MPQ读取另检查存储与解压长度；此计数不是最小准入预算。
    [[nodiscard]] std::size_t SourceBytes() const noexcept { return sourceBytes_; }
    [[nodiscard]] std::size_t WorkingBytes() const noexcept { return workingBytes_; }
    // 同一冻结最终成员视图逐项复核，核源归档、实际winner/absence与每份原字节。
    // 不接caller的“已验证”开关；真实I/O错误或来源变化保持失败。
    [[nodiscard]] Status VerifySources(const MapArchiveSession& source,
        std::span<const MemberReplacement> replacements = {}, std::span<const std::string> removals = {},
        std::stop_token cancellation = {}, const TerrainShadowCasterVerificationLimits& limits = {}) const;
    // 保存结果从真实归档重新读取；允许归档SHA改变，所有被消费依赖须仍相同。
    [[nodiscard]] Status VerifyReadback(const MapArchiveSession& saved, std::stop_token cancellation = {},
        const TerrainShadowCasterVerificationLimits& limits = {}) const;

private:
    TerrainShadowCasterResources() = default;
    std::string sourceSha256_;
    std::filesystem::path gameRoot_;
    std::filesystem::path gameRootIdentity_;
    TerrainShadowCasterLimits limits_;
    std::vector<TerrainShadowCasterDependency> inputs_;
    // 与inputs_同序，直接封存Capture实际使用的fallback与单文件上限，不重写路径分类规则。
    std::vector<std::pair<bool, std::size_t>> inputReadLimits_;
    std::vector<TerrainShadowCasterInstance> casters_;
    std::vector<TerrainShadowCasterModel> models_;
    std::vector<MapData::SpecialDoodadPlacement> special_;
    std::vector<Diagnostic> warnings_;
    std::shared_ptr<const MapData::TerrainGridSnapshot> terrain_;
    std::size_t destructableCount_ = 0, nonShadowCount_ = 0, sourceBytes_ = 0, workingBytes_ = 0;
};

} // namespace War3Map::Services
