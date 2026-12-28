#include "RoomController.h"

#include "AudastraVersion.generated.h"
#include "EditorProject.h"
#include "ObjectModule.h"
#include "ObjectNames.h"
#include "RoomMapRows.h"
#include "RoomPanel.h"
#include "SlotMenus.h"
#include "TriggerBlueprint.h"
#include "TriggerModels.h"
#include "TriggerModule.h"
#include "Widgets/ObjectTreeBrowser.h"
#include "Icons/SvgIcons.h"
#include "Modules/EditorModule.h"
#include "VariablesModule.h"
#include "Widgets/FieldPresence.h"
#include "Widgets/LoadingCard.h"
#include "Widgets/RowMarks.h"
#include "WorldModule.h"

#include "War3MapCore/Collab/AssetItems.h"
#include "War3MapCore/Collab/ObjectItems.h"
#include "War3MapCore/ObjectData/ObjectTypes.h"
#include "War3MapCore/Plugins/CoreEvents.h"
#include "War3MapCore/Plugins/CoreSlots.h"
#include "War3MapCore/Plugins/EventBus.h"
#include "War3MapCore/Plugins/NotificationQueue.h"
#include "War3MapCore/Plugins/SelectionBroadcast.h"
#include "War3MapCore/Services/CommandRegistry.h"
#include "War3MapCore/Trigger/TriggerEditing.h"
#include "War3MapCore/Trigger/TriggerPresentation.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QCoreApplication>
#include <QDateTime>
#include <QDialog>
#include <QDockWidget>
#include <QEvent>
#include <QGuiApplication>
#include <QMenu>
#include <QSettings>
#include <QSortFilterProxyModel>
#include <QTableWidget>
#include <QTimer>
#include <QTreeView>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <functional>

namespace War3Map::QtApp {
using namespace Collab;
using Phase = QtCollab::RoomSession::Phase;
using Role = QtCollab::RoomSession::Role;
using Plugins::NotificationLevel;
namespace {
constexpr auto kNameKey = "room/name", kPictureKey = "room/picture", kServerKey = "room/server";
constexpr auto kSource = "room";
constexpr qint64 kConflictMs = 30000;
constexpr int kLookingMs = 400;
constexpr double kLookingStep = 32; // 镜头和笔刷动得比这少就不用再报
constexpr int kMarkSize = 18;
constexpr std::size_t kMaximumSelectionCards = 8;
QString Text(std::string_view text) { return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size())); }

StableId ParseId(std::string_view text) {
    StableId id = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), id);
    return error == std::errc{} && end == text.data() + text.size() ? id : 0;
}
std::optional<ObjectData::ObjectType> ParseObjectType(std::string_view kind) {
    for (int type = 0; type < static_cast<int>(ObjectSource::kTypes); ++type)
        if (ObjectData::ToString(static_cast<ObjectData::ObjectType>(type)) == kind) return static_cast<ObjectData::ObjectType>(type);
    return std::nullopt;
}
// 地面上的一处写成“X:Y”，不是这种位置时为空。
std::optional<std::array<int, 2>> GroundOf(const RoomTarget& target) {
    const auto parts = target.page == "world" && target.kind == "ground" ? Text(target.id).split(QLatin1Char(':')) : QStringList{};
    if (parts.size() != 2) return std::nullopt;
    bool xOk = false, yOk = false;
    const std::array at{parts[0].toInt(&xOk), parts[1].toInt(&yOk)};
    return xOk && yOk ? std::optional(at) : std::nullopt;
}
std::array<float, 3> GroundColor(const QColor& color) {
    return {static_cast<float>(color.redF()), static_cast<float>(color.greenF()), static_cast<float>(color.blueF())};
}
QString DefaultName() {
    const auto user = qEnvironmentVariable("USERNAME").trimmed();
    // 系统自带的账号名大家都一样，不当名字用。
    const bool shared = user.startsWith(QLatin1String("admin"), Qt::CaseInsensitive)
        || !user.compare(QLatin1String("user"), Qt::CaseInsensitive) || !user.compare(QLatin1String("owner"), Qt::CaseInsensitive);
    return user.isEmpty() || shared ? QObject::tr("作者") : user.left(20);
}
template <class Model> const Model* SourceModel(const QTreeView* view) {
    if (!view) return nullptr;
    const auto* proxy = qobject_cast<const QSortFilterProxyModel*>(view->model());
    return dynamic_cast<const Model*>(proxy ? proxy->sourceModel() : view->model());
}
QModelIndex Shown(const QTreeView* view, const QModelIndex& source) {
    const auto* proxy = qobject_cast<const QSortFilterProxyModel*>(view->model());
    return proxy ? proxy->mapFromSource(source) : source;
}
} // namespace

