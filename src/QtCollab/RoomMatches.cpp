#include "RoomMatches.h"

#include "EditorProject.h"
#include "MatchFiles.h"
#include "RoomSession.h"

namespace War3Map::QtCollab {
using namespace Collab;
using State = MatchPlayer::State;
namespace {
[[nodiscard]] QString Text(const std::string& text) { return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size())); }
} // namespace

RoomMatches::RoomMatches(RoomSession& room) : QObject(&room), room_(room) {}

RoomMatchClient* RoomMatches::Client() const { return room_.client_ ? &room_.client_->Matches() : nullptr; }
bool RoomMatches::Able() const { return Client() && Client()->Able(); }
std::vector<quint32> RoomMatches::Invitable() const {
    std::vector<quint32> people;
    if (Able()) for (const auto id : Client()->Invitable()) if (id != room_.Self()) people.push_back(id);
    return people;
}
const RoomMatch& RoomMatches::Current() const {
    static const RoomMatch none;
    return Client() ? Client()->Current() : none;
}
bool RoomMatches::Agreed() const { return Client() && Client()->Agreed(); }
bool RoomMatches::Asked() const {
    const auto& match = Current();
    const auto* own = match.Find(room_.Self());
    return match.stage == RoomMatch::Stage::Asking && match.starter != room_.Self() && own
        && (own->state == State::Asked || own->state == State::Declined || own->state == State::Unable);
}
bool RoomMatches::MayEnd() const { return Current().Going() && (Current().starter == room_.Self() || room_.CurrentRole() == RoomSession::Role::Host); }
const std::vector<MatchNewsRow>& RoomMatches::Rows() const {
    static const std::vector<MatchNewsRow> none;
    return Client() ? Client()->Rows() : none;
}
Match::GameHost::Tally RoomMatches::Count() const { return Client() ? Client()->Count() : Match::GameHost::Tally{}; }
std::filesystem::path RoomMatches::Folder() const { return std::filesystem::path(room_.Folder().Team().toStdWString()); }

// ---- 发起、回答 ----
void RoomMatches::Start(Offer offer) {
    if (std::exchange(starting_, true)) return;
    const auto file = std::filesystem::path(offer.file.toStdWString());
    life_.Run(this, [file](const KeepGoing& keepGoing) { return SignFile(file, keepGoing); }, [this, file, run = room_.run_, offer = std::move(offer)](auto signature) {
        starting_ = false;
        if (run != room_.run_) return;
        if (!signature->Succeeded()) { emit StartFailed(Text(signature->diagnostics.front().message)); return; }
        if (!Able()) { emit StartFailed(tr("和房主断开了，连上以后再试一次。")); return; }
        const auto made = std::make_shared<const FileSignature>(std::move(*signature->value));
        ownFile_ = offer.file;
        ownSha_ = made->sha256;
        RoomSession::Ask(room_.host_, [made, file](HostWorker& host) { if (host.Desk()) host.Desk()->OwnFile(made->sha256, file); });
        RoomSession::Ask(room_.guest_, [made, file = offer.file](GuestWorker& guest) { if (guest.Gate()) guest.Gate()->Give(made, file); });
        OfferMatchMessage message{{}, made->blockSize, made->EncodeBlocks()};
        message.terms.map = {offer.name.toStdString(), made->sha256, made->size};
        message.terms.game = offer.game;
        message.terms.check = offer.check;
        message.terms.table = offer.table;
        message.terms.players = offer.players;
        message.terms.lua = offer.lua;
        Client()->Offer(message);
        room_.Pump();
    });
}

void RoomMatches::Answer(bool agree) {
    if (!Able() || !Asked()) return;
    if (std::exchange(in_, 0)) RoomSession::Ask(room_.guest_, [](GuestWorker& guest) { if (guest.Gate()) guest.Gate()->Forget(); }); // 再试一次时从头来
    Client()->Answer(agree);
    room_.Pump();
    Refresh();
}
void RoomMatches::Begin() { if (Client()) { Client()->Act(ActMatchMessage::Action::Start); room_.Pump(); } }
void RoomMatches::Stop() { if (Client()) { Client()->Act(ActMatchMessage::Action::Stop); room_.Pump(); } }

