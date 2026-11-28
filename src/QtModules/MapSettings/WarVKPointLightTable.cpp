#include "WarVKPointLightTable.h"
#include "EditorProject.h"

#include "War3MapCore/MapData/MapDataEditSession.h"
#include "War3MapCore/MapData/TerrainEditing.h"

#include <QColorDialog>
#include <QFont>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <set>

namespace War3Map::Modules {
namespace {
// 新点光离地 300。
constexpr double kDefaultHeight = 300;
// 列：X、Y、离地高度（原始字段为 z）、半径、颜色、强度。
enum Column : int { kX, kY, kHeight, kRadius, kColor, kIntensity, kColumns };

QColor LightColor(const MapData::WarVKPointLight& light) {
    return QColor::fromRgbF(static_cast<float>(light.red), static_cast<float>(light.green), static_cast<float>(light.blue));
}
} // namespace

std::optional<double> WarVKPointLightGround(const QtProject::EditorProject& project, double x, double y) {
    const auto* edits = project.MapEdits();
    const auto terrain = edits ? edits->Terrain() : nullptr;
    if (!terrain) return std::nullopt;
    const auto height = MapData::SampleGroundHeight(*terrain, x, y, MapData::TerrainHeightSource::RawWithRamps);
    return height ? std::optional<double>(*height) : std::nullopt;
}

WarVKPointLightTable::WarVKPointLightTable(QtProject::EditorProject& project, CommitFunction commit, QWidget* parent)
    : QWidget(parent), project_(project), commit_(std::move(commit)) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    table_ = new QTableWidget(0, kColumns, this);
    table_->setObjectName(QStringLiteral("mapWarVKPointLights"));
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    table_->setMinimumHeight(140);
    layout->addWidget(table_, 1);
    buttons_ = new QHBoxLayout;
    count_ = new QLabel(this);
    count_->setObjectName(QStringLiteral("mapWarVKPointLightCount"));
    buttons_->addWidget(count_);
    buttons_->addStretch();
    add_ = new QPushButton(tr("添加点光"), this);
    add_->setObjectName(QStringLiteral("mapWarVKAddPointLight"));
    buttons_->addWidget(add_);
    remove_ = new QPushButton(tr("删除点光"), this);
    remove_->setObjectName(QStringLiteral("mapWarVKRemovePointLight"));
    buttons_->addWidget(remove_);
    layout->addLayout(buttons_);

    connect(table_, &QTableWidget::cellChanged, this, &WarVKPointLightTable::EditCell);
    connect(table_, &QTableWidget::cellDoubleClicked, this, &WarVKPointLightTable::ChooseColor);
    connect(table_, &QTableWidget::itemSelectionChanged, this, [this] { UpdateButtons(); emit SelectionChanged(); });
    connect(add_, &QPushButton::clicked, this, &WarVKPointLightTable::AddAtCenter);
    connect(remove_, &QPushButton::clicked, this, &WarVKPointLightTable::RemoveSelected);
    Show({}, false);
}

std::optional<double> WarVKPointLightTable::Ground(const MapData::WarVKPointLight& light) const {
    return raw_ ? std::nullopt : WarVKPointLightGround(project_, light.x, light.y);
}

void WarVKPointLightTable::Show(const MapData::WarVKMapSettings& settings, bool raw) {
    // 刚添加或放置的一盏（提交推迟到下一轮事件循环）在这次显示时选中；其余按 id 保留原选中。
    const auto focus = pendingSelect_;
    pendingSelect_.reset();
    const auto selected = focus ? std::vector<std::uint64_t>{*focus} : SelectedIds();
    shown_ = settings;
    raw_ = raw;
    {
        const QSignalBlocker blocker(table_);
        const QSignalBlocker selectionBlocker(table_->selectionModel());
        table_->clearSelection();
        table_->setHorizontalHeaderLabels(raw_
            ? QStringList{QStringLiteral("x"), QStringLiteral("y"), QStringLiteral("z"), QStringLiteral("radius"),
                QStringLiteral("rgb"), QStringLiteral("intensity")}
            : QStringList{tr("X"), tr("Y"), tr("离地高度"), tr("半径"), tr("颜色"), tr("强度")});
        table_->setRowCount(static_cast<int>(shown_.pointLights.size()));
        for (int row = 0; row < table_->rowCount(); ++row) {
            const auto& light = shown_.pointLights[static_cast<std::size_t>(row)];
            table_->setVerticalHeaderItem(row, new QTableWidgetItem(raw_ ? QString::number(light.id) : tr("点光 %1").arg(light.id)));
            const auto ground = Ground(light);
            const double values[kColumns]{light.x, light.y, ground ? light.z - *ground : light.z, light.radius, 0, light.intensity};
            for (int column = 0; column < kColumns; ++column) {
                auto* item = new QTableWidgetItem;
                if (column == kColor) {
                    item->setFlags(item->flags() & ~Qt::ItemIsEditable);
                    item->setData(Qt::DecorationRole, LightColor(light));
                    item->setText(LightColor(light).name());
                } else {
                    item->setData(Qt::EditRole, values[column]);
                }
                if (column == kHeight && !raw_) {
                    if (ground) {
                        item->setToolTip(tr("地面 %1 · 绝对高度 z %2").arg(*ground, 0, 'f', 1).arg(light.z, 0, 'f', 1));
                    } else {
                        // 算不出地面时这一格是绝对高度；斜体区分，悬停说明。
                        QFont font = item->font();
                        font.setItalic(true);
                        item->setFont(font);
                        item->setToolTip(tr("该点不在地形内：显示和修改的是绝对高度 z"));
                    }
                }
                table_->setItem(row, column, item);
            }
            if (std::find(selected.begin(), selected.end(), light.id) != selected.end()) {
                table_->selectionModel()->select(table_->model()->index(row, 0),
                    QItemSelectionModel::Select | QItemSelectionModel::Rows);
                if (focus == light.id) {
                    table_->setCurrentCell(row, 0, QItemSelectionModel::NoUpdate);
                    table_->scrollToItem(table_->item(row, 0));
                }
            }
        }
    }
    count_->setText(QStringLiteral("%1 / %2").arg(shown_.pointLights.size()).arg(MapData::kWarVKMaxPointLights));
    UpdateButtons();
    emit SelectionChanged();
}

