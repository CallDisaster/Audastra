#include "MatchTestDialog.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QRadioButton>
#include <QScreen>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace War3Map::QtApp {
using Match::SeatUse;
namespace {
constexpr int kPerson = Qt::UserRole + 1;
QString Gigabytes(std::uint64_t bytes) { return QString::number(static_cast<double>(bytes) / (1024.0 * 1024 * 1024), 'f', 1); }
} // namespace

MatchTestDialog::MatchTestDialog(const Match::Table& table, const QStringList& names, std::vector<Person> people, const Last& last, bool warvk, std::uint64_t mapBytes,
    QWidget* parent)
    : QDialog(parent), table_(table), people_([&people] { people.insert(people.begin(), Person{0, {}}); return std::move(people); }()),
      graphicsOnlyMain_(last.here.graphicsOnlyMain), spare_(Match::ReadSpareMemory()), mapBytes_(mapBytes) {
    setObjectName(QStringLiteral("matchTestDialog"));
    auto* layout = new QVBoxLayout(this);
    if (people_.size() > 1) {
        room_ = new QRadioButton(tr("和房间里的人一起"), this);
        room_->setObjectName(QStringLiteral("matchTogether"));
        here_ = new QRadioButton(tr("在这台电脑上开几个窗口"), this);
        here_->setObjectName(QStringLiteral("matchHere"));
        auto* ways = new QButtonGroup(this);
        auto* line = new QHBoxLayout;
        for (auto* way : {room_, here_}) { ways->addButton(way); line->addWidget(way); }
        line->addStretch();
        layout->addLayout(line);
    }
    auto* grid = new QGridLayout;
    grid->setHorizontalSpacing(12);
    grid->setColumnStretch(1, 1);
    const bool races = std::ranges::any_of(table_.seats, Match::ChoosesRace);
    mainTitle_ = new QLabel(tr("主窗口"), this);
    grid->addWidget(mainTitle_, 0, 0);
    grid->addWidget(new QLabel(tr("位子"), this), 0, 1);
    grid->addWidget(new QLabel(tr("谁来坐"), this), 0, 2);
    if (races) grid->addWidget(new QLabel(tr("种族"), this), 0, 3);
    for (std::size_t i = 0; i < table_.seats.size(); ++i) {
        const auto& seat = table_.seats[i];
        Row row;
        row.main = new QRadioButton(this);
        row.main->setObjectName(QStringLiteral("matchMain%1").arg(seat.colour + 1));
        row.main->setToolTip(tr("有声音，一直在最前面，用你平时在局域网里的名字"));
        const auto title = QString::fromStdString(Match::SeatTitle(seat.colour));
        const auto name = i < static_cast<std::size_t>(names.size()) ? names[static_cast<qsizetype>(i)] : QString();
        row.use = new QComboBox(this);
        row.use->setObjectName(QStringLiteral("matchSeat%1").arg(seat.colour + 1));
        const int line = static_cast<int>(i) + 1;
        grid->addWidget(row.main, line, 0, Qt::AlignCenter);
        auto* who = new QLabel(name.isEmpty() ? title : title + QStringLiteral("  ") + name, this);
        who->setTextFormat(Qt::PlainText); // 名字是地图里写的
        grid->addWidget(who, line, 1);
        grid->addWidget(row.use, line, 2);
        if (Match::ChoosesRace(seat)) {
            row.race = new QComboBox(this);
            row.race->setObjectName(QStringLiteral("matchRace%1").arg(seat.colour + 1));
            for (const auto& [text, race] : {std::pair{tr("照地图"), 0}, {tr("人类"), 1}, {tr("兽人"), 2}, {tr("不死族"), 8}, {tr("暗夜精灵"), 4}, {tr("随机"), 0x20}}) row.race->addItem(text, race);
            grid->addWidget(row.race, line, 3);
        }
        connect(row.use, &QComboBox::currentIndexChanged, this, [this, i] { Moved(i); Changed(); });
        rows_.push_back(row);
    }
    layout->addLayout(grid);
    if (warvk) {
        graphics_ = new QCheckBox(tr("只有主窗口带 WarVK 光影"), this);
        graphics_->setObjectName(QStringLiteral("matchGraphicsOnlyMain"));
        connect(graphics_, &QCheckBox::clicked, this, [this](bool on) { graphicsOnlyMain_ = on; Changed(); });
        layout->addWidget(graphics_);
    }
    if (const auto screens = QGuiApplication::screens(); screens.size() > 1) {
        auto* line = new QHBoxLayout;
        line->addWidget(new QLabel(tr("窗口排在"), this));
        screen_ = new QComboBox(this);
        screen_->setObjectName(QStringLiteral("matchScreen"));
        const auto* own = parent ? parent->screen() : QGuiApplication::primaryScreen();
        for (qsizetype i = 0; i < screens.size(); ++i) {
            const auto size = screens[i]->size() * screens[i]->devicePixelRatio();
            screen_->addItem(screens[i] == own ? tr("屏幕 %1（%2×%3，编辑器在这里）").arg(i + 1).arg(size.width()).arg(size.height())
                : tr("屏幕 %1（%2×%3）").arg(i + 1).arg(size.width()).arg(size.height()), screens[i]->name());
            // 没选过时放到编辑器不在的那个屏幕上，两边都看得见。
            if (last.here.screen.isEmpty() ? screens[i] != own && screen_->currentIndex() <= 0 : screens[i]->name() == last.here.screen) screen_->setCurrentIndex(static_cast<int>(i));
        }
        line->addWidget(screen_);
        line->addStretch();
        layout->addLayout(line);
    }
    note_ = new QLabel(this);
    note_->setObjectName(QStringLiteral("matchNote"));
    note_->setWordWrap(true);
    layout->addWidget(note_);
    auto* buttons = new QDialogButtonBox(this);
    start_ = new QPushButton(this);
    start_->setObjectName(QStringLiteral("primaryButton"));
    start_->setDefault(true);
    buttons->addButton(start_, QDialogButtonBox::AcceptRole);
    buttons->addButton(tr("取消"), QDialogButtonBox::RejectRole);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);

    kept_[0] = Suits(last.here) ? last.here : Usual(false);
    // 上次是地图定成电脑的、现在能坐人了：那一格不是作者选的，开个窗口。
    for (std::size_t i = 0; i < (std::min)(kept_[0].seats.size(), kept_[0].fixed.size()); ++i)
        if (kept_[0].fixed[i] && !table_.seats[i].computer) kept_[0].seats[i] = {SeatUse::Window};
    kept_[1] = last.together.Together() && Suits(last.together) ? last.together : Usual(true);
    together_ = people_.size() > 1;
    if (room_) {
        room_->setChecked(true);
        connect(room_, &QRadioButton::toggled, this, [this](bool together) {
            kept_[together_] = Choice();
            together_ = together;
            Fill(kept_[together_]);
        });
    }
    Fill(kept_[together_]);
    start_->setFocus();
}

