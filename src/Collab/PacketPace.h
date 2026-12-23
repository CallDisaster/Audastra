#pragma once

#include "War3MapCore/Collab/PacketLink.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <utility>

namespace War3Map::Collab {

// PacketLink 发多快、同时放多少在路上。思路同 BBR：记住最近量到的最快送达速度和最短往返时间，照着它们发；
// 每隔几个往返加快一点，看看路有没有变宽，再放慢一点把多出来的排队消化掉。
// 丢包有两种：线路本身的毛病，发多慢都照样丢；发得太快，被运营商的限速或者路由器扔掉。看放慢的时候还丢不丢来分辨：
// 前一种按丢的比例多发一些，让送达的速度不变；后一种以真正送到的速度封顶，试着加快时没有多丢才往上抬。
// 一整个往返里最快的一个包都明显比平时慢，说明路由器里压着一截队：稍微放慢，队短了小消息才走得快。
class PacketPace final {
public:
    using Time = PacketLink::Time;
    static constexpr double kPacket = static_cast<double>(PacketLink::kPacketBytes);
    static constexpr double kFirstWindow = 16 * kPacket, kLeastWindow = 4 * kPacket;
    static constexpr Time kGuessedTrip = 100'000;

    // 每个包发出时记下的，送到时用来算速度。
    struct Stamp {
        std::uint64_t delivered = 0;
        Time deliveredAt = 0, firstAt = 0;
        bool limited = false; // 那时没有更多内容要发，量到的速度偏低
        enum class Kind : std::uint8_t { Other, Start, Full, Slow, Fast } kind = Kind::Other; // 那时发得多快
        std::uint32_t test = 0; // 属于第几次比较
    };

    explicit PacketPace(Time now, Time trip) : shortest_(trip), shortestAt_(now), nextAt_(now), firstRate_(kStartGain * kFirstWindow / static_cast<double>(trip > 0 ? trip : kGuessedTrip)) {}

    // small：只发几条小消息，路上已经放满了也可以再多几个包。
    [[nodiscard]] bool Open(Time now, bool small) const { return HasRoom(small) && now >= nextAt_; }
    [[nodiscard]] bool HasRoom(bool small) const { return static_cast<double>(inflight_) < Window() + (small ? kLeastWindow : 0); }
    [[nodiscard]] bool HasNothingOut() const { return inflight_ == 0; }
    [[nodiscard]] Time OpenAt() const { return nextAt_; }
    [[nodiscard]] Time Shortest() const { return shortest_; }
    [[nodiscard]] double Speed() const { return (std::min)(best_, cap_); } // 字节每微秒

    void Limited() { limitedUntil_ = (std::max<std::uint64_t>)(1, delivered_ + inflight_); } // 没有更多要发的了