void WarVKPointLightTable::SetAvailable(bool available) {
    available_ = available;
    table_->setEnabled(available);
    UpdateButtons();
}

std::vector<std::uint64_t> WarVKPointLightTable::SelectedIds() const {
    std::vector<std::uint64_t> ids;
    for (const auto& index : table_->selectionModel()->selectedRows())
        if (index.row() < static_cast<int>(shown_.pointLights.size()))
            ids.push_back(shown_.pointLights[static_cast<std::size_t>(index.row())].id);
    std::sort(ids.begin(), ids.end());
    return ids;
}

void WarVKPointLightTable::SelectId(std::uint64_t id) {
    for (int row = 0; row < static_cast<int>(shown_.pointLights.size()); ++row) {
        if (shown_.pointLights[static_cast<std::size_t>(row)].id != id) continue;
        table_->clearSelection();
        table_->selectRow(row);
        table_->scrollToItem(table_->item(row, 0));
        return;
    }
    pendingSelect_ = id;
}

void WarVKPointLightTable::InsertButton(QWidget* button) {
    buttons_->insertWidget(buttons_->indexOf(add_), button);
}

void WarVKPointLightTable::SetCenterAddVisible(bool visible) { add_->setVisible(visible); }

void WarVKPointLightTable::UpdateButtons() {
    add_->setEnabled(available_ && shown_.pointLights.size() < MapData::kWarVKMaxPointLights);
    remove_->setEnabled(available_ && table_->selectionModel()->hasSelection());
}

void WarVKPointLightTable::EditCell(int row, int column) {
    if (row < 0 || row >= static_cast<int>(shown_.pointLights.size()) || column == kColor) return;
    auto next = shown_;
    auto& light = next.pointLights[static_cast<std::size_t>(row)];
    const double value = table_->item(row, column)->data(Qt::EditRole).toDouble();
    switch (column) {
    case kX:
    case kY: {
        // 移动时保持离地高度：z 跟着新位置的地面走；任一端算不出地面时 z 不动。
        const auto before = Ground(light);
        (column == kX ? light.x : light.y) = value;
        const auto after = Ground(light);
        if (before && after) light.z += *after - *before;
        break;
    }
    case kHeight: light.z = value + Ground(light).value_or(0); break;
    case kRadius: light.radius = value; break;
    case kIntensity: light.intensity = value; break;
    default: return;
    }
    commit_(std::move(next), tr("修改点光 %1").arg(light.id));
}

void WarVKPointLightTable::ChooseColor(int row, int column) {
    if (row < 0 || row >= static_cast<int>(shown_.pointLights.size()) || column != kColor) return;
    const auto chosen = QColorDialog::getColor(LightColor(shown_.pointLights[static_cast<std::size_t>(row)]), this, tr("点光颜色"));
    if (!chosen.isValid()) return;
    auto next = shown_;
    auto& light = next.pointLights[static_cast<std::size_t>(row)];
    light.red = chosen.redF(); light.green = chosen.greenF(); light.blue = chosen.blueF();
    commit_(std::move(next), tr("修改点光 %1 的颜色").arg(light.id));
}

void WarVKPointLightTable::AddAtCenter() {
    auto next = shown_;
    MapData::WarVKPointLight light;
    light.id = MapData::NextWarVKPointLightId(shown_);
    light.z = kDefaultHeight;
    if (const auto ground = project_.QueryWarVKMapGround(); ground.Succeeded() && ground.value) {
        light.x = (ground.value->west + ground.value->east) / 2;
        light.y = (ground.value->south + ground.value->north) / 2;
        light.z = WarVKPointLightGround(project_, light.x, light.y).value_or(ground.value->lowest) + kDefaultHeight;
    }
    next.pointLights.push_back(light);
    pendingSelect_ = light.id;
    commit_(std::move(next), tr("添加点光 %1").arg(light.id));
}

void WarVKPointLightTable::RemoveSelected() {
    const auto selected = SelectedIds();
    const std::set<std::uint64_t> ids(selected.begin(), selected.end());
    if (ids.empty()) return;
    auto next = shown_;
    std::erase_if(next.pointLights, [&ids](const MapData::WarVKPointLight& light) { return ids.contains(light.id); });
    commit_(std::move(next), tr("删除 %n 盏点光", nullptr, static_cast<int>(ids.size())));
}

} // namespace War3Map::Modules
