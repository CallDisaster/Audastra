#pragma once

#include "EditorProject.h"
#include "War3MapCore/MapData/MapDataEditSession.h"
#include "War3MapCore/Services/MapSaveService.h"

#include <QString>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace War3Map::MapData { class TerrainSavePlan; }
namespace War3Map::Services { class TerrainMinimapSave; class TerrainMinimapPreserveGuard; }

// Qt job追加阶段文案、冻结地形计划与本次回读结果。归档、编辑输入、脚本目录及输出
// 均由无Qt的MapSaveTask自持有；执行阶段不得借用EditorProject的可变文档。
namespace War3Map::QtProject {

struct MapSaveRevisionBinding {
    std::uint64_t generation = 0;
    std::uint64_t revision = 0;
    EditScopeSnapshot scopes;
    std::uint64_t luaTargetGeneration = 0;
};

struct MapSaveJob final : Services::MapSaveTask {
    static_assert(kObjectTypeCount == Services::kMapSaveObjectTypeCount);

    MapSaveJob() = default;
    MapSaveJob(const MapSaveJob&) = delete;
    MapSaveJob& operator=(const MapSaveJob&) = delete;

    std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
    // 界面保存 worker 在保存前自己固定了冻结源归档的读锁证明（一次完整散列）：保存服务、写后回读和
    // 新会话物编目录都复用同一条证明链；worker 结束时释放新旧会话的租约，交互基线不持有租约。
    bool sourceLeasePinnedForSave = false;
    // 准备阶段冻结的编辑身份；提交必须重新观察并逐项匹配，不能把晚到编辑标为已保存。
    std::optional<MapSaveRevisionBinding> preparedRevision;
    // 与发布前闭包共享同一冻结计划；无状态表示尚未执行本次领域回读。
    std::shared_ptr<const MapData::TerrainSavePlan> terrainSavePlan;
    // 前台只冻结是否有地形/通行净变化；实际资源捕获与WPM生成在最终worker阶段。
    bool terrainDerivationRequired = false;
    bool rebuildTerrainShadow = false;
    // 来自前台真实Session的只读快照；私有special身份不能由worker的SetSerialized重建。
    std::shared_ptr<const MapData::MapDataEditSession> terrainSessionSnapshot;
    // 真正写地图前冻结旧保存站；成功回读和前台CAS后才交回原会话安装。
    // 该可选冷历史失败不会使已经保存成功的地图反向报失败。
    std::optional<MapData::MapDataEditSession::TerrainHistorySaveLease> terrainHistorySaveLease;
    std::string terrainHistoryWarning;
    bool derivedPreparationInstalled = false;
    // 与本次来源和编辑修订一同冻结；worker 不从 WPM 差分反推本工程限制。
    std::shared_ptr<const std::vector<std::byte>> pathingRestrictionDraft;
    // 单次请求只冻结枚举和路径；完整捕获/生成及会话复核均在worker执行。
    Services::TerrainMinimapSaveChoice minimapChoice = Services::TerrainMinimapSaveChoice::Preserve;
    std::filesystem::path minimapGameRoot;
    std::shared_ptr<const Services::TerrainMinimapSave> minimapSave;
    std::shared_ptr<const Services::TerrainMinimapPreserveGuard> minimapPreserve;
    // 作者或 Agent 明确选择“无视风险继续保存”：小地图生成的内容与能力错误也保留原小地图。
    bool acceptMinimapRisk = false;
    // worker 结论：本次只因小地图生成失败而未保存，选择无视风险后可以继续。
    bool minimapRiskAvailable = false;
    std::optional<Status> terrainReadbackStatus;
    // 准备阶段核对待写入的导入模型：几何体超出游戏上限的提醒（只提醒，不拦截保存）。
    std::vector<Diagnostic> modelGameLimitWarnings;
    // 源图文件尾带官方签名块，保存结果不带它（只提醒）。
    bool strongSignatureDropped = false;
    std::string terrainReadbackArchiveSha256;
    // 阶段提示可从工作线程调用，由 UI 调用方排队到界面线程。
    std::function<void(const QString&)> progress;

    void Report(const QString& text) const {
        if (progress) progress(text);
    }
};

// 保存和内容预检共用；只安装回调，不在调用线程读取资源或生成派生文件。
void InstallMapSaveDerivedPreparation(MapSaveJob& job);

} // namespace War3Map::QtProject
