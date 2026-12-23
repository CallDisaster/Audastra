#pragma once

#include "War3MapCore/Collab/NetAddress.h"
#include "War3MapCore/Collab/PacketLink.h"

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Collab {

// 一个房间的全部 UDP 连接：握手、打洞、选路、换路。只处理字节和时间，不碰套接字，测试里接的是模拟的路由器。
//   · 来宾往房主可能在的每个地址发招呼，同时托服务器带一份。房主收到以后，也往来宾可能在的每个地址发回答。
//     两边都在往外发，各自的路由器就都把口子打开了，这就是打洞。
//   · 很多家用路由器有个毛病：自己还没往那边发过，那边的包却先来了，这一对端口就被它占住，自己再往那边发时换了
//     端口，两边从此对不上。所以往一个新地方发的头几个包只准走过自家的几台路由器：口子打开了，对方那台还不知道。
//     万一还是被占住了，来宾换一批本机端口从头来。
//   · 服务器有两种：只握手的，带完招呼和回答就没它的事了，打不通就连不上；带中转的，打不通时内容也由它传。
//   · 先走通的先用。经中转通了就先用着，直连一通就换过去；用着的路没了动静，就把所有的路重新试一遍。
//     换路只是换个地址发，连接还是那条，上层不用重新加入房间。
//   · 招呼和回答用邀请码里的口令加密并认证，两种一样长：不知道口令的人问不出任何东西，也没法借房主的回答去淹别人。
class PacketHub final {
public:
    using Time = PacketLink::Time;
    using Peer = std::uint64_t; // 本机给每条连接的编号，不重用
    using Token = std::array<std::uint8_t, 16>;
    static constexpr Time kSilence = 20'000'000; // 这么久没有任何回音就当作断了
    static constexpr std::size_t kLongestQueue = 256u * 1024 * 1024; // 对方不收、Talk 里积压到这么多就断开，他重新连上后再补

    struct Socket {
        std::uint32_t id = 0;
        NetAddress address;
        int prefix = 0;       // 这块网卡的网段有几位
        bool outside = false; // 有网关，能到外面
    };
    struct Datagram {
        std::uint32_t socket = 0;
        NetAddress to;
        std::string bytes;
        int hops = 0; // 不为 0：只准经过这么几台路由器，走不到对方那里
    };
    struct Route {
        std::uint32_t socket = 0;
        NetAddress to;
        std::optional<Token> token; // 有值：经中转，to 是中转服务器
        auto operator<=>(const Route&) const = default;
        [[nodiscard]] bool Relayed() const noexcept { return token.has_value(); }
    };
    struct Setup {
        SecureChannel::Role role = SecureChannel::Role::Host;
        RoomId room{};
        RoomSecret secret{};
        Token owner{}; // 房主在中转服务器登记房间用的随机数，和 TCP 那边用同一个
        std::uint64_t rank = 0; // 第几个接手的，服务器认大的
        Peer firstPeer = 1;     // 连接从几号编起
    };
    struct Event {
        // Opened：对方确实知道口令。Lost：来宾用着的路没了回音，正在重新找。Moved：换了一条路，或者原来那条又通了。
        // Drained 见 WhenDrained。Gone 之后这个编号作废。
        enum class Kind : std::uint8_t { Opened, Message, Lost, Moved, Drained, Gone } kind = Kind::Opened;
        Peer peer = 0;
        std::string message;
    };
    struct Info { Route route; PacketLink::Health health; bool lost = false; }; // lost：来宾这边没了回音，正在重新找路
    struct Server {
        enum class Search : std::uint8_t { Silent, NoRoom, Found };
        bool ready = false;            // 房主：登记上了
        bool onlyIntroduces = false;   // 它说了自己只帮忙握手，不传内容
        Search search = Search::Silent; // 来宾：它没有回音；它那里没有这个房间；房主托它带来了回答
        std::uint32_t taken = 0;       // 房主：第几次被告知，已经有后接手的房主登记在那里
        bool operator==(const Server&) const = default;
    };

    explicit PacketHub(const Setup& setup);
    ~PacketHub();
    PacketHub(const PacketHub&) = delete;
    PacketHub& operator=(const PacketHub&) = delete;

    // 中转服务器认房间用的摘要，看不出房间号。
    [[nodiscard]] static Token RelayTag(const RoomId& room);

    void SetSockets(std::vector<Socket> sockets, Time now); // 网卡变了再调用一次
    void SetRelay(std::optional<NetAddress> relay, Time now);
    void SetRank(std::uint64_t rank, Time now);
    // 来宾：到这些地方找房主，一直找到 Opened 为止。上一次的连接就此作废。
    [[nodiscard]] Peer Dial(std::vector<NetAddress> places, Time now);
    void AddPlaces(const std::vector<NetAddress>& places, Time now); // 域名查出来得晚
    // 来宾：找到了房主，却这么久都没走通，该换一批本机端口了。说过一次以后过一阵再说。
    [[nodiscard]] bool WantsNewPorts(Time now);

    void Receive(std::uint32_t socket, const NetAddress& from, std::string_view bytes, Time now);
    [[nodiscard]] std::optional<Datagram> Next(Time now); // 一直调用到为空
    [[nodiscard]] Time NextTime(Time now) const;          // 期间没有别的事时，到这个时间再调用 Next
    [[nodiscard]] std::vector<Event> TakeEvents();

    void Send(Peer peer, PacketLink::Lane lane, const PackedMessage& message);
    void SendLatest(Peer peer, std::uint32_t slot, const PackedMessage& message);
    void Limit(Peer peer, std::size_t bytes);
    void WhenDrained(Peer peer, std::size_t bytes); // Bulk 里排着的不超过这么多时，给一次 Drained
    void Close(Peer peer, Time now);                // Talk 里排着的送到以后断开
    void Drop(Peer peer);                           // 马上断开，什么也不说，也没有 Gone

    [[nodiscard]] std::size_t Waiting(Peer peer, PacketLink::Lane lane) const;
    [[nodiscard]] std::optional<Info> GetInfo(Peer peer) const;
    [[nodiscard]] Server GetServer() const;

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace War3Map::Collab
