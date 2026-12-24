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
    std::size_t main = 0;                  // 哪一格是主窗口
    std::optional<bool> graphicsOnlyMain;  // 只有主窗口带光影；没选过时照窗口的多少来定
    QString screen;                        // 排在哪个屏幕上；空的用编辑器所在的那个
    [[nodiscard]] bool GraphicsOnlyMain() const { return graphicsOnlyMain.value_or(Match::WindowsIn(seats) >= 3); }
};

// 多开测试：哪几个位子开窗口，哪几个给电脑，哪几个空着。
class MatchTestDialog final : public QDialog {
    Q_OBJECT
public:
    // names 是地图里给这几个位子起的名字；last 是上次怎么选的，和这张图对不上时不用；warvk：游戏目录里装着 WarVK；
    // mapBytes 是地图文件多大，用来估要多少内存。
    MatchTestDialog(const Match::Table& table, const QStringList& names, const MatchTestChoice& last, bool warvk, std::uint64_t mapBytes = 0, QWidget* parent = nullptr);
    [[nodiscard]] MatchTestChoice Choice() const;

private:
    struct Row {
        QRadioButton* main = nullptr;
        QComboBox* use = nullptr;
        QComboBox* race = nullptr; // 地图让玩家自己选种族时才有
    };
    void Changed();

    std::vector<Row> rows_;
    std::optional<bool> graphicsOnlyMain_;
    QCheckBox* graphics_ = nullptr; // 装着 WarVK 才有
    QComboBox* screen_ = nullptr;   // 不止一个屏幕才有
    QLabel* memory_ = nullptr;
    QPushButton* start_ = nullptr;
    Match::MemoryAmount spare_;
    std::uint64_t mapBytes_ = 0;
};

} // namespace War3Map::QtApp
