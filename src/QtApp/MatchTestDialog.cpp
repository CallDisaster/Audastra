#include "MatchTestDialog.h"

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
#include <QVBoxLayout>

#include <algorithm>

namespace War3Map::QtApp {
namespace {
QString Gigabytes(std::uint64_t bytes) { return QString::number(static_cast<double>(bytes) / (1024.0 * 1024 * 1024), 'f', 1); }
} // namespace

MatchTestDialog::MatchTestDialog(const Match::Table& table, const QStringList& names, const MatchTestChoice& last, bool warvk, std::uint64_t mapBytes, QWidget* parent)
    : QDialog(parent), graphicsOnlyMain_(last.graphicsOnlyMain), spare_(Match::ReadSpareMemory()), mapBytes_(mapBytes) {
    setObjectName(QStringLiteral("matchTestDialog"));
    setWindowTitle(tr("多开测试"));
    const bool fits = Match::Fits(table, last.seats);
    auto seats = fits ? last.seats : Match::UsualChoices(table, 2);
    // 上次是地图定成电脑的、现在能坐人了：那一格不是作者选的，开个窗口。
    for (std::size_t i = 0; fits && i < (std::min)(seats.size(), last.fixed.size()); ++i)
        if (last.fixed[i] && !table.seats[i].computer) seats[i] = {Match::SeatUse::Window};
    auto* layout = new QVBoxLayout(this);
    auto* grid = new QGridLayout;
    grid->setHorizontalSpacing(12);
    grid->setColumnStretch(1, 1);
    const bool races = std::ranges::any_of(table.seats, Match::ChoosesRace);
    int column = 0;
    for (const auto& title : {tr("主窗口"), tr("位子"), tr("谁来坐"), races ? tr("种族") : QString()}) {
        grid->addWidget(new QLabel(title, this), 0, column++);
    }
    for (std::size_t i = 0; i < table.seats.size(); ++i) {
        const auto& seat = table.seats[i];
        Row row;
        row.main = new QRadioButton(this);
        row.main->setObjectName(QStringLiteral("matchMain%1").arg(seat.colour + 1));
        row.main->setToolTip(tr("有声音，一直在最前面，用你平时在局域网里的名字"));
        const auto title = QString::fromStdString(Match::SeatTitle(seat.colour));
        const auto name = i < static_cast<std::size_t>(names.size()) ? names[static_cast<qsizetype>(i)] : QString();
        row.use = new QComboBox(this);
        row.use->setObjectName(QStringLiteral("matchSeat%1").arg(seat.colour + 1));
        const auto add = [&](const QString& text, Match::SeatUse use, int skill = 1) {
            row.use->addItem(text, static_cast<int>(use) * 16 + skill);
            if (use == seats[i].use && (use != Match::SeatUse::Computer || skill == seats[i].skill)) row.use->setCurrentIndex(row.use->count() - 1);
        };
        if (!seat.computer) add(tr("开一个窗口"), Match::SeatUse::Window);
        add(tr("电脑（简单）"), Match::SeatUse::Computer, 0);
        add(tr("电脑（中等）"), Match::SeatUse::Computer, 1);
        add(tr("电脑（疯狂）"), Match::SeatUse::Computer, 2);
        if (!seat.computer) add(tr("空着"), Match::SeatUse::Empty);
        const int line = static_cast<int>(i) + 1;
        grid->addWidget(row.main, line, 0, Qt::AlignCenter);
        grid->addWidget(new QLabel(name.isEmpty() ? title : title + QStringLiteral("  ") + name, this), line, 1);
        grid->addWidget(row.use, line, 2);
        if (Match::ChoosesRace(seat)) {
            row.race = new QComboBox(this);
            row.race->setObjectName(QStringLiteral("matchRace%1").arg(seat.colour + 1));
            for (const auto& [text, race] : {std::pair{tr("照地图"), 0}, {tr("人类"), 1}, {tr("兽人"), 2}, {tr("不死族"), 8}, {tr("暗夜精灵"), 4}, {tr("随机"), 0x20}}) {
                row.race->addItem(text, race);
                if (race == seats[i].race) row.race->setCurrentIndex(row.race->count() - 1);
            }
            grid->addWidget(row.race, line, 3);
        }
        if (i == last.main && seats[i].use == Match::SeatUse::Window) row.main->setChecked(true);
        connect(row.use, &QComboBox::currentIndexChanged, this, &MatchTestDialog::Changed);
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
            if (last.screen.isEmpty() ? screens[i] != own && screen_->currentIndex() <= 0 : screens[i]->name() == last.screen) screen_->setCurrentIndex(static_cast<int>(i));
        }
        line->addWidget(screen_);
        line->addStretch();
        layout->addLayout(line);
    }
    memory_ = new QLabel(this);
    memory_->setObjectName(QStringLiteral("matchMemory"));
    memory_->setWordWrap(true);
    layout->addWidget(memory_);
    auto* buttons = new QDialogButtonBox(this);
    start_ = new QPushButton(tr("开始测试"), this);
    start_->setObjectName(QStringLiteral("primaryButton"));
    start_->setDefault(true);
    buttons->addButton(start_, QDialogButtonBox::AcceptRole);
    buttons->addButton(tr("取消"), QDialogButtonBox::RejectRole);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
    Changed();
    start_->setFocus();
}

MatchTestChoice MatchTestDialog::Choice() const {
    MatchTestChoice choice;
    for (std::size_t i = 0; i < rows_.size(); ++i) {
        const auto& row = rows_[i];
        const int value = row.use->currentData().toInt();
        choice.seats.push_back({static_cast<Match::SeatUse>(value / 16), static_cast<std::uint8_t>(value % 16), static_cast<std::uint8_t>(row.race ? row.race->currentData().toInt() : 0)});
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
    bool chosen = false;
    for (std::size_t i = 0; i < rows_.size(); ++i) {
        const bool window = seats[i].use == Match::SeatUse::Window;
        rows_[i].main->setEnabled(window);
        if (rows_[i].race) rows_[i].race->setEnabled(seats[i].use != Match::SeatUse::Empty);
        if (window && !first) first = &rows_[i];
        chosen = chosen || (window && rows_[i].main->isChecked());
    }
    if (first && !chosen) first->main->setChecked(true);
    if (graphics_) {
        graphics_->setEnabled(windows > 1);
        graphics_->setChecked(choice.GraphicsOnlyMain());
    }
    const auto need = Match::MemoryFor(windows, !graphics_ ? 0 : graphics_->isChecked() ? (std::min)(windows, std::size_t{1}) : windows, mapBytes_);
    constexpr std::uint64_t rest = 1024ull * 1024 * 1024; // 留给桌面和编辑器
    QStringList notes;
    if (spare_.system && spare_.system < need.system + rest) notes << tr("内存大约还能用 %1 GB，这几个窗口大约要 %2 GB。").arg(Gigabytes(spare_.system), Gigabytes(need.system));
    if (spare_.video && spare_.video < need.video + rest) notes << tr("显存大约还能用 %1 GB，这几个窗口大约要 %2 GB。").arg(Gigabytes(spare_.video), Gigabytes(need.video));
    memory_->setText(notes.isEmpty() ? QString() : notes.join(QString()) + tr("可能会很卡。"));
    memory_->setVisible(!notes.isEmpty());
    start_->setEnabled(windows > 0);
}

} // namespace War3Map::QtApp
