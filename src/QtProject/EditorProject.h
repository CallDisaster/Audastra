#pragma once
#include "War3MapCore/Services/MinimapMarkerEdits.h"

#include "Icons/IconProvider.h"

#include "War3MapCore/EditRevision.h"
#include "War3MapCore/MapData/MapDataEditLane.h"
#include "War3MapCore/MapData/MapTerrain.h"
#include "War3MapCore/MapData/WarVKMapSettings.h"
#include "War3MapCore/ObjectData/ObjectTypes.h"
#include "War3MapCore/Plugins/BuiltinPlugins.h"
#include "War3MapCore/Types.h"

#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>

#include "War3MapCore/Services/ArchiveMemberEdit.h"
#include "War3MapCore/Services/ProjectReferenceIndex.h"
#include "War3MapCore/Services/ObjectDeletionAssessment.h"
#include "War3MapCore/Services/ProjectChanges.h"
#include "War3MapCore/UiLibrary/UiLibrary.h"
#include "War3MapCore/ProjectStore.h"
#include "War3MapCore/Script/ScriptSectionCache.h"
#include "War3MapCore/Script/ScriptToolchainProfile.h"
#include "War3MapCore/Services/MapScriptTargetSelection.h"
#include "War3MapCore/Services/MapTestScenario.h"
#include "War3MapCore/Services/MapRuntimePackage.h"
#include "War3MapCore/Services/MapRuntimeCatalog.h"
#include "War3MapCore/Services/SkinObjectSync.h"
#include "War3MapCore/Services/TerrainMinimapSaveChoice.h"
#include "War3MapCore/Trigger/GuiConversionSnapshots.h"

#include <array>
#include <filesystem>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <initializer_list>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

class QFileSystemWatcher;
class QJsonArray;
class QStandardItemModel;
class QTimer;
class QTemporaryDir;
class QUndoStack;
class QUndoCommand;

namespace War3Map {
class DirectoryWorkspace;
class EditorSession;
class MapArchiveSession;
class MpqWorkspace;
class MapDocument;
namespace Services { struct CodeCheckProjectSnapshot; struct CodeCheckResult; class CodeCheckProjectCache; class CampaignSession; struct LuaRuntimeScripts; }
namespace Lua { struct ApiCatalog; }
namespace MapData { class MapDataEditSession; }

namespace ObjectData {
class LniObjectDocument;
class NativeObjectDocument;
class ObjectFieldSchema;
class StandardObjectCatalog;
} // namespace ObjectData

namespace Game {
class WorldEditStrings;
struct SoundTables;
class ObjectTips;
} // namespace Game

namespace Trigger {
struct EncodedTriggerDocument;
class MapObjectReferenceSnapshot;
class TriggerDocument;
class UiCatalog;
class TriggerGraphScalarEditReceipt;
} // namespace Trigger
} // namespace War3Map

namespace War3Map::QtProject {
class MapFileWatch;
class ProjectLuaFolder;
class ProjectDocumentHistory;

class TriggerGraphSnapshotUndoCommand;
class ProjectObjectCatalogState;
class ObjectAppearanceCache;
namespace detail { struct TriggerScalarUiNotice; struct TriggerUiBaseline; }

inline constexpr std::size_t kObjectTypeCount = 7;

// 会话级待导入文件。
struct PendingImport {
    QString archivePath; // 归档内路径
    QString diskPath;    // 磁盘来源路径
    qint64 size = 0;     // 文件大小
    std::shared_ptr<const std::vector<std::byte>> ownedPayload; // 工程拥有的不可变正文，不借用临时磁盘文件。
    bool runtimeLuaDraft = false; // 未确认运行时档案的草稿；改名和替换不能清除此保存门禁。
    [[nodiscard]] bool operator==(const PendingImport&) const = default;
};

// 地图已有成员的路径修改（保存时生效）：to 非空为改名 / 移动，为空为删除。from 是源归档里的原路径。
struct AssetEdit {
    QString from;
    QString to;
    [[nodiscard]] bool operator==(const AssetEdit&) const = default;
};

// 资源浏览器的一行：当前（含未保存修改）的归档路径。
struct AssetEntry {
    QString path;         // 当前归档路径
    QString originalPath; // 源归档中的路径；待导入文件为空
    qint64 size = 0;
    QString diskPath;     // 待导入文件的磁盘来源
    bool ambiguous = false; // 规范路径具有多份来源时保留诊断，不挑第一份写入。
    std::shared_ptr<const std::vector<std::byte>> ownedPayload;
    bool runtimeLuaDraft = false;
    [[nodiscard]] bool Pending() const noexcept { return ownedPayload || !diskPath.isEmpty(); }
    [[nodiscard]] bool Replacement() const noexcept { return Pending() && !originalPath.isEmpty(); }
};

// 资源编辑的完整状态（撤销 / 重做用）。
struct AssetState {
    std::vector<PendingImport> imports;
    std::vector<AssetEdit> edits;
    // 本工程的作者批准，不从地图内设置自动继承。
    std::string runtimeApprovedPackageSha256;
    [[nodiscard]] bool operator==(const AssetState&) const = default;
};
class PreparedAssetStateEdit;

// 地图保存（写回或另存）成功后的结果。
struct MapCopySaveResult {
    std::filesystem::path target;
    std::size_t memberCount = 0;
    bool savedTriggerChanges = false; // 触发器已保存但游戏脚本未重建（工具链不可用）
    bool scriptRebuilt = false;       // 游戏脚本已重建并通过语法检查
    bool scriptPreserved = false;     // 改动不影响脚本，沿用了原地图脚本
    bool inPlace = false;             // 写回了打开的地图
    std::filesystem::path backup;     // 写回时原图的备份
    double seconds = 0;               // 整个保存耗时
};

struct MapSaveJob; // MapSaveJob.h
struct PreparedTriggerLoad; // PreparedTriggerLoad.h
class ProjectSaveJob; // ProjectSaveJob.h

// 结构验证结果（诊断已写入诊断模型）。
struct ValidationSummary {
    bool opened = false;
    int objectTypesPassed = 0;
    int objectTypesFailed = 0;
    bool triggersValidated = false;
    bool triggersPassed = false;
    [[nodiscard]] bool Passed() const { return opened && objectTypesFailed == 0 && (!triggersValidated || triggersPassed); }
};

// 当前打开的地图工程：文档、会话、修订与本机资源。界面模块只通过它读写数据，
// 自身只保存视图状态。
// P1 拆分过渡期：字段暂时公开，工程生命周期（打开 / 保存 / 恢复 / 监视）迁入后改为私有接口。
// 来源监视器已由工程 QObject 拥有；其余 QObject 裸指针仍借用 QtApp 对象树所有权，不能重复删除；
// 下一步迁入生命周期服务时一并迁移其创建/停止/析构顺序。
class EditorProject final : public QObject {
    Q_OBJECT
public:
    EditorProject();
    ~EditorProject();
    EditorProject(const EditorProject&) = delete;
    EditorProject& operator=(const EditorProject&) = delete;

    // 由工程层计算来源/文档/导入字节身份，多个 UI 模块共用同一快照。
    [[nodiscard]] std::optional<EditScopeSnapshot> CaptureEditScopes(const AssetState* candidateAssets = nullptr) const;
    [[nodiscard]] std::optional<EditScopeSnapshot> CaptureMapEditScopes() const;
    [[nodiscard]] std::string ProjectFingerprint() const;
    // 保存准备阶段使用 CaptureEditScopes 已冻结的导入 SHA，避免再次读盘产生混合身份。
    [[nodiscard]] std::string ProjectFingerprint(std::span<const std::string> importSha256,
        const Trigger::EncodedTriggerDocument* encodedTriggers = nullptr) const;