RoomController::RoomController(Parts parts, QDockWidget& dock)
    : QObject(&dock), parts_(std::move(parts)), dock_(&dock), session_(parts_.project, this), programs_(parts_.project, parts_.remember),
      assignments_(session_, parts_.assistant, [this](const char* key, int level, const QString& title, const QString& text, QtCollab::RoomAssignments::Actions actions) {
          Notify(key, level, title, text, std::move(actions));
      }, [this](const std::string& key) { parts_.withdraw(key); }) {
    session_.SetVersion(QCoreApplication::applicationVersion().toStdString());
    panel_ = new QtCollab::RoomPanel(session_, &dock);
    panel_->SetPlaces([this](const RoomTarget& target) {
        QtCollab::RoomPanel::Place place;
        place.page = parts_.pageTitle(target.page);
        place.reachable = !place.page.isEmpty();
        // 条件和动作只说在哪个触发器里，成员列表放不下整句话。
        if (place.reachable) place.name = target.kind == "statement" ? NameOf({"triggers", "trigger", {}, target.container}) : NameOf(target);
        return place;
    });
    panel_->SetItemPlaces([this](const ItemKey& key) {
        const auto id = std::to_string(ItemStableId(key));
        const bool trigger = key.kind == ItemKind::Trigger && parts_.project.triggerDocument_;
        if (trigger && NameOf({"triggers", "trigger", {}, id}).isEmpty()) return QtCollab::RoomPanel::Place{{}, tr("已删除的触发器"), false};
        return QtCollab::RoomPanel::Place{{}, ItemName(key), true};
    });
    panel_->SetSelectionCards([this] { return SelectionCards(); });
    panel_->SetCopiedCards([this] { return copied_; });
    connect(&parts_.triggers, &Modules::TriggerModule::Copied, this, [this] { copied_ = session_.Live() ? SelectionCards() : std::vector<ChatCard>{}; });
    connect(QGuiApplication::clipboard(), &QClipboard::dataChanged, this, [this] { copied_.clear(); });
    dock.setWidget(panel_);
    QString name = DefaultName();
    QByteArray picture;
    QString server;
    if (parts_.remember) {
        const QSettings settings;
        name = settings.value(kNameKey, name).toString();
        picture = settings.value(kPictureKey).toByteArray();
        server = settings.value(kServerKey).toString();
    }
    SetProfile(name, picture);
    SetServer(server);
    agentIdle_.setSingleShot(true);
    connect(&agentIdle_, &QTimer::timeout, this, [this] { agentHeld_ = false; ReportAgent({}, {}); });
    looking_.setInterval(kLookingMs);
    connect(&looking_, &QTimer::timeout, this, [this] {
        if (!session_.Live()) looking_.stop();
        else if (parts_.currentPage() == "world") SendPresence();
    });
    SubscribeEvents();
    RegisterMenus();
    RegisterCommands();
    Connect();
    MapChanged();
}
RoomController::~RoomController() {
    parts_.events.RemovePlugin("core.room");
    parts_.world.SetVisitors({}); // 里面的回调要用本对象
    delete panel_.data(); // 面板引用着会话，不能比它活得久
}

void RoomController::SetProfile(const QString& name, const QByteArray& picture) {
    panel_->SetProfile(name, picture);
    profile_.name = name.toStdString();
    profile_.picture.assign(picture.constData(), static_cast<std::size_t>(picture.size()));
    session_.SetProfile(profile_);
}

void RoomController::SetAssistantReady(bool ready) {
    if (std::exchange(profile_.assistant, ready) != ready) session_.SetProfile(profile_);
}

void RoomController::SetServer(const QString& choice) {
    const auto builtin = Text(BuildInfo::RoomServer);
    panel_->SetServer(builtin, choice);
    session_.SetRelay(choice.isEmpty() ? builtin : choice == QtCollab::RoomPanel::kNoServer ? QString() : choice);
}

void RoomController::ShowPanel() {
    if (!dock_) return;
    dock_->show();
    dock_->raise();
}

QString RoomController::ButtonText() const {
    if (!session_.Live()) return session_.Active() ? tr("联机…") : tr("联机");
    const auto online = std::ranges::count_if(session_.Members(), [](const auto& item) { return item.second.online; });
    const auto unread = panel_->Unread();
    return unread ? tr("联机 %1 · %2 条新消息").arg(online).arg(unread) : tr("联机 %1").arg(online);
}

