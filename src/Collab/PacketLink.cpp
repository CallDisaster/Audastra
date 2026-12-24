#include "War3MapCore/Collab/PacketLink.h"

#include "PacketPace.h"
#include "War3MapCore/Collab/ItemBytes.h"

#include <sodium.h>

#include <algorithm>
#include <deque>
#include <map>
#include <utility>

namespace War3Map::Collab {
namespace {
using Time = PacketLink::Time;
constexpr std::uint8_t kSealed = 0xA3; // 首字节：握过手以后的包。后面是 8 字节连接编号、6 字节包编号、密文
constexpr std::size_t kHeader = 15, kTag = crypto_aead_chacha20poly1305_ietf_ABYTES;
constexpr std::size_t kBody = PacketLink::kPacketBytes - kHeader - kTag;
constexpr std::size_t kSmallLatest = 900;      // 更大的放不进一个包，改从 Talk 走
constexpr Time kMs = 1000;
constexpr Time kAckDelay = 20 * kMs;           // 收到一个包，最多拖这么久才确认
constexpr Time kLongestProbe = 1000 * kMs;     // 一直没有回音时，至少每秒试一次
constexpr Time kIdle = 5000 * kMs;             // 没话说时隔这么久打个招呼，路由器给开的口子才不会关
constexpr std::size_t kGotRanges = 64, kToldRanges = 32;
constexpr std::uint64_t kEchoBytes = 6 * 1024; // 没确认的小消息不超过这么多时，才提前再发一份

enum Frame : std::uint8_t { kAck = 1, kTalk = 2, kBulk = 3, kLatest = 4, kAsk = 5, kBye = 6, kGame = 7 };
enum MessageFlag : std::uint8_t { kPacked = 1, kOnlyLatest = 2 };
constexpr std::size_t kLanes = 3, kNoLane = kLanes;
// 这种内容属于哪条通道，次序同 PacketLink::Lane。
constexpr std::size_t LaneOf(std::uint8_t kind) { return kind == kTalk ? 0 : kind == kBulk ? 1 : kind == kGame ? 2 : kNoLane; }

unsigned char* Bytes(std::string& text) { return reinterpret_cast<unsigned char*>(text.data()); }
const unsigned char* Bytes(std::string_view text) { return reinterpret_cast<const unsigned char*>(text.data()); }
void PutNumber(std::string& out, std::uint64_t value, int bytes) { for (int i = 0; i < bytes; ++i) out.push_back(static_cast<char>(value >> (8 * i))); }
std::uint64_t GetNumber(std::string_view in, int bytes) {
    std::uint64_t value = 0;
    for (int i = 0; i < bytes; ++i) value |= static_cast<std::uint64_t>(static_cast<unsigned char>(in[static_cast<std::size_t>(i)])) << (8 * i);
    return value;
}
std::array<unsigned char, crypto_aead_chacha20poly1305_ietf_NPUBBYTES> Nonce(std::uint64_t number) {
    std::array<unsigned char, crypto_aead_chacha20poly1305_ietf_NPUBBYTES> nonce{};
    for (std::size_t i = 0; i < 8; ++i) nonce[4 + i] = static_cast<unsigned char>(number >> (8 * i));
    return nonce;
}

// 互不相连的区间 [first, last)。
class Ranges {
public:
    [[nodiscard]] bool Empty() const { return at_.empty(); }
    [[nodiscard]] std::uint64_t Total() const { return total_; }
    [[nodiscard]] std::pair<std::uint64_t, std::uint64_t> Front() const { return *at_.begin(); }
    void Add(std::uint64_t first, std::uint64_t last) {
        if (first >= last) return;
        auto it = at_.upper_bound(first);
        if (it != at_.begin() && std::prev(it)->second >= first) { --it; first = it->first; }
        while (it != at_.end() && it->first <= last) { last = (std::max)(last, it->second); total_ -= it->second - it->first; it = at_.erase(it); }
        at_.emplace(first, last);
        total_ += last - first;
    }
    void Remove(std::uint64_t first, std::uint64_t last) {
        auto it = at_.upper_bound(first);
        if (it != at_.begin()) --it;
        while (it != at_.end() && it->first < last) {
            const auto [from, to] = *it;
            if (to <= first) { ++it; continue; }
            it = at_.erase(it);
            total_ -= to - from;
            if (from < first) { at_.emplace(from, first); total_ += first - from; }
            if (to > last) { at_.emplace(last, to); total_ += to - last; }
        }
    }
    // [first, last) 里去掉已有的部分，剩下的逐段交出去。
    template <class F> void Holes(std::uint64_t first, std::uint64_t last, F&& each) const {
        auto it = at_.upper_bound(first);
        if (it != at_.begin()) --it;
        for (; it != at_.end() && it->first < last && first < last; ++it) {
            if (it->second <= first) continue;
            if (it->first > first) each(first, it->first);
            first = it->second;
        }
        if (first < last) each(first, last);
    }

private:
    std::map<std::uint64_t, std::uint64_t> at_;
    std::uint64_t total_ = 0;
};

// 一条通道要发的内容，按字节编号。
struct Outgoing {
    struct Part { std::uint64_t first = 0; std::shared_ptr<const std::string> bytes; };
    std::deque<Part> parts;
    std::uint64_t end = 0;   // 排到这里
    std::uint64_t fresh = 0; // 从这里开始还没发过
    std::uint64_t sure = 0;  // 这之前对方都收到了
    Ranges after;            // sure 之后零散送到的
    Ranges again;            // 要补发的

