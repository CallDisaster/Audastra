#pragma once

#include "War3MapCore/Types.h"
#include "War3MapCore/Runtime/MatchWindow.h"
#include "War3MapCore/Services/ExternalDependencies.h"
#include "War3MapCore/Services/MapTestExtras.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace War3Map::Services {

// PluginConfig：KKWE 等按 plugin/warcraft3/config.cfg 启用插件的运行库，装入清单见 runtimeModules。
enum class MapTestRuntimeLayout { Flat, YdweTree, PluginConfig };
// 测试游戏的窗口方式：窗口化（-window）、无边框窗口化（窗口铺满所在显示器、没有标题栏）、全屏。
enum class MapTestWindowMode : std::uint8_t { Windowed, Borderless, Fullscreen };
// 渲染方式：Direct3D（默认）或 OpenGL（-opengl）。
enum class MapTestRenderer : std::uint8_t { Direct3D, OpenGL };
// 作者看着的测试的显示设置；看不见的测试（隐身窗口、不可见桌面）一律普通窗口、不限制鼠标、用默认渲染。
struct MapTestDisplay {
    MapTestWindowMode windowMode = MapTestWindowMode::Windowed;
    // 游戏窗口在前台时鼠标不出画面，切到别的窗口或退出时放开。
    bool cursorLock = false;
    MapTestRenderer renderer = MapTestRenderer::Direct3D;
    [[nodiscard]] bool operator==(const MapTestDisplay&) const noexcept = default;
};
// 设置与命令行共用的稳定名称：windowed / borderless / fullscreen；direct3d / opengl。
[[nodiscard]] constexpr std::string_view MapTestWindowModeName(MapTestWindowMode mode) noexcept {
    return mode == MapTestWindowMode::Borderless ? "borderless" : mode == MapTestWindowMode::Fullscreen ? "fullscreen" : "windowed";
}
[[nodiscard]] constexpr std::optional<MapTestWindowMode> ParseMapTestWindowMode(std::string_view name) noexcept {
    if (name == "windowed") return MapTestWindowMode::Windowed;
    if (name == "borderless") return MapTestWindowMode::Borderless;
    if (name == "fullscreen") return MapTestWindowMode::Fullscreen;
    return std::nullopt;
}
[[nodiscard]] constexpr std::string_view MapTestRendererName(MapTestRenderer renderer) noexcept {
    return renderer == MapTestRenderer::OpenGL ? "opengl" : "direct3d";
}
[[nodiscard]] constexpr std::optional<MapTestRenderer> ParseMapTestRenderer(std::string_view name) noexcept {
    if (name == "direct3d") return MapTestRenderer::Direct3D;
    if (name == "opengl") return MapTestRenderer::OpenGL;
    return std::nullopt;
}
// PluginConfig 运行库的一项：相对运行库根的文件（bin/ 或 plugin/warcraft3/ 下），按清单顺序装入。
struct MapTestRuntimeModule {
    std::filesystem::path relativePath;
    bool initialize = false; // 装入后调用其 Initialize（原平台装载器对插件的做法）
    bool luaCore = false;    // Lua 核心（luacore.dll / lua53.dll）
};
// 作者手写 Lua（脚本里 Cheat("exec-lua: \"模块\"")）的测试运行环境。
// Owned：Audastra 自带 Lua，可热重载；地图还需要原版没有的扩展接口时改用 YDWE 引擎并提示。
// Ydwe：始终使用本机 YDWE 的 Lua 引擎（不能热重载）。
enum class MapTestLuaEngine { Owned, Ydwe };
// 经典 1.27a 的 Game.dll；后台运行钩子只认这一版本。
inline constexpr std::string_view kMapTestGame127ModuleSha256 = "e04d1716603c075eb0c8e1e21cf1093a664adc5249efab396bfa08d7b09d0c3a";

// 既有 UI 设置可指向安装根、ui 或 share/mpq；仅归一这两个已知子目录，不搜索其他父目录。
[[nodiscard]] std::filesystem::path MapTestYdweInstallRoot(const std::filesystem::path& configuredUiRoot);