    // 不依赖任何窗口的编辑修订生命周期；保存输出验证成功后才提交地图基线。
    void ResetEditTracking();
    [[nodiscard]] Status InstallDocumentUndoHistory(std::span<const std::byte> bytes);
    [[nodiscard]] bool ObserveEditState(const std::string& description);
    // 仅用于已知只修改公共地图成员的事务；保存/恢复边界仍用完整ObserveEditState。
    [[nodiscard]] bool ObserveMapDataEdit(const std::string& description);
    void ObserveObjectEdit(int typeIndex);
    void ObserveTriggerEdit();
    // 撤销/重做已知结果状态的触发器指纹时提供给下一次观察，免去整图写出；只在同一文档、
    // 同一撤销栈且栈位置一致时采用。完整核验模式下仍实算比对。
    void OfferKnownTriggerFingerprint(int stackIndex, std::string fingerprint);
    [[nodiscard]] std::optional<std::string> ObservedTriggerFingerprint() const;
    void UpdateEditDirtyFlags();
    void CommitMapEditBaseline();
    // 上次打开或保存时的触发器文档，与磁盘上的地图文件对应；没有可靠基线时为空。
    [[nodiscard]] const Trigger::TriggerDocument* SavedTriggerDocument() const noexcept {
        return changeTriggerBaselineKnown_ ? changeTriggerBaseline_.get() : nullptr;
    }
    // 只换稳定编号、不动内容：现在的文档与上次保存的那份一起换，修改对照才认得出是同一批触发器。
    [[nodiscard]] Status UpdateTriggerIdentities(const std::function<Status(Trigger::TriggerDocument&)>& apply);
    // 联机时在房间里的编号，0 表示不在房间里。联机期间撤销按条目进行，步骤不能由文档状态重建：
    // 工程里只保存当前内容，不写撤销步骤；新物体的编号按席位错开，几个人同时新建也不会撞在一起。
    void SetRoomSeat(std::uint16_t seat);
    [[nodiscard]] std::uint16_t RoomSeat() const noexcept { return roomSeat_; }
    // 地图里还没有这一类物编时先建一份空文档；已有时什么也不做。
    [[nodiscard]] Status EnsureObjectDocument(std::size_t typeIndex);

    // 文件事件只标疑似变更；显式复核保留全部诊断，不触发自动重载或保存。
    void ResetProjectWatch();
    void RefreshProjectWatch();
    [[nodiscard]] Status CheckProjectSources();
    // 一次同步写命令内（不让出事件循环）已完整核对且通过时，同一来源的后续核对直接复用结论；
    // 作用域结束即失效。避免大图在命令入口和提交时各完整散列一遍源地图。
    class SourceCheckReuseScope {
    public:
        explicit SourceCheckReuseScope(EditorProject& project) noexcept;
        ~SourceCheckReuseScope();
        SourceCheckReuseScope(const SourceCheckReuseScope&) = delete;
        SourceCheckReuseScope& operator=(const SourceCheckReuseScope&) = delete;
    private:
        EditorProject& project_;
        bool owner_ = false;
    };
    // 调用方先提交当前 UI 草稿；输出与基线提交均由工程层负责。
    [[nodiscard]] Result<ProjectSaveResult> SaveProjectToPath(
        const std::filesystem::path& target, bool recovery = false);
    [[nodiscard]] Result<std::unique_ptr<ProjectSaveJob>> PrepareProjectSave(
        const std::filesystem::path& target, bool recovery = false,
        std::optional<std::string> expectedRecoveryTargetSha256 = std::nullopt,
        std::shared_ptr<ProjectSaveControl> control = {});
    static void RunProjectSave(ProjectSaveJob& job);
    [[nodiscard]] Result<ProjectSaveResult> CommitProjectSave(ProjectSaveJob& job);
    // UI-only；仅尚未 Run 的任务能取消。取消结束 manual 票据，不触碰新 generation。
    [[nodiscard]] Status CancelPreparedProjectSave(ProjectSaveJob& job);
    // 可与 worker 并发；只请求 recovery 在发布前协作取消，不读写文档或保存票据。
    [[nodiscard]] bool RequestProjectSaveCancellation(ProjectSaveJob& job) noexcept;
    // 调用方先清理旧命令；所有模块在替换前解除对旧文档的绑定。
    void ReplaceTriggerDocument(std::unique_ptr<Trigger::TriggerDocument> document);

    // 诊断（ProjectDiagnostics.cpp）：所有环节写入同一模型，界面只显示。
    [[nodiscard]] static QString DiagnosticLevel(DiagnosticSeverity severity);
    // log=false：只进错误列表，运行日志由调用方自己写（同一批内容反复重算的来源用）。
    void AddDiagnostic(const QString& level, const QString& subsystem, const QString& code, const QString& message, bool log = true);
    void AddDiagnostics(const std::vector<Diagnostic>& diagnostics, bool log = true);
    // 用同一来源的新结果整体替换错误列表里该来源的旧条目（例如世界页每次重新读取资源）。
    void ReplaceDiagnostics(const QString& subsystem, std::vector<Diagnostic> diagnostics, bool log = true);
    // 在游戏里会出错的物体写进错误列表；没有的话去掉上一次写的（ObjectProblems.cpp）。
    void ReportObjectProblems();
    void ClearDiagnostics();

    // 触发器工作区（TriggerWorkspace.cpp）。
    [[nodiscard]] static bool HasUiCatalogConfig(const std::filesystem::path& candidate);
    [[nodiscard]] std::filesystem::path ResolveUiDataRoot() const;
    // 没设 YDWE 目录时，函数表和基础脚本都用游戏自己的，这里返回游戏目录。YDWE 目录设了但读不到时返回空：
    // 不悄悄换成游戏自带，否则函数会突然变少，用了 YDWE 的地图就读不懂了。
    [[nodiscard]] std::filesystem::path GameUiRoot() const;
    // YDWE 的覆盖层、图标和文字从哪里取；用游戏自带的函数表时不返回游戏目录（那些本来就从游戏归档取）。
    [[nodiscard]] std::filesystem::path UiToolRoot() const;
    // 地图脚本构建与代码检查用的数据根：恢复的工程用内嵌定义编辑，注入目录、include 和编译器仍在本机实际数据根；
    // 尚未载入触发器或源图不含 WTG 时，退回用户已配置的 UI/YDWE 数据根。
    [[nodiscard]] std::filesystem::path ScriptToolRoot() const {
        if (!compilerDataRoot_.empty()) return compilerDataRoot_;
        if (!activeUiDataRoot_.empty()) return activeUiDataRoot_;
        return uiDataRoot_.empty() ? GameUiRoot() : uiDataRoot_;
    }
    // 按当前 UI Catalog 合并图标映射（分类→纹理、函数→分类）并设置函数库图标的磁盘来源；
    // 不预设任何第三方库。游戏目录、UI 数据根或目录变化后调用。
    void RefreshUiIconMappings();
    // 函数目录与文档一起替换，替换前后发出 TriggerDocumentAboutToChange / TriggerDocumentChanged。
    void ReplaceTriggerWorkspace(std::shared_ptr<Trigger::UiCatalog> catalog,
        std::unique_ptr<Trigger::TriggerDocument> document);
    // 从当前来源读取 WTG/WCT（ReadTriggerSource）；失败原因写入 triggerStatus_，诊断写入诊断模型。
    // prepared 是打开地图时工作线程预先做完的目录与解析：数据根、字符串表与“仅本图启用”都一致时只装上结果，
    // 否则当场重读。两种方式的诊断、状态与结果相同。
    bool LoadTriggers(PreparedTriggerLoad* prepared = nullptr);
    // 当前来源里的 WTG/WCT：归档地图读当前归档会话（保存成功后就是刚写出的地图），不读打开时展开的旧文件；
    // 切换数据根、改函数库后重载都按它解析，已保存的触发器不会退回打开时的状态。工作区没有完整 WTG/WCT 时 present 为 false。
    struct TriggerSource {
        bool present = false;
        std::vector<std::byte> wtg;
        std::vector<std::byte> wct;
    };
    [[nodiscard]] Result<TriggerSource> ReadTriggerSource() const;
    // 不经工程读取归档地图里的 WTG/WCT：工作线程在打开地图时用；是否存在按展开目录 workRoot 判断，与 ReadTriggerSource 相同。
    [[nodiscard]] static Result<TriggerSource> ReadArchiveTriggerSource(const std::filesystem::path& workRoot,
        MapArchiveSession* session, const MpqWorkspace* readOnly);

