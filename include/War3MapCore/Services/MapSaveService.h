#pragma once

#include "War3MapCore/Feedback/Evidence.h"
#include "War3MapCore/Game/GameDataSource.h"
#include "War3MapCore/MapArchiveSession.h"
#include "War3MapCore/ObjectData/LniObjectCodec.h"
#include "War3MapCore/ObjectData/NativeObjectCodec.h"
#include "War3MapCore/ObjectData/StandardObjectCatalog.h"
#include "War3MapCore/Script/MapScriptBuild.h"
#include "War3MapCore/Services/MapScriptTargetSelection.h"
#include "War3MapCore/Services/MapRuntimePackage.h"
#include "War3MapCore/Services/SkinObjectSync.h"
#include "War3MapCore/Trigger/TriggerDocument.h"
#include "War3MapCore/Trigger/UiCatalog.h"
#include "War3MapCore/Trigger/MapObjectReferences.h"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Services {
struct LuaFolderSnapshot;

class ObjectTransactionSnapshot;
class TerrainMinimapMarkers;
class TerrainShadowBake;
struct MapRuntimeSaveState;

inline constexpr std::size_t kMapSaveObjectTypeCount = 7;

// 插件保存参与者的挂点，都在共用保存服务里的固定位置执行：
// Validate          脚本生成之前，只读检查，error 级诊断挡住保存；
// ContributeMembers 脚本与派生文件定稿之后，只能写或删本参与者声明的成员；
// Verify            归档发布之前，只读复核，失败即不写出；
// AfterSave         写出并回读成功之后的通知，诊断一律降为警告，不影响保存结果。
enum class SaveHook : std::uint8_t { Validate, ContributeMembers, Verify, AfterSave };

class SaveParticipantContext;

struct SaveParticipant {
    std::string pluginId, id;
    SaveHook hook = SaveHook::Validate;
    // ContributeMembers 可写或删除的成员（不分大小写和斜杠）；其余成员一律拒绝。
    std::vector<std::string> writes;
    // 适用的保存种类；不适用时跳过。
    bool inPlace = true, candidate = true, testCopy = true;
    std::function<Status(SaveParticipantContext&)> run;
};

// 可信宿主完成编辑命令、来源修订及 WPM 门禁后冻结的脚本输入。不得从 CLI/MCP
// 提供任意成员字节直接构造此任务；将来应由共用编辑事务生成同一份最终成员视图。
// 所有指针由任务拥有，MapScriptBuildRequest 仅在执行调用栈内按当前地址建立。
struct MapSaveScriptSnapshot {
    std::unique_ptr<Trigger::TriggerDocument> triggers;
    std::unique_ptr<Trigger::UiCatalog> catalog;
    std::unique_ptr<ObjectData::StandardObjectCatalog> standard;
    std::optional<Game::GameDataSource> game;
    std::array<std::unique_ptr<ObjectData::LniObjectDocument>, kMapSaveObjectTypeCount> editableInputs;
    std::vector<ObjectData::ObjectRecord> units;
    std::vector<ObjectData::ObjectRecord> items;
    std::vector<ObjectData::ObjectRecord> abilities;
    std::vector<std::string> layers;
    Script::ToolchainOptions toolchain;
    // 明确目标及选中W3I由任务拥有；编译成功前不发布语言/脚本成员变更。
    std::optional<PreparedLuaMapTarget> luaTarget;
    std::string scriptMember;
    std::uint64_t documentRevision = 0;
    Script::LuaTriggerBuildOptions luaTestOptions;
    bool omitWarVKObjects = false; // 见 MapScriptBuildRequest::omitWarVKObjects
};

// 单次地图保存的冻结输入与可核验结果。保留源归档完整快照副本，后台任务不借用
// EditorProject 的归档、触发器、目录或成员 span。Run / Preflight 合计只允许执行一次。
// 这是可信宿主的内部执行任务，不得把可写成员列表直接暴露给 Agent/CLI；
// 宿主必须先完成编辑事务、来源修订、脚本及 W3E/WPM 保存门禁。
struct MapSaveTask {
    MapSaveTask() = default;
    MapSaveTask(const MapSaveTask&) = delete;
    MapSaveTask& operator=(const MapSaveTask&) = delete;

    [[nodiscard]] Status FreezeArchive(const MapArchiveSession& source);

    // 只在共用保存服务完成脚本/模板、尚未发布归档的派生阶段为真。
    // 宿主不能自行打开此阶段，也不能据此重复执行同一任务。
    [[nodiscard]] bool InFinalDerivedStage() const noexcept { return executed && finalDerivedActive_; }

