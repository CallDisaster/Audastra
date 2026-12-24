#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Collab {

// 一段换了连接也接得上的话：一起测试时，游戏和主机之间说的话走它，两头各有一个。
// 房间断线重连、换了一条更好的路，都从对方收到的地方接着往下发，中间不缺也不重。
class ByteStream final {
public:
    struct Part {
        std::uint64_t first = 0; // bytes 从第几个字节起
        std::uint64_t heard = 0; // 说的一方已经收到对方多少字节
        bool last = false;       // bytes 到头就说完了，后面再没有
        std::string bytes;
        static void Fields(auto& self, auto& archive) { archive(self.first, self.heard, self.last, self.bytes); }
    };
    static constexpr std::size_t kMaximumPart = 12 * 1024;
    static constexpr std::size_t kMaximumKept = 4u * 1024 * 1024; // 对方一直没说收到，攒到这么多就不等他了

    [[nodiscard]] bool Write(std::string_view bytes); // 要说的。返回 false：攒得太多了
    void End() noexcept { ended_ = true; }            // 说完了，以后不再 Write；没送到的照样送到
    // 现在该发出去的。收了不少还没告诉对方时，自己没话也说一声。
    [[nodiscard]] std::vector<Part> Take();
    void Again(); // 连接换过了：对方没说收到的重新发；没话也说一声，他才知道该从哪里接着发
    // 收到对方的一份，返回里面新的内容；重复的已经去掉。为空（nullopt）：不合规则。
    [[nodiscard]] std::optional<std::string> Read(const Part& part);
    [[nodiscard]] bool Finished() const noexcept { return finished_; } // 对方说完了，而且都收到了

private:
    std::string kept_;                    // 对方还没说收到的
    std::uint64_t sure_ = 0, sent_ = 0;   // kept_ 从第几个字节起；发到第几个字节
    std::uint64_t heard_ = 0, told_ = 0;  // 收到对方多少字节；上次告诉他时是多少
    bool speak_ = false, ended_ = false, toldEnd_ = false, finished_ = false;
};

} // namespace War3Map::Collab