    // 显示文本字符串表（ProjectStrings.cpp）：YDWE 覆盖层 → 游戏 MPQ → 英文原版，触发器与物编共用。
    // 数据根或游戏目录变化后重新载入；只影响显示，不改变保存与脚本生成。
    [[nodiscard]] std::shared_ptr<const Game::WorldEditStrings> CurrentWorldEditStrings();
    // 原版声音通道与 EAX 设置（原值与显示名），与字符串表同时载入、同时失效；声音编辑器与 Agent 共用。
    [[nodiscard]] std::shared_ptr<const Game::SoundTables> CurrentSoundTables();
    // YDWE / KKWE 目录里带的技能说明；自定义技能沿用它的原型。没有这个目录或没有说明时为空。
    [[nodiscard]] std::string ObjectTip(ObjectData::ObjectType type, const std::string& rawcode);
    // 缓存首次查询时订阅真实命令栈，覆盖Undo后新Push复用相同index/count的分支。
    [[nodiscard]] std::uint64_t ContentCacheEpoch() const;
    // 只冻结当前语义结构并按修订缓存；磁盘、基础库与预处理在后台检查入口读取。
    [[nodiscard]] std::shared_ptr<const Services::CodeCheckProjectSnapshot> CaptureCodeCheckSnapshot() const;
    // 整图检查缓存：代码视图与 Agent 检查共用一份（一份完整地图、游戏数据与原版物编，大图约 1 GB）。
    // 每次取用都重新计时，最后一次取用 3 分钟后释放；检查仍在用时顺延，下次检查按当时来源重新捕获。
    [[nodiscard]] std::shared_ptr<Services::CodeCheckProjectCache> SharedCodeCheckCache();
    // 编辑器自带 Lua 环境的接口目录（ProjectLuaCatalog.cpp）：游戏 common.j / blizzard.j 加地图变量。
    // 按游戏目录与变量表缓存；没有游戏目录时只含 Lua 标准库。
    [[nodiscard]] std::shared_ptr<const Lua::ApiCatalog> LuaRuntimeCatalog();
    [[nodiscard]] ProjectLuaFolder& LuaFolderSource() const;
    struct LuaFolderSaveConsent {
        std::string deletionSha256;
        bool allowPrompt = true;
    };
    // 单次宿主调用的临时确认，不进入地图设置、工程持久化或撤销历史。
    [[nodiscard]] LuaFolderSaveConsent& LuaSaveConsent() noexcept { return luaFolderSaveConsent_; }
    [[nodiscard]] const LuaFolderSaveConsent& LuaSaveConsent() const noexcept { return luaFolderSaveConsent_; }
    // 作者同意过把这张地图脚本里 YDWE 换上的写法换回暴雪原版；只在这次打开期间有效。
    [[nodiscard]] bool& StockFunctionsAccepted() noexcept { return stockFunctionsAccepted_; }
    [[nodiscard]] bool IsCodeCheckBindingCurrent(std::string_view binding) const;
    void AdoptCodeCheckIndex(std::shared_ptr<const Services::CodeCheckResult> index);
    [[nodiscard]] std::shared_ptr<const Services::CodeCheckResult> CurrentCodeCheckIndex() const;
    void ApplyWorldEditStrings(Trigger::UiCatalog& catalog);
    // 游戏目录或数据根变化后调用：重新挂到当前目录，变化时发出 WorldEditStringsChanged。
    void RefreshWorldEditStrings();
    void RefreshWorldEditStringsFrom(std::shared_ptr<const Game::WorldEditStrings> previous);
    // 字符串表与声音表的纯输入载入（不读工程状态），可在工作线程提前做；启动时与窗口创建并行。
    struct PreparedWorldEditStrings {
        std::filesystem::path toolRoot;
        std::filesystem::path gameRoot;
        std::shared_ptr<const Game::WorldEditStrings> strings;
        std::shared_ptr<const Game::SoundTables> soundTables;
        std::shared_ptr<const Game::ObjectTips> objectTips;
    };
    [[nodiscard]] static PreparedWorldEditStrings PrepareWorldEditStrings(
        const std::filesystem::path& toolRoot, const std::filesystem::path& gameRoot);
    // 提前载入的表与当前数据根、游戏目录一致时直接采用，再按 RefreshWorldEditStrings 的规则通知；不一致时照常现读。
    void RefreshWorldEditStringsUsing(PreparedWorldEditStrings prepared);

    // UI 函数库两层启用（UiLibraryState.cpp）。全局设置按数据根保存在本机设置中，不修改 config。
    struct ParsedTriggers {
        std::unique_ptr<Trigger::UiCatalog> catalog;
        std::unique_ptr<Trigger::TriggerDocument> document;
    };
    [[nodiscard]] static UiLibrary::GlobalSettings ReadUiLibrarySettings(const std::filesystem::path& uiRoot);
    static void WriteUiLibrarySettings(const std::filesystem::path& uiRoot, const UiLibrary::GlobalSettings& settings);
    [[nodiscard]] Result<Trigger::UiCatalog> LoadEffectiveUiCatalog(const std::filesystem::path& uiRoot);
    // 地图引用了本机已关闭的包时，仅对本图启用实际用到的包后重新解析。
    [[nodiscard]] std::optional<ParsedTriggers> ParseWithLocallyDisabledLibraries(
        const std::filesystem::path& uiRoot, const std::vector<std::byte>& wtg, const std::vector<std::byte>& wct);
    // 记下仅对本图启用的已关闭包，并逐个报告。
    void AdoptMapOnlyLibraries(std::vector<std::string> mapOnly);
    // 切换数据根前的兼容检查：按 LoadTriggers 的同一函数库规则（本机启用设置、仅本图启用、
    // 本机已关闭但本图用到的包）用指定数据根解析给定 WTG/WCT，不改工程状态。
    [[nodiscard]] Result<Trigger::TriggerDocument> ParseTriggersWithUiRoot(
        const std::filesystem::path& uiRoot, const std::vector<std::byte>& wtg, const std::vector<std::byte>& wct) const;
    void RecordUiLibraryUsage();
    [[nodiscard]] QJsonArray UiLibraryUsageJson() const;
    // 保存全局设置并按新的有效层序重新载入触发器（调用方先确认放弃未保存的触发器修改）。
    bool ApplyUiLibrarySettings(const UiLibrary::GlobalSettings& settings, std::vector<std::string> mapOnly);
    // 函数库热重载（UiLibraryWatch.cpp，架构 §4.6）：监视当前数据根下各包的 .txt/.j/.cfg 与 config；
    // 内容指纹变化后，没有未导出的触发器修改时重新载入触发器（重新绑定定义），否则只发出提示。
    void WatchUiLibraries();
    // 与上次载入时的包清单比较，返回内容变化 / 新增 / 消失的包 ID。
    [[nodiscard]] std::vector<std::string> DetectUiLibraryChanges() const;

