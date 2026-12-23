#pragma once

#include "War3MapCore/Collab/PacketHub.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace War3Map::Collab {

// PacketHub 的套接字和线程。每块网卡开一个 UDP 套接字：收到的从原路回，也不会被代理软件的虚拟网卡带走。
// 这个线程只收发和计时；别处忙着合并修改、读写地图的时候，网络照样有回音。
// 除了 wake，全部函数都在同一个别的线程里调用。
class PacketPort final {
public:
    struct Setup {
        PacketHub::Setup hub;
        std::uint16_t port = 0;       // 房主：和 TCP 用同一个，邀请码里只写一个端口；0 由系统挑
        std::string relay;            // 服务器的地址或域名；为空就只能直连
        std::uint16_t relayPort = 0;
        std::function<void()> wake;   // 有事了，来调用 Take。在网络线程里调用，不要在里面等别的
        std::function<void(const char*)> trouble; // 网络线程里出了意外，写着是什么；连接都已经作废（有 Gone），从头再来。也在网络线程里调用
        std::vector<NetAddress> only; // 测试用：只用这些本机地址，不看网卡
    };

    explicit PacketPort(Setup setup);
    ~PacketPort(); // 马上停，不再等谁；要好好告别先调用 Close，等 Gone
    PacketPort(const PacketPort&) = delete;
    PacketPort& operator=(const PacketPort&) = delete;

    // 见 PacketHub 里同名的函数。
    [[nodiscard]] PacketHub::Peer Dial(std::vector<NetAddress> places);
    void AddPlaces(std::vector<NetAddress> places);
    void Send(PacketHub::Peer peer, PacketLink::Lane lane, const PackedMessage& message);
    void SendLatest(PacketHub::Peer peer, std::uint32_t slot, const PackedMessage& message);
    void Limit(PacketHub::Peer peer, std::size_t bytes);
    void WhenDrained(PacketHub::Peer peer, std::size_t bytes);
    void Close(PacketHub::Peer peer);
    void Drop(PacketHub::Peer peer);
    void SetRank(std::uint64_t rank);
    void UseRelay(bool use);

    [[nodiscard]] std::vector<PacketHub::Event> Take();
    [[nodiscard]] std::optional<PacketHub::Info> GetInfo(PacketHub::Peer peer) const; // 最多晚半秒
    [[nodiscard]] PacketHub::Server GetServer() const; // 变了会叫 wake

    static inline std::atomic_bool cutForTest{false}; // 测试用：为 true 时整个进程一个包也收发不了
    void CutForTest(bool cut); // 只断这一个
    static inline std::string avoidForTest; // 测试用，开始前设好：不用这样开头的本机地址，例如虚拟局域网的，好确认走的是别的路

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace War3Map::Collab
