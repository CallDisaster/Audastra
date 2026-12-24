#include "RoomPanel.h"

#include "Icons/SvgIcons.h"
#include "Theme/ThemeManager.h"
#include "Widgets/ElidedLabel.h"
#include "Widgets/FlowLayout.h"
#include "Widgets/PlainToolTip.h"
#include "Widgets/RowMarks.h"

#include <QBuffer>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QDragEnterEvent>
#include <QFileDialog>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QImageReader>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QStackedWidget>
#include <QTabBar>
#include <QTimer>
#include <QToolButton>
#include <QUrl>

namespace War3Map::QtCollab {
using namespace Collab;
using UiKit::SvgIcon;
using Phase = RoomSession::Phase;
namespace {
constexpr int kAvatar = 28, kSmallAvatar = 16, kRecentRows = 200;
constexpr std::int64_t kSameSpeakerMs = 5 * 60 * 1000;
const QString kOwnServer = QStringLiteral("own"); // “服务器”那一栏里，自己填地址的那一项
QString Text(const std::string& text) { return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size())); }

QLabel* Label(const QString& text, const char* style, QWidget* parent) {
    auto* label = new QLabel(text, parent);
    label->setObjectName(QLatin1String(style));
    label->setTextFormat(Qt::PlainText);
    return label;
}
QToolButton* IconButton(const char* icon, const QString& text, QWidget* parent) {
    auto* button = new QToolButton(parent);
    UiKit::SetToolButtonSvgIcon(*button, QLatin1String(icon), text);
    button->setToolTip(text);
    button->setAutoRaise(true);
    return button;
}
void Clear(QLayout& layout) {
    while (auto* item = layout.takeAt(0)) {
        if (auto* widget = item->widget()) { widget->hide(); widget->deleteLater(); }
        delete item;
    }
}
QString Size(quint64 bytes) {
    return bytes >= 1024 * 1024 ? QStringLiteral("%1 MB").arg(static_cast<double>(bytes) / (1024 * 1024), 0, 'f', 1) : QStringLiteral("%1 KB").arg(bytes / 1024);
}
// 只要一张小头像：裁成正方形，缩到 96 像素。
QByteArray SmallPicture(const QString& file) {
    QImageReader reader(file);
    reader.setAutoTransform(true);
    if (const auto size = reader.size(); size.isValid() && (size.width() > 512 || size.height() > 512)) reader.setScaledSize(size.scaled(512, 512, Qt::KeepAspectRatio));
    auto image = reader.read();
    if (image.isNull()) return {};
    const int side = (std::min)(image.width(), image.height());
    image = image.copy((image.width() - side) / 2, (image.height() - side) / 2, side, side).scaled(96, 96, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return bytes.size() <= static_cast<qsizetype>(MemberProfile::kMaximumPicture) ? bytes : QByteArray{};
}
// 聊天里的图：长边不超过 1600 像素。截图存 PNG 最清楚，太大才换成 JPEG，再不行就缩小。
QByteArray ChatPicture(const QImage& image) {
    for (int side = 1600; side >= 300; side = side * 3 / 4) {
        const bool large = (std::max)(image.width(), image.height()) > side;
        const auto scaled = large ? image.scaled(side, side, Qt::KeepAspectRatio, Qt::SmoothTransformation) : image;
        for (const auto& [format, quality] : {std::pair{"PNG", -1}, std::pair{"JPG", 88}, std::pair{"JPG", 72}}) {
            QByteArray bytes;
            QBuffer buffer(&bytes);
            buffer.open(QIODevice::WriteOnly);
            if (scaled.save(&buffer, format, quality) && bytes.size() <= static_cast<qsizetype>(ChatEntry::kMaximumPicture)) return bytes;
        }
    }
    return {};
}
constexpr int kPictureSide = 2048;
constexpr QSize kPictureRoom{220, 160};
QPixmap Thumbnail(const QImage& image, const QSize& room, qreal ratio) {
    if (image.isNull()) return {};
    const auto target = QSizeF(image.size()) * (std::min)({1.0, room.width() * ratio / image.width(), room.height() * ratio / image.height()});
    auto pixmap = QPixmap::fromImage(image.scaled(target.toSize().expandedTo({1, 1}), Qt::KeepAspectRatio, Qt::SmoothTransformation));
    pixmap.setDevicePixelRatio(ratio);
    return pixmap;
}
// 一整块可以点的区域。
class ClickArea final : public QFrame {
public:
    ClickArea(std::function<void()> clicked, QWidget* parent) : QFrame(parent), clicked_(std::move(clicked)) { if (clicked_) setCursor(Qt::PointingHandCursor); }

protected:
    void mouseReleaseEvent(QMouseEvent* event) override {
        if (clicked_ && event->button() == Qt::LeftButton && rect().contains(event->position().toPoint())) clicked_();
        QFrame::mouseReleaseEvent(event);
    }

private:
    std::function<void()> clicked_;
};
} // namespace

bool AskSuccessor(RoomSession& session, QWidget* parent) {
    session.SetSuccessor(0);
    const auto& members = session.Members();
    const auto others = std::ranges::count_if(members, [](const auto& item) { return item.second.online && !item.second.host; });
    if (session.CurrentRole() != RoomSession::Role::Host || !session.Live() || !others) return true;
    const auto heirs = session.Heirs();
    QMessageBox box(QMessageBox::Question, QObject::tr("关闭房间"), QObject::tr("房间里还有 %1 人。").arg(others), QMessageBox::NoButton, parent);
    const auto* next = heirs.empty() ? nullptr : box.addButton(QObject::tr("交给 %1 接着开").arg(Text(members.at(heirs.front()).profile.name)), QMessageBox::AcceptRole);
    const auto* close = box.addButton(QObject::tr("关闭房间"), QMessageBox::DestructiveRole);
    auto* cancel = box.addButton(QObject::tr("取消"), QMessageBox::RejectRole);
    box.setDefaultButton(cancel);
    box.exec();
    if (next && box.clickedButton() == next) { session.SetSuccessor(heirs.front()); return true; }
    return box.clickedButton() == close;
}

bool ReadyToLeave(RoomSession& session, QWidget* parent, const QString& action, RoomDocument::Moment moment) {
    const int received = session.TakeIn(moment), unsent = session.SendOut(moment);
    if (!received && !unsent) return true;
    QStringList lines;
    if (received) lines << QObject::tr("别人的 %1 处修改还没有写进来：这里有内容正写到一半。").arg(received);
    if (unsent) lines << QObject::tr("你有 %1 处修改还没有发给房主。").arg(unsent);
    QMessageBox box(QMessageBox::Warning, QObject::tr("联机"), lines.join(QLatin1Char('\n')), QMessageBox::NoButton, parent);
    box.setDefaultButton(box.addButton(QObject::tr("回去处理"), QMessageBox::RejectRole));
    const auto* go = box.addButton(QObject::tr("仍然%1").arg(action), QMessageBox::DestructiveRole);
    box.exec();
    return box.clickedButton() == go;
}

namespace {
std::array<std::pair<RoomRights, QString>, 5> Areas() {
    return {{{kTriggerArea, RoomPanel::tr("触发器和变量")}, {kObjectArea, RoomPanel::tr("物体")}, {kWorldArea, RoomPanel::tr("地形和摆放")},
        {kFileArea, RoomPanel::tr("导入文件和声音")}, {kSettingsArea, RoomPanel::tr("地图设置")}}};
}
} // namespace

QString RoomPanel::AreaNames(RoomRights rights) {
    QStringList names;
    for (const auto& [area, name] : Areas()) if (rights & area) names << name;
    return names.join(QStringLiteral("、"));
}

QPixmap RoomPanel::Avatar(const MemberProfile& profile, std::uint32_t color, int size, qreal ratio, bool agent, bool editing) {
    const auto sign = agent ? UiKit::AvatarSign::Agent : editing ? UiKit::AvatarSign::Editing : UiKit::AvatarSign::None;
    return UiKit::MemberAvatar(QByteArray(profile.picture.data(), static_cast<qsizetype>(profile.picture.size())), Text(profile.name), UiKit::MemberColor(color), size, ratio, sign);
}

