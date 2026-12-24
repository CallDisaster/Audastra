#pragma once

#include "War3MapCore/Match/MatchPlan.h"

#include <QDialog>
#include <QString>
#include <QStringList>

#include <optional>
#include <vector>

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QRadioButton;

namespace War3Map::QtApp {

struct MatchTestSeats { // 地图里现在有哪些位子
    Match::Table table;
    QStringList names; // 地图给它们起的名字，与 table.seats 同序
};
struct MatchTestChoice {
    std::vector<Match::SeatChoice> seats;  // 与 Match::Table::seats 同序
    std::vector<Match::Seat> offered;      // 选的时候有哪些位子
    std::vector<bool> fixed;               // 上次选的时候，哪几格是地图定成电脑的
    // 和房间里的人一起时，开窗口的位子各是谁的，与 seats 同序，0 是自己，别的位子也是 0。只在这台电脑上开时为空。
    std::vector<std::uint32_t> people;
    std::size_t main = 0;                  // 哪一格是主窗口
    std::optional<bool> graphicsOnlyMain;  // 只有主窗口带光影；没选过时照窗口的多少来定
    QString screen;                        // 排在哪个屏幕上；空的用编辑器所在的那个
    [[nodiscard]] bool GraphicsOnlyMain() const { return graphicsOnlyMain.value_or(Match::WindowsIn(seats) >= 3); }
    [[nodiscard]] bool Together() const noexcept { return !people.empty(); }
};

// 多人测试怎么坐：哪几个位子在这台电脑上开窗口，或者给房间里的谁，哪几个给电脑，哪几个空着。
class MatchTestDialog final : public QDialog {
    Q_OBJECT
public:
    struct Person { std::uint32_t id = 0; QString name; };
    struct Last { MatchTestChoice here, together; }; // 上次怎么选的，两种坐法各记各的
    // names 是地图里给这几个位子起的名字；people 是房间里能请的人；last 和这张图、和现在的人对不上时不用；
    // warvk：游戏目录里装着 WarVK；mapBytes 是地图文件多大，用来估要多少内存。
    MatchTestDialog(const Match::Table& table, const QStringList& names, std::vector<Person> people, const Last& last, bool warvk, std::uint64_t mapBytes = 0, QWidget* parent = nullptr);
    [[nodiscard]] MatchTestChoice Choice() const;

private:
    struct Row {
        QRadioButton* main = nullptr;
        QComboBox* use = nullptr;
        QComboBox* race = nullptr; // 地图让玩家自己选种族时才有
        int before = 0;            // use 上次选的是第几项
    };
    void Fill(const MatchTestChoice& choice); // 两种坐法能选的不一样，换的时候重新填
    [[nodiscard]] MatchTestChoice Usual(bool together) const;
    [[nodiscard]] bool Suits(const MatchTestChoice& choice) const;
    void Moved(std::size_t row);
    void Changed();

    const Match::Table table_;
    const std::vector<Person> people_; // 第一个是自己
    std::vector<Row> rows_;
    MatchTestChoice kept_[2];     // 换到另一种坐法时，这一种选成什么样了
    bool together_ = false;
    std::optional<bool> graphicsOnlyMain_;
    QRadioButton *here_ = nullptr, *room_ = nullptr; // 房间里有人可请才有
    QLabel* mainTitle_ = nullptr;
    QCheckBox* graphics_ = nullptr; // 装着 WarVK 才有
    QComboBox* screen_ = nullptr;   // 不止一个屏幕才有
    QLabel* note_ = nullptr;
    QPushButton* start_ = nullptr;
    Match::MemoryAmount spare_;
    std::uint64_t mapBytes_ = 0;
};

} // namespace War3Map::QtApp