void RoomController::Connect() {
    connect(panel_, &QtCollab::RoomPanel::HostRequested, this, [this] {
        const auto status = session_.StartHost();
        if (!status.Succeeded()) panel_->ShowProblem(status.diagnostics.empty() ? tr("开不了房间") : Text(status.diagnostics.front().message));
    });
    connect(panel_, &QtCollab::RoomPanel::JoinRequested, this, [this](const QString& text) {
        if (const auto invite = RoomInvite::FromText(text.toStdString())) session_.StartGuest(*invite, parts_.recentMaps());
    });
    connect(panel_, &QtCollab::RoomPanel::ProfileEdited, this, [this](const QString& name, const QByteArray& picture) {
        if (name.isEmpty()) return;
        if (parts_.remember) {
            QSettings settings;
            settings.setValue(kNameKey, name);
            settings.setValue(kPictureKey, picture);
        }
        profile_.name = name.toStdString();
        profile_.picture.assign(picture.constData(), static_cast<std::size_t>(picture.size()));
        session_.SetProfile(profile_);
    });
    connect(panel_, &QtCollab::RoomPanel::TaskAccepted, this, [this](quint64 task, bool agent) { assignments_.Accept(task, agent); });
    connect(panel_, &QtCollab::RoomPanel::ServerEdited, this, [this](const QString& choice) {
        if (parts_.remember) QSettings().setValue(kServerKey, choice);
        SetServer(choice);
    });
    connect(panel_, &QtCollab::RoomPanel::GoTo, this, &RoomController::GoTo);
    connect(panel_, &QtCollab::RoomPanel::GoToItem, this, [this](const ItemKey& key) { GoToItem(key); });
    connect(panel_, &QtCollab::RoomPanel::RevertRequested, this, [this](quint64 sequence) {
        if (!session_.RevertEdit(sequence, tr("退回一次改动"))) Notify("revert", static_cast<int>(NotificationLevel::Info), tr("现在退不回去，稍后再试"));
    });
    connect(panel_, &QtCollab::RoomPanel::FollowRequested, this, [this](quint32 member, bool agent) {
        const RoomClient::PresenceKey who{member, agent};
        Follow(following_ == who ? std::nullopt : std::optional(who));
    });
    connect(panel_, &QtCollab::RoomPanel::UnreadChanged, this, &RoomController::ButtonChanged);
    // 打开地图会转入自己的事件循环，等会话这一步做完再开始。
    connect(&session_, &QtCollab::RoomSession::OpenMap, this, [this](const QString& file) {
        if (!parts_.openMap(file)) session_.MapOpenFailed();
    }, Qt::QueuedConnection);
    connect(&session_, &QtCollab::RoomSession::PhaseChanged, this, [this] {
        HoldInput(session_.Joining());
        emit ButtonChanged();
        if (session_.Live()) { programs_.UseRoom(QString::fromStdString(session_.Folder().RoomKey())); SendPresence(); looking_.start(); }
        ScheduleMarks();
    });
    connect(&session_, &QtCollab::RoomSession::MembersChanged, this, [this] {
        emit ButtonChanged();
        ScheduleMarks();
        const auto rights = session_.Rights();
        if (std::exchange(rights_, rights) != rights && session_.Active())
            Notify("rights", static_cast<int>(NotificationLevel::Info), !rights ? tr("房主让你只看") : rights == kEveryArea ? tr("你现在都能改了")
                : tr("房主让你只改%1").arg(QtCollab::RoomPanel::AreaNames(rights)));
    });
    connect(&session_, &QtCollab::RoomSession::Withdrawn, this, [this](RoomRights areas) {
        Notify("rights", static_cast<int>(NotificationLevel::Info), session_.ViewOnly() ? tr("房主让你只看") : tr("房主没让你改%1").arg(QtCollab::RoomPanel::AreaNames(areas)),
            tr("刚才的修改已经退回"));
    });
    connect(&parts_.fields, &UiKit::FieldPresence::MineChanged, this, &RoomController::SendPresence);
    connect(&session_, &QtCollab::RoomSession::PresenceChanged, this, [this] { ScheduleMarks(); FollowStep(); });
    connect(&session_, &QtCollab::RoomSession::RequestsChanged, this, &RoomController::NotifyRequest);
    connect(&session_.Matches(), &QtCollab::RoomMatches::Changed, this, &RoomController::NotifyMatch);
    connect(&session_, &QtCollab::RoomSession::Integrated, this, [this](const QtCollab::RoomDocument::Integrated& result) {
        programs_.FilesReceived(result.assets);
        if (result.code) programs_.CodeReceived();
        NoteConflicts(result);
        NoteRenamed(result.renamed);
        ScheduleMarks();
        panel_->RefreshPlaces(); // 名字可能改了
    });
    connect(&session_, &QtCollab::RoomSession::UndoBlocked, this, [this](int places) {
        Notify("undo", static_cast<int>(NotificationLevel::Info), tr("有 %1 处后来被别人改过，没有动").arg(places));
    });
    connect(&session_, &QtCollab::RoomSession::UndoRenamed, this, &RoomController::NoteRenamed);
    connect(&session_, &QtCollab::RoomSession::UndoRefused, this, [this](const std::vector<ItemKey>& items) {
        Notify("undo-refused", static_cast<int>(NotificationLevel::Warning), tr("有 %1 处写不进地图，没有动").arg(items.size()), ItemName(items.front()));
    });
    connect(&session_, &QtCollab::RoomSession::HeldChanged, this, &RoomController::NoteHeld);
    connect(&session_, &QtCollab::RoomSession::MapUnreadable, this, [this] {
        Notify("map-copy", static_cast<int>(NotificationLevel::Warning), tr("别人现在下载不了这张地图"), tr("保存一次地图就好"));
    });
    connect(&session_, &QtCollab::RoomSession::MemberRemoved, this, [this](const QString& name) {
        Notify("removed", static_cast<int>(NotificationLevel::Info), tr("已经请出 %1").arg(name), tr("对方手里还有邀请，再来要你同意。要彻底断开，请关掉房间重新开，发新的邀请"));
    });
    connect(&session_, &QtCollab::RoomSession::GiveWayAsked, this, [this](quint32 host) {
        const auto member = session_.Members().find(host);
        rival_ = true;
        Notify("rival", static_cast<int>(NotificationLevel::Decision), tr("%1 也开着这个房间，要让给对方吗？").arg(member == session_.Members().end() ? tr("有人") : Text(member->second.profile.name)),
            tr("你请出过能接手的人，所以先问你。拿不准就选“不让”，再关掉房间重新开，发新的邀请"), {{"room.give-way", tr("让给对方")}, {"room.keep", tr("不让")}});
    });
    connect(&session_, &QtCollab::RoomSession::HostChanged, this, [this](QtCollab::RoomSession::Turn turn, quint32 host) {
        using Turn = QtCollab::RoomSession::Turn;
        ForgetRival();
        emit ButtonChanged();
        const auto member = session_.Members().find(host);
        if (turn == Turn::Merged)
            return Notify("host", static_cast<int>(NotificationLevel::Info), tr("已经和其他人重新连上"),
                member == session_.Members().end() ? QString{} : tr("断开期间房间由 %1 接着开，两边的修改已经合到一起").arg(Text(member->second.profile.name)));
        Notify("host", static_cast<int>(NotificationLevel::Info), turn == Turn::Given ? tr("现在你是房主") : tr("原来的房主断开了，房间由你接着开"), {}, {{"room.copy-invite", tr("复制邀请")}});
    });
    const auto ended = [this](const QString& reason) {
        ForgetRival();
        if (!reason.isEmpty() && dock_ && !dock_->isVisible())
            Notify("ended", static_cast<int>(NotificationLevel::Warning), tr("联机结束"), reason, {{"room.show", tr("打开联机")}});
    };
    connect(&session_, &QtCollab::RoomSession::Failed, this, ended);
    connect(&session_, &QtCollab::RoomSession::Left, this, ended);
}

void RoomController::SubscribeEvents() {
    const auto on = [this](std::string_view event, Plugins::EventBus::Handler handler) {
        if (const auto status = parts_.events.Subscribe(event, "core.room", std::move(handler)); !status.Succeeded())
            qWarning("room: %s", status.diagnostics.empty() ? "event subscription failed" : status.diagnostics.front().message.c_str());
    };
    on(Plugins::EventId::kMapOpened, [this](const Plugins::Event&) {
        const auto& source = parts_.project.sourceArchivePath_;
        const auto folder = source.empty() ? QtCollab::RoomFolder{} : QtCollab::RoomFolder::Known(QString::fromStdWString(source.wstring()));
        programs_.UseRoom(folder.Valid() ? QString::fromStdString(folder.RoomKey()) : QString());
        if (session_.Active() && session_.CurrentRole() == QtCollab::RoomSession::Role::Guest) { programs_.MapReceived(); programs_.CodeReceived(); }
        MapChanged();
        session_.MapOpened();
    });
    on(Plugins::EventId::kMapClosed, [this](const Plugins::Event&) { (void)session_.MapClosing(); });
    on(Plugins::EventId::kMapSaved, [this](const Plugins::Event& event) {
        if (event.Flag("ok") && event.Text("kind") != "test") session_.MapSaved();
        MapChanged();
    });
    on(Plugins::EventId::kModuleChanged, [this](const Plugins::Event&) { SendPresence(); });
    on(Plugins::SelectionBroadcast::kChangedEvent, [this](const Plugins::Event&) { SendPresence(); });
}

