#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace War3Map::Collab::Detail {

// 重名时谁让路：数字大的让小的。已经收下的按房间里的先后，本机还没确认的排在它们后面，撤销找回来的最后。
inline constexpr std::uint64_t kMine = UINT64_MAX - 1, kRestored = UINT64_MAX;

struct NameRow {
    std::uint64_t id = 0;       // 先后相同时小的留下
    std::string handle, before; // 写完以后的写法；文档里现在的写法，不在文档里时为空
    std::uint64_t rank = 0;
    bool current = false;       // 现在就在文档里
    bool arriving = false, restored = false, gone = false;
    bool fixed = false;         // 名称不能在这里改
    int number = 0;             // 换过名称时接在后面的数字
};
// 给重名的行接上“_2”这样的数字。handleOf(行号, 数字) 给出接上以后的写法；写法相同才算重名。
// 文档里已经有、却比刚到的还晚：是本机起的名称，房间已经收下，只是刚刚才看到别人的，由本机改；其余由别的电脑改，keeper 除外。
void YieldNames(std::vector<NameRow>& rows, bool keeper, const std::function<std::string(std::size_t, int)>& handleOf);

} // namespace War3Map::Collab::Detail