RoomPanel::RoomPanel(RoomSession& session, QWidget* parent) : QWidget(parent), session_(session) {
    setObjectName(QStringLiteral("roomPanel"));
    setMinimumWidth(280);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    pages_ = new QStackedWidget(this);
    pages_->addWidget(BuildLobby());
    pages_->addWidget(BuildProgress());
    pages_->addWidget(BuildRoom());
    layout->addWidget(pages_);
    connect(&session_, &RoomSession::PhaseChanged, this, &RoomPanel::RefreshPhase);
    connect(&session_, &RoomSession::ProgressChanged, this, &RoomPanel::RefreshProgress);
    connect(&session_, &RoomSession::RequestsChanged, this, &RoomPanel::RefreshRequests);
    const auto membersLater = [this] { // 位置一秒会变很多次，攒到下一轮画一次
        if (std::exchange(membersQueued_, true)) return;
        QTimer::singleShot(60, this, [this] { membersQueued_ = false; RefreshMembers(); });
    };
    connect(&session_, &RoomSession::MembersChanged, this, membersLater);
    connect(&session_, &RoomSession::PresenceChanged, this, membersLater);
    connect(&session_, &RoomSession::HeldChanged, this, membersLater);
    connect(&session_, &RoomSession::RelayChanged, this, membersLater);
    connect(&session_, &RoomSession::ChatArrived, this, &RoomPanel::AppendChat);
    connect(&session_, &RoomSession::ChatCut, this, &RoomPanel::RebuildChat);
    connect(&session_, &RoomSession::HostChanged, this, &RoomPanel::RefreshPhase);
    connect(&session_, &RoomSession::TasksChanged, this, [this] { if (CurrentView() == View::Tasks) RebuildChat(); else RefreshChannels(); });
    connect(&session_, &RoomSession::ChannelsChanged, this, &RoomPanel::RebuildChannels);
    connect(&session_, &RoomSession::EditsChanged, this, [this] {
        if (CurrentView() != View::Edits || std::exchange(editsQueued_, true)) return;
        QTimer::singleShot(150, this, [this] { editsQueued_ = false; if (CurrentView() == View::Edits) RebuildChat(); });
    });
    connect(&session_, &RoomSession::Failed, this, &RoomPanel::ShowProblem);
    connect(&session_, &RoomSession::Left, this, &RoomPanel::ShowProblem);
    connect(&session_, &RoomSession::Unreachable, this, [this](const QString& reason) { progressDetail_->setText(reason); });
    RefreshPhase();
}

// ---- 没联机 ----
QWidget* RoomPanel::BuildLobby() {
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(14, 12, 14, 14);
    layout->setSpacing(8);
    problem_ = Label({}, "formProblem", page);
    problem_->setWordWrap(true);
    problem_->hide();
    layout->addWidget(problem_);

    layout->addWidget(Label(tr("我的名字"), "subtitle", page));
    auto* who = new QHBoxLayout;
    picture_ = new QToolButton(page);
    picture_->setToolTip(tr("选择头像"));
    picture_->setAutoRaise(true);
    picture_->setIconSize({kAvatar, kAvatar});
    name_ = new QLineEdit(page);
    name_->setObjectName(QStringLiteral("roomMemberName"));
    name_->setMaxLength(20);
    who->addWidget(picture_);
    who->addWidget(name_, 1);
    layout->addLayout(who);
    connect(name_, &QLineEdit::textChanged, this, &RoomPanel::RefreshLobby);
    connect(name_, &QLineEdit::editingFinished, this, [this] { emit ProfileEdited(name_->text().trimmed(), pictureBytes_); });
    connect(picture_, &QToolButton::clicked, this, [this] {
        const auto file = QFileDialog::getOpenFileName(this, tr("选择头像"), {}, tr("图片 (*.png *.jpg *.jpeg *.bmp *.webp)"));
        if (file.isEmpty()) return;
        if (const auto bytes = SmallPicture(file); !bytes.isEmpty()) {
            pictureBytes_ = bytes;
            RefreshLobby();
            emit ProfileEdited(name_->text().trimmed(), pictureBytes_);
        }
    });

    layout->addSpacing(12);
    layout->addWidget(Label(tr("开房间"), "sectionTitle", page));
    mapName_ = Label({}, "subtitle", page);
    layout->addWidget(mapName_);
    host_ = new QPushButton(SvgIcon(QStringLiteral("lucide/users")), tr("用这张地图开房间"), page);
    host_->setObjectName(QStringLiteral("primaryButton"));
    connect(host_, &QPushButton::clicked, this, [this] { problem_->hide(); emit HostRequested(); });
    layout->addWidget(host_);
    auto* server = new QHBoxLayout;
    server_ = new QComboBox(page);
    server_->setObjectName(QStringLiteral("roomServer"));
    server->addWidget(Label(tr("服务器"), "subtitle", page));
    server->addWidget(server_, 1);
    layout->addLayout(server);
    serverAddress_ = new QLineEdit(page);
    serverAddress_->setObjectName(QStringLiteral("roomServerAddress"));
    serverAddress_->setPlaceholderText(tr("地址:端口"));
    layout->addWidget(serverAddress_);
    const auto edited = [this] { if (const auto choice = ServerChoice()) emit ServerEdited(*choice); };
    connect(server_, &QComboBox::currentIndexChanged, this, &RoomPanel::RefreshLobby);
    connect(server_, &QComboBox::activated, this, [this, edited] { edited(); if (serverAddress_->isVisibleTo(this)) serverAddress_->setFocus(); });
    connect(serverAddress_, &QLineEdit::textChanged, this, &RoomPanel::RefreshLobby);
    connect(serverAddress_, &QLineEdit::editingFinished, this, edited);

    layout->addSpacing(12);
    layout->addWidget(Label(tr("加入房间"), "sectionTitle", page));
    invite_ = new QPlainTextEdit(page);
    invite_->setObjectName(QStringLiteral("roomInvite"));
    invite_->setPlaceholderText(tr("粘贴邀请"));
    invite_->setFixedHeight(74);
    invite_->setTabChangesFocus(true);
    layout->addWidget(invite_);
    join_ = new QPushButton(tr("加入"), page);
    connect(invite_, &QPlainTextEdit::textChanged, this, &RoomPanel::RefreshLobby);
    connect(join_, &QPushButton::clicked, this, [this] { problem_->hide(); emit JoinRequested(invite_->toPlainText()); });
    layout->addWidget(join_);
    layout->addStretch(1);
    RefreshLobby();
    return page;
}

void RoomPanel::RefreshLobby() {
    const auto name = name_->text().trimmed();
    picture_->setIcon(QIcon(UiKit::MemberAvatar(pictureBytes_, name, UiKit::MemberColor(0), kAvatar, devicePixelRatioF())));
    serverAddress_->setVisible(server_->currentData().toString() == kOwnServer);
    host_->setEnabled(!mapName_->text().isEmpty() && !name.isEmpty() && ServerChoice());
    join_->setEnabled(!name.isEmpty() && RoomInvite::FromText(invite_->toPlainText().toStdString()).has_value());
}

void RoomPanel::SetMapName(const QString& name) {
    mapName_->setText(name);
    mapName_->setVisible(!name.isEmpty());
    RefreshLobby();
}

void RoomPanel::SetProfile(const QString& name, const QByteArray& picture) {
    pictureBytes_ = picture;
    const QSignalBlocker quiet(name_);
    name_->setText(name);
    RefreshLobby();
}

void RoomPanel::SetServer(const QString& builtin, const QString& choice) {
    const QSignalBlocker quiet(server_), quietAddress(serverAddress_);
    server_->clear();
    if (!builtin.isEmpty()) server_->addItem(tr("Audastra 的服务器"), QString());
    server_->addItem(tr("自己的服务器"), kOwnServer);
    server_->addItem(tr("不用服务器"), QString(kNoServer));
    const bool own = !choice.isEmpty() && choice != kNoServer;
    server_->setCurrentIndex(server_->findData(own ? kOwnServer : choice.isEmpty() && !builtin.isEmpty() ? QString() : QString(kNoServer)));
    if (own) serverAddress_->setText(choice);
    RefreshLobby();
}

std::optional<QString> RoomPanel::ServerChoice() const {
    if (const auto choice = server_->currentData().toString(); choice != kOwnServer) return choice;
    const auto address = serverAddress_->text().trimmed();
    return ParseRelayAddress(address) ? std::optional(address) : std::nullopt;
}