    // 地图数据（ProjectMapData.cpp）：按当前来源重新读取只读地图文档。
    void LoadMapDocument(bool afterMapSave = false);
    // 落笔前冻结当前物编覆盖；后台候选只保留这些值与不可变来源，不借用工程。
    [[nodiscard]] Status ConfigureRealtimeTerrainPathing();
    // 从当前来源（归档会话或展开目录）读取地图成员；来源不明确时报错，不在多个来源间猜测。
    [[nodiscard]] Result<std::vector<std::byte>> ReadMapMember(const std::string& name) const;
    // 归档会话里的成员：命名清单有就直接取，否则在同一可信源租约内按准确名字读取（上限 64 MiB）。
    [[nodiscard]] static Result<std::vector<std::byte>> ReadArchiveSessionMember(MapArchiveSession& session, const std::string& name);
    // 世界页和地图设置打开就要读、又常不在命名清单里的成员：趁来源租约有效（打开、保存的后台线程）先读好记在会话里，
    // 否则界面线程上每读一个都要把整张地图重新核对一遍（大图一秒多）。
    static void RememberDisplayMembers(const MapArchiveSession& session);
    [[nodiscard]] static Result<std::vector<std::byte>> ReadReadOnlyArchiveMember(const MpqWorkspace& archive, const std::string& name);
    // 会话就是当前地图的那一份。从内存答的会话随地图一起换，文件被移走也算；别的按路径现查。
    [[nodiscard]] bool MapSourceBound() const;
    // 只用于当前已打开地图；保持自然语言T，明确选择完整Lua保存后端。
    [[nodiscard]] Status ConfigureLuaMapTarget(const std::filesystem::path& configuration);
    [[nodiscard]] Status ClearLuaMapTarget();
    // 仅从已扫描的展开目录快照读取成员；map/<name> 与 <name> 同时存在时视为来源不明确。
    [[nodiscard]] static Result<std::vector<std::byte>> ReadWorkspaceMember(const DirectoryWorkspace& workspace, const std::string& name);
    [[nodiscard]] MapData::MapDataEditSession* MapEdits() noexcept { return mapEdits_.get(); }
    [[nodiscard]] const MapData::MapDataEditSession* MapEdits() const noexcept { return mapEdits_.get(); }
    // 工程级引用索引（ProjectReferences.cpp）：文档替换或撤销栈变化后在下次查询时重建。
    [[nodiscard]] const Services::ProjectReferenceIndex& References() const;
    // 删除物体前的引用检查（ProjectDeletionAssessment.cpp）。要连导入的脚本一起查时，先取一次 CaptureDeletionScripts 传进来；
    // 只在列表里看一眼的场合不传，免得每次都读脚本。一次删几个时把这一批都写进 together，它们之间的引用不算。
    struct DeletionScripts {
        std::vector<std::pair<std::string, std::vector<std::byte>>> files;
        QStringList unread;
    };
    [[nodiscard]] DeletionScripts CaptureDeletionScripts() const;
    [[nodiscard]] Services::ObjectDeletionAssessment AssessDeletion(const ObjectData::ObjectKey& subject,
        const DeletionScripts* scripts = nullptr, std::span<const ObjectData::ObjectKey> together = {}) const;
    [[nodiscard]] qint64 LastReferenceBuildMs() const noexcept { return referenceBuildMs_; }
    // 每次重建递增；视图据此判断缓存的行是否过期。
    [[nodiscard]] std::uint64_t ReferenceGeneration() const { (void)References(); return referenceGeneration_; }

    // 载入状态摘要（ProjectSummary.cpp）：无界面探针与验收记录共用。
    [[nodiscard]] QStringList DescribeLoadedState() const;
    // 地图保存分三段，调用方先提交界面草稿；任何一段失败时当前基线与修改保持不变。
    //   PrepareMapSave（界面线程，MapCopySave.cpp）：序列化修改、决定是否重建脚本，生成保存任务；
    //   RunMapSave（可在工作线程，MapSaveRun.cpp）：重建脚本、打包、验证、写回或另存，只读任务里的输入；
    //   CommitMapSave（界面线程）：写入诊断，切换到新基线。运行期间 savingMap_ 为真，界面不得修改工程。
    // inPlace 为真时写回打开的地图（原图移入备份目录），target 被忽略。
    [[nodiscard]] std::unique_ptr<MapSaveJob> PrepareMapSave(const std::filesystem::path& target, bool inPlace,
        Services::TerrainMinimapSaveChoice minimapChoice = Services::TerrainMinimapSaveChoice::Automatic);
    // 没有修改也按完整流程保存（重建并检查游戏脚本、重新打包）：只在 Ctrl+S 调用 PrepareMapSave 的那一段里打开。
    bool rebuildUnchangedMap_ = false;
    // 独立测试/验收副本，不允许 CommitMapSave 切换工程基线；用途在脚本准备前冻结。
    [[nodiscard]] std::unique_ptr<MapSaveJob> PrepareMapTestCopy(const std::filesystem::path& target,
        Services::MapRuntimeSavePurpose purpose = Services::MapRuntimeSavePurpose::TestRun);
    [[nodiscard]] Result<std::shared_ptr<const Trigger::MapObjectReferenceSnapshot>> CaptureTriggerMapObjectReferences() const;
    // 同一冻结准备路径，无输出目标；正式预检仍可在专属临时目录构建脚本。
    [[nodiscard]] std::unique_ptr<MapSaveJob> PrepareMapPreflight(
        Services::MapRuntimeSavePurpose purpose = Services::MapRuntimeSavePurpose::Normal);
    // 精确当前绑定由宿主复核；经共用逆计划作为一次普通地图数据编辑入栈。
    [[nodiscard]] Status RevertProjectChange(const Services::ProjectChangeRow& row,
        const Services::MapDataQueryBinding& currentBinding);
    [[nodiscard]] Result<Services::ProjectContentChangesContext> CaptureContentChangesContext(
        const Services::MapDataQueryBinding& binding) const;
    static void RunMapSave(MapSaveJob& job);
    [[nodiscard]] std::optional<MapCopySaveResult> CommitMapSave(MapSaveJob& job);
    // 同步执行三段（无界面探针与测试使用）。
    [[nodiscard]] std::optional<MapCopySaveResult> SaveMapCopy(const std::filesystem::path& outputPath,
        Services::TerrainMinimapSaveChoice minimapChoice = Services::TerrainMinimapSaveChoice::Automatic);
    [[nodiscard]] std::optional<MapCopySaveResult> SaveMapInPlace();
    // 是否有尚未写入地图的修改（触发器、物编、资源）。
    [[nodiscard]] bool HasUnsavedMapChanges() const;
    // 只标记后台尚未提交的地形操作；不增加文档修订，也不进入撤销或保存历史。
    // token仅由界面线程持有；提交、失败或取消后销毁，嵌套操作分别释放。
    [[nodiscard]] std::unique_ptr<QObject> BeginPendingTerrainCommit();
    [[nodiscard]] bool HasPendingTerrainCommit() const noexcept { return !pendingTerrainCommits_.empty(); }
    // 游戏脚本重建（MapScriptRebuild.cpp）：按当前触发器与编辑后的物编生成整图脚本，经注入 / Wave / 模板 /
    // jasshelper + pjass 检查。准备阶段在界面线程决定工具链是否可用（不可用返回 Skipped），执行阶段在任务里运行。
    enum class ScriptRebuild { Rebuilt, Skipped, Failed };
    [[nodiscard]] ScriptRebuild PrepareScriptRebuild(MapSaveJob& job);
    bool savingMap_ = false;
    qint64 sourceWatchQuietUntil_ = 0; // 写回地图后短时间内忽略来源监视事件（自己的替换操作）
    // 结构验证与旁路候选（ProjectValidation.cpp）。
    ValidationSummary ValidateDocuments();
    [[nodiscard]] bool HasPendingCandidateEdits() const;
    bool ExportCandidate(const std::filesystem::path& outputPath);