    void Push(std::shared_ptr<const std::string> bytes) {
        if (bytes->empty()) return;
        const auto size = bytes->size();
        parts.push_back({end, std::move(bytes)});
        end += size;
    }
    [[nodiscard]] std::uint64_t FreshEnd() const { return (std::min)(end, sure + PacketLink::kWindowBytes); }
    [[nodiscard]] bool HasFresh() const { return fresh < FreshEnd(); }
    [[nodiscard]] bool HasAny() const { return !again.Empty() || HasFresh(); }
    [[nodiscard]] bool Done() const { return sure == end; }
    void Copy(std::uint64_t first, std::uint64_t last, std::string& out) const {
        auto part = std::prev(std::upper_bound(parts.begin(), parts.end(), first, [](std::uint64_t at, const Part& one) { return at < one.first; }));
        while (first < last) {
            const auto skip = static_cast<std::size_t>(first - part->first);
            const auto size = (std::min)(static_cast<std::size_t>(last - first), part->bytes->size() - skip);
            out.append(*part->bytes, skip, size);
            first += size;
            ++part;
        }
    }
    void Arrived(std::uint64_t first, std::uint64_t last) {
        again.Remove(first, last);
        after.Add((std::max)(first, sure), last);
        while (!after.Empty() && after.Front().first <= sure) {
            const auto [from, to] = after.Front();
            sure = (std::max)(sure, to);
            after.Remove(from, to);
        }
        while (!parts.empty() && parts.front().first + parts.front().bytes->size() <= sure) parts.pop_front();
    }
    [[nodiscard]] bool Has(std::uint64_t first, std::uint64_t last) const { // 这一段对方都收到了
        bool whole = true;
        after.Holes((std::max)(first, sure), last, [&](std::uint64_t, std::uint64_t) { whole = false; });
        return whole;
    }
    void Repeat(std::uint64_t first, std::uint64_t last) { // 其间已经送到的不用再发
        after.Holes((std::max)(first, sure), last, [this](std::uint64_t from, std::uint64_t to) { again.Add(from, to); });
    }
};

// 一条通道收到的内容。
struct Incoming {
    std::uint64_t sure = 0;                     // 这之前的已经按顺序收齐
    std::map<std::uint64_t, std::string> early; // 先到的后半截
    std::size_t held = 0;
    std::string input;                          // 还不够一条消息的
    std::size_t used = 0;
};
} // namespace

struct PacketLink::State {
    struct Piece { Frame kind; std::uint64_t first = 0, last = 0; }; // 通道的一段；格子和版本
    enum class Fate : std::uint8_t { Flying, Arrived, Lost, Untold }; // Untold：只有确认的包，不要对方回话
    struct Sent {
        Time at = 0;
        std::uint32_t bytes = 0;
        Fate fate = Fate::Untold;
        PacketPace::Stamp stamp;
        std::vector<Piece> pieces;
    };
    struct Slot { std::uint64_t version = 0; PackedMessage message; bool waiting = false; };
    struct Echo { std::size_t lane = 0; std::uint64_t first = 0, last = 0; Time since = 0; int times = 0; };