void RoomPanel::ShowProblem(const QString& reason) {
    problem_->setText(reason);
    problem_->setVisible(!reason.isEmpty());
}

// ---- 正在进 ----
QWidget* RoomPanel::BuildProgress() {
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(14, 12, 14, 14);
    layout->setSpacing(8);
    progressText_ = Label({}, "sectionTitle", page);
    progressDetail_ = Label({}, "subtitle", page);
    progressDetail_->setWordWrap(true);
    progress_ = new QProgressBar(page);
    progress_->setTextVisible(false);
    progress_->setFixedHeight(6);
    auto* cancel = new QPushButton(tr("取消"), page);
    connect(cancel, &QPushButton::clicked, this, [this] { session_.Leave(); });
    layout->addWidget(progressText_);
    layout->addWidget(progress_);
    layout->addWidget(progressDetail_);
    layout->addWidget(cancel, 0, Qt::AlignLeft);
    layout->addStretch(1);
    return page;
}

void RoomPanel::RefreshProgress() {
    const auto download = session_.Download();
    if (session_.CurrentPhase() == Phase::Downloading && session_.Matches().Current().stage == RoomMatch::Stage::Playing) {
        progress_->setRange(0, 0);
        progressDetail_->setText(tr("房间里正在一起测试，地图等这一局打完再传"));
        return;
    }
    if (session_.CurrentPhase() != Phase::Downloading || !download.total) { progress_->setRange(0, 0); return; }
    progress_->setRange(0, 1000);
    progress_->setValue(static_cast<int>((download.total - (std::min)(download.missing, download.total)) * 1000 / download.total));
    progressDetail_->setText(download.missing ? tr("还差 %1，共 %2").arg(Size(download.missing), Size(download.total)) : Size(download.total));
}

void RoomPanel::RefreshPhase() {
    const auto phase = session_.CurrentPhase();
    const bool room = phase == Phase::Live || phase == Phase::Lost;
    pages_->setCurrentIndex(phase == Phase::Off ? 0 : room ? 2 : 1);
    switch (phase) {
    case Phase::Off: SetUnread(0); channelUnread_.clear(); attached_.clear(); RefreshAttached(); Clear(*chatRows_); return;
    case Phase::Preparing: progressText_->setText(tr("正在开房间")); break;
    case Phase::Connecting: progressText_->setText(tr("正在连接")); break;
    case Phase::Waiting: progressText_->setText(tr("等房主同意")); break;
    case Phase::Downloading: progressText_->setText(tr("正在取地图")); break;
    case Phase::Opening: progressText_->setText(tr("正在打开地图")); break;
    case Phase::Comparing: progressText_->setText(tr("正在对照内容")); break;
    default: break;
    }
    if (phase != Phase::Downloading) progressDetail_->clear();
    RefreshProgress();
    if (!room) return;
    roomName_->setText(session_.MapName());
    copyInvite_->setVisible(session_.CurrentRole() == RoomSession::Role::Host);
    leave_->setToolTip(session_.CurrentRole() == RoomSession::Role::Host ? tr("关闭房间") : tr("离开房间"));
    RefreshMembers();
    RefreshRequests();
    RebuildChannels();
    RebuildChat();
}

// ---- 房间 ----
QWidget* RoomPanel::BuildRoom() {
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 8, 0, 0);
    layout->setSpacing(0);

    auto* head = new QHBoxLayout;
    head->setContentsMargins(14, 0, 8, 6);
    auto* titles = new QVBoxLayout;
    titles->setSpacing(1);
    roomName_ = Label({}, "paneTitle", page);
    roomState_ = Label({}, "subtitle", page);
    titles->addWidget(roomName_);
    titles->addWidget(roomState_);
    head->addLayout(titles, 1);
    test_ = IconButton("lucide/play", tr("和房间里的人一起测试现在的地图"), page);
    test_->setObjectName(QStringLiteral("roomTest"));
    connect(test_, &QToolButton::clicked, this, &RoomPanel::TestRequested);
    connect(&session_.Matches(), &RoomMatches::Changed, this, [this] { RefreshTest(); if (pages_->currentIndex() == 1) RefreshProgress(); });
    copyInvite_ = IconButton("lucide/copy", tr("复制邀请"), page);
    copyInvite_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    connect(copyInvite_, &QToolButton::clicked, this, [this] {
        QGuiApplication::clipboard()->setText(session_.InviteText());
        copyInvite_->setText(tr("已复制"));
        QTimer::singleShot(1500, copyInvite_, [this] { copyInvite_->setText(tr("复制邀请")); });
    });
    leave_ = IconButton("lucide/power", tr("离开房间"), page);
    leave_->setObjectName(QStringLiteral("roomLeave"));
    connect(leave_, &QToolButton::clicked, this, [this] {
        leave_->setFocus(); // 写到一半的输入框交出内容，和点别处一样
        if (!AskSuccessor(session_, this)) return;
        const bool closes = session_.CurrentRole() == RoomSession::Role::Host && !session_.Successor();
        if (ReadyToLeave(session_, this, closes ? tr("关闭房间") : tr("离开"))) session_.Leave();
    });
    head->addWidget(test_, 0, Qt::AlignTop);
    head->addWidget(copyInvite_, 0, Qt::AlignTop);
    head->addWidget(leave_, 0, Qt::AlignTop);
    layout->addLayout(head);
    takeOver_ = new QPushButton(tr("由我接着开房间"), page);
    takeOver_->setObjectName(QStringLiteral("roomTakeOver"));
    connect(takeOver_, &QPushButton::clicked, this, [this] { session_.TakeOver(); });
    auto* next = new QHBoxLayout;
    next->setContentsMargins(14, 0, 14, 8);
    next->addWidget(takeOver_, 0, Qt::AlignLeft);
    layout->addLayout(next);

    auto* requests = new QWidget(page);
    requestRows_ = new QVBoxLayout(requests);
    requestRows_->setContentsMargins(10, 0, 10, 0);
    layout->addWidget(requests);
    auto* members = new QWidget(page);
    memberRows_ = new QVBoxLayout(members);
    memberRows_->setContentsMargins(8, 0, 8, 6);
    memberRows_->setSpacing(1);
    layout->addWidget(members);

    auto* line = new QFrame(page);
    line->setObjectName(QStringLiteral("commandDivider"));
    line->setFixedHeight(1);
    layout->addWidget(line);

    views_ = new QTabBar(page);
    views_->setDrawBase(false);
    views_->setExpanding(false);
    for (const auto& name : {tr("聊天"), tr("任务"), tr("改动")}) views_->addTab(name);
    connect(views_, &QTabBar::currentChanged, this, [this] { RebuildChat(); });
    auto* views = new QHBoxLayout;
    views->setContentsMargins(4, 2, 4, 4);
    views->addWidget(views_, 1);
    layout->addLayout(views);

    channelBar_ = new QWidget(page);
    auto* tabs = new UiKit::FlowLayout(channelBar_);
    tabs->setContentsMargins(8, 0, 8, 4);
    tabs->setSpacing(2);
    layout->addWidget(channelBar_);

    chatArea_ = new QScrollArea(page);
    chatArea_->setObjectName(QStringLiteral("roomChat"));
    chatArea_->setWidgetResizable(true);
    chatArea_->setFrameShape(QFrame::NoFrame);
    chatArea_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* rows = new QWidget;
    auto* rowsLayout = new QVBoxLayout(rows);
    rowsLayout->setContentsMargins(12, 4, 12, 8);
    rowsLayout->setSpacing(0);
    chatRows_ = new QVBoxLayout;
    chatRows_->setSpacing(0);
    rowsLayout->addStretch(1);
    rowsLayout->addLayout(chatRows_);
    rowsLayout->addStretch(0);
    chatArea_->setWidget(rows);
    connect(chatArea_->verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int value) { atEnd_ = value >= chatArea_->verticalScrollBar()->maximum() - 24; });
    connect(chatArea_->verticalScrollBar(), &QScrollBar::rangeChanged, this, [this] { if (atEnd_) ScrollToEnd(); });
    layout->addWidget(chatArea_, 1);

    auto* match = new RoomMatchCard(session_, page);
    connect(match, &RoomMatchCard::ShowRequested, this, &RoomPanel::ShowMatchRequested);
    auto* matchRow = new QVBoxLayout;
    matchRow->setContentsMargins(10, 4, 10, 4);
    matchRow->addWidget(match);
    layout->addLayout(matchRow);

    auto* compose = new QFrame(page);
    compose_ = compose;
    auto* composeLayout = new QVBoxLayout(compose);
    composeLayout->setContentsMargins(10, 4, 10, 10);
    composeLayout->setSpacing(4);
    attachedArea_ = new QFrame(compose);
    attachedRows_ = new QVBoxLayout(attachedArea_);
    attachedRows_->setContentsMargins(0, 0, 0, 0);
    attachedRows_->setSpacing(3);
    attachedArea_->hide();
    composeLayout->addWidget(attachedArea_);
    auto* line2 = new QHBoxLayout;
    line2->setSpacing(4);
    auto* attach = IconButton("lucide/plus", tr("附上当前选中"), compose);
    connect(attach, &QToolButton::clicked, this, [this] { if (selection_) Attach(selection_()); });
    input_ = new QPlainTextEdit(compose);
    input_->setObjectName(QStringLiteral("roomChatInput"));
    input_->setPlaceholderText(tr("发消息"));
    input_->setTabChangesFocus(true);
    input_->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    input_->installEventFilter(this);
    input_->viewport()->installEventFilter(this);
    const auto fit = [this] { // 随内容长高，最多六行
        const auto lines = (std::clamp)(input_->document()->size().height(), 1.0, 6.0);
        input_->setFixedHeight(static_cast<int>(lines * input_->fontMetrics().lineSpacing() + 2 * input_->document()->documentMargin() + 2 * input_->frameWidth() + 8));
    };
    connect(input_, &QPlainTextEdit::textChanged, this, fit);
    fit();
    auto* send = IconButton("lucide/arrow-up", tr("发送"), compose);
    connect(send, &QToolButton::clicked, this, &RoomPanel::Send);
    line2->addWidget(attach, 0, Qt::AlignBottom);
    line2->addWidget(input_, 1);
    line2->addWidget(send, 0, Qt::AlignBottom);
    composeLayout->addLayout(line2);
    layout->addWidget(compose);
    page->setAcceptDrops(true);
    page->installEventFilter(this);
    return page;
}