void RoomController::MapChanged() {
    const auto& source = parts_.project.sourceArchivePath_;
    panel_->SetMapName(source.empty() || parts_.project.campaignScope_ ? QString{} : QString::fromStdWString(source.filename().wstring()));
    ScheduleMarks();
}

// ---- 名字、卡片、跳转 ----
QString RoomController::NameOf(const RoomTarget& target) const {
    auto* document = parts_.project.triggerDocument_.get();
    if (target.page == "triggers" && document) {
        const auto id = ParseId(target.id);
        if (target.kind == "trigger") {
            for (const auto& trigger : document->triggers) if (trigger.id == id) return Text(trigger.name.text);
        } else if (target.kind == "category") {
            for (const auto& category : document->categories) if (std::to_string(category.categoryId) == target.id) return Text(category.name.text);
        } else if (target.kind == "statement" && parts_.project.uiCatalog_) {
            const auto* eca = Trigger::TriggerDocumentEditor::FindEca(*document, id);
            if (!eca) return {};
            Trigger::PresentationOptions options;
            options.referenceResolver = [this](std::string_view raw, std::string_view type) { return ResolveProjectReferencePresentation(parts_.project, raw, type); };
            return Text(Trigger::PresentEca(*document, *eca, *parts_.project.uiCatalog_, options).text);
        }
    } else if (target.page == "objects" && target.kind == "object") {
        if (const auto type = ParseObjectType(target.container)) return ResolveProjectObjectPresentation(parts_.project, {*type, target.id}).name;
    } else if (target.page == "variables" && target.kind == "variable" && document) {
        for (const auto& variable : document->variables) if (variable.id == ParseId(target.id)) return Text(variable.name.text);
    } else if (const auto at = GroundOf(target)) return tr("地面（%1，%2）").arg((*at)[0]).arg((*at)[1]);
    else if (const auto key = WorldTargetItem(target); key && MapRowTarget(parts_.project, *key, true)) return MapRowName(parts_.project, *key);
    return {};
}

QString RoomController::ItemName(const ItemKey& key) const {
    const auto id = std::to_string(ItemStableId(key));
    switch (key.kind) {
    case ItemKind::Trigger: return tr("触发器 %1").arg(NameOf({"triggers", "trigger", {}, id}));
    case ItemKind::Category: return tr("触发器类别");
    case ItemKind::Variable:
        if (const auto* document = parts_.project.triggerDocument_.get())
            for (const auto& variable : document->variables) if (variable.id == ItemStableId(key)) return tr("变量 %1").arg(Text(variable.name.text));
        return tr("变量");
    case ItemKind::TriggerGlobals: return tr("地图头代码");
    case ItemKind::Object:
        if (const auto object = ItemObjectKey(key)) return tr("%1 %2").arg(parts_.pageTitle("objects"), ResolveProjectObjectPresentation(parts_.project, *object).name);
        return {};
    case ItemKind::Asset: return tr("导入文件 %1").arg(Text(key.id));
    default: return MapRowName(parts_.project, key);
    }
}

ChatCard RoomController::CardFor(const RoomTarget& target) const {
    ChatCard card{target, NameOf(target).toStdString(), {}};
    if (target.kind == "statement") card.detail = NameOf({"triggers", "trigger", {}, target.container}).toStdString();
    else if (target.kind == "trigger" && parts_.project.triggerDocument_) {
        const auto* document = parts_.project.triggerDocument_.get();
        for (const auto& trigger : document->triggers)
            if (std::to_string(trigger.id) == target.id)
                for (const auto& category : document->categories) if (category.categoryId == trigger.categoryId) card.detail = category.name.text;
    } else if (target.kind == "object") card.detail = target.id;
    // 单条消息有长度上限，很长的语句截短。
    const auto shorten = [](std::string& text) { if (text.size() > 600) text = (Text(text).left(180) + QStringLiteral("…")).toStdString(); };
    shorten(card.title);
    shorten(card.detail);
    return card;
}

std::vector<ChatCard> RoomController::SelectionCards() const {
    std::vector<ChatCard> cards;
    const auto page = parts_.currentPage();
    if (const auto* selected = parts_.selection.Find(page))
        for (const auto& id : selected->ids) {
            if (cards.size() >= kMaximumSelectionCards) break;
            if (auto card = CardFor({page, selected->kind, selected->container, id}); !card.title.empty()) cards.push_back(std::move(card));
        }
    if (const auto ground = cards.empty() ? GroundTarget(false) : std::nullopt) cards.push_back(CardFor(*ground));
    return cards;
}

std::optional<RoomTarget> RoomController::GroundTarget(bool brushing) const {
    const auto focus = parts_.currentPage() == "world" ? parts_.world.Focus() : std::nullopt;
    if (!focus || (brushing && !focus->brushing)) return std::nullopt;
    const auto step = [](double value) { return std::to_string(static_cast<int>(std::lround(value / kLookingStep) * std::lround(kLookingStep))); };
    return RoomTarget{"world", "ground", {}, step(focus->at[0]) + ":" + step(focus->at[1])};
}