MatchTestChoice MatchTestDialog::Usual(bool together) const {
    MatchTestChoice choice;
    choice.seats = Match::UsualChoices(table_, together ? people_.size() : 2);
    if (!together) return choice;
    std::size_t next = 0; // 自己坐第一个，别人按房间里的先后往下坐
    for (const auto& seat : choice.seats) choice.people.push_back(seat.use == SeatUse::Window ? people_[next++].id : 0);
    return choice;
}
bool MatchTestDialog::Suits(const MatchTestChoice& choice) const {
    if (!Match::Fits(table_, choice.seats)) return false;
    if (!choice.Together()) return true;
    if (choice.people.size() != choice.seats.size()) return false;
    std::vector<std::uint32_t> seen;
    for (std::size_t i = 0; i < choice.seats.size(); ++i) {
        if (choice.seats[i].use != SeatUse::Window) continue;
        if (std::ranges::find(people_, choice.people[i], &Person::id) == people_.end() || std::ranges::find(seen, choice.people[i]) != seen.end()) return false;
        seen.push_back(choice.people[i]);
    }
    return true;
}

void MatchTestDialog::Fill(const MatchTestChoice& choice) {
    for (std::size_t i = 0; i < rows_.size(); ++i) {
        auto& row = rows_[i];
        const auto& seat = choice.seats[i];
        const auto person = together_ ? choice.people[i] : 0;
        const QSignalBlocker quiet(row.use);
        row.use->clear();
        const auto add = [&](const QString& text, SeatUse use, int skill = 1, std::uint32_t who = 0) {
            row.use->addItem(text, static_cast<int>(use) * 16 + skill);
            row.use->setItemData(row.use->count() - 1, who, kPerson);
            if (use == seat.use && (use == SeatUse::Computer ? skill == seat.skill : use == SeatUse::Empty || who == person)) row.use->setCurrentIndex(row.use->count() - 1);
        };
        if (table_.seats[i].computer) {} // 地图定成电脑的
        else if (!together_) add(tr("开一个窗口"), SeatUse::Window);
        else for (const auto& one : people_) add(one.id ? one.name : tr("我"), SeatUse::Window, 1, one.id);
        add(tr("电脑（简单）"), SeatUse::Computer, 0);
        add(tr("电脑（中等）"), SeatUse::Computer, 1);
        add(tr("电脑（疯狂）"), SeatUse::Computer, 2);
        if (!table_.seats[i].computer) add(tr("空着"), SeatUse::Empty);
        row.before = row.use->currentIndex();
        if (row.race) row.race->setCurrentIndex((std::max)(0, row.race->findData(static_cast<int>(seat.race))));
        if (i == choice.main && seat.use == SeatUse::Window) row.main->setChecked(true);
        row.main->setVisible(!together_);
    }
    mainTitle_->setVisible(!together_);
    if (graphics_) graphics_->setVisible(!together_);
    setWindowTitle(together_ ? tr("一起测试") : tr("多开测试"));
    start_->setText(together_ ? tr("请他们一起测试") : tr("开始测试"));
    Changed();
}