void RoomPanel::RefreshTest() {
    const auto& matches = session_.Matches();
    test_->setEnabled(!matches.Current().Going() && !matches.Invitable().empty());
}

void RoomPanel::RefreshMembers() {
    if (pages_->currentIndex() != 2) return;
    RefreshTest();
    if (std::exchange(rights_, session_.Rights()) != session_.Rights()) {
        RebuildChannels();
        if (CurrentView() != View::Chat) RebuildChat();
    }
    Clear(*memberRows_);
    const auto& theme = UiKit::ThemeManager::ThemeForWidget(this);
    int online = 0;
    const auto addRow = [&](const RoomMember& member, bool agent) {
        const auto found = session_.Presences().find({member.id, agent});
        const auto* presence = found == session_.Presences().end() ? nullptr : &found->second;
        if (agent && !presence) return;
        const bool self = member.id == session_.Self();
        const auto place = presence && !presence->at.page.empty() && describe_ ? describe_(presence->at) : Place{};
        const auto target = presence ? presence->at : RoomTarget{};
        auto* row = new ClickArea(place.reachable && !self ? std::function<void()>([this, target] { emit GoTo({target, {}, {}}); }) : nullptr, this);
        row->setObjectName(QStringLiteral("roomMember"));
        row->setStyleSheet(QStringLiteral("QFrame#roomMember { border:0; border-radius:8px; background:transparent; } QFrame#roomMember:hover { background:%1; }")
                               .arg(place.reachable && !self ? UiKit::ToCss(theme.colors.hover) : QStringLiteral("transparent")));
        auto* layout = new QHBoxLayout(row);
        layout->setContentsMargins(6, 4, 6, 4);
        layout->setSpacing(9);
        auto* avatar = new QLabel(row);
        avatar->setPixmap(Avatar(member.profile, member.color, kAvatar, devicePixelRatioF(), agent));
        avatar->setFixedSize(kAvatar, kAvatar);
        avatar->setEnabled(member.online);
        layout->addWidget(avatar);
        auto* texts = new QVBoxLayout;
        texts->setSpacing(0);
        auto name = agent ? tr("%1 的 AI").arg(Text(member.profile.name)) : Text(member.profile.name);
        if (!agent) {
            QStringList notes;
            if (self) notes << tr("我");
            if (member.host) notes << tr("房主");
            if (!member.rights) notes << tr("只看");
            else if (member.rights != kEveryArea) notes << tr("只改%1").arg(AreaNames(member.rights));
            if (!member.online) notes << tr("离线");
            if (!notes.isEmpty()) name += QStringLiteral("（%1）").arg(notes.join(QStringLiteral("，")));
        }
        auto* title = new QLabel(name, row);
        title->setTextFormat(Qt::PlainText);
        texts->addWidget(title);
        QStringList at{place.page, place.name, presence ? Text(presence->label) : QString{}};
        at.removeAll({});
        QString where = agent && !presence->activity.empty() ? Text(presence->activity) : at.join(QStringLiteral(" · "));
        if (presence && presence->editing && !where.isEmpty()) where = tr("正在改 %1").arg(where);
        if (!self && member.online && !where.isEmpty()) {
            auto* detail = new UiKit::ElidedLabel(row);
            detail->setObjectName(QStringLiteral("subtitle"));
            detail->setText(where);
            texts->addWidget(detail);
        }
        layout->addLayout(texts, 1);
        if (!self && member.online && presence) {
            const bool on = following_ && following_->member == member.id && following_->agent == agent;
            auto* follow = IconButton("lucide/eye", on ? tr("停止跟随") : tr("跟随"), row);
            follow->setCheckable(true);
            follow->setChecked(on);
            connect(follow, &QToolButton::clicked, this, [this, id = member.id, agent] { emit FollowRequested(id, agent); });
            layout->addWidget(follow);
        }
        if (session_.CurrentRole() == RoomSession::Role::Host && !self && !agent) {
            const auto show = [this, id = member.id, rights = member.rights](const QPoint& at) {
                QMenu menu(this);
                const auto add = [&](const QString& name, RoomRights wanted, bool checked) {
                    auto* action = menu.addAction(name, this, [this, id, wanted] { session_.SetRights(id, wanted); });
                    action->setCheckable(true);
                    action->setChecked(checked);
                };
                add(tr("都能改"), kEveryArea, rights == kEveryArea);
                add(tr("只让看"), 0, !rights);
                menu.addSection(tr("能改"));
                for (const auto& [area, name] : Areas()) add(name, static_cast<RoomRights>(rights ^ area), (rights & area) != 0);
                menu.addSeparator();
                const auto heirs = session_.Heirs();
                if (std::ranges::find(heirs, id) != heirs.end()) menu.addAction(tr("让他当房主"), this, [this, id] { session_.GiveRoomTo(id); });
                menu.addAction(tr("请出房间"), this, [this, id] { session_.RemoveMember(id); });
                menu.exec(at);
            };
            auto* more = IconButton("lucide/sliders-horizontal", tr("权限"), row);
            more->setObjectName(QStringLiteral("roomMemberMore"));
            connect(more, &QToolButton::clicked, this, [more, show] { show(more->mapToGlobal(more->rect().bottomLeft())); });
            layout->addWidget(more);
            row->setContextMenuPolicy(Qt::CustomContextMenu);
            connect(row, &QWidget::customContextMenuRequested, this, [row, show](const QPoint& at) { show(row->mapToGlobal(at)); });
        }
        memberRows_->addWidget(row);
    };
    for (const auto& [id, member] : session_.Members()) {
        online += member.online;
        addRow(member, false);
        if (member.online) addRow(member, true);
    }
    QStringList state;
    takeOver_->setVisible(session_.MayTakeOver());
    if (session_.CurrentPhase() == Phase::Lost) state << tr("连接断开，正在重连");
    else {
        state << tr("%1 人在线").arg(online);
        if (session_.CurrentRole() == RoomSession::Role::Guest && session_.LatencyMs() > 0) state << (session_.Relayed() ? tr("中转 %1 ms") : tr("直连 %1 ms")).arg(session_.LatencyMs());
    }
    if (session_.Waiting()) state << tr("别人的修改等你忙完再写进来");
    if (const auto held = session_.HeldItems().size()) state << tr("%1 处没有同步").arg(held);
    if (session_.Relay() == RoomSession::RelayState::Ready) state << tr("服务器已连上");
    else if (session_.Relay() == RoomSession::RelayState::Failed) state << tr("服务器连不上");
    roomState_->setText(state.join(QStringLiteral(" · ")));
}