    // 导入队列（ImportQueue.cpp）。用户编辑发 ImportsEdited（调度恢复点），任何变化发 ImportsChanged。
    [[nodiscard]] static QString SuggestImportPath(const QString& diskPath);
    // folder 非空时放进该文件夹，否则按文件类型建议路径。
    int AddImportFiles(const QStringList& diskPaths, const QString& folder = {});
    int AddImportFiles(AssetState& state, const QStringList& diskPaths, const QString& folder = {}) const;
    // 用磁盘文件替换已有资源的内容：归档路径（文件夹与名字）保持不变，只换来源，保存时写入。返回空字符串表示成功。
    [[nodiscard]] QString ReplaceAssetFile(AssetState& state, const QString& path, const QString& diskPath) const;
    void RemoveImports(std::vector<int> rows);
    void ClearImports();
    // 按明确归档路径加入已读入内存的文件，整批一次进入资源撤销栈。路径须通过 CheckAssetPath；
    // 路径已有文件（含未列入清单的归档成员）时须 replaceExisting。返回空字符串表示成功。
    struct ImportPayload {
        QString archivePath;
        std::shared_ptr<const std::vector<std::byte>> bytes;
        bool replaced = false; // 输出：覆盖了已有文件
    };
    [[nodiscard]] QString AddImportPayloads(std::vector<ImportPayload>& payloads, bool replaceExisting,
        const QString& label);
    // 只准备候选，不发布、不入栈；供触发器与其资源在同一事务中提交。
    [[nodiscard]] QString PrepareImportPayloads(AssetState& state, std::vector<ImportPayload>& payloads,
        bool replaceExisting) const;
    struct MapRuntimeState {
        Services::MapRuntimeSettings settings;
        std::uint64_t generation = 0, revision = 0;
        bool approved = false;
        std::vector<Services::MapRuntimePackageInfo> packages;
    };
    [[nodiscard]] Result<Services::MapRuntimeSettings> QueryMapRuntimeSettings() const;
    [[nodiscard]] Result<MapRuntimeState> QueryMapRuntimeState() const;
    // 仅本机安装配置；无地图/Agent路径参数。重新载入不改变地图设置或批准。
    [[nodiscard]] Status ReloadInstalledMapRuntimeCatalog();
    // 只准备关联事务候选；UI与Agent须传入刚查询的修订及已列出的可信包身份。
    [[nodiscard]] Status PrepareMapRuntimeSettings(AssetState& state, const Services::MapRuntimeSettings& settings,
        std::uint64_t expectedGeneration, std::uint64_t expectedRevision) const;
    // 编辑器自有的地图成员（运行库设置、WarVK 设置）的当前内容：待保存导入优先，其次已打开的地图或目录；不存在时为空。
    // 被普通资源命令移动或删除、有多份来源、超出预算都报错，不回落到旧内容。成员规格来自自有成员登记表。
    using OwnedMemberSpec = Plugins::OwnedMember;
    [[nodiscard]] Result<std::optional<std::vector<std::byte>>> ReadOwnedMapMember(const OwnedMemberSpec& spec) const;
    // WarVK 渲染设置（地图成员 audastra\warvk.ini）：地图设置页、物编“远景”勾选与 Agent 命令共用。
    // 每次修改是地图设置撤销栈上的一条记录；撤销重做按设置值核对，其他操作先改了设置时不覆盖。
    [[nodiscard]] Result<MapData::WarVKMapSettings> QueryWarVKMapSettings() const;
    [[nodiscard]] Status EditWarVKMapSettings(const MapData::WarVKMapSettings& settings, const QString& undoLabel);
    // 当前地形（含未保存的地形编辑）的地面范围，供云海盒预览；保存时脚本生成另按待写出的 w3e 计算。
    [[nodiscard]] Result<MapData::TerrainGround> QueryWarVKMapGround() const;
    // 标记或取消一个装饰物类型为远景；已标 16 个时拒绝第 17 个并说明，不截断。
    [[nodiscard]] Status SetWarVKFarDoodadType(std::string_view rawcode, bool far);
    // 插件的地图级设置（R4，ProjectPluginMapSettings.cpp）：按运行时登记的插件描述读写。value 是规范 JSON 文本，
    // 成员不在时为只有 always 字段的空设置；notes 是描述里 checks 的提醒。插件不在时报 PLUGIN_MAP_SETTINGS_ABSENT。
    struct PluginMapSettingsView {
        std::string pluginId, title, member, value;
        bool memberPresent = false;
        std::vector<Diagnostic> notes;
    };
    [[nodiscard]] Result<PluginMapSettingsView> QueryPluginMapSettings(std::string_view pluginId) const;
    // 一次修改是地图设置撤销栈上的一条记录；与当前值相同时什么也不做。undoLabel 为空时用“修改 <标题> 设置”。
    [[nodiscard]] Status EditPluginMapSettings(std::string_view pluginId, std::string_view valueJson, const QString& undoLabel = {});
    // 资源路径编辑（AssetEdits.cpp）：改名 / 移动 / 删除地图已有成员或待导入文件。
    // 返回空字符串表示成功，否则为不能修改的原因（非法路径、重名、编辑器管理的文件）。
    [[nodiscard]] QString MoveAsset(const QString& from, const QString& to);
    [[nodiscard]] QString RemoveAsset(const QString& path);
    // 私有候选状态规划供资源与 Lua 页面共用；这些重载不发布信号或修改当前工程。
    [[nodiscard]] QString MoveAsset(AssetState& state, const QString& from, const QString& to) const;
    [[nodiscard]] QString RemoveAsset(AssetState& state, const QString& path) const;
    // 删除资源前的路径查找（ProjectAssetMentions.cpp）：按当前内容（含未保存修改）在脚本、触发器、七类物编、
    // 地图数据、导入模型与界面文本里查找路径字符串，与独立 MCP 删除导入文件同一规则。
    // unread 列出读不到的来源；找不到不等于没有引用（动态拼接的路径查不出）。
    struct AssetMentionScan {
        std::vector<std::vector<Services::ArchivePathMention>> mentions; // 与 paths 对齐
        QStringList unread;
        std::size_t scannedMembers = 0;
    };
    [[nodiscard]] AssetMentionScan FindAssetMentions(const QStringList& paths) const;
    // 游戏自带同一路径的文件：图里没写到它，也会代替原来的那个。
    [[nodiscard]] bool ReplacesGameFile(const QString& path) const;
    // 当前内容里的资源（含改名、待导入与草稿），accept 按归一后的路径挑；关联了 Lua 文件夹时 .lua 取文件夹里的。
    // 读到时才去取内容，读不出来返回空；unread 是还没读就知道看不到的来源。
    struct AssetFile {
        QString path;
        std::function<std::optional<std::vector<std::byte>>()> read;
    };
    [[nodiscard]] std::vector<AssetFile> AssetFiles(const std::function<bool(const QString& key)>& accept, QStringList& unread) const;
    void VisitAssetBytes(const std::function<bool(const QString& key)>& accept,
        const std::function<void(const QString& path, std::vector<std::byte> bytes)>& visit, QStringList& unread) const;
    // 搜索等只读调用可请求当前序列的有界前缀；原无参数调用仍取完整资源列表。
    [[nodiscard]] std::vector<AssetEntry> AssetEntries(
        std::size_t maxEntries = (std::numeric_limits<std::size_t>::max)()) const;
    [[nodiscard]] std::vector<AssetEntry> AssetEntries(const AssetState& state,
        std::size_t maxEntries = (std::numeric_limits<std::size_t>::max)()) const;
    [[nodiscard]] bool HasPendingAssetEdits() const noexcept { return !pendingImports_.empty() || !assetEdits_.empty(); }
    // 归档路径是否可以由用户放置资源；不可以时返回原因。
    [[nodiscard]] static QString CheckAssetPath(const QString& path);
    [[nodiscard]] static QString AssetKey(const QString& path);
    [[nodiscard]] AssetState CaptureAssets() const;
    [[nodiscard]] QUndoStack* AssetUndoStack() const noexcept { return assetUndoStack_; }
    // 当前文档修订的文字形式（代次.修订号）：插槽上下文用它标明“这是哪一版文档上的选中”。
    // 修订号合成一个数（generation 在高 32 位），只用于“变没变”的比较（world.lighting 的 documentRevision）。
    [[nodiscard]] std::uint64_t DocumentRevisionKey() const {
        return (static_cast<std::uint64_t>(editRevision_.Generation()) << 32) ^ static_cast<std::uint64_t>(editRevision_.Revision());
    }
    [[nodiscard]] QString DocumentRevisionText() const {
        return QStringLiteral("%1.%2").arg(editRevision_.Generation()).arg(editRevision_.Revision());
    }
    [[nodiscard]] Result<Services::MinimapMarkerView> QueryMinimapMarkers() const;
    [[nodiscard]] Status EditMinimapMarkers(std::string_view revision, std::span<const Services::MinimapMarkerEdit> edits);
    // writablePlugins：这次整个移除数据的不在的插件，放行它们的只读成员（只给“移除插件数据”用）。
    [[nodiscard]] QString RecordAssetEdit(const QString& label,
        const std::function<QString(AssetState&)>& prepare, std::span<const std::string> writablePlugins = {});
    // 地图里属于插件的数据（audastra\<id>\ 下的成员和登记的旧成员，按当前资源视图含未保存修改），按插件 id 排序。
    struct PluginMapData {
        QString pluginId;
        QStringList members;
        bool present = false;   // 本编辑器有这个插件（内置插件随构建；外部插件 P3a 一律不在）
        bool hasCache = false;  // 有脚本段缓存
    };
    [[nodiscard]] std::vector<PluginMapData> PluginDataInMap() const;
    // 移除不在的插件留在图里的全部数据：一次资源修改，进撤销栈；下次保存时脚本按没有这个插件真正重建
    // （原脚本里可能还带着它的段）。插件在时拒绝（数据由插件自己的页面管）。返回空表示成功，否则是原因。
    [[nodiscard]] QString RemovePluginData(const QString& pluginId);
    // 读当前来源里插件的脚本段缓存（开图提示的行数、“查看”只读显示）。没有缓存时成功但为空。
    [[nodiscard]] Result<std::optional<Script::ScriptSectionCache>> ReadPluginCache(const QString& pluginId) const;
    // 收据已准备好的完整状态通过一次 swap 发布；正文保存仍走原导入队列。
    [[nodiscard]] Result<std::shared_ptr<PreparedAssetStateEdit>> PrepareAssetStateEdit(AssetState candidate,
        std::uint64_t expectedGeneration, std::uint64_t expectedRevision, std::string description,
        EditOperation operation = EditOperation::Edit);
    [[nodiscard]] Status PublishPreparedAssetState(PreparedAssetStateEdit& prepared);
    // operation 为 Restore 时是放回记录过的状态（RestoreAssets），不按“修改”核对不在的插件的只读成员。
    Status PublishAssetState(AssetState state, EditOperation operation = EditOperation::Edit);
    // 按钮图标对应的暂停图标路径（游戏按“CommandButtonsDisabled\DIS + 文件名”查找）；不是 BTN/PAS 图标时为空。
    [[nodiscard]] static QString DisabledIconPath(const QString& iconPath);
    // 缺少暂停图标的按钮图标（地图与游戏数据里都没有对应的 DIS 文件）；保存时自动生成。
    [[nodiscard]] QStringList MissingDisabledIcons() const;
    void RestoreAssets(const AssetState& state);
    // 队列或归档会话被整体替换（打开 / 重置 / 保存）后调用，界面据此刷新。
    void NotifyImportsChanged(bool userEdit = false);
    // 导入文件按用途粗分，供各页面判断一次导入变化与自己有没有关系。认不出的一律算 Other（按相关处理）。
    // SurfaceMaterial 只指材质表 WarVK\materials.ini 本身；材质图片按扩展名归到 Texture 或 Other。
    // WarVKSettings 只指编辑器自有的 WarVK 设置 audastra\warvk.ini。
    enum class ImportUse : std::uint8_t { UiDescription, Script, Sound, Model, Texture, SurfaceMaterial, WarVKSettings, Other };
    [[nodiscard]] static ImportUse ClassifyImport(const QString& path);
    // 正在同步发出的 ImportsChanged 涉及的归档路径（AssetKey）。只有资源修改发布通知期间有值；
    // 打开、保存、撤销栈清空等其他来源的通知为空，监听者按“什么都可能变了”处理。
    [[nodiscard]] const std::optional<QStringList>& ChangingImports() const noexcept { return changingImports_; }
    // 正在通知的导入变化确定只涉及 uses 里的用途时返回 true（可以跳过整体刷新）；不确定时返回 false。
    [[nodiscard]] bool ImportChangeOnly(std::initializer_list<ImportUse> uses) const;

