#include "MatchDesk.h"

#include <QScopedValueRollback>

namespace War3Map::QtCollab {
using namespace Collab;
namespace {
constexpr int kTallyMs = 1000; // 走了几步、比对了几步，隔这么久说一次

[[nodiscard]] std::string Reason(const std::vector<Diagnostic>& diagnostics) { return diagnostics.empty() ? std::string() : diagnostics.front().message; }
} // namespace

MatchDesk::MatchDesk(RoomMatchHost& rules, std::filesystem::path folder, std::function<void()> pump)
    : rules_(rules), folder_(std::move(folder)), pump_(std::move(pump)) {
    connect(&tally_, &QTimer::timeout, this, [this] { TakeNews(match_); });
    // 换了一局、不再等人回答了，收地图的事也就停了（见 Serve），所以这里听到的都是现在这一局的。
    const auto told = [this] { if (!serving_) pump_(); };
    connect(&intake_, &MatchIntake::Missing, this, [this, told](const std::vector<BlockRange>& ranges) { rules_.Ask(ranges); told(); });
    connect(&intake_, &MatchIntake::Here, this, [this, told](const QString& file) {
        rules_.HaveFile(rules_.Current().map.sha256, std::filesystem::path(file.toStdWString()));
        emit FileHere(rules_.Current().id, file);
        told();
    });
    connect(&intake_, &MatchIntake::Failed, this, [this, told](const QString& reason) {
        rules_.NoFile(rules_.Current().map.sha256, "房主那边收不下测试地图：" + reason.toStdString());
        told();
    });
}

void MatchDesk::Serve(const std::filesystem::path& like) {
    const QScopedValueRollback serving(serving_, true);
    const auto& match = rules_.Current();
    const bool fresh = std::exchange(seen_, match.id) != match.id;
    if (fresh || match.stage != RoomMatch::Stage::Asking) intake_.Stop();
    if (const auto wanted = rules_.TakeFetch()) intake_.Start(match.map, {folder_, like}, *wanted);
    else if (fresh && rules_.StartedHere()) {
        if (match.map.sha256 == ownSha_) rules_.HaveFile(ownSha_, ownFile_); else rules_.NoFile(match.map.sha256, "测试地图找不到了");
    }
    for (const auto& block : rules_.TakeBlocks()) intake_.Write(block.sha256, block.block, block.bytes);
    if (server_ && (!rules_.Playing() || match.id != match_)) { tally_.stop(); server_.reset(); }
    if (auto opening = rules_.TakeOpening()) Open(std::move(*opening));
    const bool start = rules_.TakeStart(), goOn = rules_.TakeGoOn();
    if (server_ && start) server_->Start();
    if (server_ && goOn) server_->GoOn();
    for (auto& words : rules_.TakeWords()) if (server_) server_->FromMember(words.member, std::move(words.bytes));
}

void MatchDesk::OwnFile(std::string sha256, std::filesystem::path file) {
    ownSha_ = std::move(sha256);
    ownFile_ = std::move(file);
}

// ---- 主机 ----
void MatchDesk::Open(RoomMatchHost::Opening opening) {
    match_ = opening.id;
    Match::MatchServer::Setup setup;
    setup.game = std::move(opening.game);
    setup.members = std::move(opening.members);
    // 主机在自己的线程里说话，排着队交回来；那时这一局已经完了的，规则那边不理。
    setup.changed = [this, match = match_] { QMetaObject::invokeMethod(this, [this, match] { TakeNews(match); }, Qt::QueuedConnection); };
    setup.toMember = [this, match = match_](RoomMatchHost::Member member, std::string bytes) {
        QMetaObject::invokeMethod(this, [this, match, member, bytes = std::move(bytes)] { rules_.Said(match, member, bytes); pump_(); }, Qt::QueuedConnection);
    };
    auto server = Match::MatchServer::Open(std::move(setup));
    if (!server.Succeeded()) { rules_.Failed(match_, "房主那边开不了主机：" + Reason(server.diagnostics)); return; }
    server_ = std::move(*server.value);
    rules_.Opened(match_, server_->Port());
    tally_.start(kTallyMs);
}

void MatchDesk::TakeNews(std::uint64_t match) {
    if (!server_ || match != match_) return;
    rules_.Told(match, server_->TakeNews(), server_->Count());
    pump_();
}

} // namespace War3Map::QtCollab