void RoomPanel::RefreshRequests() {
    Clear(*requestRows_);
    for (const auto& request : session_.Requests()) {
        auto* card = new QFrame(this);
        card->setObjectName(QStringLiteral("valuePanelCurrentCard"));
        auto* rows = new QVBoxLayout(card);
        rows->setContentsMargins(9, 7, 7, 7);
        auto* layout = new QHBoxLayout;
        rows->addLayout(layout);
        auto* avatar = new QLabel(card);
        avatar->setPixmap(UiKit::MemberAvatar(request.picture, request.name, UiKit::MemberColor(static_cast<unsigned>(session_.Members().size())), kAvatar, devicePixelRatioF()));
        layout->addWidget(avatar);
        auto* text = new QLabel(tr("%1 想加入").arg(request.name), card);
        text->setTextFormat(Qt::PlainText);
        text->setWordWrap(true);
        layout->addWidget(text, 1);
        auto* accept = new QPushButton(tr("同意"), card);
        accept->setObjectName(QStringLiteral("accentButton"));
        auto* view = new QPushButton(tr("只让看"), card);
        auto* decline = new QPushButton(tr("拒绝"), card);
        connect(accept, &QPushButton::clicked, this, [this, id = request.connection] { session_.Decide(id, true); });
        connect(view, &QPushButton::clicked, this, [this, id = request.connection] { session_.Decide(id, true, 0); });
        connect(decline, &QPushButton::clicked, this, [this, id = request.connection] { session_.Decide(id, false); });
        auto* buttons = new QHBoxLayout;
        rows->addLayout(buttons);
        buttons->addStretch(1);
        for (auto* button : {decline, view, accept}) buttons->addWidget(button);
        requestRows_->addWidget(card);
    }
    requestRows_->setContentsMargins(10, 0, 10, session_.Requests().empty() ? 0 : 6);
}

// ---- 聊天 ----
bool RoomPanel::Shown(const ChatEntry& entry) const {
    return channel_ == QLatin1String("all") || (entry.member && Text(entry.channel) == channel_);
}

QWidget* RoomPanel::CardButton(const ChatCard& card) {
    const auto& theme = UiKit::ThemeManager::ThemeForWidget(this);
    const auto place = describe_ ? describe_(card.at) : Place{};
    auto* area = new ClickArea(place.reachable ? std::function<void()>([this, card] { emit GoTo(card); }) : nullptr, this);
    area->setObjectName(QStringLiteral("roomCard"));
    area->setStyleSheet(QStringLiteral("QFrame#roomCard { background:%1; border:1px solid %2; border-radius:8px; } QFrame#roomCard:hover { border-color:%3; }")
                            .arg(UiKit::ToCss(theme.colors.raised), UiKit::ToCss(theme.colors.line), UiKit::ToCss(place.reachable ? theme.colors.accentLine : theme.colors.line)));
    auto* layout = new QHBoxLayout(area);
    layout->setContentsMargins(9, 6, 9, 6);
    layout->setSpacing(8);
    auto* icon = new QLabel(area);
    const char* name = card.at.page == "objects" ? "lucide/box" : card.at.kind == "statement" ? "lucide/list-tree" : card.at.kind == "category" ? "lucide/folder" : "lucide/zap";
    icon->setPixmap(SvgIcon(QLatin1String(name)).pixmap(QSize(kSmallAvatar, kSmallAvatar), devicePixelRatioF()));
    layout->addWidget(icon, 0, Qt::AlignTop);
    auto* texts = new QVBoxLayout;
    texts->setSpacing(1);
    auto* title = new UiKit::ElidedLabel(area);
    title->setText(Text(card.title));
    texts->addWidget(title);
    if (!card.detail.empty()) {
        auto* detail = new UiKit::ElidedLabel(area);
        detail->setObjectName(QStringLiteral("subtitle"));
        detail->setText(Text(card.detail));
        texts->addWidget(detail);
    }
    layout->addLayout(texts, 1);
    return area;
}

QWidget* RoomPanel::ChatRow(const ChatEntry& entry, const ChatEntry* previous) {
    auto* row = new QWidget(this);
    const auto time = QDateTime::fromMSecsSinceEpoch(entry.timeMs);
    if (!entry.member) { // 加入、离开、换房主
        auto* layout = new QVBoxLayout(row);
        layout->setContentsMargins(0, 6, 0, 6);
        auto* text = Label((entry.text == "joined" ? tr("%1 加入了房间") : entry.text == "host" ? tr("%1 成了房主") : tr("%1 离开了房间")).arg(Text(entry.author)), "subtitle", row);
        text->setAlignment(Qt::AlignCenter);
        layout->addWidget(text);
        return row;
    }
    const bool follows = previous && previous->member == entry.member && previous->agent == entry.agent && previous->channel == entry.channel
        && entry.timeMs - previous->timeMs < kSameSpeakerMs;
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, follows ? 2 : 9, 0, 0);
    layout->setSpacing(9);
    auto* avatar = new QLabel(row);
    avatar->setFixedWidth(kAvatar);
    const auto member = session_.Members().find(entry.member);
    if (!follows)
        avatar->setPixmap(member == session_.Members().end() ? Avatar({entry.author, {}}, entry.member - 1, kAvatar, devicePixelRatioF(), entry.agent)
                                                             : Avatar(member->second.profile, member->second.color, kAvatar, devicePixelRatioF(), entry.agent));
    layout->addWidget(avatar, 0, Qt::AlignTop);
    auto* body = new QVBoxLayout;
    body->setSpacing(3);
    if (!follows) {
        auto* line = new QHBoxLayout;
        line->setSpacing(7);
        auto* author = new QLabel(entry.agent ? tr("%1 的 AI").arg(Text(entry.author)) : Text(entry.author), row);
        author->setTextFormat(Qt::PlainText);
        author->setObjectName(QStringLiteral("paneTitle"));
        line->addWidget(author);
        QString when = time.date() == QDate::currentDate() ? time.toString(QStringLiteral("HH:mm")) : time.toString(QStringLiteral("M月d日 HH:mm"));
        for (const auto& [channel, tab] : tabs_) if (Text(entry.channel) == channel.id && channel.id != QLatin1String("all")) when += QStringLiteral(" · ") + channel.name;
        line->addWidget(Label(when, "subtitle", row), 0, Qt::AlignBottom);
        line->addStretch(1);
        body->addLayout(line);
    }
    if (!entry.text.empty()) {
        auto* text = new QLabel(Text(entry.text), row);
        text->setTextFormat(Qt::PlainText);
        text->setWordWrap(true);
        text->setTextInteractionFlags(Qt::TextSelectableByMouse);
        text->setCursor(Qt::IBeamCursor);
        body->addWidget(text);
    }
    for (const auto& card : entry.cards) body->addWidget(CardButton(card));
    // 只留压缩的原样和一张小图，点开时才整张解开。
    const auto bytes = QByteArray::fromStdString(entry.picture);
    if (const auto image = UiKit::ReceivedPicture(bytes, kPictureSide, kPictureRoom * devicePixelRatioF()); !image.isNull()) {
        auto* area = new ClickArea([this, bytes, title = QStringLiteral("%1 %2").arg(Text(entry.author), time.toString(QStringLiteral("HH:mm")))] { ShowPicture(bytes, title); }, row);
        auto* picture = new QLabel(area);
        picture->setPixmap(Thumbnail(image, kPictureRoom, devicePixelRatioF()));
        auto* fit = new QHBoxLayout(area);
        fit->setContentsMargins(0, 0, 0, 0);
        fit->addWidget(picture, 0, Qt::AlignLeft);
        body->addWidget(area, 0, Qt::AlignLeft);
    }
    layout->addLayout(body, 1);
    return row;
}

