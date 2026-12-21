#pragma once
// 第三方 Lua 插件的运行时（界面一侧）：启动时按目录扫描加载已确认的用户目录插件，把它们登记的操作接进命令面板、
// “插件”菜单和开放的右键菜单，面板做成外壳的停靠窗，事件从事件总线转过去，设置、通知、日志、当前选择和编辑器工具
// 都经这里提供。核对（快照、指纹、授权）在 Plugins::PreparePluginLoad，Lua 在 Plugins::PluginLuaHost。
//
// 操作执行失败（出错、超预算）时，这次执行期间各撤销栈新增的修改整步撤回；成功时照常留在各自的撤销栈里。
// 插件调用的编辑器工具与内置助手、MCP 同一个执行器（LiveEditorTools），本版只开放查询和修改地图两档，
// 保存、外部文件与进程、助手和插件管理的工具一律拒绝。

#include "MapTestPrepare.h"
#include "McpServer.h"
#include "War3MapCore/PluginEntries.h"
#include "War3MapCore/Plugins/UiContributions.h"
#include "War3MapCore/Plugins/NotificationQueue.h"
#include "War3MapCore/Plugins/PluginCatalog.h"
#include "War3MapCore/Plugins/PluginMapSettings.h"
#include "War3MapCore/Plugins/PluginLuaHost.h"
#include "War3MapCore/Plugins/PluginSaveLua.h"
#include "War3MapCore/Plugins/WorldMarkers.h"

#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class QDockWidget;
class QMainWindow;
class QMenu;
class QUndoStack;

namespace War3Map::Services { class CommandRegistry; }
namespace War3Map::Plugins { class EventBus; class SelectionBroadcast; }
namespace War3Map::QtPlugins { class SlotMenus; }
namespace War3Map::QtProject { class EditorProject; class WorldPickBroker; }

namespace War3Map::QtApp {

class LiveEditorTools;
class PluginUndoMark;

class PluginRuntime final : public QObject {
    Q_OBJECT
public:
    struct Context {
        QMainWindow* window = nullptr;
        QtProject::EditorProject* project = nullptr;
        Services::CommandRegistry* commands = nullptr;
        QtPlugins::SlotMenus* menus = nullptr;
        Plugins::EventBus* events = nullptr;
        Plugins::SelectionBroadcast* selection = nullptr;
        std::function<void(const Plugins::NotificationPost&)> notify;
        // 插件改了地图之后让界面刷新（与助手工具改完后同一套）。
        std::function<void()> afterEdit;
        // 插件调写工具之前：保存中拒绝，触发器页先提交正在编辑的参数。
        std::function<bool()> beforeWrite;
        std::function<QList<QUndoStack*>()> undoStacks;
        // 世界页的停靠区（插槽 world.dock）：host = world 的面板交给它；没给时这些面板放在外壳。
        std::function<void(QDockWidget*, Qt::DockWidgetArea)> worldDock;
        // 世界页的点选会话（操作的 pick），以及切到世界页；没给时带 pick 的操作说明原因、不执行。
        QtProject::WorldPickBroker* worldPick = nullptr;
        std::function<void()> showWorld;
        // 换掉一个插件画在世界页里的标记（audastra.world.set_markers）。
        std::function<void(const QString& pluginId, std::vector<Plugins::WorldMarker>)> worldMarkers;
        // mapTest.prepare 的 hook 链（危险层插件的 unsafe.hooks 挂在这里）；没给时这类 hook 不挂、写日志。
        MapTestPrepareChain* mapTestPrepare = nullptr;
        // 挂 hook 时发现的问题（宿主核对去掉的环境变量等）进问题列表。
        std::function<void(const QString& code, const QString& message)> problem;
    };

    struct PluginStatus {
        QString id;
        bool loaded = false;
        QString message;  // 失败原因；加载成功时写操作和面板的个数
    };

    explicit PluginRuntime(Context context, QObject* parent = nullptr);
    ~PluginRuntime() override;

