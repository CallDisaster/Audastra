#pragma once

#include "RoomAssignments.h"
#include "RoomPanel.h"
#include "RoomPrograms.h"
#include "RoomSession.h"

#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

class QDockWidget;
class QTreeView;
namespace War3Map::Modules { class ObjectModule; class TriggerModule; class VariablesModule; class WorldModule; }
namespace War3Map::Plugins { class EventBus; class SelectionBroadcast; struct NotificationPost; }
namespace War3Map::QtPlugins { class SlotMenus; }
namespace War3Map::Services { class CommandRegistry; }
namespace War3Map::Shell { struct NavigationTarget; }
namespace War3Map::UiKit { class FieldPresence; class LoadingCard; class RowMarks; }

namespace War3Map::QtApp {
class LiveEditorTools;

// 联机在编辑器里的样子：面板、别人所在行的高亮与头像、聊天卡片的内容和跳转、冲突与加入请求的通知。
// 房间本身的规则在 RoomSession；这里只把它接到选中、导航、菜单和通知上。
class RoomController final : public QObject {
    Q_OBJECT
public:
    struct Parts {
        QtProject::EditorProject& project;
        Plugins::EventBus& events;
        const Plugins::SelectionBroadcast& selection;
        UiKit::FieldPresence& fields;
        QtPlugins::SlotMenus& menus;
        Services::CommandRegistry& commands;
        Modules::TriggerModule& triggers;
        Modules::ObjectModule& objects;
        Modules::VariablesModule& variables;
        Modules::WorldModule& world;
        std::function<bool(const QString& file)> openMap;
        std::function<void(const Shell::NavigationTarget&)> navigate;
        std::function<void(const std::string& page)> showPage;
        std::function<std::string()> currentPage;
        std::function<QString(const std::string& page)> pageTitle; // 没有这一页时为空
        std::function<void(const Plugins::NotificationPost&)> notify;
        std::function<void(const std::string& key)> withdraw;
        std::function<QStringList()> recentMaps;
        QtCollab::RoomAssignments::Assistant assistant; // 内置 AI
        bool remember = true; // 读写本机保存的名字和头像
    };
    RoomController(Parts parts, QDockWidget& dock);
    ~RoomController() override;

    [[nodiscard]] QtCollab::RoomSession& Session() noexcept { return session_; }
    [[nodiscard]] QtCollab::RoomPanel& Panel() noexcept { return *panel_; }
    [[nodiscard]] QtCollab::RoomPrograms& Programs() noexcept { return programs_; }
    void SetProfile(const QString& name, const QByteArray& picture);
    void SetServer(const QString& choice); // 见 RoomPanel::SetServer
    void ShowPanel();
    void ShowTasks();
    // 顶栏按钮上的文字：联机、在线人数和未读。
    [[nodiscard]] QString ButtonText() const;
    // 选中的东西或指定的位置做成聊天卡片。
    [[nodiscard]] std::vector<Collab::ChatCard> SelectionCards() const;
    [[nodiscard]] Collab::ChatCard CardFor(const Collab::RoomTarget& target) const;
    void GoTo(const Collab::ChatCard& card);
    // 地图要关掉之前，按这个次序：房主走了房间怎么办；别人的修改先写进来，写不进来时问作者。返回 false 时作者不关了。
    [[nodiscard]] bool AskSuccessor();
    [[nodiscard]] bool ReadyToClose(const QString& action, bool updating);
    // 存盘和测试地图之前：图里要有别人已经改完的。写不进来时告诉作者这次还差几处。
    void TakeInBefore(bool testing);
    // 给 AI 的工具（RoomAgentTools.cpp），以及 AI 每次调用别的工具时顺手更新“正在做什么”。
    void RegisterTools(LiveEditorTools& tools);
    void NoteAgentTool(const QString& tool, const QString& title);
    void SetAssistantReady(bool ready); // 内置 AI 能不能替别人做事；房间里的人据此决定能不能请它
    [[nodiscard]] QtCollab::RoomAssignments& Assignments() noexcept { return assignments_; }

signals:
    void ButtonChanged();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    [[nodiscard]] QString NameOf(const Collab::RoomTarget& target) const;
    [[nodiscard]] QString ItemName(const Collab::ItemKey& key) const;
    void SubscribeEvents();
    void RegisterMenus();
    void RegisterCommands();
    void Connect();
    void MapChanged();
    void SendPresence();
    [[nodiscard]] std::optional<Collab::RoomTarget> GroundTarget(bool brushing) const; // 世界页里正在看或正在刷的地面
    [[nodiscard]] QJsonObject AgentStatus(const QJsonObject& arguments) const;
    [[nodiscard]] std::optional<std::string> ChannelId(const QString& given) const; // 名字或编号；没有这个频道时为空
    void ReportAgent(const QString& activity, const Collab::RoomTarget& target);
    void RefreshMarks();
    void ScheduleMarks();
    void NotifyRequest();
    void NotifyMatch(); // 有人请本机一起测试，面板没开着时
    void ForgetRival(); // 不用再问了
    void NoteConflicts(const QtCollab::RoomDocument::Integrated& result);
    void NoteRenamed(const std::vector<Collab::RenamedItem>& renamed);
    void NoteHeld();
    void HoldInput(bool hold);
    void WatchInput(); // 需要时才在整个程序上看键盘和鼠标
    void Follow(std::optional<Collab::RoomClient::PresenceKey> who);
    void FollowStep();
    void GoToItem(const Collab::ItemKey& key, std::uint64_t node = 0);
    void Notify(const char* key, int level, const QString& title, const QString& text = {}, std::vector<std::pair<std::string, QString>> actions = {}, qint64 lifetimeMs = 0);

    Parts parts_;
    QPointer<QDockWidget> dock_;
    QtCollab::RoomSession session_;
    QtCollab::RoomPrograms programs_;
    QtCollab::RoomAssignments assignments_;
    Collab::MemberProfile profile_;
    QPointer<QtCollab::RoomPanel> panel_;
    QPointer<UiKit::RowMarks> explorerMarks_, logicMarks_, objectMarks_, fieldMarks_, variableMarks_, worldMarks_;
    std::vector<Collab::ChatCard> copied_; // 刚复制的触发器或条件动作；之后别处又复制了东西就作废
    std::vector<Collab::SharedWorkspace::Notice> conflicts_;
    qint64 conflictsAt_ = 0;
    bool marksQueued_ = false;
    std::unique_ptr<UiKit::LoadingCard> joining_; // 对照内容期间盖在窗口上，同时不收键盘鼠标
    std::vector<Collab::ItemKey> held_;
    std::optional<quint64> asked_; // “想加入房间”的通知上写的是哪个连接
    quint64 invited_ = 0;          // “请你一起测试”的通知上写的是哪一局
    bool rival_ = false;           // 正问着作者要不要把房间让给另一个房主
    QTimer agentIdle_;        // AI 一阵子没动静就当它做完了
    QTimer looking_;          // 在世界页里时隔一会儿报一次正在看的位置
    bool agentHeld_ = false;  // AI 自己报告过在做什么
    Collab::RoomRights rights_ = Collab::kEveryArea; // 已经告诉过作者他能改哪几块
    std::optional<Collab::RoomClient::PresenceKey> following_; // 画面跟着谁走；自己一动手就停
    Collab::RoomTarget followed_;
    bool watching_ = false;
};

} // namespace War3Map::QtApp