void RoomPanel::ShowPicture(const QByteArray& bytes, const QString& title) {
    const auto room = screen()->availableSize() * 0.85;
    const auto image = UiKit::ReceivedPicture(bytes, kPictureSide, room * devicePixelRatioF());
    auto* viewer = new QDialog(window());
    viewer->setAttribute(Qt::WA_DeleteOnClose);
    viewer->setWindowTitle(title);
    auto* layout = new QVBoxLayout(viewer);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSizeConstraint(QLayout::SetFixedSize);
    auto* picture = new QLabel(viewer);
    picture->setPixmap(Thumbnail(image, room, devicePixelRatioF()));
    layout->addWidget(picture);
    viewer->show();
}

void RoomPanel::AttachPicture(const QImage& image) {
    attachedPicture_ = image.isNull() ? QByteArray() : ChatPicture(image);
    RefreshAttached();
    input_->setFocus();
}

bool RoomPanel::TakePicture(const QMimeData& given) {
    if (CurrentView() != View::Chat) return false;
    if (given.hasImage()) { AttachPicture(qvariant_cast<QImage>(given.imageData())); return true; }
    const auto urls = given.urls();
    if (urls.size() != 1 || !urls.front().isLocalFile()) return false;
    QImageReader reader(urls.front().toLocalFile());
    reader.setAutoTransform(true);
    if (!reader.canRead()) return false;
    if (const auto size = reader.size(); size.isValid() && (std::max)(size.width(), size.height()) > 3200) reader.setScaledSize(size.scaled(3200, 3200, Qt::KeepAspectRatio));
    AttachPicture(reader.read());
    return true;
}

RoomPanel::View RoomPanel::CurrentView() const { return views_ ? static_cast<View>(views_->currentIndex()) : View::Chat; }
void RoomPanel::ShowView(View view) { views_->setCurrentIndex(static_cast<int>(view)); }

// ---- 改动记录 ----
QWidget* RoomPanel::EditRow(const RoomSession::Edit& edit) {
    const auto& theme = UiKit::ThemeManager::ThemeForWidget(this);
    const auto owner = session_.Members().find(edit.member);
    QStringList names, all;
    std::optional<ItemKey> target;
    // 刷一笔地形会带着上面的单位和装饰物升降：先说地形。
    std::vector<const SharedWorkspace::Revision*> revisions;
    for (const auto& revision : edit.revisions) revisions.push_back(&revision);
    std::ranges::stable_partition(revisions, [](const auto* revision) { return IsTerrainItem(revision->key.kind); });
    for (const auto* revision : revisions) {
        const auto place = describeItem_ ? describeItem_(revision->key) : Place{};
        if (!target && place.reachable) target = revision->key;
        if (place.name.isEmpty() || all.contains(place.name)) continue;
        if (names.size() < 2) names << place.name;
        if (all.size() < 20) all << place.name;
    }
    auto* row = new ClickArea(target ? std::function<void()>([this, key = *target] { emit GoToItem(key); }) : nullptr, this);
    row->setObjectName(QStringLiteral("roomEdit"));
    row->setStyleSheet(QStringLiteral("QFrame#roomEdit { border:0; border-radius:8px; background:transparent; } QFrame#roomEdit:hover { background:%1; }")
                           .arg(target ? UiKit::ToCss(theme.colors.hover) : QStringLiteral("transparent")));
    if (all.size() > names.size()) row->setToolTip(UiKit::PlainToolTip(all.join(QLatin1Char('\n'))));
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(6, 5, 4, 5);
    layout->setSpacing(9);
    auto* avatar = new QLabel(row);
    const auto profile = owner == session_.Members().end() ? MemberProfile{tr("已离开").toStdString(), {}} : owner->second.profile;
    avatar->setPixmap(Avatar(profile, owner == session_.Members().end() ? 0 : owner->second.color, kAvatar, devicePixelRatioF()));
    layout->addWidget(avatar, 0, Qt::AlignTop);
    auto* texts = new QVBoxLayout;
    texts->setSpacing(0);
    auto* head = new QHBoxLayout;
    head->setSpacing(6);
    auto* who = new QLabel(Text(profile.name), row);
    who->setTextFormat(Qt::PlainText);
    head->addWidget(who);
    head->addWidget(Label(QDateTime::fromMSecsSinceEpoch(edit.timeMs).toString(QStringLiteral("HH:mm")), "subtitle", row));
    head->addStretch(1);
    texts->addLayout(head);
    auto where = names.join(QStringLiteral("、"));
    if (const auto more = edit.revisions.size() - (std::min)(edit.revisions.size(), static_cast<std::size_t>(names.size())); more && !names.isEmpty())
        where = tr("%1 等 %2 处").arg(where).arg(edit.revisions.size());
    const auto label = Text(edit.label);
    auto* what = new UiKit::ElidedLabel(row);
    what->setObjectName(QStringLiteral("subtitle"));
    what->setText(label.isEmpty() ? where : where.isEmpty() ? label : QStringLiteral("%1 · %2").arg(label, where));
    texts->addWidget(what);
    layout->addLayout(texts, 1);
    if (session_.MayRevert(edit)) {
        auto* revert = IconButton("lucide/undo-2", tr("退回这次改动"), row);
        connect(revert, &QToolButton::clicked, this, [this, sequence = edit.sequence] { emit RevertRequested(sequence); });
        layout->addWidget(revert, 0, Qt::AlignVCenter);
    }
    return row;
}

// ---- 任务 ----
QWidget* RoomPanel::TaskRow(const RoomTask& task) {
    using Action = EditTaskMessage::Action;
    const auto& theme = UiKit::ThemeManager::ThemeForWidget(this);
    const bool done = task.state == RoomTask::State::Done, taken = task.state == RoomTask::State::Taken;
    const bool mine = taken && task.owner == session_.Self();
    const auto act = [this, id = task.id](Action action) { session_.EditTask({action, false, id, {}, {}}); };
    auto* row = new QFrame(this);
    row->setObjectName(QStringLiteral("roomTask"));
    row->setStyleSheet(QStringLiteral("QFrame#roomTask { background:%1; border:1px solid %2; border-radius:8px; }")
                           .arg(UiKit::ToCss(theme.colors.raised), UiKit::ToCss(mine ? theme.colors.accentLine : theme.colors.line)));
    auto* layout = new QVBoxLayout(row);
    layout->setContentsMargins(9, 7, 7, 7);
    layout->setSpacing(4);
    auto* text = new QLabel(Text(task.text), row);
    text->setTextFormat(Qt::PlainText);
    text->setWordWrap(true);
    text->setTextInteractionFlags(Qt::TextSelectableByMouse);
    if (done) { auto font = text->font(); font.setStrikeOut(true); text->setFont(font); text->setEnabled(false); }
    layout->addWidget(text);
    if (!task.result.empty()) {
        auto* result = Label(Text(task.result), "subtitle", row);
        result->setWordWrap(true);
        layout->addWidget(result);
    }
    for (const auto& card : task.cards) layout->addWidget(CardButton(card));
    auto* foot = new QHBoxLayout;
    foot->setSpacing(6);
    if (!task.ownerName.empty()) {
        const auto owner = session_.Members().find(task.owner);
        auto* avatar = new QLabel(row);
        avatar->setPixmap(owner == session_.Members().end() ? Avatar({task.ownerName, {}}, 0, kSmallAvatar, devicePixelRatioF(), task.agent)
                                                            : Avatar(owner->second.profile, owner->second.color, kSmallAvatar, devicePixelRatioF(), task.agent));
        foot->addWidget(avatar);
        foot->addWidget(Label(task.agent ? tr("%1 的 AI").arg(Text(task.ownerName)) : Text(task.ownerName), "subtitle", row));
    } else {
        const bool me = task.asked && task.asked == session_.Self();
        const auto asked = task.askedAgent ? tr("%1 的 AI").arg(Text(task.askedName)) : Text(task.askedName);
        const auto who = me ? (task.askedAgent ? tr("%1 请你的 AI 做") : tr("%1 请你做")).arg(Text(task.askerName))
            : task.asked ? tr("等 %1 答复").arg(asked) : !task.declined.empty() ? tr("%1 没接").arg(Text(task.declined)) : tr("%1 提出").arg(Text(task.author));
        auto* label = new UiKit::ElidedLabel(row);
        label->setObjectName(QStringLiteral("subtitle"));
        label->setText(who);
        foot->addWidget(label, 1);
    }
    if (!task.ownerName.empty()) foot->addStretch(1);
    if (session_.ViewOnly()) { layout->addLayout(foot); return row; } // 只能看：不领也不改
    const auto button = [&](const QString& label, Action action, bool main) {
        auto* push = new QPushButton(label, row);
        if (main) push->setObjectName(QStringLiteral("accentButton"));
        connect(push, &QPushButton::clicked, this, [act, action] { act(action); });
        foot->addWidget(push);
    };
    if (mine) { button(tr("放回"), Action::Release, false); button(tr("完成"), Action::Finish, true); }
    else if (task.state == RoomTask::State::Open && task.asked && task.asked == session_.Self()) {
        button(tr("不接"), Action::Decline, false);
        auto* agree = new QPushButton(task.askedAgent ? tr("同意") : tr("接下"), row);
        agree->setObjectName(QStringLiteral("accentButton"));
        connect(agree, &QPushButton::clicked, this, [this, id = task.id, agent = task.askedAgent] { emit TaskAccepted(id, agent); });
        foot->addWidget(agree);
    } else if (task.state == RoomTask::State::Open) {
        auto* ask = new QPushButton(tr("交给…"), row);
        ask->setObjectName(QStringLiteral("roomAsk"));
        connect(ask, &QPushButton::clicked, this, [this, ask, task] { ShowAskMenu(task, ask->mapToGlobal(ask->rect().bottomLeft())); });
        foot->addWidget(ask);
        button(tr("我来做"), Action::Take, true);
    }
    layout->addLayout(foot);
    row->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(row, &QWidget::customContextMenuRequested, this, [this, row, act, done, taken](const QPoint& at) {
        QMenu menu(this);
        if (done || taken) menu.addAction(tr("重新放出来"), this, [act] { act(Action::Release); });
        menu.addAction(tr("删除"), this, [act] { act(Action::Remove); });
        menu.exec(row->mapToGlobal(at));
    });
    return row;
}