    [[nodiscard]] Stamp Sending(Time now, std::size_t bytes) {
        if (inflight_ == 0) firstAt_ = deliveredAt_ = now;
        inflight_ += bytes;
        const double rate = Rate();
        const auto burst = (std::max<Time>)(2'000, static_cast<Time>(4 * kPacket / rate)); // 定时器不准，允许补上这么久的量
        nextAt_ = (std::max)(nextAt_, now - burst) + static_cast<Time>(static_cast<double>(bytes) / rate);
        const bool limited = limitedUntil_ > delivered_;
        const auto kind = limited || mode_ == Mode::Listen || (mode_ == Mode::Cruise && step_ == 1) ? Stamp::Kind::Slow
            : mode_ == Mode::Start ? Stamp::Kind::Start : mode_ != Mode::Cruise ? Stamp::Kind::Other : step_ > 1 ? Stamp::Kind::Full : Stamp::Kind::Fast;
        if (asking_) {
            if (askedBytes_ == 0) askedFrom_ = now;
            askedBytes_ += static_cast<double>(bytes);
            askedTo_ = now;
        }
        return {delivered_, deliveredAt_, firstAt_, limited, kind, test_};
    }

    // 一份确认里每个新送到的包各调用一次，最后调用一次 Settle。
    void Arrived(const Stamp& stamp, Time sentAt, std::size_t bytes, Time now, bool wasLost) {
        if (!wasLost) inflight_ -= (std::min)(inflight_, bytes);
        delivered_ += bytes;
        deliveredAt_ = now;
        if (!sampled_ || stamp.delivered > prior_.delivered) {
            sampled_ = true;
            prior_ = stamp;
            sendTook_ = sentAt - stamp.firstAt;
            firstAt_ = sentAt;
        }
        if (auto* tally = TallyOf(stamp)) {
            tally->seen += 1;
            if (wasLost && tally->lost >= 1) tally->lost -= 1;
        }
    }
    // latest 是刚量到的往返时间，pure 去掉了对方拖着没确认的那一小会儿；没量到时为 0。
    void Settle(Time now, Time latest, Time pure) {
        if (latest > 0) { Trip(now, latest); quickest_ = (std::min)(quickest_, pure); }
        if (!std::exchange(sampled_, false)) return;
        const bool round = prior_.delivered >= roundEnd_;
        if (round) {
            roundEnd_ = delivered_;
            ++round_;
            // 路突然变窄：排队变长了，这一轮量到的又明显比记住的慢，就不等旧的过期。
            if (measured_ && latest > shortest_ * 3 / 2 + 20'000 && recent_ < best_ * 0.7) Forget(recent_);
            Judge(now);
            recent_ = 0;
            measured_ = false;
            queued_ = quickest_ != PacketLink::kNever && quickest_ > shortest_ * 9 / 8 + 8'000;
            quickest_ = PacketLink::kNever;
        }
        if (limitedUntil_ && delivered_ > limitedUntil_) limitedUntil_ = 0;
        const auto took = (std::max)(sendTook_, now - prior_.deliveredAt);
        const double rate = took > 0 ? static_cast<double>(delivered_ - prior_.delivered) / static_cast<double>(took) : 0;
        if (rate > 0 && took >= shortest_) {
            if (!prior_.limited) { recent_ = (std::max)(recent_, rate); measured_ = true; }
            if (!prior_.limited || rate >= best_) {
                while (!bests_.empty() && bests_.back().second <= rate) bests_.pop_back();
                bests_.emplace_back(round_, rate);
                while (bests_.front().first + kRounds < round_) bests_.pop_front();
                best_ = bests_.front().second;
            }
        }
        Turn(now, round);
        crowded_ = false;
    }
    // 判定丢了的包。latest 是那时量到的往返时间；row 是紧挨着它前面连着丢了几个。
    void Lost(const Stamp& stamp, std::size_t bytes, Time latest, std::size_t row) {
        inflight_ -= (std::min)(inflight_, bytes);
        crowded_ = true;
        auto* tally = TallyOf(stamp);
        if (!tally || row >= 8) return; // 连着丢一大片的是断了一下，只算头几个
        // 放慢时丢的，要是往返时间也变长了，那是前面加快时排的队还没消化完，不怪线路。
        if (stamp.kind != Stamp::Kind::Slow || latest < shortest_ * 5 / 4 + 10'000) tally->lost += 1; else tally->seen += 1;
    }

    // 线路本身丢包的比例。
    [[nodiscard]] double Leak() const { return asking_ ? known_ : slow_.All() < kEnough ? 0 : (std::min)(0.4, slow_.Share()); }

private:
    enum class Mode : std::uint8_t { Start, Drain, Cruise, Listen };
    // 一批包里丢了几个。
    struct Tally {
        double seen = 0, lost = 0;
        [[nodiscard]] double All() const { return seen + lost; }
        [[nodiscard]] double Share() const { return lost / (std::max)(1.0, All()); }
        // 丢得明显比 usual 这个比例多，不是碰巧。
        [[nodiscard]] bool Above(double usual) const {
            const double expected = All() * (usual + 0.03);
            return lost > expected + 2 * std::sqrt(expected) + 2;
        }
    };
    static constexpr double kEnough = 24;
    // 快四分之一时丢到这个比例，多发的就只有一半能送到了：再快不划算。
    [[nodiscard]] static double Worth(double share) { return share + 0.1 * (1 - share); }
    static constexpr double kStartGain = 2.885;
    static constexpr double kSteps[] = {1.25, 0.75, 1, 1, 1, 1, 1, 1};
    static constexpr std::uint64_t kRounds = 10;
    static constexpr Time kListenEvery = 10'000'000, kListenFor = 200'000;

    [[nodiscard]] double Gain() const {
        switch (mode_) {
        case Mode::Start: return kStartGain;
        case Mode::Drain: return 1 / kStartGain;
        case Mode::Cruise: return queued_ && step_ > 1 ? 0.85 : kSteps[step_];
        default: return 1;
        }
    }
    [[nodiscard]] double OneTrip() const { return Speed() * static_cast<double>(shortest_ > 0 ? shortest_ : kGuessedTrip) / (1 - Leak()); }
    [[nodiscard]] double Rate() const {
        const double least = kLeastWindow / static_cast<double>((std::max<Time>)(shortest_, kGuessedTrip));
        return (std::max)(Gain() * Speed() / (1 - Leak()), mode_ == Mode::Start ? firstRate_ : least);
    }
    [[nodiscard]] double Window() const {
        if (mode_ == Mode::Listen) return (std::max)(kLeastWindow, OneTrip() / 2);
        const double slack = 3 * kPacket + Speed() * 5'000; // 对方会攒几毫秒再确认
        if (mode_ == Mode::Cruise) return (std::max)(kLeastWindow, 2 * OneTrip() + slack);
        return (std::max)(kFirstWindow, kStartGain * OneTrip() + slack);
    }
    [[nodiscard]] Tally* TallyOf(const Stamp& stamp) {
        switch (stamp.kind) {
        case Stamp::Kind::Start: return mode_ == Mode::Start ? &start_ : nullptr;
        case Stamp::Kind::Full: return stamp.test == test_ ? &full_ : nullptr;
        case Stamp::Kind::Fast: return stamp.test == test_ ? &fast_ : nullptr;
        case Stamp::Kind::Slow:
            if (stamp.test != test_) return nullptr;
            if (slow_.All() > 200) { slow_.seen /= 2; slow_.lost /= 2; }
            return &slow_;
        default: return nullptr;
        }
    }
    void Forget(double rate) { bests_.assign(1, {round_, rate}); best_ = rate; }
    // 丢得比平时多：放慢一小会儿，看还丢不丢。丢得少了就再放慢一级，直到丢的比例不再变：剩下的才是线路的毛病。
    void Ask(Time now, const Tally& suspect) {
        if (!asking_) {
            known_ = Leak();
            arrived_ = now > countedAt_ ? static_cast<double>(delivered_ - counted_) / static_cast<double>(now - countedAt_) : 0;
        }
        suspect_ = suspect;
        slow_ = fast_ = {};
        askedBytes_ = 0;
        ++test_;
        asking_ = true;
        askedAt_ = now;
        step_ = 1;
        stepAt_ = now;
    }
    void Recount(Time now) {
        full_ = {};
        counted_ = delivered_;
        countedAt_ = now;
    }
    void Judge(Time now) { // 每个往返一次
        const auto trip = shortest_ > 0 ? shortest_ : kGuessedTrip;
        if (mode_ == Mode::Start) {
            if (start_.All() < 8) return;
            if (least_ < 1 && start_.Above(least_ + 0.1)) mode_ = Mode::Drain; // 一加快就忽然多丢很多：到顶了
            least_ = (std::min)(least_, start_.Share());
            startAll_ = start_;
            start_ = {};
        } else if (asking_) {
            const double enough = std::clamp(OneTrip() / kPacket, kEnough, 100.0);
            const auto longest = 8 * trip + static_cast<Time>(2 * enough * kPacket / Rate());
            if (mode_ != Mode::Cruise || (slow_.All() < enough && now - askedAt_ < longest)) return;
            const double share = slow_.Share();
            if (suspect_.Above(Worth(share))) { // 刚才发得太快。真正能送到的速度：丢着包时送到的，或者这次送到的，取大的
                if (askedTo_ > askedFrom_) arrived_ = (std::max)(arrived_, askedBytes_ / static_cast<double>(askedTo_ - askedFrom_) * (1 - share));
                if (arrived_ > 0) cap_ = (std::min)(cap_, arrived_);
                known_ = (std::min)(known_, share);
                if (share > 0.05) return Ask(now, Tally(slow_));
            }
            asking_ = false;
            step_ = 2;
            stepAt_ = now;
            Recount(now);
        } else {
            if (mode_ == Mode::Cruise && step_ > 2 && fast_.All() > 0) { // 试着加快的那一下有结果了
                if (cap_ < best_ && !fast_.Above(Worth(Leak()))) cap_ *= 1.25;
                fast_ = {};
            }
            if (full_.All() < 32) return;
            if (mode_ == Mode::Cruise && full_.Above(Worth(Leak()))) Ask(now, full_);
            Recount(now);
        }
    }
    void Trip(Time now, Time latest) {
        if (shortest_ <= 0 || latest <= shortest_) { shortest_ = latest; shortestAt_ = now; }
        else if (mode_ == Mode::Listen) listened_ = listened_ > 0 ? (std::min)(listened_, latest) : latest;
        else if (now - shortestAt_ > kListenEvery) {
            if (limitedUntil_ || mode_ != Mode::Cruise) { shortest_ = latest; shortestAt_ = now; return; }
            mode_ = Mode::Listen; // 停一小会儿，让排队空掉，重新量一次最短的
            listened_ = 0;
            listenUntil_ = now + (std::max)(kListenFor, latest);
        }
    }
    void Turn(Time now, bool round) {
        const auto trip = shortest_ > 0 ? shortest_ : kGuessedTrip;
        switch (mode_) {
        case Mode::Start:
            if (!round || prior_.limited) break;
            if (best_ >= plateau_ * 1.25) { plateau_ = best_; flat_ = 0; }
            else if (++flat_ >= 3) mode_ = Mode::Drain;
            break;
        case Mode::Drain:
            if (static_cast<double>(inflight_) > OneTrip()) break;
            mode_ = Mode::Cruise;
            step_ = 1;
            stepAt_ = now;
            if (startAll_.Above(0)) Ask(now, startAll_);
            break;
        case Mode::Cruise: {
            const bool passed = now - stepAt_ > trip;
            const auto load = static_cast<double>(inflight_);
            const bool done = step_ == 0 ? passed && (load >= 1.25 * OneTrip() || crowded_ || prior_.limited) : step_ == 1 ? !asking_ && (passed || load <= OneTrip()) : passed;
            if (done) { step_ = (step_ + 1) % std::size(kSteps); stepAt_ = now; }
            break;
        }
        case Mode::Listen:
            if (now < listenUntil_) break;
            if (listened_ > 0) shortest_ = listened_;
            shortestAt_ = now;
            mode_ = Mode::Cruise;
            step_ = 0;
            stepAt_ = now;
            break;
        }
    }

    Mode mode_ = Mode::Start;
    double best_ = 0, cap_ = 1e9;
    std::deque<std::pair<std::uint64_t, double>> bests_; // 最近十个往返里的最大值
    Time shortest_ = 0, shortestAt_ = 0;
    std::uint64_t delivered_ = 0, roundEnd_ = 0, round_ = 0, limitedUntil_ = 0;
    Time deliveredAt_ = 0, firstAt_ = 0;
    std::size_t inflight_ = 0;
    Time nextAt_ = 0;
    double firstRate_ = 0;
    double plateau_ = 0;
    int flat_ = 0;
    std::size_t step_ = 0;
    Time stepAt_ = 0, listenUntil_ = 0, listened_ = 0;
    Tally start_, startAll_, full_, slow_, fast_, suspect_;
    double least_ = 1; // 刚开始那几轮里丢得最少的一轮
    std::uint32_t test_ = 0;
    bool asking_ = false;
    Time askedAt_ = 0;
    double arrived_ = 0, known_ = 0, askedBytes_ = 0;
    Time askedFrom_ = 0, askedTo_ = 0, countedAt_ = 0;
    std::uint64_t counted_ = 0;
    double recent_ = 0;
    bool measured_ = false, crowded_ = false, queued_ = false;
    Time quickest_ = PacketLink::kNever; // 这一轮里最快的一个来回
    bool sampled_ = false;
    Stamp prior_;
    Time sendTook_ = 0;
};

} // namespace War3Map::Collab