    PacketKeys keys;
    PacketPace pace;
    std::size_t limit = SecureChannel::kMaximumMessage;
    bool broken = false, closed = false;
    Time heard = 0;
    // 收
    std::vector<std::pair<std::uint64_t, std::uint64_t>> got; // 收到过的包编号，从新到旧的若干段 [first, last]
    std::uint64_t floor = 0; // 再早的已经不记得，一律当作收过了
    Time newestAt = 0, ackAt = kNever, ackAgainAt = kNever;
    int owed = 0;
    std::array<Incoming, kLanes> incoming;
    std::map<std::uint64_t, std::uint64_t> versions;
    // 发
    std::uint64_t next = 1, base = 1; // sent[i] 的编号是 base + i
    std::deque<Sent> sent;
    std::array<Outgoing, kLanes> outgoing;
    std::map<std::uint32_t, Slot> slots;
    std::multimap<Time, Echo> echoes; // 到时间还没确认就再发一份的小消息
    bool closing = false, byeWaiting = false;
    std::uint64_t told = 0; // 对方确认过的最大编号
    Time trip = 0, swing = 0, latest = 0;
    Time lostAt = kNever, askedAt = kNever, spokeAt = 0, waitingSince = 0;
    int probes = 0, owedProbes = 0;
    std::uint64_t reorder = 3; // 比它晚发这么多个的都到了，就当它丢了
    double patience = 1.125;
    double seen = 0, missed = 0;

    State(const PacketKeys& given, Time now, Time guess) : keys(given), pace(now, guess), heard(now), trip(guess), swing(guess / 2), latest(guess), spokeAt(now) {}
    ~State() { sodium_memzero(&keys, sizeof keys); }

    [[nodiscard]] Outgoing& Out(Lane lane) { return outgoing[static_cast<std::size_t>(lane)]; }

