// 座位怎么分、窗口叫什么、在屏幕上怎么排。
#include "War3MapCore/Match/MatchPlan.h"

#include <iostream>
#include <stdexcept>
#include <string>

namespace {

using namespace War3Map::Match;

void Require(bool condition, const char* what) { if (!condition) throw std::runtime_error(what); }

Table Example() { // 玩家 1、2、3 能坐人，玩家 5 地图定成电脑，玩家 8 能坐人
    Table table;
    for (const int colour : {0, 1, 2, 4, 7}) table.seats.push_back({static_cast<std::uint8_t>(colour)});
    table.seats[3].computer = true;
    table.seats[3].skill = 2;
    return table;
}

void SeatsAreChosen() {
    const auto table = Example();
    auto choices = UsualChoices(table, 2);
    Require(choices == std::vector<SeatChoice>{{SeatUse::Window}, {SeatUse::Window}, {SeatUse::Empty}, {SeatUse::Computer, 2}, {SeatUse::Empty}} && WindowsIn(choices) == 2,
        "头两个开窗口，电脑照地图，其余空着");
    Require(Fits(table, choices) && WindowsIn(UsualChoices(table, 9)) == 4, "要的窗口比位子多时有几个算几个");
    choices[3] = {SeatUse::Window};
    Require(!Fits(table, choices), "地图定成电脑的位子不能开窗口");
    choices[3] = {SeatUse::Computer, 0};
    Require(Fits(table, choices), "电脑的水平可以改");
    choices[0].race = 8;
    Require(!Fits(table, choices), "地图没让选种族");
    auto open = table;
    open.seats[0].race = 0x60;
    Require(ChoosesRace(open.seats[0]) && Fits(open, choices), "让选的可以选");
    choices[0].race = 3;
    Require(!Fits(open, choices), "没有这个种族");
    Require(!Fits(table, UsualChoices(table, 0)) && !Fits(table, {}), "一个窗口都没有不行，格数不对也不行");
}

void ChoicesAreWritten() {
    const std::vector<SeatChoice> choices{{SeatUse::Window}, {SeatUse::Computer, 0, 8}, {SeatUse::Empty}, {SeatUse::Window, 1, 0x20}, {SeatUse::Computer, 2}};
    Require(WriteChoices(choices) == "w,c0:u,-,w:r,c2" && ReadChoices(WriteChoices(choices)) == choices, "写出来再读回来不一样");
    Require(ReadChoices("") == std::vector<SeatChoice>{} && ReadChoices("w") == std::vector<SeatChoice>{{SeatUse::Window}}, "空的和只有一个的");
    for (const auto* bad : {"x", "w,", ",w", "c3", "c", "w:x", "w:", "w w", "ww", ":h"}) Require(!ReadChoices(bad), "写错的不能认");
}

void WindowsAreNamed() {
    Require(SeatTitle(0) == "玩家 1（红）" && SeatTitle(9) == "玩家 10（淡蓝）" && SeatTitle(12) == "玩家 13", "标题不对");
    using Names = std::vector<std::string>;
    Require(PlayerNames("小明", {0, 1, 7}, 0) == Names{"小明", "小明2", "小明8"}, "主窗口是自己的名字，其余加编号");
    Require(PlayerNames("小明", {0, 1, 7}, 2) == Names{"小明1", "小明2", "小明"}, "主窗口不一定是第一个");
    Require(PlayerNames("", {2, 3}, 0) == Names{"玩家3", "玩家4"}, "没有名字时都用玩家编号");
    Require(PlayerNames("abcdefghijklmnopq", {0, 10}, 0) == Names{"abcdefghijklmno", "abcdefghijklm11"}, "太长的截短");
    Require(PlayerNames("一二三四五六", {0, 1}, 0) == Names{"一二三四五", "一二三四2"}, "不切断一个字");
    Require(PlayerNames("abcdefghijklm11", {0, 10}, 0) == Names{"abcdefghijklm11", "玩家11"}, "截短加编号以后不能和自己的名字一样");
    Require(PlayerNames("\xFF\xFE", {0}, 0)[0] == "玩家1" && PlayerNames("a\nb", {0}, 0)[0] == "玩家1", "不能用的名字换掉");
    Require(MemberNames({"小明", "小红", "小明", "小明"}) == Names{"小明", "小红", "小明2", "小明3"}, "房间里重名的加数字");
    Require(MemberNames({"一二三四五六", "一二三四五七", "", "小明2", "小明", "小明"}) == Names{"一二三四五", "一二三四2", "玩家3", "小明2", "小明", "小明3"}, "截短以后也不能重名");
}

void WindowsAreArranged() {
    const Area screen{100, 0, 2560, 1400};
    const Frame frame{31, 7};
    const auto two = ArrangeWindows(screen, 2, 16.0 / 9, frame);
    Require(two.size() == 2 && two[0].width == 1280 + 14 && two[0].height == 720 + 31 + 7 && two[0].left == 100 - 7 && two[1].left == 100 + 1280 - 7
        && two[0].top == two[1].top && two[0].top == (1400 - 751) / 2, "两个窗口左右并排，看不见的边叠在一起");
    const auto four = ArrangeWindows(screen, 4, 16.0 / 9, frame);
    Require(four.size() == 4 && four[1].top == four[0].top && four[2].left == four[0].left && four[2].top == four[0].top + 700 && four[0].height == 700 + 7,
        "四个窗口两行两列");
    for (std::size_t count = 1; count <= 12; ++count)
        for (const auto& area : ArrangeWindows(screen, count, 4.0 / 3, frame))
            Require(area.left + frame.hidden >= screen.left && area.top >= screen.top && area.left + area.width - frame.hidden <= screen.left + screen.width
                && area.top + area.height - frame.hidden <= screen.top + screen.height, "窗口出了屏幕");
    Require(ArrangeWindows({0, 0, 1000, 20}, 2, 1, frame).empty(), "放不下时不硬放");
}

// 显示进度的小窗口要有地方放：有空的就放那里，占满了窗口就让一让。
void RoomIsLeftBeside() {
    const Frame frame{31, 7};
    for (const Area screen : {Area{0, 0, 2560, 1400}, Area{-1920, 40, 1920, 1032}, Area{0, 0, 1366, 728}})
        for (const double aspect : {4.0 / 3, 16.0 / 10, 16.0 / 9})
            for (std::size_t count = 1; count <= 12; ++count) {
                const std::int32_t width = 436, height = static_cast<std::int32_t>(169 + 30 * count);
                const auto areas = ArrangeWindowsBeside(screen, count, aspect, frame, width, height);
                Require(areas.size() == count, "少了窗口");
                const auto spot = FreeSpot(screen, areas, width, height);
                Require(spot && spot->left >= screen.left && spot->top >= screen.top && spot->left + width <= screen.left + screen.width
                    && spot->top + height <= screen.top + screen.height, "没有留出地方");
                for (const auto& area : areas) Require(!Overlap(area, *spot), "挡住了");
            }
    const Area screen{0, 0, 2560, 1400};
    const auto full = ArrangeWindows(screen, 3, 16.0 / 9, frame);
    const auto kept = ArrangeWindowsBeside(screen, 3, 16.0 / 9, frame, 436, 259);
    Require(kept.front().width == full.front().width && FreeSpot(screen, kept, 436, 259)->top > full[2].top, "三个窗口空着一格，不用让");
    Require(ArrangeWindowsBeside(screen, 4, 16.0 / 9, frame, 0, 0).front().width == ArrangeWindows(screen, 4, 16.0 / 9, frame).front().width, "不用留的时候占满");
    Require(!FreeSpot(screen, {screen}, 1, 1) && FreeSpot(screen, {}, 2560, 1400) && !FreeSpot(screen, {}, 2561, 10), "占满的、空的、放不下的");
}

// 估得不比实测少，也不多出一半；实测的是小图、7 MB 和 345 MB 的图。
void MemoryIsEstimated() {
    constexpr std::uint64_t megabyte = 1024 * 1024;
    const auto enough = [](std::uint64_t estimate, std::uint64_t measured) { return estimate >= measured * megabyte && estimate <= measured * megabyte * 3 / 2; };
    Require(enough(MemoryFor(1, 0, 7 * megabyte).system, 351) && enough(MemoryFor(4, 0, 345 * megabyte).system, 4 * 861), "只开窗口");
    const auto small = MemoryFor(2, 2, megabyte / 16), large = MemoryFor(2, 2, 345 * megabyte);
    Require(enough(small.video, 2 * 523) && enough(large.video, 2 * 905) && enough(large.system, 2 * (531 + 1445)) && small.system >= 2 * (143 + 909) * megabyte, "都带光影");
    const auto mixed = MemoryFor(3, 1, 0);
    Require(mixed.system < MemoryFor(3, 3, 0).system && mixed.video < MemoryFor(3, 3, 0).video && MemoryFor(0, 0, 345 * megabyte).system == 0, "只有主窗口带时少得多");
}

} // namespace

int main() {
    try {
        SeatsAreChosen();
        ChoicesAreWritten();
        WindowsAreNamed();
        WindowsAreArranged();
        RoomIsLeftBeside();
        MemoryIsEstimated();
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    std::cout << "match plan: 6 groups passed\n";
    return 0;
}
