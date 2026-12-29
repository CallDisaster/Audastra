#pragma once

#include "War3MapCore/Services/MapTestService.h"
#include "War3MapCore/Services/RuntimeTestSession.h"
#include "War3MapCore/Script/GameCrashReport.h"
#include "War3MapCore/Script/MapTestInput.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace War3Map::Services { class LuaTestMailboxSession; }

namespace War3Map::Script {

// 原生测试 SLK 优化：从游戏目录读取原版物编表，调用 ObjectData::OptimizeObjectDataToSlk，
// 只向本次独占目录的新地图写出。有效物编逐字段回读、替换成员回读和源图未变均通过才返回成功；
// 成功结果附带转换摘要与保留原因（Info）。不调用任何外部工具。
[[nodiscard]] Status OptimizeMapTestSlk(const Services::MapTestSlkRequest& request);

// 根据所选游戏脚本与地图实际依赖预检原生/扩展启动；不读取YDWE或注册表。
[[nodiscard]] Result<Services::MapTestLaunchPlan> BuildIndependentMapTestLaunchPlan(
    const Services::MapTestArtifact& artifact, const Services::MapTestProgress& progress = {});

struct MapTestLaunchReceipt;
struct MapTestWindowSnapshot {
    std::uint64_t window = 0;
    std::uint32_t processId = 0, threadId = 0, cloakFlags = 0;
    int width = 0, height = 0;
    bool visible = false, minimized = false, cloakKnown = false, inputReceiver = false;
    std::string className;
};
struct MapTestRetainedSnapshot {
    std::vector<std::uint32_t> activeProcessIds;
    std::vector<MapTestProcessExit> processes;
    std::vector<MapTestWindowSnapshot> windows;
    std::filesystem::path preparedMap, gameMapCopy;
    std::vector<std::filesystem::path> launcherReceipts; // 几个窗口打一局时每个窗口一份
    bool windowEnumerationComplete = false;
};
struct MapTestMatchWindow { // 几个窗口打一局时的一个窗口
    std::uint64_t window = 0;
    std::uint32_t processId = 0;
    Runtime::MatchStage stage = Runtime::MatchStage::Starting; // 走到了哪一步
    std::string title;
};
namespace detail { struct MapTestLaunchAccess; }
class MapTestLaunchLease final {
public:
    ~MapTestLaunchLease();
    MapTestLaunchLease(const MapTestLaunchLease&) = delete;
    MapTestLaunchLease& operator=(const MapTestLaunchLease&) = delete;
    // Job仍有进程或无法确认已空时返回true。
    // 子进程捕获不完整但Job已空时允许重试；Cleanup仍保留副本并说明缺失证据。
    // 宿主存活时观察Job新进程；宿主退出后仅已捕获进程持有Job，不继续观察新后代。
    [[nodiscard]] bool IsActive() const noexcept;
    // 结束本次 Job 里的全部进程（只作用于本次启动的进程树，不枚举其他游戏）。已结束时直接成功；
    // 返回只代表已发出终止，终态仍由 IsActive/Cleanup 确认。这样结束的不算出错退出。
    [[nodiscard]] Status Stop();
    // 几个窗口打一局时，现在开着的那几个。
    [[nodiscard]] std::vector<MapTestMatchWindow> MatchWindows() const;
    // 本次 Job 里仍在运行的进程编号（找本次游戏窗口用）；已结束或无法查询时为空。
    [[nodiscard]] std::vector<std::uint32_t> ProcessIds() const;
    // 游戏所在的不可见桌面句柄（HDESK，找窗口用）；游戏开在用户桌面上时为空。
    [[nodiscard]] void* HiddenDesktop() const noexcept;
    // 本次测试不显示在屏幕上（不可见桌面或隐身窗口）：用户无法自己退出，由编辑器负责结束。
    [[nodiscard]] bool Unseen() const noexcept;
    // 看不见的这一局和别的魔兽互不相挡：它跑着的时候，作者照样能开自己的测试。认不出要接的几处时为 false。
    [[nodiscard]] bool BesideOthers() const noexcept;
    // 本次进程树里客户区最大的可见顶层窗口（HWND），即游戏窗口；后台测试在它的不可见桌面上找。没找到时为空。
    [[nodiscard]] void* GameWindow() const;
    // 给游戏窗口发一次空格，越过载入后的“按任意键继续”（载入中会被忽略）。没找到窗口时返回 false。
    [[nodiscard]] bool PressSpace() const;
    // 仅已核验本Job原游戏身份、且安装了隐身测试接收器的窗口；绝不抢系统焦点或移动真实鼠标。
    // Complete只代表目标队列投递成功和虚拟状态完成；业务效果须另核截图/运行库回执。
    [[nodiscard]] Result<MapTestInputReceipt> SendTestInput(const MapTestInput& input) const;
    [[nodiscard]] std::vector<MapTestProcessExit> ProcessExits() const;
    // 游戏在本次测试期间自己写下的出错报告；还在运行或没有报告时为空。
    [[nodiscard]] std::optional<GameCrashReport> CrashReport() const;
    // 只读取本Job进程/窗口与冻结副本路径；未知游戏内部界面由截图佐证，不猜测菜单状态。
    [[nodiscard]] Result<MapTestRetainedSnapshot> InspectRetainedState() const;
    // 让本次测试的游戏（1.22 到 1.27）用自己的截图功能存一张画面（取自游戏后台缓冲，屏幕关闭、锁屏、
    // 不可见桌面都能截）。返回游戏写在 <游戏目录>\Screenshots 下的新 TGA，调用方读完后删除。
    // 找不到它的截图功能、游戏已结束，或限时内没画出新帧（最小化、暂停）时失败，不留下待截请求。
    [[nodiscard]] Result<std::filesystem::path> RequestGameScreenshot(std::uint32_t timeoutMs = 5000) const;
    // 只读本次专用会话邮箱；不读取游戏内存，不依赖地图中的其他模块。
    [[nodiscard]] Result<Services::RuntimeTestSnapshot> QueryRuntimeEvidence() const;
    // 仅原进程树终态后调用；在后台核对并清理本次短路径副本，返回启动终态诊断。
    [[nodiscard]] Status Cleanup();
private:
    struct Impl;
    explicit MapTestLaunchLease(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
    friend Result<MapTestLaunchReceipt> LaunchMapTest(const Services::MapTestArtifact& artifact,
        const Services::MapTestProgress& progress);
    friend struct detail::MapTestLaunchAccess;
};

struct MapTestLaunchReceipt {
    std::uint32_t launcherProcessId = 0;
    std::shared_ptr<MapTestLaunchLease> lease;
    // 只有自有 Lua 且原 Job/游戏句柄归属得到验证时才提供；UI/MCP 不接触共享内存。
    std::shared_ptr<Services::LuaTestMailboxSession> luaMailbox;
    // 作者手写 Lua 的入口模块；非空且有 luaMailbox 时，编辑器按文件把修改送进游戏。
    std::vector<std::string> luaEntryModules;
    bool luaHotReload = false;
};

// 只发起已验证的独立计划；返回不代表游戏进图。挂起主线程在Job归属成立后才恢复。
// Job不设置KILL_ON_JOB_CLOSE，编辑器退出不结束用户游戏；宿主只在IsActive=false后清理地图。
// 几个窗口打一局时主机就在编辑器里，编辑器不在了这一局也没了：租约释放或编辑器被结束时，那几个窗口一起结束。
[[nodiscard]] Result<MapTestLaunchReceipt> LaunchMapTest(const Services::MapTestArtifact& artifact,
    const Services::MapTestProgress& progress = {});

} // namespace War3Map::Script