void RoomPanel::ShowAskMenu(const RoomTask& task, const QPoint& at) {
    QMenu menu(this);
    const auto add = [&](const QString& name, std::uint32_t to, bool agent) {
        auto* action = menu.addAction(name, this, [this, id = task.id, to, agent] { session_.EditTask({EditTaskMessage::Action::Ask, false, id, {}, {}, 0, to, agent}); });
        action->setCheckable(true);
        action->setChecked(to && task.asked == to && task.askedAgent == agent);
    };
    const auto self = session_.Members().find(session_.Self());
    if (self != session_.Members().end() && self->second.profile.assistant) add(tr("我的 AI"), session_.Self(), true);
    for (const auto& [id, member] : session_.Members()) {
        if (id == session_.Self() || !member.online || !member.rights) continue;
        add(Text(member.profile.name), id, false);
        if (member.profile.assistant) add(tr("%1 的 AI").arg(Text(member.profile.name)), id, true);
    }
    if (task.asked) { menu.addSeparator(); add(tr("不请了"), 0, false); }
    if (menu.isEmpty()) menu.addAction(tr("房间里没有别人"))->setEnabled(false);
    menu.exec(at);
}

void RoomPanel::RebuildChat() {
    Clear(*chatRows_);
    const auto view = CurrentView();
    const bool tasks = view == View::Tasks, fromTop = view != View::Chat;
    auto* rows = static_cast<QVBoxLayout*>(chatArea_->widget()->layout());
    rows->setStretch(0, fromTop ? 0 : 1); // 任务和改动从上往下排，聊天贴着底
    rows->setStretch(2, fromTop ? 1 : 0);
    chatRows_->setSpacing(tasks ? 6 : 0);
    channelBar_->setVisible(view == View::Chat);
    compose_->setVisible(view != View::Edits);
    RefreshAttached();
    input_->setPlaceholderText(tasks ? tr("加一条任务") : tr("发消息"));
    if (view == View::Edits) {
        RefreshChannels();
        const auto& edits = session_.Edits();
        const auto shown = (std::min)(edits.size(), static_cast<std::size_t>(kRecentRows));
        for (std::size_t i = 0; i < shown; ++i) chatRows_->addWidget(EditRow(edits[edits.size() - 1 - i])); // 新的在前
        atEnd_ = false;
        return;
    }
    if (tasks) {
        RefreshChannels();
        // 正在做的在前，做完的在后；同一类里新的在前。
        std::vector<const RoomTask*> shown;
        for (const auto& task : session_.Tasks()) shown.push_back(&task);
        const auto rank = [](const RoomTask& task) { return task.state == RoomTask::State::Taken ? 0 : task.state == RoomTask::State::Open ? 1 : 2; };
        std::ranges::stable_sort(shown, [&](const auto* a, const auto* b) { return rank(*a) != rank(*b) ? rank(*a) < rank(*b) : a->timeMs > b->timeMs; });
        for (const auto* task : shown) chatRows_->addWidget(TaskRow(*task));
        atEnd_ = false;
        return;
    }
    if (channel_ == QLatin1String("all")) channelUnread_.clear();
    else channelUnread_.remove(channel_);
    RefreshChannels();
    std::vector<const ChatEntry*> shown;
    for (const auto& entry : session_.Chat()) if (Shown(entry)) shown.push_back(&entry);
    const auto first = shown.size() > kRecentRows ? shown.size() - kRecentRows : 0;
    for (std::size_t i = first; i < shown.size(); ++i) chatRows_->addWidget(ChatRow(*shown[i], i > first ? shown[i - 1] : nullptr));
    atEnd_ = true;
    ScrollToEnd();
}

void RoomPanel::AppendChat(int count) {
    if (pages_->currentIndex() != 2 || count <= 0) return;
    const bool elsewhere = CurrentView() != View::Chat;
    const auto& chat = session_.Chat();
    const auto first = chat.size() - (std::min)(chat.size(), static_cast<std::size_t>(count));
    const ChatEntry* previous = nullptr;
    for (std::size_t i = first; i-- > 0;) if (Shown(chat[i])) { previous = &chat[i]; break; }
    int unread = unread_;
    for (std::size_t i = first; i < chat.size(); ++i) {
        const auto& entry = chat[i];
        const bool own = entry.member == session_.Self() && !entry.agent;
        if (elsewhere) {
            if (entry.member && !own) ++channelUnread_[Text(entry.channel)];
        } else if (Shown(entry)) {
            chatRows_->addWidget(ChatRow(entry, previous));
            previous = &entry;
        } else if (entry.member && !own) ++channelUnread_[Text(entry.channel)];
        if (own && !elsewhere) atEnd_ = true;
        else if (!own && entry.member && !isVisible()) ++unread;
    }
    while (chatRows_->count() > kRecentRows * 2) { auto* item = chatRows_->takeAt(0); item->widget()->deleteLater(); delete item; }
    RefreshChannels();
    SetUnread(unread);
    if (atEnd_) ScrollToEnd();
}

std::vector<RoomPanel::Channel> RoomPanel::AllChannels() const {
    std::vector<Channel> channels{{QStringLiteral("all"), tr("全部")}, {QStringLiteral("triggers"), tr("触发")}, {QStringLiteral("terrain"), tr("地形")},
        {QStringLiteral("objects"), tr("物编")}, {QStringLiteral("ai"), tr("AI")}};
    for (const auto& channel : session_.Channels()) channels.push_back({Text(channel.id), Text(channel.name), true});
    return channels;
}

