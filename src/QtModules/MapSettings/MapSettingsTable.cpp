#include "MapSettingsTable.h"

#include <QColorDialog>
#include <QFont>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <set>

namespace War3Map::Modules {
namespace {
using Plugins::MapSettingType;

QString Text(const std::string& text) { return QString::fromStdString(text); }

std::optional<std::uint64_t> RowId(const QJsonObject& row) {
    const auto text = row.value(QStringLiteral("id")).toString().toStdString();
    std::uint64_t id = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), id);
    if (text.empty() || parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) return std::nullopt;
    return id;
}

QColor ColorOf(const QJsonValue& value) {
    const auto rgb = value.toArray();
    if (rgb.size() != 3) return QColor(Qt::white);
    return QColor::fromRgbF(static_cast<float>(rgb[0].toDouble()), static_cast<float>(rgb[1].toDouble()),
        static_cast<float>(rgb[2].toDouble()));
}

double Quantized(double value, int places) {
    if (places < 0) return value;
    const double scale = std::pow(10.0, places);
    return std::round(value * scale) / scale;
}

const Plugins::MapSettingField* Find(const Plugins::MapSettingField& field, std::string_view key) {
    const auto found = std::find_if(field.items.begin(), field.items.end(), [&](const Plugins::MapSettingField& item) { return item.key == key; });
    return found == field.items.end() ? nullptr : &*found;
}

// 列没有写默认值时的初值：数取 0 并夹到范围内，flag 为假，颜色为白。
QJsonValue PlainDefault(const Plugins::MapSettingField& item) {
    if (!item.defaultJson.empty()) {
        const auto document = QJsonDocument::fromJson(QByteArray::fromStdString("[" + item.defaultJson + "]"));
        if (document.isArray() && !document.array().isEmpty()) return document.array().first();
    }
    switch (item.type) {
    case MapSettingType::Flag: return false;
    case MapSettingType::Color: return QJsonArray{1, 1, 1};
    case MapSettingType::Integer: {
        if (!item.integers.empty()) return static_cast<double>(item.integers.front());
        [[fallthrough]];
    }
    default: {
        double value = 0;
        if (item.minimum) value = std::max(value, *item.minimum);
        if (item.maximum) value = std::min(value, *item.maximum);
        return value;
    }
    }
}
} // namespace

MapSettingsTable::MapSettingsTable(Plugins::MapSettingField field, Host host, CommitFunction commit, QWidget* parent)
    : QWidget(parent), field_(std::move(field)), host_(std::move(host)), commit_(std::move(commit)) {
    hasDerived_ = std::any_of(field_.items.begin(), field_.items.end(), [](const Plugins::MapSettingField& item) { return !item.derived.empty(); });
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    table_ = new QTableWidget(0, 0, this);
    if (!field_.objectName.empty()) table_->setObjectName(Text(field_.objectName));
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    table_->setMinimumHeight(140);
    layout->addWidget(table_, 1);
    buttons_ = new QHBoxLayout;
    count_ = new QLabel(this);
    buttons_->addWidget(count_);
    buttons_->addStretch();
    add_ = new QPushButton(tr("添加%1").arg(Text(field_.text)), this);
    buttons_->addWidget(add_);
    remove_ = new QPushButton(tr("删除%1").arg(Text(field_.text)), this);
    buttons_->addWidget(remove_);
    if (!field_.objectName.empty()) {
        count_->setObjectName(Text(field_.objectName) + QStringLiteral("Count"));
        add_->setObjectName(Text(field_.objectName) + QStringLiteral("Add"));
        remove_->setObjectName(Text(field_.objectName) + QStringLiteral("Remove"));
    }
    layout->addLayout(buttons_);

    connect(table_, &QTableWidget::cellChanged, this, &MapSettingsTable::EditCell);
    connect(table_, &QTableWidget::cellDoubleClicked, this, &MapSettingsTable::ChooseColor);
    connect(table_, &QTableWidget::itemSelectionChanged, this, [this] { UpdateButtons(); emit SelectionChanged(); });
    connect(add_, &QPushButton::clicked, this, &MapSettingsTable::AddAtCenter);
    connect(remove_, &QPushButton::clicked, this, &MapSettingsTable::RemoveSelected);
    Show({}, false);
}