    // 只优化同次成功标量发布的 UI 刷新；不是编辑、观察或保存资格，不能由 DTO 创建。
    using ScalarUiNotice = std::shared_ptr<const detail::TriggerScalarUiNotice>;
    [[nodiscard]] ScalarUiNotice ActiveScalarUiNotice(const Trigger::TriggerDocument* boundDocument,
        const Trigger::UiCatalog* boundCatalog, std::uint64_t boundGeneration, std::uint64_t boundRevision,
        const QObject* consumer) const;
    [[nodiscard]] bool ScalarUiNoticeMatchesIndex(const ScalarUiNotice& notice,
        const QUndoStack* stack, int index, const QObject* consumer) const;
    // 仅供冷路径 UI 重新绑定：冻结的成功 Reset 来源事实，不授编辑或观察权限。
    [[nodiscard]] bool IsEditTrackingUiBaselineCurrent(std::uint64_t generation, std::uint64_t revision) const;

signals:
    void LuaSourceChanged();
    void PendingTerrainCommitStateChanged(bool pending);
    void ObjectDocumentsAboutToReplace();
    void ObjectDocumentsReplaced();
    void ObjectCatalogAboutToChange();
    void ObjectCatalogChanged();
    void SourceStateChanged();
    void TriggerDocumentAboutToChange();
    void TriggerDocumentChanged();
    void EditTrackingBaselineChanged(quint64 generation, quint64 revision);
    void ImportsChanged();
    void MapDocumentChanged();
    void RoomSeatChanged(); // 进了房间、换了座位或离开了房间
    void ImportsEdited();
    // 函数库文件在磁盘上变化；reloaded 表示已按新定义重新载入触发器。
    void UiLibrariesChanged(const QStringList& packages, bool reloaded);
    // 显示文本字符串表换了（游戏目录或数据根变化）；界面重绘即可，文档不变。
    void WorldEditStringsChanged();

public:
    // 先声明以便后析构：归档/文档/图标释放后才删除恢复提取目录。
    std::shared_ptr<QTemporaryDir> restoredFiles_;
    // 归档打开派生的地图工作目录，独立于 .forge 的解包源；只回收本会话新建目录。
    std::shared_ptr<QTemporaryDir> mapWorkspace_;

    // ── 工作区与来源 ──
    std::filesystem::path projectRoot_;
    std::filesystem::path sourceArchivePath_; // 打开的 w3x/w3m 源归档路径
    // 工程/恢复点记录的作者原地图路径。原图已变或缺失时会话只能打开临时基线，此处保留原路径供另存为与下一次恢复点沿用。
    std::filesystem::path recordedSourceMapPath_;
    // 当前地图来源是否为恢复工程解出的临时基线（不是作者的地图，“保存地图”不能写回这里）。
    [[nodiscard]] bool MapSourceIsRecoveryCopy() const;
    // 写入工程清单的原地图路径：临时基线会话沿用记录值，否则为当前打开的地图。
    [[nodiscard]] std::filesystem::path AuthorMapPath() const;
    std::unique_ptr<EditorSession> session_;
    std::shared_ptr<MapArchiveSession> archiveSession_;
    // 严格保存快照不可用时仍可绑定只读预览；不可用于授予地图保存资格。
    std::shared_ptr<const MpqWorkspace> readOnlyArchive_;
    // 战役模块拥有的独立物编/资源上下文；非空时资源读取和发布由同一战役会话负责。
    std::shared_ptr<Services::CampaignSession> campaignScope_;
    std::unique_ptr<MapDocument> mapDocument_;
    std::unique_ptr<MapData::MapDataEditSession> mapEdits_;
    std::string terrainJournalWarning_; // raw草稿降级说明；仅显示/持久化，不参与来源授权。
    // 地图数据按页面分为三个撤销栈，共用同一编辑会话；一个栈的撤销不会回退其他栈的内容。
    QUndoStack* mapDataUndoStack_ = nullptr; // 世界页：地形、通行、摆放、区域、镜头、范围与尺寸。
    QUndoStack* mapSettingsUndoStack_ = nullptr; // 地图设置页（含玩家、科技、随机组）。
    QUndoStack* soundUndoStack_ = nullptr; // 声音定义。
    [[nodiscard]] QUndoStack* MapDataUndoStack(MapData::MapDataEditLane lane) const noexcept;
    // 顺序与MapDataEditLane一致：世界、设置、声音。
    [[nodiscard]] std::array<QUndoStack*, 3> MapDataUndoStacks() const noexcept {
        return {mapDataUndoStack_, mapSettingsUndoStack_, soundUndoStack_};
    }
    std::unique_ptr<DirectoryWorkspace> directorySnapshot_;