void RoomController::GoTo(const ChatCard& card) {
    auto target = card.at;
    const auto* document = parts_.project.triggerDocument_.get();
    if (target.page == "triggers" && document) {
        // 卡片可能是上一次联机留下的，编号已经换过：名字对不上时按名字找。
        const auto& name = target.kind == "statement" ? card.detail : card.title;
        auto& triggerId = target.kind == "statement" ? target.container : target.id;
        if (target.kind != "category" && !name.empty() && NameOf({"triggers", "trigger", {}, triggerId}).toStdString() != name)
            for (const auto& trigger : document->triggers)
                if (trigger.name.text == name) {
                    triggerId = std::to_string(trigger.id);
                    if (target.kind == "statement") target.id.clear();
                    break;
                }
        const auto owner = target.kind == "statement" ? Trigger::TriggerDocumentEditor::EcaOwnerTrigger(*document, ParseId(target.id)) : 0;
        if (owner && std::to_string(owner) == target.container)
            return parts_.navigate({"triggers", "eca", Text(target.id), {}});
        if (target.kind == "statement") target = {"triggers", "trigger", {}, target.container}; // 语句已经删了，到它所在的触发器
        if (target.kind == "trigger" && !NameOf(target).isEmpty()) return parts_.navigate({"triggers", "trigger", Text(target.id), {{"stableIdentity", true}}});
        if (target.kind == "trigger") return Notify("gone", static_cast<int>(NotificationLevel::Info), tr("%1 已经删除").arg(Text(card.title)));
    } else if (target.page == "objects" && target.kind == "object") {
        return parts_.navigate({"objects", "object", Text(target.container + ":" + target.id), {}});
    } else if (target.page == "variables" && target.kind == "variable") {
        if (!NameOf(target).isEmpty()) return parts_.navigate({"variables", "variable", Text(target.id), {{"stableIdentity", true}}});
    } else if (GroundOf(target)) {
        return parts_.navigate({"world", "terrain", Text(target.id), {}});
    } else if (const auto key = WorldTargetItem(target)) {
        if (const auto place = MapRowTarget(parts_.project, *key, true)) return parts_.navigate(*place);
        return Notify("gone", static_cast<int>(NotificationLevel::Info), tr("%1 已经删除").arg(Text(card.title)));
    }
    if (!parts_.pageTitle(target.page).isEmpty()) parts_.showPage(target.page);
}

// ---- 自己在哪里，别人在哪里 ----
void RoomController::SendPresence() {
    if (!session_.Live()) return;
    MemberPresence presence;
    presence.at.page = parts_.currentPage();
    if (const auto* selected = parts_.selection.Find(presence.at.page); selected && !selected->ids.empty()) {
        presence.at.kind = selected->kind;
        presence.at.container = selected->container;
        presence.at.id = selected->ids.front();
        presence.count = static_cast<std::uint32_t>((std::min<std::uint64_t>)(selected->count, 1'000'000));
    }
    // 停在某一格上：说得更细，嵌套的参数窗口里选中的行可能不是正在改的这条。
    if (const auto* mine = parts_.fields.Mine(presence.at.page)) {
        RoomTarget at{mine->module, mine->kind, mine->container, mine->id};
        if (!(presence.at == at)) presence.count = 1;
        presence.at = std::move(at);
        presence.editing = mine->editing;
        presence.field = mine->field;
        presence.label = Text(mine->label).simplified().left(60).toStdString();
    }
    // 刷地形时报笔刷的位置；没选东西时报正在看的地方。
    if (auto ground = GroundTarget(!presence.at.kind.empty())) { presence.at = std::move(*ground); presence.count = 1; }
    session_.SetPresence(false, std::move(presence));
}

void RoomController::ScheduleMarks() {
    if (std::exchange(marksQueued_, true)) return;
    QTimer::singleShot(30, this, [this] { marksQueued_ = false; RefreshMarks(); });
}

void RoomController::RefreshMarks() {
    const auto marksOn = [](auto* view, QPointer<UiKit::RowMarks>& marks) {
        if (view && !marks) marks = new UiKit::RowMarks(*view);
        return view;
    };
    const auto marksFor = [&](QWidget* page, const QString& name, QPointer<UiKit::RowMarks>& marks) {
        return marksOn(page ? page->findChild<QTreeView*>(name) : nullptr, marks);
    };
    const bool room = session_.Live() || session_.CurrentPhase() == Phase::Lost;
    if (!room && !explorerMarks_ && !logicMarks_ && !objectMarks_ && !fieldMarks_ && !variableMarks_ && !worldMarks_) return;
    auto* explorer = marksFor(parts_.triggers.Widget(), QStringLiteral("triggerExplorer"), explorerMarks_);
    auto* logic = marksFor(parts_.triggers.Widget(), QStringLiteral("triggerLogicTree"), logicMarks_);
    auto* objects = marksFor(parts_.objects.Widget(), QStringLiteral("objectTree"), objectMarks_);
    auto* outliner = marksOn(parts_.world.Outliner(), worldMarks_);
    auto* fields = marksOn(parts_.objects.FieldTable(), fieldMarks_);
    auto* variables = marksOn(parts_.variables.Table(), variableMarks_);
    std::vector<UiKit::RowMarks::Mark> inExplorer, inLogic, inObjects, inObjectFields, inVariables, inWorld;
    std::vector<UiKit::FieldPresence::Person> inFields;
    std::vector<::TriggerBlueprint::Visitor> inBlueprint;
    std::vector<Modules::WorldModule::Visitor> onGround;
    if (room)
        for (const auto& [who, presence] : session_.Presences()) {
            const auto member = session_.Members().find(who.member);
            if (member == session_.Members().end() || !member->second.online || (who.member == session_.Self() && !who.agent)) continue;
            const auto ratio = explorer ? explorer->devicePixelRatioF() : 1.0;
            UiKit::RowMarks::Mark mark;
            mark.color = UiKit::MemberColor(member->second.color);
            mark.badge = QtCollab::RoomPanel::Avatar(member->second.profile, member->second.color, kMarkSize, ratio, who.agent, presence.editing);
            mark.name = who.agent ? tr("%1 的 AI").arg(Text(member->second.profile.name)) : Text(member->second.profile.name);
            if (presence.editing) mark.name = tr("%1 正在改 %2").arg(mark.name, Text(presence.label)).trimmed();
            const auto& at = presence.at;
            const auto id = ParseId(at.id);
            if (!presence.field.empty())
                inFields.push_back({{at.page, at.kind, at.container, at.id, presence.field, presence.label, presence.editing}, mark.badge, mark.color, mark.name});
            if (at.page == "triggers" && explorer && logic) {
                const auto trigger = at.kind == "trigger" ? id : at.kind == "statement" ? ParseId(at.container) : 0;
                if (trigger) {
                    mark.row = [explorer, trigger] {
                        const auto* model = SourceModel<::TriggerExplorerModel>(explorer);
                        return model ? Shown(explorer, model->IndexForTriggerId(trigger)) : QModelIndex{};
                    };
                    inExplorer.push_back(mark);
                } else if (at.kind == "category") {
                    mark.row = [explorer, category = std::atoi(at.id.c_str())] {
                        const auto* model = SourceModel<::TriggerExplorerModel>(explorer);
                        return model ? Shown(explorer, model->IndexForCategoryId(category)) : QModelIndex{};
                    };
                    inExplorer.push_back(mark);
                }
                if (at.kind == "statement" && id) {
                    inBlueprint.push_back({id, mark.color, mark.badge});
                    mark.row = [logic, id] {
                        const auto* model = SourceModel<::TriggerEcaModel>(logic);
                        return model ? model->IndexForStableId(id) : QModelIndex{};
                    };
                    inLogic.push_back(std::move(mark));
                }
            } else if (at.page == "objects" && at.kind == "object" && objects) {
                mark.row = [this, objects, kind = Text(at.container), object = Text(at.id)]() -> QModelIndex {
                    const auto* browser = qobject_cast<const ObjectTreeBrowser*>(objects->parentWidget());
                    return browser ? browser->Find(kind, object) : QModelIndex{};
                };
                inObjects.push_back(mark);
                if (presence.field.empty()) continue;
                mark.row = [this, at, field = presence.field] { return parts_.objects.FieldRow(at.container, at.id, field); };
                inObjectFields.push_back(std::move(mark));
            } else if (at.page == "variables" && at.kind == "variable" && variables) {
                mark.row = [this, id] { return parts_.variables.RowOf(id); };
                inVariables.push_back(std::move(mark));
            } else if (const auto ground = GroundOf(at)) {
                onGround.push_back({{}, GroundColor(mark.color), std::array<double, 2>{static_cast<double>((*ground)[0]), static_cast<double>((*ground)[1])}});
            } else if (const auto key = WorldTargetItem(at)) {
                const auto find = [this, key = *key] { return MapRowId(parts_.project, key); };
                onGround.push_back({find, GroundColor(mark.color), std::nullopt});
                if (!outliner) continue;
                mark.row = [this, find] {
                    const auto id = find();
                    return id ? parts_.world.OutlinerRow(*id) : QModelIndex{};
                };
                inWorld.push_back(std::move(mark));
            }
        }
    if (explorerMarks_) explorerMarks_->Set(std::move(inExplorer));
    if (logicMarks_) logicMarks_->Set(std::move(inLogic));
    if (auto* blueprint = parts_.triggers.Blueprint()) blueprint->SetVisitors(std::move(inBlueprint));
    if (objectMarks_) objectMarks_->Set(std::move(inObjects));
    if (fields) fieldMarks_->Set(std::move(inObjectFields));
    if (variables) variableMarks_->Set(std::move(inVariables));
    parts_.fields.SetOthers(std::move(inFields));
    if (worldMarks_) worldMarks_->Set(std::move(inWorld));
    parts_.world.SetVisitors(std::move(onGround));
}