std::vector<MapSettingsTable::Column> MapSettingsTable::VisibleColumns() const {
    // 有派生列时：平时显示派生列、不显示 z；原始字段模式反过来。
    std::vector<Column> columns;
    for (const auto& item : field_.items) {
        const bool derived = !item.derived.empty();
        if (hasDerived_ && (raw_ ? derived : item.key == "z")) continue;
        columns.push_back({&item, derived});
    }
    return columns;
}

std::optional<double> MapSettingsTable::Ground(const QJsonObject& row) const {
    if (raw_ || !hasDerived_ || !host_.ground) return std::nullopt;
    return host_.ground(row.value(QStringLiteral("x")).toDouble(), row.value(QStringLiteral("y")).toDouble());
}

QString MapSettingsTable::RowName(const QJsonObject& row) const {
    return Text(field_.text) + QLatin1Char(' ') + row.value(QStringLiteral("id")).toString();
}

void MapSettingsTable::Show(const QJsonArray& rows, bool raw) {
    // 刚添加的一行（提交推迟到下一轮事件循环）在这次显示时选中；其余按 id 保留原选中。
    const auto focus = pendingSelect_;
    pendingSelect_.reset();
    const auto selected = focus ? std::vector<QString>{*focus} : SelectedIds();
    shown_ = rows;
    raw_ = raw;
    columns_ = VisibleColumns();
    {
        const QSignalBlocker blocker(table_);
        const QSignalBlocker selectionBlocker(table_->selectionModel());
        table_->clearSelection();
        table_->setColumnCount(static_cast<int>(columns_.size()));
        QStringList headers;
        for (const auto& column : columns_) headers << (raw_ ? Text(column.item->key) : Text(column.item->text));
        table_->setHorizontalHeaderLabels(headers);
        for (int index = 0; index < static_cast<int>(columns_.size()); ++index)
            if (auto* header = table_->horizontalHeaderItem(index)) header->setToolTip(Text(columns_[static_cast<std::size_t>(index)].item->description));
        table_->setRowCount(static_cast<int>(shown_.size()));
        for (int row = 0; row < table_->rowCount(); ++row) {
            const auto entry = shown_[row].toObject();
            table_->setVerticalHeaderItem(row, new QTableWidgetItem(raw_ ? entry.value(QStringLiteral("id")).toString() : RowName(entry)));
            const auto ground = Ground(entry);
            for (int column = 0; column < static_cast<int>(columns_.size()); ++column) {
                const auto& info = columns_[static_cast<std::size_t>(column)];
                auto* item = new QTableWidgetItem;
                const auto key = QString::fromStdString(info.item->key);
                if (info.derived) {
                    const double z = entry.value(QStringLiteral("z")).toDouble();
                    item->setData(Qt::EditRole, ground ? z - *ground : z);
                    if (ground) {
                        item->setToolTip(tr("地面 %1 · 绝对高度 z %2").arg(*ground, 0, 'f', 1).arg(z, 0, 'f', 1));
                    } else {
                        // 算不出地面时这一格是绝对高度；斜体区分，悬停说明。
                        QFont font = item->font();
                        font.setItalic(true);
                        item->setFont(font);
                        item->setToolTip(tr("该点不在地形内：显示和修改的是绝对高度 z"));
                    }
                } else if (info.item->type == MapSettingType::Color) {
                    item->setFlags(item->flags() & ~Qt::ItemIsEditable);
                    const auto color = ColorOf(entry.value(key));
                    item->setData(Qt::DecorationRole, color);
                    item->setText(color.name());
                } else if (info.item->type == MapSettingType::Flag) {
                    item->setFlags((item->flags() & ~Qt::ItemIsEditable) | Qt::ItemIsUserCheckable);
                    item->setCheckState(entry.value(key).toBool() ? Qt::Checked : Qt::Unchecked);
                } else {
                    item->setData(Qt::EditRole, entry.value(key).toDouble());
                }
                table_->setItem(row, column, item);
            }
            const auto id = entry.value(QStringLiteral("id")).toString();
            if (std::find(selected.begin(), selected.end(), id) != selected.end()) {
                table_->selectionModel()->select(table_->model()->index(row, 0), QItemSelectionModel::Select | QItemSelectionModel::Rows);
                if (focus == id) {
                    table_->setCurrentCell(row, 0, QItemSelectionModel::NoUpdate);
                    table_->scrollToItem(table_->item(row, 0));
                }
            }
        }
    }
    count_->setText(QStringLiteral("%1 / %2").arg(shown_.size()).arg(field_.maxItems));
    UpdateButtons();
    emit SelectionChanged();
}