    std::filesystem::path target;
    bool inPlace = false;
    // 宿主显式标记独立测试副本；热重载登记层仅可用于此任务或其只读预检。
    bool testCopyOnly = false;
    InPlaceSaveOptions inPlaceOptions;
    std::unique_ptr<MapArchiveSession> archive;
    std::filesystem::path sourcePath;
    std::string sourceSha256;
    std::vector<MemberReplacement> replacements;
    std::vector<std::string> removals;
    std::filesystem::path luaFolderOverride;
    std::string luaFolderDeletionApproval;
    std::shared_ptr<LuaFolderSnapshot> luaFolderSnapshot;
    // 生成器已冻结作者源并完成模块组合时，只保存关联，不再用源目录覆盖生成模块。
    // 最终路径与暂存路径分开；仍核对源快照、发布前身份和关联成员回读。
    struct GeneratedLuaFolderLink {
        std::shared_ptr<const LuaFolderSnapshot> source;
        std::filesystem::path output;
    };
    std::optional<GeneratedLuaFolderLink> generatedLuaFolderLink;
    std::vector<std::string> luaFolderDeletedFiles;
    std::array<std::unique_ptr<ObjectData::NativeObjectDocument>, kMapSaveObjectTypeCount> nextBaselines;
    std::array<std::unique_ptr<ObjectData::LniObjectDocument>, kMapSaveObjectTypeCount> generatedObjectBaselines;
    std::array<SkinObjectHistory::Prepared, kMapSaveObjectTypeCount> skinObjects; // 提交后记进工程的外观历史
    bool triggerChanges = false;
    bool scriptSkipped = false;
    // 仅供地图数据类的窄事务：脚本模板可以运行，但不得顺带修改或新增七类物编。
    // 比较生成 native 与冻结源成员的完整字节，合并/写候选前失败。
    bool requireGeneratedNativeByteEquality = false;
    // 宿主保存的是作者已有地图时开启：改动不影响脚本就沿用源脚本。新建地图的种子脚本只是占位，不能开启。
    bool preserveUnaffectedScript = false;
    // 判定“改动不影响脚本”的对照构建与本次构建同时进行；关掉时先后进行，结果相同（对照测试用）。
    bool concurrentSourceCheck = true;
    // 没有 YDWE、原脚本里却有 YDWE 换上的写法时，要作者同意才写新脚本（Script/StockScriptNotes.h）；测试副本不问。
    bool acceptStockFunctions = false;
    // 这次因为还没有得到同意而没有保存时，是要问作者的那段话。
    std::string stockFunctionsQuestion;
    std::vector<MapRuntimePackageSource> runtimePackageSources;
    std::vector<Diagnostic> runtimeCatalogDiagnostics;
    // 可信宿主从本工程的明确批准事务冻结；地图自带设置不能为自己授予启用资格。
    std::string runtimeApprovedPackageSha256;
    MapRuntimeSavePurpose runtimePurpose = MapRuntimeSavePurpose::Normal;
    std::shared_ptr<MapRuntimeSaveState> runtimeState;
    // 窄物编事务只允许模板重现这些封印候选；其余类别继续和源成员逐字节一致。
    std::vector<std::shared_ptr<const ObjectTransactionSnapshot>> objectTransactions;
    std::optional<MapSaveScriptSnapshot> script;
    std::shared_ptr<const Trigger::MapObjectReferenceSnapshot> mapObjectReferences;
    std::filesystem::path mapObjectReferenceGameRoot;
    // 冻结后的有效函数库层序；脚本完成时 script 会释放，回执仍须能核对层序。
    std::vector<std::string> scriptLayers;
    // 工作目录在脚本快照释放后仍供最终提交点标记与有界清理使用。
    std::filesystem::path scriptWorkspace;

    // 可信宿主的派生文件准备：脚本/模板的最终成员已确定后执行一次，
    // 小地图等派生文件必须消费这一份列表。失败或异常都不得发布归档。
    std::function<Status(MapSaveTask&)> prepareFinalDerived;
    // 实际来源生成的MMP owner，通用保存服务在发布前与回读阶段核对。
    std::shared_ptr<const TerrainMinimapMarkers> minimapMarkers;
    // 仅作者显式计算时存在；普通保存不自动重算阴影。
    std::shared_ptr<const TerrainShadowBake> terrainShadow;