// ---- 菜单、命令、通知 ----
void RoomController::RegisterMenus() {
    namespace SlotId = Plugins::SlotId;
    namespace Group = Plugins::SlotGroup;
    const auto add = [this](std::string_view slot, std::string_view group) {
        Plugins::SlotItem describe;
        describe.title = tr("发到联机聊天").toStdString();
        const auto status = parts_.menus.AddBuilder(slot, group, 5, "room-chat", [this](QMenu& menu, const QtPlugins::SlotContext&) {
            if (!session_.Live()) return;
            menu.addAction(UiKit::SvgIcon(QStringLiteral("lucide/users")), tr("发到联机聊天"), this, [this] {
                auto cards = SelectionCards();
                if (cards.empty()) return;
                ShowPanel();
                panel_->Attach(std::move(cards));
            });
        }, std::move(describe));
        if (!status.Succeeded()) qWarning("room menu: %s", status.diagnostics.empty() ? "registration failed" : status.diagnostics.front().message.c_str());
    };
    add(SlotId::kContextTriggersTree, Group::kTriggersManage);
    add(SlotId::kContextTriggersNode, Group::kNodeManage);
    add(SlotId::kContextTriggersBlueprint, Group::kNodeManage);
    add(SlotId::kContextObjectsTree, Group::kObjectsReferences);
    add(SlotId::kContextObjectsItem, Group::kObjectsReferences);
}

void RoomController::RegisterCommands() {
    const auto add = [this](const char* id, const QString& title, std::function<bool()> available, std::function<void()> run) {
        Services::CommandDefinition command;
        command.id = id;
        command.title = title.toStdString();
        command.group = tr("联机").toStdString();
        command.keywords = "room collaboration online";
        command.availability = [available] { const bool ready = available(); return Services::CommandAvailability{ready, ready ? std::string{} : std::string("现在没有这件事")}; };
        command.execute = [available, run] {
            if (!available()) return Services::CommandExecution{Services::CommandExecutionStatus::Disabled, {}, "现在没有这件事"};
            run();
            return Services::CommandExecution{};
        };
        std::string error;
        if (!parts_.commands.Register(std::move(command), &error)) qWarning("room command: %s", error.c_str());
    };
    add("room.show", tr("打开联机"), [] { return true; }, [this] { ShowPanel(); });
    add("room.tasks", tr("打开任务清单"), [this] { return session_.Live(); }, [this] { ShowTasks(); });
    add("room.copy-invite", tr("复制联机邀请"), [this] { return session_.CurrentRole() == Role::Host && session_.Port(); }, [this] { QGuiApplication::clipboard()->setText(session_.InviteText()); });
    // 通知上写着谁，按钮就只对谁有效：那个人已经走了、换成别人排在前面时，不能算同意了别人。
    const auto waiting = [this] { return asked_ && std::ranges::find(session_.Requests(), *asked_, &QtCollab::RoomSession::Request::connection) != session_.Requests().end(); };
    add("room.accept", tr("同意加入"), waiting, [this] { session_.Decide(*asked_, true); });
    add("room.decline", tr("拒绝加入"), waiting, [this] { session_.Decide(*asked_, false); });
    const auto invited = [this] { return invited_ && session_.Matches().Current().id == invited_ && session_.Matches().Asked(); };
    add("room.match-agree", tr("同意一起测试"), invited, [this] { session_.Matches().Answer(true); ShowPanel(); });
    add("room.match-decline", tr("不参加一起测试"), invited, [this] { session_.Matches().Answer(false); });
    add("room.give-way", tr("把房间让给另一个房主"), [this] { return rival_; }, [this] { ForgetRival(); session_.GiveWay(); });
    add("room.keep", tr("不让出房间"), [this] { return rival_; }, [this] { ForgetRival(); });
    const auto answer = [&](const char* id, const QString& title, QtCollab::RoomAssignments::Answer reply) {
        add(id, title, [this, reply] { return assignments_.Asked(reply); }, [this, reply] { assignments_.Reply(reply); });
    };
    answer("room.task-take", tr("接下别人请的事"), QtCollab::RoomAssignments::Answer::Take);
    answer("room.task-trust", tr("同意，这个人以后不再问"), QtCollab::RoomAssignments::Answer::Trust);
    answer("room.task-decline", tr("不接别人请的事"), QtCollab::RoomAssignments::Answer::Decline);
    add("room.task-session", tr("打开 AI 正在做的联机任务"), [this] { return assignments_.CanShowAssistant(); }, [this] { assignments_.ShowAssistant(); });
    add("room.take-mine", tr("冲突处改成我的"), [this] { return session_.Live() && !conflicts_.empty(); }, [this] {
        std::vector<Collab::SharedWorkspace::Notice> mine;
        for (const auto& notice : conflicts_) if (notice.mineWins) mine.push_back(notice);
        if (session_.TakeMine(mine, tr("改成我的"))) conflicts_.clear();
        else Notify("mine", static_cast<int>(NotificationLevel::Info), tr("现在改不了，稍后再试"));
    });
    add("room.show-conflict", tr("查看冲突处"), [this] { return !conflicts_.empty(); }, [this] {
        const auto& notice = conflicts_.back();
        GoToItem(notice.key, notice.conflicts.empty() ? 0 : notice.conflicts.front().node);
    });
}

