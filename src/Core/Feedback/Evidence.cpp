#include "War3MapCore/Feedback/Evidence.h"

#include "War3MapCore/Hash.h"
#include "War3MapCore/IO/FileBytes.h"

#include <algorithm>
#include <deque>
#include <mutex>
#include <set>

namespace War3Map::Feedback {
namespace {

constexpr std::size_t kMaxRecorded = 8;
constexpr std::uint64_t kMaxListingHashTotal = 64ull * 1024 * 1024;
constexpr std::size_t kMaxScannedEntries = 50000;

constexpr std::uint64_t kMaxHeldBytes = 64ull * 1024 * 1024;
constexpr std::int64_t kMaxHeldSeconds = 3600;

std::mutex& BoardLock() { static std::mutex lock; return lock; }
std::deque<EvidenceSet>& Board() { static std::deque<EvidenceSet> board; return board; }

std::uint64_t HeldBytes(const std::deque<EvidenceSet>& board) {
    std::uint64_t total = 0;
    for (const auto& set : board)
        for (const auto& source : set.sources) total += source.bytes.size();
    return total;
}

std::vector<std::string> SortedCodes(std::vector<std::string> codes) {
    std::sort(codes.begin(), codes.end());
    codes.erase(std::unique(codes.begin(), codes.end()), codes.end());
    return codes;
}

std::string LowerAscii(std::string text) {
    for (auto& c : text) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return text;
}

// 写进“未上传”清单的名字：不可用作附件名的字符换成 '?'，不把控制字符带进文本。
std::string Printable(std::string_view text) {
    std::string result;
    for (const auto c : text) {
        const auto u = static_cast<unsigned char>(c);
        result.push_back(u < 0x20 || u == 0x7f ? '?' : c);
    }
    return result.size() > 300 ? result.substr(0, 300) : result;
}

// 按 UTF-8 字符边界截取前 maxBytes 字节。
std::string Utf8Prefix(std::string_view text, std::size_t maxBytes) {
    if (text.size() <= maxBytes) return std::string(text);
    auto cut = maxBytes;
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) --cut;
    return std::string(text.substr(0, cut));
}

struct Collector {
    const EvidenceBudget& budget;
    std::vector<CollectedAttachment> out;
    std::set<std::string> names;
    std::uint64_t total = 0;
    std::vector<std::string> omitted;

    void Omit(std::string_view name, std::string_view reason) {
        if (omitted.size() < 2000) omitted.push_back(Printable(name) + "\t" + std::string(reason));
    }
    bool Room(std::string_view name, std::uint64_t size) {
        if (out.size() >= budget.maxFiles) { Omit(name, "文件数超过上限"); return false; }
        if (size > budget.maxFileBytes) { Omit(name, "单个文件超过上限（" + std::to_string(size) + " 字节）"); return false; }
        if (total + size > budget.maxTotalBytes) { Omit(name, "合计超过上限（" + std::to_string(size) + " 字节）"); return false; }
        return true;
    }
    void Add(std::string name, std::string_view role, std::vector<std::byte> content) {
        if (!ValidAttachmentName(name)) { Omit(name, "名字不能用作附件名"); return; }
        if (names.contains(name) || !Room(name, content.size())) return;
        auto sha = Sha256(content);
        if (!sha.Succeeded() || !sha.value) { Omit(name, "无法计算指纹"); return; }
        total += content.size();
        names.insert(name);
        out.push_back({{std::move(name), std::string(role), std::move(*sha.value), content.size()}, std::move(content)});
    }
    void AddFile(std::string name, std::string_view role, const std::filesystem::path& path, std::uint64_t limit) {
        std::error_code error;
        const auto size = std::filesystem::file_size(path, error);
        if (error) { Omit(name, "读不到文件"); return; }
        if (size > limit) { Omit(name, "单个文件超过上限（" + std::to_string(size) + " 字节）"); return; }
        if (!ValidAttachmentName(name)) { Omit(name, "名字不能用作附件名"); return; }
        if (names.contains(name) || !Room(name, size)) return;
        auto bytes = IO::ReadFileBytes(path, limit);
        if (!bytes.Succeeded() || !bytes.value) { Omit(name, "读不到文件"); return; }
        Add(std::move(name), role, std::move(*bytes.value));
    }
};

std::string Join(std::string_view prefix, std::string_view relative) {
    return prefix.empty() ? std::string(relative) : std::string(prefix) + "/" + std::string(relative);
}

// 有界遍历：不跟随符号链接，深度与条目数都有上限；结果按相对路径排序，输出稳定。
struct WalkEntry { std::string relative; std::filesystem::path path; std::uint64_t size = 0; };
std::vector<WalkEntry> Walk(const std::filesystem::path& root, std::uint32_t maxDepth, bool& truncated) {
    std::vector<WalkEntry> entries;
    truncated = false;
    std::error_code error;
    std::filesystem::recursive_directory_iterator it(root, std::filesystem::directory_options::skip_permission_denied, error), end;
    std::size_t scanned = 0;
    for (; !error && it != end; it.increment(error)) {
        if (++scanned > kMaxScannedEntries) { truncated = true; break; }
        std::error_code status;
        if (it->is_symlink(status)) { if (it->is_directory(status)) it.disable_recursion_pending(); continue; }
        if (it->is_directory(status)) {
            if (static_cast<std::uint32_t>(it.depth()) + 1 >= maxDepth) it.disable_recursion_pending();
            continue;
        }
        if (!it->is_regular_file(status)) continue;
        const auto size = it->file_size(status);
        if (status) continue;
        entries.push_back({IO::GenericPathUtf8(it->path().lexically_relative(root)), it->path(), size});
    }
    std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.relative < b.relative; });
    return entries;
}