    // ── 触发器 ──
    // 用户持久化配置的外部 UI 数据根；切换项目时不清空。
    std::filesystem::path uiDataRoot_;
    // 设置里填了 YDWE 目录、但这次读不到时记下它：此时 uiDataRoot_ 是空的，也不改用游戏自带的函数表。
    std::filesystem::path unavailableUiDataRoot_;
    // 当前项目实际使用的 UI 根；可以是项目内 ui/config 层或本次显式选择。
    std::filesystem::path activeUiDataRoot_;
    // 工程内嵌定义用于编辑；地图脚本依赖本机实际编译器头文件。
    std::filesystem::path compilerDataRoot_;
    // 仅宿主安装配置注入；不从地图或Agent参数解析本机路径/分发许可。
    std::vector<Services::MapRuntimePackageSource> runtimePackageSources_;
    std::vector<Diagnostic> runtimeCatalogDiagnostics_;
    // 已打开归档里的编辑器自有成员：同一归档会话（同一来源 SHA）内容不变，每个成员只读一次。精确读取每次都要把
    // 整张地图重新散列（大图一秒多）；来源变化由来源监视另行发现，保存时仍按冻结来源重新读取。
    struct OwnedMemberCache {
        const MapArchiveSession* archive = nullptr;
        std::string sourceSha256, member;
        std::size_t maxBytes = 0;
        std::optional<std::vector<std::byte>> bytes;
    };
    mutable std::vector<OwnedMemberCache> ownedMemberCache_;
    std::string runtimeApprovedPackageSha256_;
    // 一般来源档案的owned逐文件声明；保存时进入同一Capture/Verify/Replay，不授予读取资格。
    std::vector<Script::ScriptProfileSourceEncoding> scriptSourceEncodings_;
    std::vector<Script::ScriptProfileIncludeAccess> scriptSourceIncludeAccess_;
    std::filesystem::path scriptSourceEncodingsFile_; // 配置被移除时撤下该文件提交的声明。
    std::optional<Services::LuaMapTargetRequest> luaMapTarget_;
    std::filesystem::path luaMapTargetSource_;
    std::uint64_t luaMapTargetGeneration_ = 0;
    // 每次 MapDocumentChanged 通知最先递增（构造时第一个连接）：观察者据此判断本次通知里是否已按新数据重建过。
    std::uint64_t mapDocumentChangeSerial_ = 0;
    // 正在打开地图（嵌套计数）：打开期间的数据通知只记下“需要重读”，重活（世界页整体重读等）等打开结束后再做。
    int mapOpening_ = 0;
    // 下一次测试副本保存要编进的测试场景（只进本次脚本生成用的触发器副本）；生成后记下结果文件与读取计划。
    std::optional<Services::MapTestScenarioRequest> testScenario_;
    std::optional<Services::MapTestScenarioPlan> testScenarioPlan_;
    // 下一次测试副本保存不建 WarVK 对象（点光以联动为准）；测试启动方在保存前后设置与清除。
    bool testOmitWarVKObjects_ = false;
    // 下一次测试副本保存要真正重建脚本：图里原来的开不了局。同样由测试启动方设置与清除。
    bool testRebuildScript_ = false;
    // 共享所有权：后台核对（运行库兼容等）直接持有同一份目录，不在界面线程上整份复制。
    std::shared_ptr<Trigger::UiCatalog> uiCatalog_;
    // 正在后台读取 uiCatalog_ 的任务数（界面线程增减）；不为零时字符串表刷新推迟，不在原处改共享目录。
    int uiCatalogBackgroundReaders_ = 0;
    std::unique_ptr<Trigger::TriggerDocument> triggerDocument_;
    Trigger::GuiConversionSnapshots guiConversionSnapshots_;
    QUndoStack* triggerUndoStack_ = nullptr;
    bool triggerDirty_ = false;
    bool restoredTriggerOverlay_ = false;

    // ── 物体数据 ──
    std::array<std::unique_ptr<ObjectData::LniObjectDocument>, kObjectTypeCount> objectDocuments_;
    // native 物体基线文档（另存为写回的回灌目标），与 objectDocuments_ 同索引。
    std::array<std::unique_ptr<ObjectData::NativeObjectDocument>, kObjectTypeCount> nativeObjectDocuments_;
    std::array<Services::SkinObjectHistory, kObjectTypeCount> skinObjectHistory_; // 新版地图的外观文件随各次保存的变化
    std::array<bool, kObjectTypeCount> objectDirty_{};
    std::array<QUndoStack*, kObjectTypeCount> objectUndoStacks_{};
    // 目录加载后只读；后台资源索引持有同一不可变快照，避免UI复制整份原版字段。
    std::shared_ptr<const ObjectData::StandardObjectCatalog> standardCatalog_;
    std::shared_ptr<ProjectObjectCatalogState> objectCatalogState_;
    mutable std::shared_ptr<ObjectAppearanceCache> objectAppearance_; // 新版地图外观文件的显示叠加，见 ObjectAppearance.h
    std::shared_ptr<const ObjectData::ObjectFieldSchema> objectFieldSchema_;

    // ── 导入资源 ──
    std::vector<PendingImport> pendingImports_;
    std::vector<AssetEdit> assetEdits_;
    std::optional<QStringList> changingImports_;  // 见 ChangingImports()
    QUndoStack* assetUndoStack_ = nullptr;

    // ── 工程文件、修订与恢复 ──
    QTimer* recoveryTimer_ = nullptr;
    std::filesystem::path recoveryPath_;
    std::string recoveryFileSha256_; // 上一有效恢复回执；下一次更新不在 UI 重新散列整包。
    std::filesystem::path restoredRecoveryPath_; // 这次编辑是从哪个恢复点接着来的；存好以后它也用不着了
    std::string lastProjectFingerprint_;
    std::filesystem::path projectFilePath_;
    std::string projectFileSha256_;
    std::string restoredProjectJournalJson_;
    EditRevision editRevision_;
    bool editTrackingReady_ = false;
    bool editTrackingFailed_ = false;

    // ── 来源监视 ──
    // 打开着的地图文件：整份在内存里，被别的程序改了不影响编辑，只是要说一声。
    MapFileWatch* mapFileWatch_ = nullptr;
    bool replaceChangedMapFile_ = false; // 这一次保存，被别的程序改过也照样换掉；助手说明过才打开
    // 工程文件和展开的目录：变了就不能接着用，标成来源可疑，核对过才放行。
    QFileSystemWatcher* projectWatch_ = nullptr;
    // 只为“替换检测”而观察的父目录 → 其中被观察文件的大小与修改时间；目录事件仅在这些文件变化时才算来源变化。
    std::map<QString, std::vector<std::pair<QString, std::pair<qint64, qint64>>>> parentWatchStamps_;
    bool sourceChangeSuspected_ = false;
    bool sourceChangeConfirmed_ = false;
    bool sourceCheckReuse_ = false;           // SourceCheckReuseScope 有效期间
    const void* sourceCheckedIdentity_ = nullptr; // 本作用域内已核对通过的来源对象；空表示尚未核对
    bool projectWatchLimited_ = false;
    bool projectNoticeDismissed_ = false;
    std::filesystem::path recoveryNoticePath_;

    // ── 本机资源 ──
    std::filesystem::path war3GameRoot_; // 魔兽争霸 3 安装目录（图标资源）
    std::filesystem::path extraIconDir_; // 额外磁盘图标目录（YDWE 自带纹理回退）
    std::unique_ptr<QtApp::IconProvider> iconProvider_;
    std::shared_ptr<const Game::WorldEditStrings> worldEditStrings_;
    std::filesystem::path worldEditStringsToolRoot_; // 载入字符串表时的数据根与游戏目录
    std::filesystem::path worldEditStringsGameRoot_;
    std::shared_ptr<const Game::SoundTables> soundTables_;
    std::shared_ptr<const Game::ObjectTips> objectTips_;

