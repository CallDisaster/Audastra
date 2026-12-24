#pragma once

#include "RoomMatchCard.h"
#include "RoomSession.h"

#include <QHash>
#include <QPointer>
#include <QWidget>

#include <optional>

class QButtonGroup;
class QComboBox;
class QMimeData;
class QTabBar;
class QFrame;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QScrollArea;
class QStackedWidget;
class QToolButton;
class QVBoxLayout;

namespace War3Map::QtCollab {

// 房主要走，房间里还有别人：交给谁接着开，还是关掉房间。选好的记在会话里，离开时照办。返回 false 时作者不走了。
[[nodiscard]] bool AskSuccessor(RoomSession& session, QWidget* parent);
// 离开房间之前把两边补齐；补不齐时告诉作者还差几处，由作者决定。返回 false 时作者要回去处理。
[[nodiscard]] bool ReadyToLeave(RoomSession& session, QWidget* parent, const QString& action, RoomDocument::Moment moment = RoomDocument::Moment::Any);

// 联机面板：没联机时开房或加入；联机后显示成员、各自在看哪里、加入请求和聊天。
class RoomPanel final : public QWidget {
    Q_OBJECT
public:
    explicit RoomPanel(RoomSession& session, QWidget* parent = nullptr);

    // 一个位置怎么叫、现在能不能跳过去，由编辑器告诉面板。
    struct Place { QString page, name; bool reachable = false; };
    void SetPlaces(std::function<Place(const Collab::RoomTarget&)> describe) { describe_ = std::move(describe); }
    void SetItemPlaces(std::function<Place(const Collab::ItemKey&)> describe) { describeItem_ = std::move(describe); }
    // 当前选中的东西做成聊天卡片；拖放和“附上当前选中”都用它。
    void SetSelectionCards(std::function<std::vector<Collab::ChatCard>()> cards) { selection_ = std::move(cards); }
    // 输入框里按粘贴时先问这里：刚复制的是触发器或条件动作就附成卡片，没有时照常粘贴文字。
    void SetCopiedCards(std::function<std::vector<Collab::ChatCard>()> cards) { copied_ = std::move(cards); }
    void Attach(std::vector<Collab::ChatCard> cards); // 放进输入框上方，等作者发送
    void SetMapName(const QString& name);             // 为空：没有可以开房的地图
    void SetProfile(const QString& name, const QByteArray& picture);
    // 开房间用哪台服务器。builtin 是随程序带的那台的地址，为空就没有。
    void SetServer(const QString& builtin, const QString& choice);
    static constexpr QLatin1StringView kNoServer{"-"}; // choice：为空用 builtin，kNoServer 不用服务器，其余是自己的服务器的地址
    void ShowProblem(const QString& reason); // 空串收起
    void ShowTasks() { ShowView(View::Tasks); }
    void ShowEdits() { ShowView(View::Edits); }
    void SetFollowing(std::optional<Collab::RoomClient::PresenceKey> who); // 正在跟着谁走
    void RefreshPlaces() { RefreshMembers(); }         // 改名、换页之后重写成员所在位置
    [[nodiscard]] int Unread() const noexcept { return unread_; }
    [[nodiscard]] static QString AreaNames(Collab::RoomRights rights); // “触发器、物体”
    [[nodiscard]] static QPixmap Avatar(const Collab::MemberProfile& profile, std::uint32_t color, int size, qreal ratio, bool agent = false, bool editing = false);

signals:
    void HostRequested();
    void JoinRequested(const QString& invite);
    void GoTo(const War3Map::Collab::ChatCard& card); // 点成员时只有位置
    void GoToItem(const War3Map::Collab::ItemKey& key);
    void RevertRequested(quint64 sequence);
    void FollowRequested(quint32 member, bool agent); // 再点一次是不跟了
    void TaskAccepted(quint64 task, bool agent);      // 别人请本机（或本机的 AI）做的事，作者答应了
    void TestRequested();                             // 请大家一起测试现在的地图
    void ShowMatchRequested();                        // 看正在打的这一局同步不同步
    void ProfileEdited(const QString& name, const QByteArray& picture);
    void ServerEdited(const QString& choice);
    void UnreadChanged(int count);

protected:
    void changeEvent(QEvent* event) override;
    void showEvent(QShowEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    enum class View { Chat, Tasks, Edits };
    [[nodiscard]] View CurrentView() const;
    void ShowView(View view);
    [[nodiscard]] QWidget* BuildLobby();
    void RefreshLobby();
    [[nodiscard]] std::optional<QString> ServerChoice() const; // 自己的服务器地址没写对时为空
    [[nodiscard]] QWidget* BuildProgress();
    [[nodiscard]] QWidget* BuildRoom();
    void RefreshPhase();
    void RefreshProgress();
    void RefreshMembers();
    void RefreshTest();
    void RefreshRequests();
    void RebuildChat();
    void AppendChat(int count);
    [[nodiscard]] QWidget* ChatRow(const Collab::ChatEntry& entry, const Collab::ChatEntry* previous);
    [[nodiscard]] QWidget* CardButton(const Collab::ChatCard& card);
    [[nodiscard]] QWidget* TaskRow(const Collab::RoomTask& task);
    [[nodiscard]] QWidget* EditRow(const RoomSession::Edit& edit);
    [[nodiscard]] bool Shown(const Collab::ChatEntry& entry) const;
    struct Channel { QString id, name; bool own = false; }; // own：大家自己加的，可以改名和删除
    [[nodiscard]] std::vector<Channel> AllChannels() const;
    void RebuildChannels();  // 频道增减、改名之后
    void RefreshChannels();  // 只更新未读数
    void EditChannel(Collab::EditChannelMessage::Action action, const QString& id, const QString& name);
    void ShowAskMenu(const Collab::RoomTask& task, const QPoint& at);
    void RefreshAttached();
    void AttachPicture(const QImage& image);
    [[nodiscard]] bool TakePicture(const QMimeData& given); // 粘贴或拖进来的图片；不是图片时返回 false
    void ShowPicture(const QByteArray& bytes, const QString& title);
    void Send();
    void SetUnread(int count);
    void ScrollToEnd();

    RoomSession& session_;
    std::function<Place(const Collab::RoomTarget&)> describe_;
    std::function<Place(const Collab::ItemKey&)> describeItem_;
    std::function<std::vector<Collab::ChatCard>()> selection_, copied_;
    QStackedWidget* pages_ = nullptr;
    // 没联机
    QLineEdit *name_ = nullptr, *serverAddress_ = nullptr;
    QComboBox* server_ = nullptr;
    QToolButton* picture_ = nullptr;
    QByteArray pictureBytes_;
    QLabel *mapName_ = nullptr, *problem_ = nullptr;
    QPushButton *host_ = nullptr, *join_ = nullptr;
    QPlainTextEdit* invite_ = nullptr;
    // 正在进
    QLabel *progressText_ = nullptr, *progressDetail_ = nullptr;
    QProgressBar* progress_ = nullptr;
    // 房间
    QLabel *roomName_ = nullptr, *roomState_ = nullptr;
    QToolButton *test_ = nullptr, *copyInvite_ = nullptr, *leave_ = nullptr;
    QPushButton* takeOver_ = nullptr; // 房主断了，本机的门已经开着
    QVBoxLayout *requestRows_ = nullptr, *memberRows_ = nullptr, *chatRows_ = nullptr;
    QTabBar* views_ = nullptr; // 次序与 View 相同
    QWidget *channelBar_ = nullptr, *compose_ = nullptr;
    std::vector<std::pair<Channel, QToolButton*>> tabs_; // 频道栏上的几个
    QString channel_ = QStringLiteral("all"); // 现在看的频道，"all" 是全部
    QScrollArea* chatArea_ = nullptr;
    QFrame* attachedArea_ = nullptr;
    QVBoxLayout* attachedRows_ = nullptr;
    QPlainTextEdit* input_ = nullptr;
    std::vector<Collab::ChatCard> attached_;
    QByteArray attachedPicture_; // 要跟着下一条消息发出去的图
    QHash<QString, int> channelUnread_;
    int unread_ = 0;
    bool atEnd_ = true, membersQueued_ = false, editsQueued_ = false;
    Collab::RoomRights rights_ = Collab::kEveryArea; // 现在的任务和改动是按这个画的
    std::optional<Collab::RoomClient::PresenceKey> following_;
};

} // namespace War3Map::QtCollab