    // 宿主事务 lease 的最终复核：派生文件完成后、归档发布前执行。失败保留全部
    // 冻结输入并拒绝写出；源归档本身仍由归档服务独立验证。
    std::function<Status()> beforePublish;

    // 插件保存参与者，宿主按登记表排好顺序后放入；同一挂点按此顺序执行。
    std::vector<SaveParticipant> participants;

    // 替换或删除一个成员：同名（不分大小写和斜杠）的旧替换和删除一并撤掉，新条目排在最后。
    void ReplaceMember(std::string name, std::vector<std::byte> bytes);
    void RemoveMember(std::string name);

    std::vector<Diagnostic> diagnostics;
    // 失败时登记给错误报告的出错现场（脚本重建失败的各阶段文件、UI 库、框架清单）；Run 结束时统一登记。
    std::vector<Feedback::EvidenceSource> failureEvidence;
    bool executed = false;
    bool succeeded = false;
    bool scriptRebuilt = false;
    std::vector<std::string> scriptInjectedSourceSha256;
    // 已重建并核对：本次改动不影响脚本，写出的是源地图原脚本（scriptRebuilt 同时为真）。
    bool scriptPreserved = false;
    double scriptSeconds = 0;
    std::size_t memberCount = 0;
    std::filesystem::path written;
    std::filesystem::path backup;
    std::size_t prunedBackups = 0;
    std::unique_ptr<MapArchiveSession> nextSession;
    // 实际本次编译的生成单元；整份脚本构建和保存检查通过后宿主才可作为本局基线。
    std::optional<Script::LuaTriggerUnit> generatedLuaTestUnit;
    // 经典Lua bootstrap实际安装的全图符号白名单；一局测试内不得随成功ACK扩大。
    std::optional<std::vector<std::string>> luaTestInstalledBindings;
    // 同一保存链实际生成或明确移除的脚本成员；其余作者脚本仍参与地图内容绑定。
    std::vector<std::string> generatedScriptMembers;
    std::string luaTestMapBinding;

private:
    friend class MapSaveService;
    bool finalDerivedActive_ = false;
};

// 保存参与者看到的任务视图：只读访问冻结任务；写入只在 ContributeMembers 挂点、只限声明的成员。
class SaveParticipantContext final {
public:
    SaveParticipantContext(const SaveParticipantContext&) = delete;
    SaveParticipantContext& operator=(const SaveParticipantContext&) = delete;

    [[nodiscard]] const MapSaveTask& Task() const noexcept { return task_; }
    [[nodiscard]] const MapArchiveSession& Source() const noexcept { return *task_.archive; }
    // AfterSave 时为写出后重新打开的会话，其余挂点为空。
    [[nodiscard]] const MapArchiveSession* Saved() const noexcept { return task_.nextSession.get(); }
    [[nodiscard]] Status Write(std::string member, std::vector<std::byte> bytes);
    [[nodiscard]] Status Remove(std::string member);

private:
    friend class MapSaveService;
    SaveParticipantContext(MapSaveTask& task, const SaveParticipant& participant) noexcept
        : task_(task), participant_(participant) {}
    [[nodiscard]] Status CheckWrite(std::string_view member) const;

    MapSaveTask& task_;
    const SaveParticipant& participant_;
};

class MapSaveService final {
public:
    using Progress = std::function<void(std::string_view stage)>;

    // 仅执行可信宿主已冻结的任务。源 SHA 由 MapArchiveSession 再验证；脚本、模板、
    // 物编替换预检、归档回读与 AfterSave 属于同一执行路径。成功前不切换调用方基线。
    static void Run(MapSaveTask& task, const Progress& progress = {});

    // 消费独立冻结任务，复用保存检查及脚本重建；不发布候选，不 AfterSave / 切换基线。
    // 允许 target 为空，此时只检查内容与来源。非空另存目标还检查现有路径状态。
    // 编译链仍可写独占临时目录，并非完全零磁盘写入；不证明输出、回读或原地备份成功。
    // 返回诊断，task.executed=true；task.succeeded 只代表 Run，预检成功也保持 false。
    [[nodiscard]] static Status Preflight(MapSaveTask& task, const Progress& progress = {});

private:
    static void Execute(MapSaveTask& task, const Progress& progress, bool preflight);
    // 依次执行某个挂点上适用的参与者；返回 false 表示应停止保存。
    static bool RunParticipants(MapSaveTask& task, SaveHook hook, const Progress& progress);
};

} // namespace War3Map::Services