struct MapTestRequest {
    std::filesystem::path inputMap;
    std::string expectedInputSha256;
    std::filesystem::path sourceMap; // 用于保护打开的原图；可与 inputMap 相同。
    std::filesystem::path gameRoot; // 启动游戏，SLK 优化也从这里读取原版物编表。
    // 必须尚不存在。宿主的冻结保存输入放在其父目录；本服务只拥有该子目录。
    std::filesystem::path workspace;
    bool optimizeSlk = false;
    std::uint64_t maxMapBytes = 1024ull * 1024 * 1024;
    std::filesystem::path runtimeRoot; // 可选的独立扩展插件目录。
    std::filesystem::path runtimeBridge;
    std::filesystem::path runtimeBootstrap;
    // runtimeRoot 留空且地图需要扩展接口时，才只读使用已配置的本机 YDWE 安装。
    std::filesystem::path runtimeYdweRoot;
    // 显式选择自有经典 Lua；不能由 YDWE 路径或热重载请求隐式改变运行时。
    bool useOwnedLuaRuntime = false;
    bool enableLuaHotReload = false;
    MapTestLuaEngine handwrittenLuaEngine = MapTestLuaEngine::Owned;
    bool handwrittenLuaHotReload = true;
    std::filesystem::path externalDependenciesDirectory;
};

// 几个窗口打一局：副本要放到游戏目录的哪里已经定下来、别的检查都过了以后调用，返回每个窗口的参数。失败时不启动。
struct MapTestLaunchPlan;
using MapTestMatchOpener = std::function<Result<std::vector<Runtime::MatchWindow>>(const MapTestLaunchPlan&)>;

struct MapTestArtifact {
    std::filesystem::path testMap;
    std::filesystem::path workspace;
    std::filesystem::path gameRoot;
    std::string inputSha256;
    std::string testMapSha256;
    bool optimizedSlk = false;
    std::filesystem::path sourceMap;
    std::filesystem::path inputMap;
    std::filesystem::path runtimeRoot;
    std::filesystem::path runtimeBridge;
    std::filesystem::path runtimeBootstrap;
    std::filesystem::path runtimeYdweRoot;
    bool onlyNeededRuntime = false; // 地图用不上时，上面选好的运行库也不装
    MapTestRuntimeLayout runtimeLayout = MapTestRuntimeLayout::Flat;
    std::vector<MapTestRuntimeModule> runtimeModules; // 仅 PluginConfig
    bool useOwnedLuaRuntime = false;
    bool enableLuaHotReload = false;
    MapTestLuaEngine handwrittenLuaEngine = MapTestLuaEngine::Owned;
    bool handwrittenLuaHotReload = true;
    // 游戏开在用户看不见的独立桌面上：不弹出、不抢焦点、不接收键鼠（Agent 测试默认）。
    bool hiddenDesktop = false;
    // 无人值守测试：失焦不暂停、后台不降速。只在 1.27a 上生效，其他版本照常启动。
    bool backgroundPlay = false;
    // 看不见但照常绘制：游戏留在用户桌面上，窗口隐身、不进任务栏、不激活，能截图。
    // 自动要求后台运行能力（1.27a）；身份不符则拒绝，不能静默切换到不可见桌面。
    bool cloakedWindow = false;
    MapTestDisplay display;
    // 有值时不直接载入地图：游戏自己走进编辑器开的那一局。游戏要过得了 CheckMatchGame；一律窗口化，没有热重载和运行库证据会话。
    MapTestMatchOpener openMatch;
    // 副本放在游戏目录的 Maps\Audastra 下哪个文件夹，16 位十六进制；空着时按本次测试自己取。
    // 房间里几台电脑打一局时，主机要告诉每个游戏它的地图在哪里，文件夹是大家先说好的。
    std::string gameFolder;
    // 宿主额外交给游戏进程树的环境变量（如 WarVK 联动的配对）。键不能为空、不能含 =，不能是 AUDASTRA_TEST_*；
    // 与继承环境同名的键以这里为准。不改编辑器自己的环境。
    std::vector<std::pair<std::wstring, std::wstring>> gameEnvironment;
    std::filesystem::path externalDependenciesDirectory;
    std::vector<ExternalDependencyFile> externalDependencyFiles;
    // 旧平台插件（KKWE Dz）：没有入口导出，由启动组件在游戏进程启动时按 SHA 装入。
    std::vector<ExternalDependencyFile> legacyPluginFiles;
};

struct MapTestSlkRequest {
    std::filesystem::path inputMap;
    std::filesystem::path outputMap;
    std::filesystem::path gameRoot; // 原版物编表来源；不需要外部工具。
    std::filesystem::path workspace;
    std::string expectedInputSha256;
};

