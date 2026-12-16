#pragma once
// 第三方 Lua 插件的运行时（界面一侧）：启动时按目录扫描加载已确认的用户目录插件，把它们登记的操作接进命令面板、
// “插件”菜单和开放的右键菜单，面板做成外壳的停靠窗，事件从事件总线转过去，设置、通知、日志、当前选择和编辑器工具
// 都经这里提供。核对（快照、指纹、授权）在 Plugins::PreparePluginLoad，Lua 在 Plugins::PluginLuaHost。
//
// 操作执行失败（出错、超预算）时，这次执行期间各撤销栈新增的修改整步撤回；成功时照常留在各自的撤销栈里。
// 插件调用的编辑器工具与内置助手、MCP 同一个执行器（LiveEditorTools），本版只开放查询和修改地图两档，
// 保存、外部文件与进程、助手和插件管理的工具一律拒绝。

#include "War3MapCore/Plugins/NotificationQueue.h"
#include "War3MapCore/Plugins/PluginCatalog.h"

#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>

#include <functional>
#include <memory>
#include <string>
#include <vector>

class QDockWidget;
class QMainWindow;
class QMenu;
class QUndoStack;

namespace War3Map::Services { class CommandRegistry; }
namespace War3Map::Plugins { class EventBus; class SelectionBroadcast; }
namespace War3Map::QtPlugins { class SlotMenus; }
namespace War3Map::QtProject { class EditorProject; }

namespace War3Map::QtApp {

class LiveEditorTools;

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
    // 把已加载插件清单里的 Agent 工具（mcpTools）登记进 tools（助手与外部 MCP 用的那一份）。
    // 工具执行即调用插件的处理函数，预算记在插件名下；出错或超预算时这次的修改整步撤回。
    void RegisterAgentTools(LiveEditorTools& tools);
    // “插件”菜单：弹出时按插槽 menus.plugins 现填。没有插件往里放东西时宿主把菜单按钮藏起来。
    void AttachPluginsMenu(QMenu* menu);
    [[nodiscard]] bool HasPluginsMenuItems() const;

private:
    struct Plugin;
    void Activate(Plugin& plugin);
    void ExecuteOperator(Plugin& plugin, const QString& operatorId, QJsonObject context);
    [[nodiscard]] QJsonObject CallPluginTool(Plugin& plugin, const std::string& handler, const QJsonObject& arguments);
    // 执行插件代码前后的撤销栈位置：失败时撤回到执行前，成功时给新增的撤销项标上插件名。
    struct UndoMark {
        QList<QUndoStack*> stacks;
        QList<int> before;
    };
    [[nodiscard]] UndoMark MarkUndo() const;
    [[nodiscard]] bool RollbackUndo(const UndoMark& mark) const;
    [[nodiscard]] bool LabelUndo(const UndoMark& mark, const QString& pluginName) const;
    void RedrawPanels(Plugin& plugin);
    void RedrawPanel(Plugin& plugin, const QString& panelId);
    void Log(const QString& pluginId, const QString& level, const QString& text);
    [[nodiscard]] LiveEditorTools& Tools();

    Context context_;
    std::vector<std::unique_ptr<Plugin>> plugins_;
    std::unique_ptr<LiveEditorTools> tools_;
    QPointer<QMenu> pluginsMenu_;
    bool toolsChanged_ = false;
};

} // namespace War3Map::QtApp