bool ExtensionAllowed(const std::filesystem::path& path, const std::vector<std::string>& extensions) {
    if (extensions.empty()) return true;
    const auto extension = LowerAscii(IO::GenericPathUtf8(path.extension()));
    return std::find(extensions.begin(), extensions.end(), extension) != extensions.end();
}

std::vector<std::byte> Bytes(std::string_view text) {
    std::vector<std::byte> bytes(text.size());
    std::transform(text.begin(), text.end(), bytes.begin(), [](char c) { return static_cast<std::byte>(c); });
    return bytes;
}

std::string Listing(const EvidenceSource& source, const EvidenceBudget& budget) {
    bool truncated = false;
    auto entries = Walk(source.path, source.maxDepth, truncated);
    std::string text = "# Audastra 目录清单 v1：相对路径\t字节数\tSHA-256（只给不超过 "
        + std::to_string(budget.maxListingHashBytes) + " 字节的文件计算）\n";
    if (truncated || entries.size() > budget.maxListingEntries) text += "# 条目过多，只列出前 " + std::to_string(budget.maxListingEntries) + " 项\n";
    if (entries.size() > budget.maxListingEntries) entries.resize(budget.maxListingEntries);
    std::uint64_t hashed = 0;
    for (const auto& entry : entries) {
        // 地图文件名可能是作者的私有名字，清单里不列地图本身。
        const auto extension = LowerAscii(IO::GenericPathUtf8(entry.path.extension()));
        if (extension == ".w3x" || extension == ".w3m" || extension == ".w3n") continue;
        std::string sha = "-";
        if (entry.size <= budget.maxListingHashBytes && hashed + entry.size <= kMaxListingHashTotal) {
            if (auto hash = Sha256File(entry.path); hash.Succeeded() && hash.value) { sha = *hash.value; hashed += entry.size; }
        }
        text += Printable(entry.relative) + "\t" + std::to_string(entry.size) + "\t" + sha + "\n";
    }
    if (entries.empty()) text += "# 目录不存在、为空或读不了\n";
    return text;
}

} // namespace