void RoomMatches::Placed(quint64 match, bool differs) {
    if (match != in_ || !Client()) return;
    Client()->Report(State::Ready, 100, differs);
    room_.Pump();
}
void RoomMatches::Cannot(quint64 match, const QString& why) {
    if (match != in_ || !Client()) return;
    Client()->Report(State::Unable, 0, false, why.toStdString());
    room_.Pump();
}

// ---- 走到哪一步了 ----
void RoomMatches::Refresh() {
    const auto& match = Current();
    if (in_ && (match.id != in_ || !match.Going())) {
        RoomSession::Ask(room_.guest_, [](GuestWorker& guest) { if (guest.Gate()) guest.Gate()->Forget(); });
        emit Ended(std::exchange(in_, 0));
    }
    if (!in_ && match.Going() && Agreed()) Enter();
    if (in_ && !entered_ && Client()->Go()) {
        entered_ = true;
        const auto go = *Client()->Go();
        if (go.port) DoorOpen(go.id, go.port);
        else RoomSession::Ask(room_.guest_, [go](GuestWorker& guest) { if (guest.Gate()) guest.Gate()->OpenDoor(go.id, go.key); });
    }
    emit Changed();
}

void RoomMatches::Enter() {
    const auto& match = Current();
    in_ = match.id;
    entered_ = false;
    percent_ = 0;
    if (match.stage != RoomMatch::Stage::Asking) return; // 开打以后才接上的：地图早就放好了
    if (match.map.sha256 == ownSha_) emit MapHere(in_, ownFile_);
    else if (room_.CurrentRole() != RoomSession::Role::Host) Fetch();
    else if (match.map.sha256 == hostSha_) emit MapHere(in_, hostFile_); // 不然等它收到，见 HostFile
}

void RoomMatches::Fetch() {
    life_.Run(this, [folder = Folder(), sha = Current().map.sha256](const KeepGoing&) {
        const bool here = MatchFiles::Here(folder, sha);
        MatchFiles::DropOthers(folder, sha);
        return here;
    }, [this, match = in_](std::shared_ptr<bool> here) {
        if (match != in_) return;
        const auto file = QString::fromStdWString(MatchFiles::FileOf(Folder(), Current().map.sha256).wstring());
        if (*here) { emit MapHere(in_, file); return; }
        // 多半和打开着的这张差不多，里面有的就不用传了。
        RoomSession::Ask(room_.guest_, [target = file + QStringLiteral(".part"), like = QString::fromStdWString(room_.project_.sourceArchivePath_.wstring())](GuestWorker& guest) {
            if (guest.Gate()) guest.Gate()->Fetch(target, like);
        });
    });
}

void RoomMatches::HostFile(const QString& file, const QString& sha256) {
    hostFile_ = file;
    hostSha_ = sha256.toStdString();
    if (in_ && Current().map.sha256 == hostSha_ && ownSha_ != hostSha_) emit MapHere(in_, hostFile_);
}
void RoomMatches::FileProgress(int percent) {
    const auto before = std::exchange(percent_, percent);
    if (in_ && percent / 10 != before / 10) { // 别人看个大概就够了
        Client()->Report(State::Fetching, static_cast<std::uint8_t>(percent));
        room_.Pump();
    }
    emit Changed();
}
void RoomMatches::FileHere(const QString& part) {
    if (!in_) return;
    const auto file = MatchFiles::FileOf(Folder(), Current().map.sha256);
    std::error_code error;
    std::filesystem::rename(std::filesystem::path(part.toStdWString()), file, error);
    if (error) Cannot(in_, tr("收来的地图放不进 Map 文件夹"));
    else emit MapHere(in_, QString::fromStdWString(file.wstring()));
}
void RoomMatches::FileFailed(const QString& reason) { if (in_) Cannot(in_, reason); }
void RoomMatches::DoorOpen(quint64 match, quint16 port) {
    if (match != in_ || !Client() || !Client()->Go()) return;
    const auto& go = *Client()->Go();
    if (port) emit MayEnter(match, Text(go.name), go.key, port);
    else Cannot(match, tr("本机开不了给游戏用的端口"));
}

} // namespace War3Map::QtCollab