    // 加载 records 里所有已确认的用户目录 Lua 插件（Plugins::IsLoadableLuaPlugin）。只调一次。
    void Load(const std::vector<Plugins::PluginRecord>& records);
    [[nodiscard]] QList<PluginStatus> Statuses() const;
    // 加载成功的插件 id（登记成“在场”，它们自己的地图成员才可以改）。
    [[nodiscard]] std::vector<std::string> LoadedPluginIds() const;  // 只算第三方插件
    // 加载了 Lua 的官方插件包（入口开着或只跑数据通路的都算）。
    [[nodiscard]] std::vector<std::string> LoadedOfficialLuaIds() const;
    // 加载成功的插件声明的地图设置（加载前校验过的描述）。
    [[nodiscard]] Plugins::PluginMapSettingsEntries LoadedMapSettings() const;
    // 加载成功的插件在清单里声明的资源检查提醒（contributes.assetChecks）。
    [[nodiscard]] std::vector<Plugins::PluginAssetCheck> LoadedAssetChecks() const;
    // 加载成功、清单声明了保存检查或脚本段（而且申请了 map.save）的第三方插件：保存时在后台用新建的 Lua 状态跑它们。
    [[nodiscard]] Plugins::PluginSavePackages LoadedSavePackages() const;
    // 把已加载插件清单里的 Agent 工具（mcpTools）登记进 tools（助手与外部 MCP 用的那一份）。
    // 工具执行即调用插件的处理函数，预算记在插件名下；出错或超预算时这次的修改整步撤回。
    void RegisterAgentTools(LiveEditorTools& tools);
    // “插件”菜单：弹出时按插槽 menus.plugins 现填。没有插件往里放东西时宿主把菜单按钮藏起来。
    void AttachPluginsMenu(QMenu* menu);
    [[nodiscard]] bool HasPluginsMenuItems() const;

private:
    struct Plugin;
    void Activate(Plugin& plugin);
    // 危险层插件清单里的 hook（unsafe.hooks，带 handler）：挂到对应的 hook 链上。返回挂上的个数。
    int RegisterHooks(Plugin& plugin);
    // 带 pick 的操作先进世界页等点选，点到以后带着 ctx.pick 再执行。
    void ExecuteOperator(Plugin& plugin, const QString& operatorId, QJsonObject context);
    void StartPick(Plugin& plugin, const QString& operatorId, const Plugins::PluginPick& pick, QJsonObject context);
    void NotifyOperator(const Plugin& plugin, const QString& operatorId, Plugins::NotificationLevel level,
        const QString& title, const QString& text);
    // 菜单和按钮共用：poll 不通过时返回 false。
    [[nodiscard]] bool OperatorAvailable(Plugin& plugin, const QString& operatorId, bool hasPoll, const QJsonObject& context);
    // 经助手或外部 MCP 调到插件 Agent 工具时，调用方当时的工具权限；插件在工具里再调编辑器工具时照它收紧。
    struct Caller {
        Mcp::ToolPolicy policy;
        bool readOnly = false;  // 插件工具声明为 query
    };
    [[nodiscard]] QJsonObject CallPluginTool(Plugin& plugin, const std::string& handler, const QString& toolName,
        const QJsonObject& arguments, Caller caller);
    // 执行插件代码前记下各撤销栈（PluginUndoMark.h）：失败时撤回这次新增的，成功时给它们标上插件名。
    [[nodiscard]] PluginUndoMark MarkUndo() const;
    [[nodiscard]] QString RolledBackNote(bool lost, bool changed) const;
    void RedrawPanels(Plugin& plugin);
    void RedrawPanel(Plugin& plugin, const QString& panelId);
    void Log(const QString& pluginId, const QString& level, const QString& text);
    [[nodiscard]] LiveEditorTools& Tools();

    Context context_;
    std::vector<std::unique_ptr<Plugin>> plugins_;
    std::unique_ptr<LiveEditorTools> tools_;
    QPointer<QMenu> pluginsMenu_;
    bool toolsChanged_ = false;
    int writeDepth_ = 0;              // >0：正在执行操作或插件 Agent 工具，可以调改地图的工具
    std::optional<Caller> caller_;    // 正在执行的插件 Agent 工具的调用方
};

} // namespace War3Map::QtApp