void MapSettingsTable::SetAvailable(bool available) {
    available_ = available;
    table_->setEnabled(available);
    UpdateButtons();
}

std::vector<QString> MapSettingsTable::SelectedIds() const {
    std::vector<QString> ids;
    for (const auto& index : table_->selectionModel()->selectedRows())
        if (index.row() < shown_.size()) ids.push_back(shown_[index.row()].toObject().value(QStringLiteral("id")).toString());
    std::sort(ids.begin(), ids.end(), [](const QString& a, const QString& b) {
        return a.size() != b.size() ? a.size() < b.size() : a < b;  // 十进制 id 按数值排
    });
    return ids;
}

void MapSettingsTable::SelectId(const QString& id) {
    for (int row = 0; row < shown_.size(); ++row) {
        if (shown_[row].toObject().value(QStringLiteral("id")).toString() != id) continue;
        table_->clearSelection();
        table_->selectRow(row);
        table_->scrollToItem(table_->item(row, 0));
        return;
    }
    pendingSelect_ = id;
}

void MapSettingsTable::InsertButton(QWidget* button) { buttons_->insertWidget(buttons_->indexOf(add_), button); }

void MapSettingsTable::SetCenterAddVisible(bool visible) { add_->setVisible(visible); }

void MapSettingsTable::UpdateButtons() {
    add_->setEnabled(available_ && static_cast<std::size_t>(shown_.size()) < field_.maxItems);
    remove_->setEnabled(available_ && table_->selectionModel()->hasSelection());
}

void MapSettingsTable::EditCell(int row, int column) {
    if (row < 0 || row >= shown_.size() || column < 0 || column >= static_cast<int>(columns_.size())) return;
    const auto& info = columns_[static_cast<std::size_t>(column)];
    if (info.item->type == MapSettingType::Color && !info.derived) return;
    auto entry = shown_[row].toObject();
    const auto key = QString::fromStdString(info.item->key);
    auto* cell = table_->item(row, column);
    QString label = tr("修改%1").arg(RowName(entry));
    if (info.derived) {
        entry.insert(QStringLiteral("z"), cell->data(Qt::EditRole).toDouble() + Ground(entry).value_or(0));
    } else if (info.item->type == MapSettingType::Flag) {
        const bool on = cell->checkState() == Qt::Checked;
        entry.insert(key, on);
        label = on ? tr("%1 %2").arg(RowName(entry), Text(info.item->text)) : tr("%1 不%2").arg(RowName(entry), Text(info.item->text));
    } else if (hasDerived_ && (key == QStringLiteral("x") || key == QStringLiteral("y"))) {
        // 移动时保持离地高度：z 跟着新位置的地面走；任一端算不出地面时 z 不动。
        const auto before = Ground(entry);
        entry.insert(key, cell->data(Qt::EditRole).toDouble());
        const auto after = Ground(entry);
        if (before && after) entry.insert(QStringLiteral("z"), entry.value(QStringLiteral("z")).toDouble() + *after - *before);
    } else {
        const double value = cell->data(Qt::EditRole).toDouble();
        entry.insert(key, info.item->type == MapSettingType::Integer ? std::round(value) : value);
    }
    auto next = shown_;
    next[row] = entry;
    commit_(std::move(next), label);
}