void RoomController::GoToItem(const ItemKey& key, std::uint64_t node) {
    const auto id = std::to_string(ItemStableId(key));
    if (key.kind == ItemKind::Trigger)
        GoTo(node ? ChatCard{{"triggers", "statement", id, std::to_string(node)}, {}, {}} : ChatCard{{"triggers", "trigger", {}, id}, {}, {}});
    else if (const auto object = key.kind == ItemKind::Object ? ItemObjectKey(key) : std::nullopt)
        GoTo({{"objects", "object", std::string(ObjectData::ToString(object->type)), object->rawcode}, {}, {}});
    else if (key.kind == ItemKind::MapOptions || key.kind == ItemKind::Asset) parts_.showPage(key.kind == ItemKind::Asset ? "assets" : "map-settings");
    else if (IsMapItem(key.kind) || IsTerrainItem(key.kind)) {
        if (const auto place = MapRowTarget(parts_.project, key, parts_.currentPage() == "world")) parts_.navigate(*place);
    } else parts_.showPage(key.kind == ItemKind::Variable ? "variables" : "triggers");
}

// ---- 跟随 ----
void RoomController::Follow(std::optional<RoomClient::PresenceKey> who) {
    if (following_ == who) return;
    following_ = who;
    followed_ = {};
    WatchInput();
    if (panel_) panel_->SetFollowing(who);
    FollowStep();
}

void RoomController::FollowStep() {
    if (!following_) return;
    const auto member = session_.Members().find(following_->member);
    if (!session_.Live() || member == session_.Members().end() || !member->second.online) return Follow({});
    const auto found = session_.Presences().find(*following_);
    if (found == session_.Presences().end() || found->second.at.page.empty() || found->second.at == followed_) return;
    if (QApplication::activeModalWidget() || QApplication::activePopupWidget()) return;
    followed_ = found->second.at;
    // 面板里正在打字时，画面换了，光标还留在输入框。
    const QPointer<QWidget> typing = dock_ && dock_->isAncestorOf(QApplication::focusWidget()) ? QApplication::focusWidget() : nullptr;
    if (!followed_.kind.empty() && !NameOf(followed_).isEmpty()) GoTo({followed_, {}, {}});
    else if (!parts_.pageTitle(followed_.page).isEmpty() && parts_.currentPage() != followed_.page) parts_.showPage(followed_.page);
    if (typing) typing->setFocus();
}

void RoomController::ShowTasks() {
    ShowPanel();
    panel_->ShowTasks();
}

void RoomController::Notify(const char* key, int level, const QString& title, const QString& text, std::vector<std::pair<std::string, QString>> actions, qint64 lifetimeMs) {
    Plugins::NotificationPost post;
    post.source = kSource;
    post.key = key;
    post.level = static_cast<NotificationLevel>(level);
    post.title = title.toStdString();
    post.text = text.toStdString();
    for (auto& [command, label] : actions) post.actions.push_back({std::move(command), label.toStdString()});
    post.lifetimeMs = lifetimeMs;
    parts_.notify(post);
}

void RoomController::ForgetRival() { if (std::exchange(rival_, false)) parts_.withdraw("rival"); }

void RoomController::NotifyRequest() {
    const auto& requests = session_.Requests();
    if (requests.empty() || (dock_ && dock_->isVisible())) { asked_.reset(); parts_.withdraw("request"); return; }
    asked_ = requests.front().connection;
    Notify("request", static_cast<int>(NotificationLevel::Decision), tr("%1 想加入房间").arg(requests.front().name),
        requests.size() > 1 ? tr("还有 %1 人在等").arg(requests.size() - 1) : QString{}, {{"room.accept", tr("同意")}, {"room.decline", tr("拒绝")}});
}

void RoomController::NotifyMatch() {
    const auto& matches = session_.Matches();
    const auto* own = matches.Current().Find(session_.Self());
    if (!matches.Asked() || own->state != MatchPlayer::State::Asked || (dock_ && dock_->isVisible())) {
        if (std::exchange(invited_, 0)) parts_.withdraw("match");
        return;
    }
    if (std::exchange(invited_, matches.Current().id) == matches.Current().id) return;
    using Card = QtCollab::RoomMatchCard;
    Notify("match", static_cast<int>(NotificationLevel::Decision), Card::Title(session_), Card::Map(session_) + QLatin1Char('\n') + Card::Caution(session_),
        {{"room.match-decline", tr("不参加")}, {"room.match-agree", tr("同意")}});
}