    // 触发器未就绪时给界面显示的原因；成功载入后为空。
    QString triggerStatus_;

    // ── UI 函数库 ──
    std::vector<UiLibrary::PackageInfo> uiLibraryPackages_;
    UiLibrary::GlobalSettings uiLibraryGlobal_;
    std::vector<std::string> uiLibraryMapOnly_;      // 仅对当前地图启用的包
    std::optional<UiLibrary::MapUsage> uiLibraryUsage_;
    QFileSystemWatcher* uiLibraryWatcher_ = nullptr;
    QTimer* uiLibraryDebounce_ = nullptr;

private:
    friend class AssetStateCommand;
    friend class WarVKSettingsCommand;
    friend class PluginMapSettingsCommand;
    [[nodiscard]] Status PublishPluginMapSettings(std::string_view pluginId, std::string_view valueJson, EditOperation operation);
    // 地图或目录里已有的内容（不含待保存导入）。
    [[nodiscard]] Result<std::optional<std::vector<std::byte>>> ReadBaseOwnedMapMember(const OwnedMemberSpec& spec) const;
    // 只发布资源候选，不入撤销栈；首次修改与撤销重做共用。
    [[nodiscard]] Status PublishWarVKMapSettings(const MapData::WarVKMapSettings& settings, EditOperation operation);
    // 把自有成员的新内容发布成待导入文件，经资产状态发布（保存、修订、脏标记同一条路）。
    // content 为空表示与地图里已有的相同：撤掉待导入文件，原字节保留。错误码为 codePrefix 加 _BUSY/_STALE/_CONFLICT。
    struct OwnedMemberPublish {
        QString member;
        const std::vector<std::byte>* content = nullptr;
        std::string_view codePrefix;
        std::string_view label;
    };
    [[nodiscard]] Status PublishOwnedMemberBytes(const OwnedMemberPublish& publish, EditOperation operation);
    std::unique_ptr<ProjectDocumentHistory> documentUndoHistory_;
    std::uint16_t roomSeat_ = 0;
    // writablePlugins：这次允许改动其成员的不在的插件（“移除插件数据”）；其余不在的插件的成员只读。
    [[nodiscard]] Result<std::shared_ptr<PreparedAssetStateEdit>> PrepareAssetStateEditImpl(AssetState candidate,
        std::uint64_t expectedGeneration, std::uint64_t expectedRevision, std::string description,
        EditOperation operation, const AssetState* sealedReceipt, std::span<const std::string> writablePlugins = {});
    std::set<const QObject*> pendingTerrainCommits_;
    // 只在成功打开/保存提交时捕获一次，不在修改面板刷新时复制整份文档。
    void CaptureContentChangesBaseline();
    std::array<std::unique_ptr<ObjectData::LniObjectDocument>, kObjectTypeCount> changeObjectBaselines_;
    std::array<bool, kObjectTypeCount> changeObjectBaselineKnown_{};
    std::unique_ptr<Trigger::TriggerDocument> changeTriggerBaseline_;
    bool changeTriggerBaselineKnown_ = false;
    std::uint64_t changeBaselineGeneration_ = 0;
    EditScopeSnapshot changeContentBaselineScopes_;
    [[nodiscard]] std::string ReferenceStamp() const;
    // 只含物编与地图数据来源（不含触发器）：触发器编辑不让预放对象等缓存失效。
    [[nodiscard]] std::string ObjectSourceStamp() const;
    mutable std::unique_ptr<Services::ProjectReferenceIndex> referenceIndex_;
    mutable std::string referenceStamp_;
    mutable qint64 referenceBuildMs_ = 0;
    mutable std::uint64_t referenceGeneration_ = 0;
    struct DeletionIndexes; // 删除检查用的索引，跟 referenceGeneration_ 一起失效
    mutable std::shared_ptr<DeletionIndexes> deletionIndexes_;
    mutable std::string codeCheckStamp_;
    [[nodiscard]] std::string CodeCheckSourceStamp() const;
    mutable std::shared_ptr<const Services::CodeCheckProjectSnapshot> codeCheckSnapshot_;
    // 预放引用快照按捕获输入缓存（TriggerMapObjectReferences.cpp）：大图每次捕获需数秒，查询与写入共用。
    struct TriggerMapObjectCache;
    mutable std::shared_ptr<const TriggerMapObjectCache> triggerMapObjectCache_;
    [[nodiscard]] Result<std::shared_ptr<const Trigger::MapObjectReferenceSnapshot>> CaptureTriggerMapObjectReferencesUncached() const;
    std::shared_ptr<Services::CodeCheckProjectCache> codeCheckCache_;
    std::uint64_t codeCheckCacheTouch_ = 0;
    void ScheduleCodeCheckCacheRelease();
    std::shared_ptr<const Services::CodeCheckResult> codeCheckIndex_;
    std::shared_ptr<const Services::LuaRuntimeScripts> luaRuntimeScripts_;
    std::optional<std::filesystem::path> luaRuntimeScriptsRoot_;
    std::shared_ptr<const Lua::ApiCatalog> luaRuntimeCatalog_;
    std::string luaRuntimeCatalogKey_;
    std::unique_ptr<ProjectLuaFolder> luaFolderSource_;
    // 单次宿主请求的删除确认，不写入地图或工程，不授予未来保存资格。
    LuaFolderSaveConsent luaFolderSaveConsent_;
    bool stockFunctionsAccepted_ = false;
    mutable std::uint64_t contentCacheEpoch_ = 0;
    mutable std::uint64_t contentCacheEditGeneration_ = (std::numeric_limits<std::uint64_t>::max)();
    mutable std::uint64_t contentCacheEditRevision_ = (std::numeric_limits<std::uint64_t>::max)();
    mutable std::vector<QPointer<QUndoStack>> contentCacheStacks_;

public:

    // ── 诊断 ──
    QStandardItemModel* diagnosticsModel_ = nullptr;

private:
    void InitializeDiagnostics();
    friend class TriggerGraphSnapshotUndoCommand;
    // 仅标量 Undo 命令调用：实际 Core Replay 成功后立即复用同次已验证的配对摘要。
    // 不接收摘要 DTO 或外置 success 标记，不在两步骤间发信号或处理事件。
    [[nodiscard]] Status ReplayScalarAndObserve(Trigger::TriggerDocument* expectedDocument,
        const Trigger::UiCatalog* expectedCatalog, std::uint64_t expectedGeneration,
        const Trigger::TriggerGraphScalarEditReceipt& receipt, bool forward);
    // 只由本命令在实际 Core 成功且 FirstPublication 已置位的直线尾段调用。
    // scope 自有存储在 emit 删除 Project 后也可安全关闭，不回写已释放 QObject 成员。
    void PublishScalarTriggerChange(const QUndoCommand* command, std::uint64_t beforeGeneration,
        std::uint64_t beforeRevision, bool forward);
    std::shared_ptr<detail::TriggerScalarUiNotice> scalarUiNotice_;
    struct KnownTriggerFingerprint { const void* document = nullptr; const QUndoStack* stack = nullptr; int index = -1; std::string value; };
    std::optional<KnownTriggerFingerprint> knownTriggerFingerprint_;
    std::shared_ptr<const detail::TriggerUiBaseline> editTrackingUiBaseline_;
    [[nodiscard]] std::unique_ptr<MapSaveJob> PrepareMapSaveImpl(
        const std::filesystem::path& target, bool inPlace, bool contentOnly,
        Services::TerrainMinimapSaveChoice minimapChoice = Services::TerrainMinimapSaveChoice::Automatic,
        Services::MapRuntimeSavePurpose purpose = Services::MapRuntimeSavePurpose::Normal);
    [[nodiscard]] std::optional<std::string> CaptureTriggerFingerprint() const;
};

} // namespace War3Map::QtProject