void MapSettingsTable::ChooseColor(int row, int column) {
    if (row < 0 || row >= shown_.size() || column < 0 || column >= static_cast<int>(columns_.size())) return;
    const auto& info = columns_[static_cast<std::size_t>(column)];
    if (info.derived || info.item->type != MapSettingType::Color) return;
    auto entry = shown_[row].toObject();
    const auto key = QString::fromStdString(info.item->key);
    const auto chosen = QColorDialog::getColor(ColorOf(entry.value(key)), this, RowName(entry) + Text(info.item->text));
    if (!chosen.isValid()) return;
    const int places = info.item->quantize;
    entry.insert(key, QJsonArray{Quantized(chosen.redF(), places), Quantized(chosen.greenF(), places), Quantized(chosen.blueF(), places)});
    auto next = shown_;
    next[row] = entry;
    commit_(std::move(next), tr("修改%1 的%2").arg(RowName(entry), Text(info.item->text)));
}

std::optional<QJsonObject> MapSettingsTable::NewRowAtCenter() const {
    if (static_cast<std::size_t>(shown_.size()) >= field_.maxItems) return std::nullopt;
    std::uint64_t highest = 0;
    for (const auto& value : shown_)
        if (const auto id = RowId(value.toObject())) highest = std::max(highest, *id);
    if (highest == std::numeric_limits<std::uint64_t>::max()) return std::nullopt;
    QJsonObject row{{QStringLiteral("id"), QString::number(highest + 1)}};
    const auto center = host_.center ? host_.center() : std::nullopt;
    for (const auto& item : field_.items) {
        if (!item.derived.empty()) continue;
        const auto key = QString::fromStdString(item.key);
        if (item.hostDefault == "map.centerX" && center) row.insert(key, center->x());
        else if (item.hostDefault == "map.centerY" && center) row.insert(key, center->y());
        else if (item.hostDefault.empty() || item.hostDefault == "map.centerX" || item.hostDefault == "map.centerY") row.insert(key, PlainDefault(item));
    }
    // 地面高度在 x、y 定下以后取：该点没有地形时用最低地面，再没有时只用偏移。
    for (const auto& item : field_.items) {
        if (item.hostDefault != "groundHeight") continue;
        const double x = row.value(QStringLiteral("x")).toDouble(), y = row.value(QStringLiteral("y")).toDouble();
        auto ground = host_.ground ? host_.ground(x, y) : std::nullopt;
        if (!ground && host_.lowest) ground = host_.lowest();
        row.insert(QString::fromStdString(item.key), ground.value_or(0) + item.hostOffset);
    }
    return row;
}

void MapSettingsTable::AddAtCenter() {
    const auto row = NewRowAtCenter();
    if (!row) return;
    auto next = shown_;
    next.append(*row);
    pendingSelect_ = row->value(QStringLiteral("id")).toString();
    commit_(std::move(next), tr("添加%1").arg(RowName(*row)));
}

void MapSettingsTable::RemoveSelected() {
    const auto selected = SelectedIds();
    const std::set<QString> ids(selected.begin(), selected.end());
    if (ids.empty()) return;
    QJsonArray next;
    for (const auto& value : shown_)
        if (!ids.contains(value.toObject().value(QStringLiteral("id")).toString())) next.append(value);
    commit_(std::move(next), tr("删除 %1 个%2").arg(ids.size()).arg(Text(field_.text)));
}

} // namespace War3Map::Modules