void RecordFailureEvidence(std::vector<std::string> errorCodes, std::vector<EvidenceSource> sources, std::int64_t nowUnixSeconds,
    std::vector<std::string> messages) {
    if (errorCodes.empty() || sources.empty()) return;
    auto codes = SortedCodes(std::move(errorCodes));
    // 只留正文开头（够匹配、不囤长文本）；太短的不用来匹配，免得误配到别的报错。
    std::vector<std::string> keys;
    for (auto& message : messages) {
        auto key = Utf8Prefix(message, 120);
        if (key.size() >= 12) keys.push_back(std::move(key));
    }
    std::scoped_lock lock(BoardLock());
    auto& board = Board();
    board.erase(std::remove_if(board.begin(), board.end(), [&](const EvidenceSet& set) { return set.errorCodes == codes; }), board.end());
    // 过期的现场不会再被报错窗口取用，登记时顺手丢掉。
    board.erase(std::remove_if(board.begin(), board.end(), [&](const EvidenceSet& set) {
        return nowUnixSeconds - set.recordedUnixSeconds > kMaxHeldSeconds || nowUnixSeconds < set.recordedUnixSeconds; }), board.end());
    board.push_back({std::move(codes), std::move(keys), nowUnixSeconds, std::move(sources)});
    while (board.size() > kMaxRecorded) board.pop_front();
    // 内存里暂存的字节（如主脚本）合计有上限：连续失败时只留最近的。
    while (board.size() > 1 && HeldBytes(board) > kMaxHeldBytes) board.pop_front();
}

std::optional<EvidenceSet> FindFailureEvidence(std::span<const std::string> errorCodes, std::int64_t nowUnixSeconds, bool take,
    std::int64_t maxAgeSeconds, std::string_view dialogText) {
    std::scoped_lock lock(BoardLock());
    auto& board = Board();
    for (auto it = board.rbegin(); it != board.rend(); ++it) {
        if (nowUnixSeconds - it->recordedUnixSeconds > maxAgeSeconds || nowUnixSeconds < it->recordedUnixSeconds) continue;
        const bool matches = std::any_of(errorCodes.begin(), errorCodes.end(), [&](const std::string& code) {
            return std::binary_search(it->errorCodes.begin(), it->errorCodes.end(), code); })
            || (!dialogText.empty() && std::any_of(it->messages.begin(), it->messages.end(), [&](const std::string& key) {
                return dialogText.find(key) != std::string_view::npos; }));
        if (!matches) continue;
        if (!take) return *it;
        auto found = std::move(*it);
        board.erase(std::next(it).base());
        return found;
    }
    return std::nullopt;
}

void ClearFailureEvidence() {
    std::scoped_lock lock(BoardLock());
    Board().clear();
}

std::vector<std::string> EvidenceRoles(const EvidenceSet& set) {
    std::vector<std::string> roles;
    for (const auto& source : set.sources)
        if (std::find(roles.begin(), roles.end(), source.role) == roles.end()) roles.push_back(source.role);
    return roles;
}

std::vector<CollectedAttachment> CollectEvidence(const EvidenceSet& set, const EvidenceBudget& budget) {
    Collector collector{budget};
    for (const auto& source : set.sources) {
        if (!ValidAttachmentRole(source.role)) { collector.Omit(source.name, "类别名无效"); continue; }
        switch (source.kind) {
        case EvidenceKind::Bytes:
            collector.Add(source.name, source.role, source.bytes);
            break;
        case EvidenceKind::File:
            collector.AddFile(source.name, source.role, source.path, budget.maxFileBytes);
            break;
        case EvidenceKind::Tree: {
            bool truncated = false;
            const auto limit = source.maxFileBytes ? (std::min)(source.maxFileBytes, budget.maxFileBytes) : budget.maxTreeFileBytes;
            for (const auto& entry : Walk(source.path, source.maxDepth, truncated)) {
                if (!ExtensionAllowed(entry.path, source.extensions)) continue;
                collector.AddFile(Join(source.name, entry.relative), source.role, entry.path, limit);
            }
            if (truncated) collector.Omit(source.name, "目录条目过多，只看了前一部分");
            break;
        }
        case EvidenceKind::Listing:
            collector.Add(source.name, source.role, Bytes(Listing(source, budget)));
            break;
        }
    }
    if (!collector.omitted.empty()) {
        std::string text = "# 以下现场文件没有上传：名字\t原因\n";
        for (const auto& line : collector.omitted) text += line + "\n";
        auto content = Bytes(text);
        if (auto sha = Sha256(content); sha.Succeeded() && sha.value)
            collector.out.push_back({{"evidence-omitted.txt", "evidence-omitted", std::move(*sha.value), content.size()}, std::move(content)});
    }
    return std::move(collector.out);
}

} // namespace War3Map::Feedback
