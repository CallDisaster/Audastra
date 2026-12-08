#include "Fixtures.h"

#include "War3MapCore/Feedback/Evidence.h"
#include "War3MapCore/IO/FileBytes.h"

#include <nlohmann/json.hpp>

#include <iostream>

using namespace War3Map;
using namespace War3Map::Feedback;
using namespace FeedbackFixtures;

namespace {

std::vector<std::byte> Bytes(std::string_view text) {
    std::vector<std::byte> bytes(text.size());
    std::transform(text.begin(), text.end(), bytes.begin(), [](char c) { return static_cast<std::byte>(c); });
    return bytes;
}
std::string Text(const std::vector<std::byte>& bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}
const CollectedAttachment* Named(const std::vector<CollectedAttachment>& list, std::string_view name) {
    for (const auto& item : list) if (item.ref.name == name) return &item;
    return nullptr;
}

void Names() {
    for (const auto* name : {"script/4_template.j", "ui/ydtrigger/action.txt", "ui/中文/条件.txt", "a"})
        Require(ValidAttachmentName(name), "ordinary relative attachment names are accepted");
    for (const auto* name : {"", "/abs.j", "a//b", "a/./b", "../x", "a/..", "C:/x", "a\\b", "a/b?", "a/b\x01"})
        Require(!ValidAttachmentName(name), "absolute, empty, dot, drive and control-character names are refused");
    Require(!ValidAttachmentName(std::string(241, 'a')), "names longer than 240 bytes are refused");
    Require(!ValidAttachmentName("\xC0\x80"), "invalid UTF-8 is refused");
    Require(ValidAttachmentRole("script-stage") && !ValidAttachmentRole("Script") && !ValidAttachmentRole(""), "role charset");
}

void Board() {
    ClearFailureEvidence();
    RecordFailureEvidence({"REPACK_SCRIPT_REJECTED", "TEMPLATE_LUA_ERROR"},
        {{EvidenceKind::Bytes, "main-script", "map/war3map.j", {}, Bytes("x")}}, 1000);
    const std::vector<std::string> other{"MAP_TEST_RUNTIME_MISSING"};
    Require(!FindFailureEvidence(other, 1001, false), "unrelated codes find nothing");
    const std::vector<std::string> codes{"TEMPLATE_LUA_ERROR"};
    Require(!FindFailureEvidence(codes, 1000 + 901, false), "evidence older than the window is not used");
    Require(FindFailureEvidence(codes, 1001, false).has_value(), "peek keeps the evidence");
    const auto taken = FindFailureEvidence(codes, 1002, true);
    Require(taken && EvidenceRoles(*taken) == std::vector<std::string>{"main-script"}, "take returns the recorded set");
    Require(!FindFailureEvidence(codes, 1003, false), "taken evidence is gone");
    for (int i = 0; i < 12; ++i)
        RecordFailureEvidence({"CODE_" + std::to_string(i)}, {{EvidenceKind::Bytes, "main-script", "m.j", {}, Bytes("y")}}, 2000 + i);
    const std::vector<std::string> oldest{"CODE_0"}, newest{"CODE_11"};
    Require(!FindFailureEvidence(oldest, 2020, false) && FindFailureEvidence(newest, 2020, false), "only the latest eight are kept");
    ClearFailureEvidence();
    // 弹窗只显示正文时按诊断正文开头匹配；太短的正文不用来匹配。
    RecordFailureEvidence({"MAP_TEST_RUNTIME_MISSING"}, {{EvidenceKind::Bytes, "runtime-listing", "ydwe-files.txt", {}, Bytes("z")}},
        3000, {"YDWE / 运行时目录缺少 3 个文件（或不是普通文件、经重解析目录）：bin/ydbase.dll", "短"});
    const std::vector<std::string> none;
    Require(FindFailureEvidence(none, 3001, false, 900,
        "地图测试未启动\nYDWE / 运行时目录缺少 3 个文件（或不是普通文件、经重解析目录）：bin/ydbase.dll\n原图和当前编辑均保留。").has_value(),
        "dialog text containing the recorded message finds the evidence");
    Require(!FindFailureEvidence(none, 3001, false, 900, "短"), "short messages are not used for matching");
    Require(!FindFailureEvidence(none, 3001, false, 900, "别的错误"), "unrelated dialog text finds nothing");
    ClearFailureEvidence();
    // 暂存字节合计超过上限时只留最近的；一小时前的现场在登记时丢掉。
    RecordFailureEvidence({"BIG_A"}, {{EvidenceKind::Bytes, "main-script", "a.j", {}, std::vector<std::byte>(40u << 20)}}, 4000);
    RecordFailureEvidence({"BIG_B"}, {{EvidenceKind::Bytes, "main-script", "b.j", {}, std::vector<std::byte>(40u << 20)}}, 4001);
    const std::vector<std::string> bigA{"BIG_A"}, bigB{"BIG_B"};
    Require(!FindFailureEvidence(bigA, 4002, false) && FindFailureEvidence(bigB, 4002, false).has_value(),
        "held bytes are capped and the newest set is kept");
    RecordFailureEvidence({"LATE"}, {{EvidenceKind::Bytes, "main-script", "c.j", {}, Bytes("c")}}, 4001 + 3601);
    Require(!FindFailureEvidence(bigB, 4001 + 3601, false, 100000), "evidence older than an hour is dropped when recording");
    ClearFailureEvidence();
}

void Collect() {
    Temp temp;
    const auto stages = temp.Path() / L"stages";
    const auto ui = temp.Path() / L"ui";
    std::filesystem::create_directories(stages);
    std::filesystem::create_directories(ui / L"ydtrigger");
    std::filesystem::create_directories(ui / L"deep" / L"a" / L"b" / L"c");
    Write(stages / L"1_war3map.j", "function main takes nothing returns nothing\nendfunction\n");
    Write(stages / L"4_template.j", "<? XG.damplus = 1 ?>\n");
    Write(ui / L"config", "ydtrigger\n");
    Write(ui / L"ydtrigger" / L"action.txt", "[A]\n");
    Write(ui / L"ydtrigger" / L"icon.blp", "BLP1");
    Write(ui / L"deep" / L"a" / L"b" / L"c" / L"far.txt", "far\n");
    Write(ui / L"big.txt", std::string(5000, 'b'));
    EvidenceSet set;
    set.errorCodes = {"REPACK_SCRIPT_REJECTED"};
    set.sources.push_back({EvidenceKind::Tree, "script-stage", "script", stages, {}, {}, 2});
    set.sources.push_back({EvidenceKind::Tree, "ui-library", "ui", ui, {}, {".txt", ""}, 3});
    set.sources.push_back({EvidenceKind::Listing, "ui-listing", "ui-files.txt", ui, {}, {}, 8});
    set.sources.push_back({EvidenceKind::Bytes, "main-script", "map/war3map.j", {}, Bytes("main\n")});
    EvidenceBudget budget;
    budget.maxTreeFileBytes = 4096;
    const auto collected = CollectEvidence(set, budget);
    const auto* first = Named(collected, "script/1_war3map.j");
    Require(first && first->ref.role == "script-stage" && Text(first->content).starts_with("function main")
        && first->ref.bytes == first->content.size() && first->ref.sha256 == *Sha256(first->content).value,
        "stage files are collected with their size and fingerprint");
    Require(Named(collected, "script/4_template.j") && Named(collected, "ui/config") && Named(collected, "ui/ydtrigger/action.txt"),
        "tree collects matching extensions including files without one");
    Require(!Named(collected, "ui/ydtrigger/icon.blp"), "tree skips extensions that were not asked for");
    Require(!Named(collected, "ui/deep/a/b/c/far.txt"), "tree stays within its depth");
    Require(!Named(collected, "ui/big.txt"), "files over the tree limit are not uploaded");
    const auto* omitted = Named(collected, "evidence-omitted.txt");
    Require(omitted && Text(omitted->content).find("ui/big.txt") != std::string::npos, "skipped files are named in the omitted list");
    const auto* listing = Named(collected, "ui-files.txt");
    Require(listing && Text(listing->content).find("ydtrigger/action.txt\t4\t") != std::string::npos
        && Text(listing->content).find("deep/a/b/c/far.txt") != std::string::npos, "listing shows relative paths and sizes");
    const auto root = IO::GenericPathUtf8(temp.Path());
    for (const auto& item : collected) {
        Require(Text(item.content).find(root) == std::string::npos || item.ref.role == "script-stage",
            "listings and names never contain the local absolute root");
        Require(item.ref.name.find(':') == std::string::npos, "names are relative");
    }
    Require(Named(collected, "map/war3map.j") != nullptr, "in-memory bytes are collected");

    EvidenceBudget tight;
    tight.maxTotalBytes = 60;
    const auto limited = CollectEvidence(set, tight);
    std::uint64_t total = 0;
    for (const auto& item : limited) if (item.ref.role != "evidence-omitted") total += item.ref.bytes;
    Require(total <= 60 && Named(limited, "evidence-omitted.txt"), "the total budget holds and the rest is listed as omitted");
}

void ReportRoundTrip() {
    DraftInput draft;
    draft.source = ReportSource::User;
    draft.kind = ReportKind::Problem;
    draft.application.version = "0.5.15";
    draft.errorCode = "REPACK_SCRIPT_REJECTED";
    draft.callSite = "地图保存结果";
    draft.diagnostic = "失败";
    const std::string sha(64, 'a');
    draft.attachments = {{"script/4_template.j", "script-stage", sha, 10}};
    const auto clean = CleanDraft(draft);
    Require(clean.Succeeded() && clean.value->attachments == draft.attachments, "user reports keep the attachment list");
    Require(ValidateCleanReport(*clean.value).Succeeded(), "a cleaned report with attachments validates");
    auto agent = draft;
    agent.source = ReportSource::Agent;
    agent.agentIssue = AgentIssue::InternalToolError;
    Require(!CleanDraft(agent).Succeeded(), "agent reports cannot carry attachments");
    auto badName = draft;
    badName.attachments[0].name = "C:/Users/x/map.j";
    Require(!CleanDraft(badName).Succeeded(), "absolute names are refused");
    auto upper = draft;
    upper.attachments[0].sha256 = std::string(64, 'A');
    Require(!CleanDraft(upper).Succeeded(), "fingerprints must be lowercase hex");
    auto duplicate = draft;
    duplicate.attachments.push_back(draft.attachments[0]);
    Require(!CleanDraft(duplicate).Succeeded(), "duplicate names are refused");

    Temp temp;
    auto queue = Take(FeedbackQueue::Open(temp.Path() / L"queue"), "open queue");
    const auto drafted = Take(queue->Draft(draft, 5000), "draft with attachments");
    const auto preview = Take(queue->GetPreview(drafted.entry.id), "preview with attachments");
    Require(preview.delivery.attachments == draft.attachments, "delivery carries the attachment list");
    const auto json = nlohmann::json::parse(preview.delivery.reportJson);
    Require(json.at("attachments").size() == 1 && json.at("attachments")[0].at("sha256") == sha, "report json lists attachments");
    queue.reset();
    auto reopened = Take(FeedbackQueue::Open(temp.Path() / L"queue"), "reopen queue with attachments");
    const auto again = Take(reopened->GetPreview(drafted.entry.id), "persisted preview");
    Require(again.delivery.attachments == draft.attachments, "attachments survive the persisted queue");
    auto plain = draft;
    plain.attachments.clear();
    plain.errorCode = "OTHER_CODE";
    const auto plainDraft = Take(reopened->Draft(plain, 5001), "draft without attachments");
    const auto plainJson = nlohmann::json::parse(Take(reopened->GetPreview(plainDraft.entry.id), "plain preview").delivery.reportJson);
    Require(!plainJson.contains("attachments"), "reports without attachments keep the old shape");
}

} // namespace

int main() {
    try {
        Names();
        Board();
        Collect();
        ReportRoundTrip();
        std::cout << "feedback evidence checks=" << checks << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "feedback evidence failure: " << error.what() << '\n';
        return 1;
    }
}