    // ---- 收 ----
    [[nodiscard]] bool Seen(std::uint64_t number) const {
        if (number < floor) return true;
        return std::ranges::any_of(got, [&](const auto& range) { return number >= range.first && number <= range.second; });
    }
    void Note(std::uint64_t number) {
        std::size_t at = 0;
        while (at < got.size() && got[at].first > number + 1) ++at;
        if (at < got.size() && got[at].first == number + 1) {
            got[at].first = number;
            if (at + 1 < got.size() && got[at + 1].second + 1 == number) { got[at].first = got[at + 1].first; got.erase(got.begin() + static_cast<std::ptrdiff_t>(at) + 1); }
        } else if (at < got.size() && got[at].second + 1 == number) got[at].second = number;
        else got.insert(got.begin() + static_cast<std::ptrdiff_t>(at), {number, number});
        while (got.size() > kGotRanges) { floor = got.back().second + 1; got.pop_back(); }
    }
    Got Receive(std::string_view packet, Time now, std::vector<std::string>& messages) {
        if (broken || PacketLink::Target(packet) != keys.own) return Got::Nothing;
        const auto number = GetNumber(packet.substr(9), 6);
        if (number == 0 || Seen(number)) return Got::Nothing;
        std::string body(packet.size() - kHeader - kTag, '\0');
        if (crypto_aead_chacha20poly1305_ietf_decrypt(Bytes(body), nullptr, nullptr, Bytes(packet) + kHeader, packet.size() - kHeader,
                Bytes(packet), kHeader, Nonce(number).data(), keys.receive.data()) != 0) return Got::Nothing;
        const auto newest = got.empty() ? 0 : got.front().second;
        const bool inOrder = number == newest + 1;
        Note(number);
        heard = now;
        waitingSince = 0;
        if (number > newest) newestAt = now;
        bool asks = false;
        ItemReader in(body);
        while (!broken && in.Ok() && !in.Finished()) broken = !Read(in, now, messages, asks);
        broken = broken || !in.Ok();
        if (asks) {
            ackAgainAt = kNever;
            ++owed;
            ackAt = (std::min)(ackAt, !inOrder ? now : owed > 1 ? now + (std::clamp<Time>)(trip / 8, kMs, 5 * kMs) : now + kAckDelay);
        }
        return number > newest ? Got::Newest : Got::Late;
    }
    bool Read(ItemReader& in, Time now, std::vector<std::string>& messages, bool& asks) {
        const auto kind = in.U8();
        if (kind != kAck) asks = true;
        switch (kind) {
        case kAck: return Told(in, now);
        case kTalk: case kBulk: case kGame: {
            const auto first = in.Number();
            const auto bytes = in.Text(kPacketBytes);
            return in.Ok() && Arrive(incoming[LaneOf(kind)], first, bytes, messages);
        }
        case kLatest: {
            const auto slot = in.Number(), version = in.Number();
            const bool packed = in.Flag();
            const auto bytes = in.Text(kPacketBytes);
            return in.Ok() && Deliver(std::string(bytes), packed, true, slot, version, messages);
        }
        case kAsk: return true;
        case kBye: closed = true; return true;
        default: return false;
        }
    }
    bool Arrive(Incoming& in, std::uint64_t first, std::string_view bytes, std::vector<std::string>& messages) {
        const auto last = first + bytes.size();
        const auto window = (std::min)(kWindowBytes, 2 * limit + 64 * 1024); // 还没同意加入的人只能提前塞一点点
        if (bytes.empty() || last < first || last > in.sure + window) return false;
        if (last <= in.sure) return true;
        if (first > in.sure) {
            auto& kept = in.early[first];
            if (bytes.size() > kept.size()) { in.held += bytes.size() - kept.size(); kept = bytes; }
            return in.held <= 2 * kWindowBytes;
        }
        const auto take = [&](std::uint64_t from, std::string_view part) {
            if (from + part.size() <= in.sure) return;
            in.input.append(part.substr(static_cast<std::size_t>(in.sure - from)));
            in.sure = from + part.size();
        };
        take(first, bytes);
        while (!in.early.empty() && in.early.begin()->first <= in.sure) {
            take(in.early.begin()->first, in.early.begin()->second);
            in.held -= in.early.begin()->second.size();
            in.early.erase(in.early.begin());
        }
        // 从攒好的字节里切出一条条消息：标记、（只留最新的）格子和版本、长度、内容。
        while (true) {
            const auto left = std::string_view(in.input).substr(in.used);
            ItemReader head(left);
            const auto flags = head.U8();
            const auto slot = flags & kOnlyLatest ? head.Number() : 0, version = flags & kOnlyLatest ? head.Number() : 0;
            const auto size = head.Number();
            if (!head.Ok()) { if (left.size() >= 40) return false; break; }
            if (flags > (kPacked | kOnlyLatest) || size > limit) return false;
            const auto body = head.Rest();
            if (body.size() < size) break;
            in.used += left.size() - body.size() + static_cast<std::size_t>(size);
            if (!Deliver(std::string(body.substr(0, static_cast<std::size_t>(size))), flags & kPacked, flags & kOnlyLatest, slot, version, messages)) return false;
        }
        if (in.used == in.input.size() || in.used > 256 * 1024) { in.input.erase(0, in.used); in.used = 0; }
        return true;
    }
    bool Deliver(std::string bytes, bool packed, bool only, std::uint64_t slot, std::uint64_t version, std::vector<std::string>& messages) {
        if (only) {
            auto& known = versions[slot];
            if (versions.size() > kMaximumSlots) return false;
            if (version <= known) return true;
            known = version;
        }
        auto message = PackedMessage::Open(std::move(bytes), packed, limit);
        if (message) messages.push_back(std::move(*message));
        return message.has_value();
    }
    // 对方告诉我们收到了哪些包。
    bool Told(ItemReader& in, Time now) {
        const auto largest = in.Number(), delay = in.Number(), count = in.Number();
        if (!in.Ok() || largest == 0 || largest >= next || count == 0 || count > kGotRanges) return false;
        Time sample = 0;
        bool news = false;
        std::uint64_t first = 0, last = largest;
        for (std::uint64_t i = 0; i < count; ++i) {
            if (i) {
                const auto gap = in.Number();
                if (!in.Ok() || gap < 2 || gap >= first) return false;
                last = first - gap;
            }
            const auto length = in.Number();
            if (!in.Ok() || length >= last) return false;
            first = last - length;
            for (auto number = (std::max)(first, base); number <= last; ++number) {
                auto& one = sent[static_cast<std::size_t>(number - base)];
                if (one.fate != Fate::Flying && one.fate != Fate::Lost) continue;
                const bool wasLost = one.fate == Fate::Lost;
                if (wasLost) { // 其实没丢，只是绕了远路：以后多等一会儿
                    reorder = (std::min<std::uint64_t>)(256, (std::max)(reorder, (std::max)(told, largest) - number + 1));
                    patience = (std::min)(2.0, patience + 0.125);
                    missed = (std::max)(0.0, missed - 1);
                } else if (number < told) reorder = (std::min<std::uint64_t>)(256, (std::max)(reorder, told - number + 1));
                one.fate = Fate::Arrived;
                news = true;
                Count(false);
                pace.Arrived(one.stamp, one.at, one.bytes, now, wasLost);
                if (number == largest) sample = (std::max<Time>)(1, now - one.at);
                for (const auto& piece : one.pieces) Arrived(piece);
            }
        }
        told = (std::max)(told, largest);
        Time pure = 0;
        if (sample > 0) {
            latest = sample;
            // 对方拖着没确认的那一小会儿不算在路上的时间。
            const auto spent = (std::min<Time>)(static_cast<Time>((std::min<std::uint64_t>)(delay, static_cast<std::uint64_t>(kNever))), kAckDelay + 5 * kMs);
            pure = pace.Shortest() > 0 && sample - spent < pace.Shortest() ? sample : sample - spent;
            if (trip <= 0) { trip = pure; swing = pure / 2; }
            else { swing = (3 * swing + (trip > pure ? trip - pure : pure - trip)) / 4; trip = (7 * trip + pure) / 8; }
        }
        if (news) probes = 0;
        FindLost(now);
        pace.Settle(now, sample, pure);
        Trim(now);
        return true;
    }
    // 有了结果的发送记录不再留着；判定丢了的再等一会儿，它可能只是迟到。
    void Trim(Time now) {
        while (!sent.empty() && sent.front().fate != Fate::Flying && (sent.front().fate != Fate::Lost || now - sent.front().at > 3 * trip + kAckDelay)) { sent.pop_front(); ++base; }
    }
    void Arrived(const Piece& piece) {
        if (const auto lane = LaneOf(piece.kind); lane != kNoLane) outgoing[lane].Arrived(piece.first, piece.last);
        else if (piece.kind == kBye) byeWaiting = false;
    }