// 一个人只坐一格：换到他已经坐着的，两格对调。
void MatchTestDialog::Moved(std::size_t moved) {
    auto& row = rows_[moved];
    const int before = std::exchange(row.before, row.use->currentIndex());
    if (!together_ || row.use->currentData().toInt() / 16 != static_cast<int>(SeatUse::Window)) return;
    for (auto& other : rows_) {
        if (&other == &row || other.use->currentData().toInt() / 16 != static_cast<int>(SeatUse::Window) || other.use->currentData(kPerson) != row.use->currentData(kPerson)) continue;
        const QSignalBlocker quiet(other.use);
        other.use->setCurrentIndex(before); // 能坐人的位子选项都一样
        other.before = before;
    }
}

MatchTestChoice MatchTestDialog::Choice() const {
    MatchTestChoice choice;
    for (std::size_t i = 0; i < rows_.size(); ++i) {
        const auto& row = rows_[i];
        const int value = row.use->currentData().toInt();
        choice.seats.push_back({static_cast<SeatUse>(value / 16), static_cast<std::uint8_t>(value % 16), static_cast<std::uint8_t>(row.race ? row.race->currentData().toInt() : 0)});
        if (together_) choice.people.push_back(row.use->currentData(kPerson).toUInt());
        if (row.main->isChecked()) choice.main = i;
    }
    choice.graphicsOnlyMain = graphicsOnlyMain_;
    if (screen_) choice.screen = screen_->currentData().toString();
    return choice;
}

void MatchTestDialog::Changed() {
    const auto choice = Choice();
    const auto& seats = choice.seats;
    const auto windows = Match::WindowsIn(seats);
    // 主窗口的位子不开窗口了，就换成第一个开窗口的。
    const Row* first = nullptr;
    bool chosen = false, self = false;
    for (std::size_t i = 0; i < rows_.size(); ++i) {
        const bool window = seats[i].use == SeatUse::Window;
        rows_[i].main->setEnabled(window);
        if (rows_[i].race) rows_[i].race->setEnabled(seats[i].use != SeatUse::Empty);
        if (window && !first) first = &rows_[i];
        chosen = chosen || (window && rows_[i].main->isChecked());
        self = self || (window && together_ && !choice.people[i]);
    }
    if (first && !chosen) first->main->setChecked(true);
    QStringList notes;
    if (together_) {
        if (!self) notes << tr("你自己也要坐一个位子。");
        else if (windows < 2) notes << tr("至少要请一个人。");
        note_->setText(notes.join(QString()));
        note_->setVisible(!notes.isEmpty());
        start_->setEnabled(notes.isEmpty());
        return;
    }
    if (graphics_) {
        graphics_->setEnabled(windows > 1);
        graphics_->setChecked(choice.GraphicsOnlyMain());
    }
    const auto need = Match::MemoryFor(windows, !graphics_ ? 0 : graphics_->isChecked() ? (std::min)(windows, std::size_t{1}) : windows, mapBytes_);
    constexpr std::uint64_t rest = 1024ull * 1024 * 1024; // 留给桌面和编辑器
    if (spare_.system && spare_.system < need.system + rest) notes << tr("内存大约还能用 %1 GB，这几个窗口大约要 %2 GB。").arg(Gigabytes(spare_.system), Gigabytes(need.system));
    if (spare_.video && spare_.video < need.video + rest) notes << tr("显存大约还能用 %1 GB，这几个窗口大约要 %2 GB。").arg(Gigabytes(spare_.video), Gigabytes(need.video));
    note_->setText(notes.isEmpty() ? QString() : notes.join(QString()) + tr("可能会很卡。"));
    note_->setVisible(!notes.isEmpty());
    start_->setEnabled(windows > 0);
}

} // namespace War3Map::QtApp