void RoomPanel::RebuildChannels() {
    using Action = EditChannelMessage::Action;
    auto* bar = channelBar_->layout();
    Clear(*bar);
    tabs_.clear();
    const auto channels = AllChannels();
    const auto here = [&](const QString& id) { return std::ranges::any_of(channels, [&](const auto& channel) { return channel.id == id; }); };
    const bool left = !here(channel_);
    if (left) channel_ = QStringLiteral("all"); // 正看着的频道被人删了
    for (auto unread = channelUnread_.begin(); unread != channelUnread_.end();) unread = here(unread.key()) ? std::next(unread) : channelUnread_.erase(unread);
    for (const auto& channel : channels) {
        auto* tab = new QToolButton(channelBar_);
        tab->setObjectName(QStringLiteral("roomChannel"));
        tab->setCheckable(true);
        tab->setAutoExclusive(true);
        tab->setChecked(channel.id == channel_);
        connect(tab, &QToolButton::clicked, this, [this, id = channel.id] { channel_ = id; RebuildChat(); });
        if (channel.own && !session_.ViewOnly()) {
            tab->setContextMenuPolicy(Qt::CustomContextMenu);
            connect(tab, &QWidget::customContextMenuRequested, this, [this, tab, channel](const QPoint& at) {
                QMenu menu(this);
                menu.addAction(tr("改名"), this, [this, channel] { EditChannel(Action::Rename, channel.id, channel.name); });
                menu.addAction(tr("删除"), this, [this, channel] { EditChannel(Action::Remove, channel.id, {}); });
                menu.exec(tab->mapToGlobal(at));
            });
        }
        bar->addWidget(tab);
        tab->show();
        tabs_.emplace_back(channel, tab);
    }
    if (!session_.ViewOnly() && session_.Channels().size() < RoomChannel::kMaximumCount) {
        auto* add = IconButton("lucide/plus", tr("加一个频道"), channelBar_);
        add->setObjectName(QStringLiteral("roomAddChannel"));
        connect(add, &QToolButton::clicked, this, [this] { EditChannel(Action::Add, {}, {}); });
        bar->addWidget(add);
        add->show();
    }
    if (left && CurrentView() == View::Chat) RebuildChat(); else RefreshChannels();
}

void RoomPanel::EditChannel(EditChannelMessage::Action action, const QString& id, const QString& name) {
    using Action = EditChannelMessage::Action;
    auto wanted = name;
    if (action != Action::Remove) {
        bool chosen = false;
        wanted = QInputDialog::getText(this, action == Action::Add ? tr("加一个频道") : tr("频道改名"), tr("名称"), QLineEdit::Normal, name, &chosen).simplified();
        if (!chosen || wanted.isEmpty() || wanted == name) return;
        while (wanted.toUtf8().size() > static_cast<qsizetype>(RoomChannel::kMaximumName)) wanted.chop(1);
        for (const auto& channel : AllChannels()) if (channel.name == wanted) { // 已经有这个频道：转过去
            channel_ = channel.id;
            RebuildChannels();
            RebuildChat();
            return;
        }
    }
    session_.EditChannel({action, id.toStdString(), wanted.toStdString()});
}

void RoomPanel::RefreshChannels() {
    for (const auto& [channel, tab] : tabs_) {
        const auto unread = channelUnread_.value(channel.id);
        tab->setText(unread ? QStringLiteral("%1 %2").arg(channel.name).arg(unread) : channel.name);
    }
    int unread = 0;
    for (const auto count : channelUnread_) unread += count;
    const auto open = std::ranges::count_if(session_.Tasks(), [](const auto& task) { return task.state != RoomTask::State::Done; });
    views_->setTabText(static_cast<int>(View::Chat), unread && CurrentView() != View::Chat ? tr("聊天 %1").arg(unread) : tr("聊天"));
    views_->setTabText(static_cast<int>(View::Tasks), open ? tr("任务 %1").arg(open) : tr("任务"));
}

void RoomPanel::SetFollowing(std::optional<RoomClient::PresenceKey> who) {
    following_ = who;
    RefreshMembers();
}

void RoomPanel::ScrollToEnd() {
    QTimer::singleShot(0, this, [this] { if (atEnd_) chatArea_->verticalScrollBar()->setValue(chatArea_->verticalScrollBar()->maximum()); });
}

void RoomPanel::SetUnread(int count) {
    if (std::exchange(unread_, count) != count) emit UnreadChanged(count);
}

void RoomPanel::Attach(std::vector<ChatCard> cards) {
    for (auto& card : cards) {
        if (attached_.size() >= ChatEntry::kMaximumCards) break;
        if (std::ranges::none_of(attached_, [&](const ChatCard& known) { return known.at == card.at; })) attached_.push_back(std::move(card));
    }
    RefreshAttached();
    if (pages_->currentIndex() == 2) input_->setFocus();
}

void RoomPanel::RefreshAttached() {
    if (!attachedRows_) return;
    Clear(*attachedRows_);
    for (std::size_t i = 0; i < attached_.size(); ++i) {
        auto* row = new QWidget(attachedArea_);
        auto* layout = new QHBoxLayout(row);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(CardButton(attached_[i]), 1);
        auto* remove = IconButton("lucide/x", tr("去掉"), row);
        connect(remove, &QToolButton::clicked, this, [this, i] {
            if (i < attached_.size()) attached_.erase(attached_.begin() + static_cast<std::ptrdiff_t>(i));
            RefreshAttached();
        });
        layout->addWidget(remove);
        attachedRows_->addWidget(row);
    }
    const bool picture = !attachedPicture_.isEmpty() && CurrentView() == View::Chat;
    if (picture) {
        auto* row = new QWidget(attachedArea_);
        auto* layout = new QHBoxLayout(row);
        layout->setContentsMargins(0, 0, 0, 0);
        auto* preview = new QLabel(row);
        preview->setPixmap(Thumbnail(QImage::fromData(attachedPicture_), {180, 90}, devicePixelRatioF()));
        layout->addWidget(preview, 1, Qt::AlignLeft);
        auto* remove = IconButton("lucide/x", tr("去掉"), row);
        connect(remove, &QToolButton::clicked, this, [this] { attachedPicture_.clear(); RefreshAttached(); });
        layout->addWidget(remove, 0, Qt::AlignTop);
        attachedRows_->addWidget(row);
    }
    attachedArea_->setVisible(!attached_.empty() || picture);
}

void RoomPanel::Send() {
    const auto text = input_->toPlainText().trimmed();
    if ((text.isEmpty() && attached_.empty() && attachedPicture_.isEmpty()) || !session_.Live()) return;
    auto bytes = text.toUtf8();
    if (CurrentView() == View::Tasks) {
        if (text.isEmpty()) return;
        if (bytes.size() > static_cast<qsizetype>(RoomTask::kMaximumText)) bytes = text.left(RoomTask::kMaximumText / 4).toUtf8();
        session_.EditTask({EditTaskMessage::Action::Add, false, 0, bytes.toStdString(), std::exchange(attached_, {})});
        input_->clear();
        RefreshAttached();
        return;
    }
    if (bytes.size() > static_cast<qsizetype>(ChatEntry::kMaximumText)) bytes = text.left(ChatEntry::kMaximumText / 4).toUtf8();
    session_.Say({false, channel_.toStdString(), bytes.toStdString(), std::exchange(attached_, {}),
        std::exchange(attachedPicture_, {}).toStdString()});
    input_->clear();
    RefreshAttached();
}

bool RoomPanel::eventFilter(QObject* watched, QEvent* event) {
    if (watched == input_ && event->type() == QEvent::KeyPress) {
        const auto* key = static_cast<QKeyEvent*>(event);
        if ((key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) && !(key->modifiers() & Qt::ShiftModifier)) { Send(); return true; }
        if (key->matches(QKeySequence::Paste)) {
            if (auto cards = copied_ ? copied_() : std::vector<ChatCard>{}; !cards.empty()) { Attach(std::move(cards)); return true; }
            if (const auto* pasted = QGuiApplication::clipboard()->mimeData(); pasted && !pasted->hasText() && TakePicture(*pasted)) return true;
        }
    }
    // 从触发器目录、逻辑区拖过来：拖的就是当前选中的内容。
    if (event->type() == QEvent::DragEnter || event->type() == QEvent::DragMove || event->type() == QEvent::Drop) {
        auto* drop = static_cast<QDropEvent*>(event);
        const auto formats = drop->mimeData()->formats();
        if (std::ranges::any_of(formats, [](const QString& format) { return format.startsWith(QLatin1String("application/x-war3-trigger")); })) {
            drop->setDropAction(Qt::CopyAction);
            drop->accept();
            if (event->type() == QEvent::Drop && selection_) Attach(selection_());
            return true;
        }
        if (CurrentView() == View::Chat && (drop->mimeData()->hasImage() || drop->mimeData()->hasUrls())) {
            drop->setDropAction(Qt::CopyAction);
            drop->accept();
            if (event->type() == QEvent::Drop) (void)TakePicture(*drop->mimeData());
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void RoomPanel::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    SetUnread(0);
    RefreshMembers();
    ScrollToEnd();
}

void RoomPanel::changeEvent(QEvent* event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange && pages_ && pages_->currentIndex() == 2) QTimer::singleShot(0, this, [this] { RefreshMembers(); RebuildChat(); });
}

} // namespace War3Map::QtCollab