    // ---- 发 ----
    void Count(bool lost) {
        (lost ? missed : seen) += 1;
        if (seen + missed > 256) { seen /= 2; missed /= 2; }
    }
    [[nodiscard]] double Loss() const { return seen + missed < 16 ? 0 : missed / (seen + missed); }
    // 小消息不等确认说丢了才补：隔一小会儿就再发一份，丢得多的线上发两份；过了该有回音的时候还没有，就接着补。
    void Schedule(Echo echo, Time now) {
        const auto soon = (std::clamp<Time>)(trip / 4, 5 * kMs, 30 * kMs);
        if (echo.times == 1 && Loss() < 0.08) ++echo.times;
        const auto at = echo.times == 0 ? echo.since + soon : echo.times == 1 ? echo.since + 5 * soon / 2
            : echo.times == 2 ? echo.since + trip + (std::max)(4 * swing, 10 * kMs) + 10 * kMs : now + (std::max)(trip / 2, 30 * kMs);
        if (echo.times < 8) echoes.emplace((std::max)(at, now + kMs), echo);
    }
    void Again(const Piece& piece) {
        if (const auto lane = LaneOf(piece.kind); lane != kNoLane) outgoing[lane].Repeat(piece.first, piece.last);
        else if (piece.kind == kLatest) {
            const auto slot = slots.find(static_cast<std::uint32_t>(piece.first));
            if (slot != slots.end() && slot->second.version == piece.last) slot->second.waiting = true;
        } else if (piece.kind == kBye) byeWaiting = true;
    }
    void FindLost(Time now) {
        lostAt = kNever;
        const auto wait = (std::max<Time>)(kMs, static_cast<Time>(static_cast<double>((std::max)(trip, latest)) * patience));
        std::size_t row = 0; // 前面紧挨着连丢了几个
        for (std::size_t i = 0; i < sent.size() && base + i < told; ++i) {
            auto& one = sent[i];
            if (one.fate == Fate::Arrived) row = 0;
            if (one.fate != Fate::Flying) continue;
            if (told - (base + i) < reorder && one.at + wait > now) { lostAt = (std::min)(lostAt, one.at + wait); continue; }
            one.fate = Fate::Lost;
            Count(true);
            pace.Lost(one.stamp, one.bytes, latest, row++);
            for (const auto& piece : one.pieces) Again(piece);
        }
    }
    [[nodiscard]] Time ProbeAt() const {
        if (askedAt == kNever || pace.HasNothingOut()) return kNever;
        const auto wait = (trip > 0 ? trip : PacketPace::kGuessedTrip) + (std::max)(4 * swing, kMs) + kAckDelay;
        return askedAt + (std::min)(wait * (std::max)(probes, 1), (std::max)(kLongestProbe, wait));
    }
    // 该有回音却没有：把最早没确认的一两个包里的内容再发一遍。
    void Probe() {
        ++probes;
        owedProbes = 2;
        int repeated = 0;
        for (const auto& one : sent) {
            if (one.fate != Fate::Flying || one.pieces.empty()) continue;
            for (const auto& piece : one.pieces) Again(piece);
            if (++repeated == 2) break;
        }
    }
    [[nodiscard]] bool ByeDue() const { return byeWaiting && outgoing[0].Done() && std::ranges::none_of(slots, [](const auto& slot) { return slot.second.waiting; }); }
    [[nodiscard]] bool HasSmall() const { return outgoing[0].HasAny() || outgoing[2].HasAny() || ByeDue() || std::ranges::any_of(slots, [](const auto& slot) { return slot.second.waiting; }); }
    [[nodiscard]] bool HasBulk() const { return outgoing[1].HasAny(); }
    void Fill(std::string& body, std::vector<Piece>& pieces, Frame kind, bool fresh, Time now) {
        const auto number = LaneOf(kind);
        auto& lane = outgoing[number];
        while (body.size() + 40 <= kBody && (fresh ? lane.HasFresh() : !lane.again.Empty())) {
            auto [first, last] = fresh ? std::pair(lane.fresh, lane.FreshEnd()) : lane.again.Front();
            ItemWriter head;
            head.U8(kind);
            head.Number(first);
            last = (std::min<std::uint64_t>)(last, first + (kBody - body.size() - head.Size() - 2));
            head.Number(last - first);
            body += head.Take();
            lane.Copy(first, last, body);
            pieces.push_back({kind, first, last});
            if (!fresh) { lane.again.Remove(first, last); continue; }
            lane.fresh = last;
            if (kind != kBulk && lane.fresh - lane.sure <= kEchoBytes) Schedule({number, first, last, now}, now);
        }
    }
    void FillLatest(std::string& body, std::vector<Piece>& pieces) {
        for (auto& [number, slot] : slots) {
            if (!slot.waiting || body.size() + slot.message.bytes->size() + 24 > kBody) continue;
            ItemWriter out;
            out.U8(kLatest);
            out.Number(number);
            out.Number(slot.version);
            out.Flag(slot.message.packed);
            out.Text(*slot.message.bytes);
            body += out.Take();
            slot.waiting = false;
            pieces.push_back({kLatest, number, slot.version});
        }
    }
    void Tell(std::string& body, Time now) {
        ItemWriter out;
        out.U8(kAck);
        out.Number(got.front().second);
        out.Number(static_cast<std::uint64_t>((std::max<Time>)(0, now - newestAt)));
        const auto count = (std::min)(got.size(), kToldRanges);
        out.Number(count);
        for (std::size_t i = 0; i < count; ++i) {
            if (i) out.Number(got[i - 1].first - got[i].second);
            out.Number(got[i].second - got[i].first);
        }
        body += out.Take();
        // 会丢包的线上，确认也会丢：之后要是没有新的包来，再确认一次。
        ackAgainAt = ackAgainAt == kNever && (got.size() > 1 || Loss() > 0.01) ? now + (std::clamp<Time>)(trip / 2, kAckDelay, 100 * kMs) : kNever;
        owed = 0;
        ackAt = kNever;
    }
    std::optional<std::string> Next(Time now) {
        if (broken) return std::nullopt;
        while (!echoes.empty() && echoes.begin()->first <= now) {
            auto echo = echoes.begin()->second;
            echoes.erase(echoes.begin());
            auto& lane = outgoing[echo.lane];
            if (lane.Has(echo.first, echo.last)) continue;
            lane.Repeat(echo.first, echo.last);
            ++echo.times;
            Schedule(echo, now);
        }
        if (now >= lostAt) FindLost(now);
        if (owedProbes == 0 && now >= ProbeAt()) Probe();
        const bool small = HasSmall(), bulk = HasBulk(), wide = owedProbes > 0 || pace.Open(now, false);
        std::string body;
        std::vector<Piece> pieces;
        body.reserve(kBody);
        if (owedProbes > 0 || (bulk && wide) || (small && pace.Open(now, true))) {
            if (owed > 0) Tell(body, now);
            Fill(body, pieces, kGame, false, now);
            Fill(body, pieces, kGame, true, now);
            Fill(body, pieces, kTalk, false, now);
            FillLatest(body, pieces);
            Fill(body, pieces, kTalk, true, now);
            if (ByeDue() && body.size() < kBody) { body.push_back(static_cast<char>(kBye)); byeWaiting = false; pieces.push_back({kBye}); }
            if (wide) {
                Fill(body, pieces, kBulk, false, now);
                Fill(body, pieces, kBulk, true, now);
            }
            if (pieces.empty()) { body.push_back(static_cast<char>(kAsk)); pieces.push_back({kAsk}); }
        } else if (now >= (std::min)(ackAt, ackAgainAt)) Tell(body, now);
        else if (now >= spokeAt + kIdle) { body.push_back(static_cast<char>(kAsk)); pieces.push_back({kAsk}); }
        else {
            if (!small && !bulk && pace.HasRoom(false)) pace.Limited();
            return std::nullopt;
        }
        return Seal(body, std::move(pieces), now);
    }
    std::string Seal(std::string_view body, std::vector<Piece> pieces, Time now) {
        const auto number = next++;
        std::string packet;
        packet.reserve(kPacketBytes);
        packet.push_back(static_cast<char>(kSealed));
        PutNumber(packet, keys.other, 8);
        PutNumber(packet, number, 6);
        packet.resize(kHeader + body.size() + kTag);
        crypto_aead_chacha20poly1305_ietf_encrypt(Bytes(packet) + kHeader, nullptr, Bytes(body), body.size(), Bytes(packet), kHeader, nullptr, Nonce(number).data(), keys.send.data());
        Sent record;
        record.at = now;
        record.bytes = static_cast<std::uint32_t>(packet.size());
        if (!pieces.empty()) {
            record.fate = Fate::Flying;
            record.stamp = pace.Sending(now, packet.size());
            record.pieces = std::move(pieces);
            askedAt = spokeAt = now;
            if (waitingSince == 0) waitingSince = now;
            if (owedProbes > 0) --owedProbes;
        }
        sent.push_back(std::move(record));
        Trim(now); // 只收不发的一方也不会越攒越多
        return packet;
    }
    [[nodiscard]] Time NextTime(Time now) const {
        if (broken) return kNever;
        auto at = (std::min)({ackAt, ackAgainAt, lostAt, ProbeAt(), spokeAt + kIdle, echoes.empty() ? kNever : echoes.begin()->first});
        if (owedProbes > 0) at = now;
        else if ((HasBulk() && pace.HasRoom(false)) || (HasSmall() && pace.HasRoom(true))) at = (std::min)(at, pace.OpenAt());
        return (std::max)(at, now);
    }
};

PacketLink::PacketLink(const PacketKeys& keys, Time now, Time rtt) : state_(std::make_unique<State>(keys, now, rtt)) {}
PacketLink::~PacketLink() = default;

std::optional<std::uint64_t> PacketLink::Target(std::string_view packet) noexcept {
    if (packet.size() <= kHeader + kTag || packet.size() > kPacketBytes || static_cast<std::uint8_t>(packet[0]) != kSealed) return std::nullopt;
    return GetNumber(packet.substr(1), 8);
}

void PacketLink::Limit(std::size_t bytes) noexcept { state_->limit = (std::min)(bytes, SecureChannel::kMaximumMessage); }

void PacketLink::Send(Lane lane, const PackedMessage& message) {
    ItemWriter head;
    head.U8(message.packed ? kPacked : 0);
    head.Number(message.bytes->size());
    auto& out = state_->Out(lane);
    if (message.bytes->size() < 1024) { // 小的和头拼在一起，少记一段
        head.Raw(*message.bytes);
        out.Push(std::make_shared<const std::string>(head.Take()));
        return;
    }
    out.Push(std::make_shared<const std::string>(head.Take()));
    out.Push(message.bytes);
}

void PacketLink::SendLatest(std::uint32_t slot, const PackedMessage& message) {
    auto& kept = state_->slots[slot];
    ++kept.version;
    kept.waiting = message.bytes->size() <= kSmallLatest;
    if (kept.waiting) { kept.message = message; return; }
    kept.message = {};
    ItemWriter head;
    head.U8(static_cast<std::uint8_t>((message.packed ? kPacked : 0) | kOnlyLatest));
    head.Number(slot);
    head.Number(kept.version);
    head.Number(message.bytes->size());
    state_->Out(Lane::Talk).Push(std::make_shared<const std::string>(head.Take()));
    state_->Out(Lane::Talk).Push(message.bytes);
}

void PacketLink::Close() { if (!std::exchange(state_->closing, true)) state_->byeWaiting = true; }
PacketLink::Got PacketLink::Receive(std::string_view packet, Time now, std::vector<std::string>& messages) { return state_->Receive(packet, now, messages); }
std::optional<std::string> PacketLink::NextPacket(Time now) { return state_->Next(now); }
PacketLink::Time PacketLink::NextTime(Time now) const { return state_->NextTime(now); }

void PacketLink::Moved(Time now) {
    auto& state = *state_;
    // 旧路上的包多半到不了了，内容重发；它们迟到的确认不再算数，速度从头量起。
    for (auto& one : state.sent) {
        if (one.fate == State::Fate::Flying) for (const auto& piece : one.pieces) state.Again(piece);
        one.fate = State::Fate::Untold;
    }
    state.pace = PacketPace(now, 0);
    state.trip = state.swing = state.latest = 0;
    state.probes = 0;
    state.owedProbes = 1; // 没话也马上说一句，对方才知道该往哪里回
    state.lostAt = kNever;
}

std::size_t PacketLink::Waiting(Lane lane) const noexcept {
    const auto& out = state_->outgoing[static_cast<std::size_t>(lane)];
    return static_cast<std::size_t>(out.end - out.fresh + out.again.Total());
}
bool PacketLink::Quiet() const noexcept {
    return std::ranges::all_of(state_->outgoing, &Outgoing::Done) && !state_->byeWaiting && state_->pace.HasNothingOut()
        && std::ranges::none_of(state_->slots, [](const auto& slot) { return slot.second.waiting; });
}
bool PacketLink::Confirmed() const noexcept { return !state_->got.empty(); }
bool PacketLink::Closed() const noexcept { return state_->closed; }
bool PacketLink::Broken() const noexcept { return state_->broken; }
PacketLink::Time PacketLink::Heard() const noexcept { return state_->heard; }
PacketLink::Time PacketLink::Unanswered(Time now) const noexcept { return state_->waitingSince ? now - state_->waitingSince : 0; }
PacketLink::Health PacketLink::GetHealth() const noexcept {
    return {state_->trip, state_->pace.Shortest(), state_->Loss(), state_->pace.Speed() * 1'000'000};
}

} // namespace War3Map::Collab