// 测试独占目录与本次用到的安装目录的规范路径。独占目录不得经重解析点写出，也不得落在游戏、
// 独立运行时、所用 YDWE 安装/数据或外部依赖目录内。准备测试与宿主选择测试目录共用这一条规则。
struct MapTestLocations {
    std::filesystem::path workspace, gameRoot, runtimeRoot, runtimeYdweRoot;
};
[[nodiscard]] Result<MapTestLocations> ResolveMapTestLocations(const MapTestRequest& request);

// 可信内部适配器：必须核验有效物编语义，输出只写给定独占目录，禁止降级到未优化副本。
using MapTestSlkConverter = std::function<Status(const MapTestSlkRequest&)>;
using MapTestProgress = std::function<void(std::string_view)>;

// 仅消费冻结后的磁盘输入。复制、优化失败均不改变原图、宿主文档、基线或撤销状态。
// 失败保留独占目录供诊断；成功测试地图须在游戏退出后由宿主安全清理，不能随编辑器析构删除。
[[nodiscard]] Result<MapTestArtifact> PrepareMapTest(
    const MapTestRequest& request, const MapTestSlkConverter& converter = {},
    const MapTestProgress& progress = {});

struct MapTestLaunchPlan {
    std::filesystem::path executable;
    std::vector<std::wstring> arguments;
    std::filesystem::path workingDirectory;
    std::filesystem::path testMap;
    std::string testMapSha256;
    // 经典游戏需要短 -loadfile 参数；只使用本轮新建的 Maps/Audastra 子目录。
    std::filesystem::path gameMapCopy;
    std::string executableSha256;
    std::string gameExecutableSha256;
    std::string gameModuleSha256;
    std::filesystem::path runtimeRoot;
    std::filesystem::path runtimeReceipt;
    MapTestRuntimeLayout runtimeLayout = MapTestRuntimeLayout::Flat;
    bool useOwnedLuaRuntime = false;
    bool enableLuaHotReload = false;
    // 脚本中实际出现的 exec-lua 入口模块（按出现顺序）；为空表示地图不加载手写 Lua。
    std::vector<std::string> luaEntryModules;
    // 与启动器、Game.dll一同持有到进程终态，防止预检后替换注入库。
    std::filesystem::path runtimeBootstrap;
    std::string runtimeBootstrapSha256;
    // 启动入口及其子进程放在本轮新建的不可见桌面上。
    bool hiddenDesktop = false;
    // 启动器在游戏入口前挂上失焦不暂停与后台不降速；Game.dll 已核对为 1.27a。
    bool backgroundPlay = false;
    // 启动器在游戏建窗口前挂上窗口隐身；这时不再建不可见桌面。
    bool cloakedWindow = false;
    // 几个窗口打一局；窗口的参数由 AddMapTestMatchWindows 补进 arguments，之后 matchWindows 是窗口个数。
    bool match = false;
    std::size_t matchWindows = 0;
    MapTestExtras extras; // 装进游戏的那些；几台电脑打一局时各人要一样
    // 实际采用的显示设置（看不见的测试已退回默认）。无边框与限制鼠标由启动组件在游戏进程里处理，只在 1.27a 上提供。
    MapTestDisplay display;
    // 见 MapTestArtifact::gameEnvironment，启动时并入子进程环境。
    std::vector<std::pair<std::wstring, std::wstring>> gameEnvironment;
};

// 这份 Game.dll 能不能开几个窗口打一局：1.22 到 1.27，并且要接上的几处都找得到（Runtime/GameLayout.h）。
[[nodiscard]] Status CheckMatchGame(const std::filesystem::path& gameModule);

// 核验所选游戏和本轮短路径复制目标；不启动进程、不写安装配置或注册表。
[[nodiscard]] Result<MapTestLaunchPlan> BuildMapTestLaunchPlan(const MapTestArtifact& artifact);

// 开局，把每个窗口的参数补进计划。不是几个窗口打一局时什么也不做。
[[nodiscard]] Status AddMapTestMatchWindows(const MapTestArtifact& artifact, MapTestLaunchPlan& plan);

// 仅生成已选提供者的启动参数；不核验游戏身份，也不发起进程。
[[nodiscard]] Result<std::vector<std::wstring>> BuildMapTestProviderArguments(
    const std::vector<ExternalDependencyFile>& files, bool ownedLua);

} // namespace War3Map::Services