void RoomController::NoteRenamed(const std::vector<RenamedItem>& renamed) {
    if (renamed.empty()) return;
    QStringList names;
    for (const auto& row : renamed) names << tr("%1 改成了 %2").arg(Text(row.from), Text(row.to));
    Notify("renamed", static_cast<int>(NotificationLevel::Info), tr("和别人的重名，已经改了名称"), names.mid(0, 4).join(QStringLiteral("、")) + (names.size() > 4 ? QStringLiteral("…") : QString{}));
}

bool RoomController::AskSuccessor() { return QtCollab::AskSuccessor(session_, dock_ ? dock_->parentWidget() : nullptr); }

bool RoomController::ReadyToClose(const QString& action, bool updating) {
    using Moment = QtCollab::RoomDocument::Moment;
    return QtCollab::ReadyToLeave(session_, dock_ ? dock_->parentWidget() : nullptr, action, updating ? Moment::Updating : Moment::Closing);
}

void RoomController::TakeInBefore(bool testing) {
    using Moment = QtCollab::RoomDocument::Moment;
    if (const int left = session_.TakeIn(testing ? Moment::Any : Moment::Closing))
        Notify("not-saved", static_cast<int>(NotificationLevel::Warning),
            (testing ? tr("别人的 %1 处修改还没写进来，这次测试里没有") : tr("别人的 %1 处修改还没写进来，这次没有存进去")).arg(left));
    else parts_.withdraw("not-saved");
}

void RoomController::NoteHeld() {
    auto held = session_.HeldItems();
    QStringList names;
    for (const auto& key : held) {
        if (std::ranges::find(held_, key) != held_.end()) continue;
        if (const auto name = ItemName(key); !name.isEmpty()) names << name;
    }
    held_ = std::move(held);
    if (held_.empty()) parts_.withdraw("held");
    else if (!names.isEmpty()) {
        auto text = names.mid(0, 4).join(QStringLiteral("、"));
        if (session_.OlderEditorsHere() && std::ranges::any_of(held_, std::not_fn(Collab::PlainlyNamed)))
            text += QLatin1Char('\n') + tr("房间里有人用的是旧版本，收不下中文名的文件；都更新以后会自己同步");
        Notify("held", static_cast<int>(NotificationLevel::Warning), tr("%1 处内容没有同步，两边可能不一样").arg(held_.size()), text);
    }
}

// 来宾打开地图以后、对照完以前，触发器的编号还不是房间里的，这时改动会对不上：先不收键盘鼠标。联机面板和弹出的对话框照常。
void RoomController::HoldInput(bool hold) {
    if (hold == (joining_ != nullptr)) return;
    if (hold) joining_ = std::make_unique<UiKit::LoadingCard>(dock_ ? dock_->parentWidget() : nullptr, tr("正在加入房间"), QStringList{tr("对照内容")});
    else joining_.reset();
    WatchInput();
}

void RoomController::WatchInput() {
    const bool watch = joining_ || following_;
    if (std::exchange(watching_, watch) == watch) return;
    if (watch) QCoreApplication::instance()->installEventFilter(this); else QCoreApplication::instance()->removeEventFilter(this);
}

bool RoomController::eventFilter(QObject* watched, QEvent* event) {
    if (following_ && (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::Wheel || event->type() == QEvent::KeyPress)) {
        const auto* widget = qobject_cast<const QWidget*>(watched);
        if (widget && !(dock_ && (widget == dock_ || dock_->isAncestorOf(widget)))) Follow({});
    }
    switch (event->type()) {
    case QEvent::MouseButtonPress: case QEvent::MouseButtonDblClick: case QEvent::ContextMenu: case QEvent::KeyPress: case QEvent::ShortcutOverride:
    case QEvent::Shortcut: case QEvent::InputMethod: case QEvent::DragEnter: case QEvent::Drop: {
        const auto* widget = qobject_cast<const QWidget*>(watched);
        if (!joining_ || !widget || qobject_cast<const QDialog*>(widget->window()) || (dock_ && (widget == dock_ || dock_->isAncestorOf(widget)))) break;
        return true;
    }
    default: break;
    }
    return QObject::eventFilter(watched, event);
}

void RoomController::NoteConflicts(const QtCollab::RoomDocument::Integrated& result) {
    if (!result.missingFunctions.empty()) {
        QStringList names;
        for (const auto& name : result.missingFunctions) names << Text(name);
        Notify("functions", static_cast<int>(NotificationLevel::Warning), tr("本机函数库里没有别人用的函数"), names.mid(0, 6).join(QStringLiteral("、")));
    }
    if (!result.rejected.empty())
        Notify("rejected", static_cast<int>(NotificationLevel::Error), tr("别人的 %1 处修改没能写进本机地图").arg(result.rejected.size()), ItemName(result.rejected.front()));
    if (result.notices.empty()) return;
    const auto now = QDateTime::currentMSecsSinceEpoch();
    if (now - std::exchange(conflictsAt_, now) > kConflictMs) conflicts_.clear(); // 上一张卡已经收起
    QStringList places;
    bool mine = false;
    for (const auto& notice : result.notices) conflicts_.push_back(notice);
    for (const auto& notice : conflicts_) {
        mine |= notice.mineWins != nullptr;
        if (const auto name = ItemName(notice.key); !name.isEmpty() && !places.contains(name)) places << name;
    }
    std::vector<std::pair<std::string, QString>> actions;
    if (mine) actions.emplace_back("room.take-mine", tr("改成我的"));
    actions.emplace_back("room.show-conflict", tr("去看看"));
    Notify("conflict", static_cast<int>(NotificationLevel::Decision), tr("和别人改了同一处，留的是对方的"),
        places.size() > 4 ? tr("%1 等 %2 处").arg(places.mid(0, 4).join(QStringLiteral("、"))).arg(places.size()) : places.join(QStringLiteral("、")), std::move(actions), kConflictMs);
}

} // namespace War3Map::QtApp
