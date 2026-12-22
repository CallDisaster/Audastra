#include "LineMerge.h"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace War3Map::Collab::Detail {
namespace {
constexpr std::size_t kNone = SIZE_MAX;
constexpr int kMaximumDistance = 2000;
constexpr std::size_t kMaximumLines = 200'000;
using Lines = std::vector<std::string_view>;

Lines Split(std::string_view text) { // 行尾符留在行里
    Lines lines;
    while (!text.empty()) {
        const auto end = text.find('\n');
        const auto size = end == std::string_view::npos ? text.size() : end + 1;
        lines.push_back(text.substr(0, size));
        text.remove_prefix(size);
    }
    return lines;
}

// Myers 最短编辑：结果[i] 是 a 的第 i 行在 b 里对应的行号。
std::optional<std::vector<std::size_t>> Match(const Lines& a, const Lines& b) {
    std::vector<std::size_t> match(a.size(), kNone);
    std::size_t head = 0, tail = 0;
    while (head < a.size() && head < b.size() && a[head] == b[head]) { match[head] = head; ++head; }
    while (tail < a.size() - head && tail < b.size() - head && a[a.size() - 1 - tail] == b[b.size() - 1 - tail]) {
        match[a.size() - 1 - tail] = b.size() - 1 - tail;
        ++tail;
    }
    const int n = static_cast<int>(a.size() - head - tail), m = static_cast<int>(b.size() - head - tail);
    if (n == 0 || m == 0) return match;
    const int limit = (std::min)(kMaximumDistance, n + m);
    std::vector<int> reach(static_cast<std::size_t>(2 * limit + 3), 0);
    const auto at = [&](std::vector<int>& row, int k) -> int& { return row[static_cast<std::size_t>(k + limit + 1)]; };
    std::vector<std::vector<int>> trace;
    int distance = -1;
    for (int d = 0; d <= limit && distance < 0; ++d) {
        for (int k = -d; k <= d; k += 2) {
            int x = k == -d || (k != d && at(reach, k - 1) < at(reach, k + 1)) ? at(reach, k + 1) : at(reach, k - 1) + 1;
            int y = x - k;
            while (x < n && y < m && a[head + static_cast<std::size_t>(x)] == b[head + static_cast<std::size_t>(y)]) { ++x; ++y; }
            at(reach, k) = x;
            if (x >= n && y >= m) { distance = d; break; }
        }
        trace.emplace_back(reach.begin() + (limit + 1 - d), reach.begin() + (limit + 1 + d) + 1); // 只留 -d..d
    }
    if (distance < 0) return std::nullopt;
    int x = n, y = m;
    for (int d = distance; d > 0; --d) {
        const auto& row = trace[static_cast<std::size_t>(d - 1)]; // 上一步结束时的 -(d-1)..(d-1)
        const auto old = [&](int k) { return row[static_cast<std::size_t>(k + d - 1)]; };
        const int k = x - y;
        const int previous = k == -d || (k != d && old(k - 1) < old(k + 1)) ? k + 1 : k - 1;
        const int px = old(previous), py = px - previous;
        while (x > px && y > py) {
            --x; --y;
            match[head + static_cast<std::size_t>(x)] = head + static_cast<std::size_t>(y);
        }
        x = px; y = py;
    }
    while (x > 0 && y > 0) { --x; --y; match[head + static_cast<std::size_t>(x)] = head + static_cast<std::size_t>(y); }
    return match;
}

bool SameLines(const Lines& a, std::size_t from, std::size_t to, const Lines& b, std::size_t bFrom, std::size_t bTo) {
    return std::equal(a.begin() + static_cast<std::ptrdiff_t>(from), a.begin() + static_cast<std::ptrdiff_t>(to),
        b.begin() + static_cast<std::ptrdiff_t>(bFrom), b.begin() + static_cast<std::ptrdiff_t>(bTo));
}
void Append(std::string& out, const Lines& lines, std::size_t from, std::size_t to) {
    for (; from < to; ++from) {
        if (!out.empty() && out.back() != '\n') out += '\n'; // 原来的最后一行没有换行符，后面又接了新行
        out.append(lines[from]);
    }
}
} // namespace

std::optional<MergedText> MergeLines(std::string_view baseText, std::string_view theirsText, std::string_view mineText) {
    const auto base = Split(baseText), theirs = Split(theirsText), mine = Split(mineText);
    if (base.size() + theirs.size() + mine.size() > kMaximumLines) return std::nullopt;
    const auto toTheirs = Match(base, theirs), toMine = Match(base, mine);
    if (!toTheirs || !toMine) return std::nullopt;
    MergedText result;
    std::size_t b = 0, t = 0, m = 0;
    while (true) {
        std::size_t next = b;
        while (next < base.size() && ((*toTheirs)[next] == kNone || (*toMine)[next] == kNone)) ++next;
        const bool end = next == base.size();
        const std::size_t tEnd = end ? theirs.size() : (*toTheirs)[next], mEnd = end ? mine.size() : (*toMine)[next];
        const bool theirsSame = SameLines(base, b, next, theirs, t, tEnd), mineSame = SameLines(base, b, next, mine, m, mEnd);
        if (theirsSame && !mineSame) {
            Append(result.text, mine, m, mEnd);
        } else {
            if (!theirsSame && !mineSame && !SameLines(theirs, t, tEnd, mine, m, mEnd)) {
                result.conflict = true;
                Append(result.mineLost, mine, m, mEnd);
                Append(result.theirsKept, theirs, t, tEnd);
            }
            Append(result.text, theirs, t, tEnd);
        }
        if (end) return result;
        Append(result.text, theirs, tEnd, tEnd + 1);
        b = next + 1; t = tEnd + 1; m = mEnd + 1;
    }
}

} // namespace War3Map::Collab::Detail
