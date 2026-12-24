#include "MatchDesk.h"

#include "MatchFiles.h"

namespace War3Map::QtCollab {
using namespace Collab;
namespace {
constexpr int kTallyMs = 1000; // 走了几步、比对了几步，隔这么久说一次

[[nodiscard]] std::string Reason(const std::vector<Diagnostic>& diagnostics) { return diagnostics.empty() ? std::string() : diagnostics.front().message; }
} // namespace

MatchDesk::MatchDesk(RoomMatchHost& rules, std::filesystem::path folder, std::function<void()> pump, QObject* parent)
    : QObject(parent), rules_(rules), folder_(std::move(folder)), pump_(std::move(pump)) {
    connect(&tally_, &QTimer::timeout, this, [this] { TakeNews(match_); });
}

void MatchDesk::Serve(const std::filesystem::path& like) {
    const auto& match = rules_.Current();
    if (std::exchange(seen_, match.id) != match.id && match.map.sha256 == ownSha_) rules_.HaveFile(ownSha_, ownFile_);
    if (const auto wanted = rules_.TakeFetch()) Fetch(wanted, like);
    Write();
    if (server_ && (!rules_.Playing() || match.id != match_)) { tally_.stop(); server_.reset(); }
    if (auto opening = rules_.TakeOpening()) Open(std::move(*opening));
    const bool start = rules_.TakeStart();
    if (start && server_) server_->Start();
    for (auto& words : rules_.TakeWords()) if (server_) server_->FromMember(words.member, std::move(words.bytes));
}

void MatchDesk::OwnFile(std::string sha256, std::filesystem::path file) {
    ownSha_ = std::move(sha256);
    ownFile_ = std::move(file);
    seen_ = 0;
    pump_();
}

// ---- 地图 ----
void MatchDesk::Fetch(const Signature& wanted, const std::filesystem::path& like) {
    if (assembly_ && assembly_->Signature().sha256 == wanted->sha256) { rules_.Ask(assembly_->Missing()); return; } // 他换过连接，接着要
    if (preparing_ == wanted->sha256) return;
    preparing_ = wanted->sha256;
    assembly_.reset();
    struct Made { bool here = false; std::optional<FileAssembly> assembly; std::string reason; };
    life_.Run(this, [wanted, like, folder = folder_](const KeepGoing& keepGoing) {
        Made made;
        made.here = MatchFiles::Here(folder, wanted->sha256); // 上次测试的就是这一份
        MatchFiles::DropOthers(folder, wanted->sha256);
        if (made.here) return made;
        auto part = MatchFiles::FileOf(folder, wanted->sha256);
        part += ".part";
        auto started = FileAssembly::Start(part, *wanted, like, keepGoing);
        if (started.Succeeded()) made.assembly = std::move(*started.value); else made.reason = Reason(started.diagnostics);
        return made;
    }, [this, sha = wanted->sha256](std::shared_ptr<Made> made) {
        if (preparing_ != sha) return; // 又换了一局
        preparing_.clear();
        if (made->here) Here(sha);
        else if (!made->assembly) rules_.NoFile(sha, "房主那边放不下测试地图：" + made->reason);
        else {
            assembly_ = std::move(made->assembly);
            if (assembly_->Complete()) Finish(); else rules_.Ask(assembly_->Missing());
        }
        pump_();
    });
}

void MatchDesk::Write() {
    auto blocks = rules_.TakeBlocks();
    if (!assembly_ || blocks.empty()) return;
    const auto sha = assembly_->Signature().sha256;
    for (const auto& block : blocks) {
        if (block.sha256 != sha) continue;
        const auto written = assembly_->Write(block.block, block.bytes);
        if (written.Succeeded()) continue;
        assembly_.reset();
        rules_.NoFile(sha, "房主那边收不下测试地图：" + Reason(written.diagnostics));
        return;
    }
    if (assembly_->Complete()) Finish();
}

void MatchDesk::Finish() { // 几百 MB 的要核对一两秒
    auto assembly = std::make_shared<FileAssembly>(std::move(*assembly_));
    assembly_.reset();
    const auto sha = assembly->Signature().sha256;
    preparing_ = sha;
    life_.Run(this, [assembly, file = MatchFiles::FileOf(folder_, sha)](const KeepGoing&) {
        const auto finished = assembly->Finish();
        if (!finished.Succeeded()) return Reason(finished.diagnostics);
        std::error_code error;
        std::filesystem::rename(assembly->Target(), file, error);
        return error ? std::string("文件改不了名字") : std::string();
    }, [this, sha](std::shared_ptr<std::string> reason) {
        if (preparing_ != sha) return;
        preparing_.clear();
        if (reason->empty()) Here(sha); else rules_.NoFile(sha, "房主那边收不下测试地图：" + *reason);
        pump_();
    });
}

void MatchDesk::Here(const std::string& sha256) {
    const auto file = MatchFiles::FileOf(folder_, sha256);
    rules_.HaveFile(sha256, file);
    emit FileHere(QString::fromStdWString(file.wstring()), QString::fromStdString(sha256));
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
