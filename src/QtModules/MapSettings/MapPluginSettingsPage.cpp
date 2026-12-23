#include "MapPluginSettingsPage.h"

#include "EditorProject.h"
#include "Icons/IconProvider.h"
#include "MapSettingsLogic.h"
#include "MapSettingsTable.h"
#include "ObjectNames.h"
#include "ProjectObjectCatalog.h"
#include "Widgets/DraftInput.h"
#include "War3MapCore/MapData/MapDataEditSession.h"
#include "War3MapCore/MapData/MapTerrain.h"
#include "War3MapCore/MapData/TerrainEditing.h"
#include "../../QtCommon/DiagnosticTimings.h"

#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QIcon>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPixmap>
#include <QPointer>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <limits>

namespace War3Map::Modules {
namespace {
using Plugins::MapSettingField;
using Plugins::MapSettingType;

QString Text(const std::string& text) { return QString::fromStdString(text); }

// 描述里的默认值（JSON 文本）→ 值；没写时为空值。
QJsonValue DefaultOf(const MapSettingField& item) {
    if (item.defaultJson.empty()) return {};
    const auto document = QJsonDocument::fromJson(QByteArray::fromStdString("[" + item.defaultJson + "]"));
    return document.isArray() && !document.array().isEmpty() ? document.array().first() : QJsonValue{};
}

double Quantized(double value, int places) {
    if (places < 0) return value;
    const double scale = std::pow(10.0, places);
    return std::round(value * scale) / scale;
}

// 数值框只显示有限位小数：显示值没被改动时沿用设置里的原值，避免改别的项时顺带把 Agent 写的精确值截短。
double Kept(double current, const QDoubleSpinBox* box) {
    const double scale = std::pow(10.0, box->decimals());
    return std::abs(box->value() - std::round(current * scale) / scale) < 0.5 / scale ? current : box->value();
}

QColor ColorOf(const QJsonValue& value) {
    const auto rgb = value.toArray();
    if (rgb.size() != 3) return QColor(Qt::white);
    return QColor::fromRgbF(static_cast<float>(rgb[0].toDouble()), static_cast<float>(rgb[1].toDouble()),
        static_cast<float>(rgb[2].toDouble()));
}

void ShowColor(QPushButton* button, const QColor& color) {
    QPixmap swatch(28, 14);
    swatch.fill(color);
    button->setIcon(QIcon(swatch));
    button->setText(color.name(QColor::HexRgb).toUpper());
}

QDoubleSpinBox* MakeSpin(const MapSettingField& item, QWidget* parent) {
    auto* box = new QDoubleSpinBox(parent);
    if (!item.objectName.empty()) box->setObjectName(Text(item.objectName));
    const int decimals = item.decimals >= 0 ? item.decimals : 3;
    box->setDecimals(decimals);
    double low = item.minimum.value_or(-1e12), high = item.maximum.value_or(1e12);
    if (item.maximumExclusive && item.maximum) high = *item.maximum - std::pow(10.0, -decimals);
    box->setRange(low, high);
    if (item.step > 0) box->setSingleStep(item.step);
    box->setPrefix(Text(item.prefix));
    box->setSuffix(Text(item.suffix));
    box->setWrapping(item.wrap);
    box->setToolTip(Text(item.description));
    return box;
}

QSpinBox* MakeIntegerSpin(const MapSettingField& item, QWidget* parent) {
    auto* box = new QSpinBox(parent);
    if (!item.objectName.empty()) box->setObjectName(Text(item.objectName));
    constexpr double kLow = std::numeric_limits<int>::min(), kHigh = std::numeric_limits<int>::max();
    box->setRange(static_cast<int>(std::clamp(item.minimum.value_or(kLow), kLow, kHigh)),
        static_cast<int>(std::clamp(item.maximum.value_or(kHigh), kLow, kHigh)));
    if (item.step > 0) box->setSingleStep(std::max(1, static_cast<int>(item.step)));
    box->setPrefix(Text(item.prefix));
    box->setSuffix(Text(item.suffix));
    box->setToolTip(Text(item.description));
    return box;
}

// 带可选值的整数：下拉框，显示名用 labels，没有时写“前缀 值 后缀”。
QComboBox* MakeIntegerChoice(const MapSettingField& item, QWidget* parent) {
    auto* box = new QComboBox(parent);
    if (!item.objectName.empty()) box->setObjectName(Text(item.objectName));
    for (std::size_t i = 0; i < item.integers.size(); ++i) {
        const auto value = item.integers[i];
        const auto text = i < item.labels.size() ? Text(item.labels[i]) : Text(item.prefix) + QString::number(value) + Text(item.suffix);
        box->addItem(text, static_cast<qlonglong>(value));
    }
    box->setToolTip(Text(item.description));
    return box;
}

void SetSwitch(QComboBox* box, const QJsonValue& value) {
    box->setCurrentIndex(!value.isBool() ? 0 : value.toBool() ? 1 : 2);
}

QJsonValue SwitchValue(const QComboBox* box) {
    const int value = box->currentData().toInt();
    return value < 0 ? QJsonValue{} : QJsonValue(value == 1);
}

// tuple 各项在原始字段里的序号：lines 格式逗号分开的位置，颜色占三个。
std::vector<int> FlatIndexes(const MapSettingField& field) {
    std::vector<int> indexes;
    int next = 0;
    for (const auto& item : field.items) {
        indexes.push_back(next);
        next += item.type == MapSettingType::Color ? 3 : 1;
    }
    return indexes;
}

ObjectData::ObjectType ObjectTypeOf(const std::string& name) {
    using ObjectData::ObjectType;
    if (name == "unit") return ObjectType::Unit;
    if (name == "item") return ObjectType::Item;
    if (name == "ability") return ObjectType::Ability;
    if (name == "buff") return ObjectType::Buff;
    if (name == "upgrade") return ObjectType::Upgrade;
    if (name == "destructable") return ObjectType::Destructable;
    return ObjectType::Doodad;
}
} // namespace

std::optional<double> MapGroundHeight(const QtProject::EditorProject& project, double x, double y) {
    const auto* edits = project.MapEdits();
    const auto terrain = edits ? edits->Terrain() : nullptr;
    if (!terrain) return std::nullopt;
    const auto height = MapData::SampleGroundHeight(*terrain, x, y, MapData::TerrainHeightSource::RawWithRamps);
    return height ? std::optional<double>(*height) : std::nullopt;
}

MapPluginSettingsPage::MapPluginSettingsPage(QtProject::EditorProject& project, std::string pluginId, QObject* context,
    std::function<QString()> blocked, std::function<void(const QString&)> report, bool raw, QWidget* parent)
    : QWidget(parent), project_(project), pluginId_(std::move(pluginId)), context_(context), blocked_(std::move(blocked)),
      report_(std::move(report)), raw_(raw) {
    entries_ = Plugins::RuntimePluginMapSettings();
    if (const auto* entry = Plugins::FindPluginMapSettings(*entries_, pluginId_)) schema_ = &entry->schema;
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    auto* form = new QFormLayout;
    form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    form->setHorizontalSpacing(16);
    form->setVerticalSpacing(9);
    layout->addLayout(form);
    QString problemName = QStringLiteral("mapPluginSettingsProblem");
    if (schema_) {
        if (!schema_->objectName.empty()) {
            setObjectName(Text(schema_->objectName));
            problemName = objectName().endsWith(QStringLiteral("Page")) ? objectName().chopped(4) + QStringLiteral("Problem")
                : objectName() + QStringLiteral("Problem");
        }
        for (const auto& field : schema_->fields) AddField(form, field);
    }
    problem_ = new QLabel(this);
    problem_->setObjectName(problemName);
    problem_->setWordWrap(true);
    problem_->setVisible(false);
    layout->addWidget(problem_);
    // 待保存导入被其他入口改动（资源页替换、物编勾选、助手修改）时重新读取。
    connect(&project_, &QtProject::EditorProject::ImportsChanged, this, &MapPluginSettingsPage::Fill);
    SetRaw(raw);
}

void MapPluginSettingsPage::AddCaption(QFormLayout* form, const QString& display, const QString& raw, QWidget* field) {
    auto* label = new QLabel(this);
    label->setBuddy(field);
    captions_.push_back({label, display, raw});
    form->addRow(label, field);
}

MapSettingsTable* MapPluginSettingsPage::Table(std::string_view key) const {
    for (const auto& [name, table] : tables_) if (name == key) return table;
    return nullptr;
}

void MapPluginSettingsPage::AddField(QFormLayout* form, const MapSettingField& field) {
    const auto key = Text(field.key);
    const auto label = tr("修改%1").arg(Text(field.text));
    const auto* f = &field;
    switch (field.type) {
    case MapSettingType::Enum: {
        auto* box = new QComboBox(this);
        if (!field.objectName.empty()) box->setObjectName(Text(field.objectName));
        box->setToolTip(Text(field.description));
        if (!field.always) box->addItem(tr("不设置"), QVariant());
        for (const auto& value : field.values) box->addItem(Text(value), Text(value));
        AddCaption(form, Text(field.text), key, box);
        bindings_.push_back({[this, box, f, key] {
            const QSignalBlocker blocker(box);
            const int offset = f->always ? 0 : 1;
            for (std::size_t i = 0; i < f->values.size(); ++i)
                box->setItemText(static_cast<int>(i) + offset, !raw_ && i < f->labels.size() ? Text(f->labels[i]) : Text(f->values[i]));
            const int found = box->findData(current_.value(key).toString());
            box->setCurrentIndex(current_.contains(key) && found >= 0 ? found : 0);
        }, {box}});
        connect(box, qOverload<int>(&QComboBox::currentIndexChanged), this, [this, box, key, label](int) {
            auto next = current_;
            if (box->currentData().isNull()) next.remove(key); else next.insert(key, box->currentData().toString());
            Commit(std::move(next), label);
        });
        break;
    }
    case MapSettingType::Number:
    case MapSettingType::Integer: {
        // 顶层数值：不是 always 时前面带“启用”勾选。
        auto* row = new QWidget(this);
        auto* rowLayout = new QHBoxLayout(row);
        rowLayout->setContentsMargins(0, 0, 0, 0);
        QCheckBox* enable = nullptr;
        if (!field.always) {
            enable = new QCheckBox(tr("启用"), row);
            rowLayout->addWidget(enable);
        }
        QDoubleSpinBox* number = field.type == MapSettingType::Number ? MakeSpin(field, row) : nullptr;
        QSpinBox* integer = field.type == MapSettingType::Integer ? MakeIntegerSpin(field, row) : nullptr;
        QWidget* spin = number ? static_cast<QWidget*>(number) : integer;
        rowLayout->addWidget(spin, 1);
        AddCaption(form, Text(field.text), key, row);
        std::vector<QWidget*> widgets{spin};
        if (enable) widgets.push_back(enable);
        bindings_.push_back({[this, enable, number, integer, f, key] {
            const QSignalBlocker a(number), b(integer), c(enable);
            const auto value = current_.contains(key) ? current_.value(key) : DefaultOf(*f);
            if (number) number->setValue(value.toDouble());
            if (integer) integer->setValue(value.toInt());
            if (enable) enable->setChecked(current_.contains(key));
            (number ? static_cast<QWidget*>(number) : integer)->setEnabled(!enable || current_.contains(key));
        }, widgets});
        const auto commit = [this, enable, number, integer, key, label] {
            auto next = current_;
            if (enable && !enable->isChecked()) next.remove(key);
            else if (number) next.insert(key, Kept(current_.value(key).toDouble(number->value()), number));
            else next.insert(key, integer->value());
            Commit(std::move(next), label);
        };
        if (enable) connect(enable, &QCheckBox::toggled, this, commit);
        if (number) { UiKit::WatchDraftInput(*number); connect(number, &QDoubleSpinBox::editingFinished, this, commit); }
        if (integer) { UiKit::WatchDraftInput(*integer); connect(integer, &QSpinBox::editingFinished, this, commit); }
        break;
    }
    case MapSettingType::Switch: {
        auto* box = new QComboBox(this);
        if (!field.objectName.empty()) box->setObjectName(Text(field.objectName));
        box->setToolTip(Text(field.description));
        box->addItem(tr("不设置"), -1);
        box->addItem(tr("开"), 1);
        box->addItem(tr("关"), 0);
        AddCaption(form, Text(field.text), key, box);
        // 不设置而 implied 成立时显示实际生效的值，“不设置”项不可选；没改动时保持不设置。
        const auto implied = [this, f]() -> QJsonValue {
            const auto value = Plugins::ImpliedMapSettingValue(*schema_, currentJson_, f->key);
            return value ? QJsonValue(*value == "true") : QJsonValue{};
        };
        bindings_.push_back({[this, box, key, implied] {
            const QSignalBlocker blocker(box);
            const auto effective = current_.contains(key) ? current_.value(key) : implied();
            SetSwitch(box, effective);
            if (auto* model = qobject_cast<QStandardItemModel*>(box->model()))
                if (auto* item = model->item(0)) item->setEnabled(current_.contains(key) || effective.isUndefined() || effective.isNull());
        }, {box}});
        connect(box, qOverload<int>(&QComboBox::currentIndexChanged), this, [this, box, key, label, implied](int) {
            const auto shown = SwitchValue(box);
            auto next = current_;
            if (!current_.contains(key) && shown == implied()) return;
            if (shown.isUndefined() || shown.isNull()) next.remove(key); else next.insert(key, shown);
            Commit(std::move(next), label);
        });
        break;
    }
    case MapSettingType::String: {
        QWidget* control = nullptr;
        QComboBox* models = nullptr;
        QLineEdit* line = nullptr;
        if (field.format == "modelPath") {
            // 模型路径：列出地图里（含待保存导入）的模型文件，也可直接输入游戏路径；正斜杠按反斜杠写。
            models = new QComboBox(this);
            models->setEditable(true);
            models->setInsertPolicy(QComboBox::NoInsert);
            models->setMaxVisibleItems(20);
            line = models->lineEdit();
            control = models;
        } else {
            line = new QLineEdit(this);
            control = line;
        }
        if (!field.objectName.empty()) control->setObjectName(Text(field.objectName));
        control->setToolTip(Text(field.description));
        AddCaption(form, Text(field.text), key, control);
        bindings_.push_back({[this, models, line, key] {
            const QSignalBlocker a(models), b(line);
            if (models) {
                QStringList paths;
                for (const auto& entry : project_.AssetEntries()) {
                    const auto lower = entry.path.toLower();
                    if (lower.endsWith(QStringLiteral(".mdx")) || lower.endsWith(QStringLiteral(".mdl"))) paths << entry.path;
                }
                paths.sort(Qt::CaseInsensitive);
                models->clear();
                models->addItem(QString());
                models->addItems(paths);
                models->setEditText(current_.value(key).toString());
            } else {
                line->setText(current_.value(key).toString());
            }
        }, {control}});
        const auto commit = [this, line, f, key, label] {
            auto text = line->text().trimmed();
            if (f->format == "modelPath") text.replace(QLatin1Char('/'), QLatin1Char('\\'));
            auto next = current_;
            if (text.isEmpty() && !f->always) next.remove(key); else next.insert(key, text);
            Commit(std::move(next), label);
        };
        if (models) connect(models, qOverload<int>(&QComboBox::activated), this, commit);
        UiKit::WatchDraftInput(*line);
        connect(line, &QLineEdit::editingFinished, this, commit);
        break;
    }
    case MapSettingType::Rawcodes: {
        auto* box = new QWidget(this);
        auto* boxLayout = new QVBoxLayout(box);
        boxLayout->setContentsMargins(0, 0, 0, 0);
        auto* list = new QListWidget(box);
        if (!field.objectName.empty()) list->setObjectName(Text(field.objectName));
        list->setSelectionMode(QAbstractItemView::ExtendedSelection);
        list->setIconSize(QSize(24, 24));
        list->setMinimumHeight(160);
        list->setToolTip(Text(field.description));
        boxLayout->addWidget(list);
        auto* buttons = new QHBoxLayout;
        auto* count = new QLabel(box);
        buttons->addWidget(count);
        buttons->addStretch();
        auto* remove = new QPushButton(field.removeText.empty() ? tr("移除所选") : Text(field.removeText), box);
        buttons->addWidget(remove);
        boxLayout->addLayout(buttons);
        // 描述写了 count/removeObjectName 时用它（沿用旧页面名字），否则是 objectName 加后缀。
        if (!field.countObjectName.empty()) count->setObjectName(Text(field.countObjectName));
        else if (!field.objectName.empty()) count->setObjectName(Text(field.objectName) + QStringLiteral("Count"));
        if (!field.removeObjectName.empty()) remove->setObjectName(Text(field.removeObjectName));
        else if (!field.objectName.empty()) remove->setObjectName(Text(field.objectName) + QStringLiteral("Remove"));
        AddCaption(form, Text(field.text), key, box);
        bindings_.push_back({[this, list, count, remove, f, key] {
            if (!f->objectType.empty() && !project_.standardCatalog_) (void)QtProject::EnsureProjectObjectCatalog(project_);
            list->clear();
            const auto codes = current_.value(key).toArray();
            for (const auto& value : codes) {
                const auto raw = value.toString();
                auto* item = new QListWidgetItem(raw, list);
                item->setData(Qt::UserRole, raw);
                item->setToolTip(raw);
                if (raw_ || f->objectType.empty()) continue;
                const auto shown = ResolveProjectObjectPresentation(project_, {ObjectTypeOf(f->objectType), raw.toStdString()});
                if (!shown.name.isEmpty()) item->setText(shown.name + QStringLiteral(" (") + raw + QChar(')'));
                if (project_.iconProvider_ && !shown.iconPath.isEmpty()) item->setIcon(project_.iconProvider_->IconForTexture(shown.iconPath));
            }
            count->setText(QStringLiteral("%1 / %2").arg(codes.size()).arg(f->maxItems));
            remove->setEnabled(false);
        }, {list, remove}});
        connect(list, &QListWidget::itemSelectionChanged, this, [list, remove] { remove->setEnabled(!list->selectedItems().isEmpty()); });
        connect(remove, &QPushButton::clicked, this, [this, list, f, key] {
            QStringList removed;
            for (const auto* item : list->selectedItems()) removed << item->data(Qt::UserRole).toString();
            QJsonArray kept;
            for (const auto& value : current_.value(key).toArray()) if (!removed.contains(value.toString())) kept.append(value);
            if (removed.isEmpty()) return;
            auto next = current_;
            if (kept.isEmpty()) next.remove(key); else next.insert(key, kept);
            Commit(std::move(next), tr("移除 %1 个%2").arg(removed.size()).arg(Text(f->text)));
        });
        break;
    }
    case MapSettingType::Tuple:
        AddTuple(form, field);
        break;
    case MapSettingType::Table: {
        MapSettingsTable::Host host;
        host.ground = [this](double x, double y) { return MapGroundHeight(project_, x, y); };
        host.center = [this]() -> std::optional<QPointF> {
            const auto ground = project_.QueryWarVKMapGround();
            if (!ground.Succeeded() || !ground.value) return std::nullopt;
            return QPointF((ground.value->west + ground.value->east) / 2, (ground.value->south + ground.value->north) / 2);
        };
        host.lowest = [this]() -> std::optional<double> {
            const auto ground = project_.QueryWarVKMapGround();
            return ground.Succeeded() && ground.value ? std::optional<double>(ground.value->lowest) : std::nullopt;
        };
        auto* table = new MapSettingsTable(field, std::move(host), [this, key](QJsonArray rows, const QString& rowLabel) {
            auto next = current_;
            if (rows.isEmpty()) next.remove(key); else next.insert(key, rows);
            Commit(std::move(next), rowLabel);
        }, this);
        tables_.emplace_back(field.key, table);
        AddCaption(form, Text(field.text), key, table);
        bindings_.push_back({[this, table, key] { table->Show(current_.value(key).toArray(), raw_); }, {}});
        break;
    }
    default:
        break;
    }
}

void MapPluginSettingsPage::AddTuple(QFormLayout* form, const MapSettingField& field) {
    const auto key = Text(field.key);
    const auto* f = &field;
    const auto indexes = FlatIndexes(field);
    // 标题行：不是 always 时带“启用”；颜色项和 flag 项放在这一行。
    auto* header = new QWidget(this);
    auto* headerLayout = new QHBoxLayout(header);
    headerLayout->setContentsMargins(0, 0, 0, 0);
    QCheckBox* enable = nullptr;
    if (!field.always) {
        enable = new QCheckBox(tr("启用"), header);
        if (!field.objectName.empty()) enable->setObjectName(Text(field.objectName));
        enable->setToolTip(Text(field.description));
        headerLayout->addWidget(enable);
    }
    struct ItemControl {
        const MapSettingField* item = nullptr;
        QDoubleSpinBox* number = nullptr;
        QSpinBox* integer = nullptr;
        QComboBox* choice = nullptr;
        QPushButton* color = nullptr;
        QCheckBox* flag = nullptr;
    };
    auto controls = std::make_shared<std::vector<ItemControl>>();
    for (std::size_t i = 0; i < field.items.size(); ++i) {
        const auto& item = field.items[i];
        ItemControl control{&item};
        if (item.type == MapSettingType::Color) {
            control.color = new QPushButton(header);
            if (!item.objectName.empty()) control.color->setObjectName(Text(item.objectName));
            control.color->setIconSize(QSize(28, 14));
            headerLayout->addWidget(control.color);
        } else if (item.type == MapSettingType::Flag) {
            control.flag = new QCheckBox(Text(item.text), header);
            if (!item.objectName.empty()) control.flag->setObjectName(Text(item.objectName));
            headerLayout->addWidget(control.flag);
        }
        controls->push_back(control);
    }
    headerLayout->addStretch();
    const bool headerUsed = enable || std::any_of(controls->begin(), controls->end(),
        [](const ItemControl& control) { return control.color || control.flag; });
    if (headerUsed) AddCaption(form, Text(field.text), key, header);
    else header->hide();
    for (std::size_t i = 0; i < field.items.size(); ++i) {
        auto& control = (*controls)[i];
        const auto& item = field.items[i];
        const auto raw = key + QLatin1Char('[') + QString::number(indexes[i]) + QLatin1Char(']');
        if (item.type == MapSettingType::Number) {
            control.number = MakeSpin(item, this);
            AddCaption(form, Text(item.text), raw, control.number);
            tooltipTargets_[field.key + "." + item.key] = control.number;
        } else if (item.type == MapSettingType::Integer) {
            if (!item.integers.empty()) {
                control.choice = MakeIntegerChoice(item, this);
                AddCaption(form, Text(item.text), raw, control.choice);
            } else {
                control.integer = MakeIntegerSpin(item, this);
                AddCaption(form, Text(item.text), raw, control.integer);
            }
        }
    }
    std::vector<QWidget*> widgets;
    if (enable) widgets.push_back(enable);
    for (const auto& control : *controls)
        for (QWidget* widget : std::initializer_list<QWidget*>{control.number, control.integer, control.choice, control.color, control.flag})
            if (widget) widgets.push_back(widget);
    // 当前值；没有设时取各项默认值显示。
    const auto shownValue = [this, f, key] {
        auto value = current_.value(key).toObject();
        for (const auto& item : f->items)
            if (!value.contains(Text(item.key))) value.insert(Text(item.key), DefaultOf(item).isUndefined() ? QJsonValue(0) : DefaultOf(item));
        return value;
    };
    bindings_.push_back({[this, enable, controls, key, shownValue] {
        const bool present = current_.contains(key);
        const auto value = shownValue();
        if (enable) {
            const QSignalBlocker blocker(enable);
            enable->setChecked(present);
        }
        const bool active = present || !enable;
        for (auto& control : *controls) {
            const auto itemKey = Text(control.item->key);
            const auto entry = value.value(itemKey);
            if (control.number) { const QSignalBlocker b(control.number); control.number->setValue(entry.toDouble()); control.number->setEnabled(active); }
            if (control.integer) { const QSignalBlocker b(control.integer); control.integer->setValue(entry.toInt()); control.integer->setEnabled(active); }
            if (control.choice) {
                const QSignalBlocker b(control.choice);
                control.choice->setCurrentIndex(std::max(0, control.choice->findData(static_cast<qlonglong>(entry.toDouble()))));
                control.choice->setEnabled(active);
            }
            if (control.color) { ShowColor(control.color, ColorOf(entry)); control.color->setEnabled(active); }
            if (control.flag) { const QSignalBlocker b(control.flag); control.flag->setChecked(entry.toBool()); control.flag->setEnabled(active); }
        }
    }, widgets});
    // 改一项：其余项按显示值（数值框沿用未改动的原值），不设时用默认值。
    const auto edited = [this, enable, controls, key, shownValue] {
        auto next = current_;
        if (enable && !enable->isChecked()) { next.remove(key); return next; }
        const auto old = shownValue();
        QJsonObject value = current_.value(key).toObject();  // 不认识的项（不该有）原样留着由校验拒绝
        for (const auto& control : *controls) {
            const auto itemKey = Text(control.item->key);
            if (control.number) value.insert(itemKey, Kept(old.value(itemKey).toDouble(), control.number));
            else if (control.integer) value.insert(itemKey, control.integer->value());
            else if (control.choice) value.insert(itemKey, control.choice->currentData().toLongLong());
            else if (control.color) value.insert(itemKey, old.value(itemKey));
            else if (control.flag) value.insert(itemKey, control.flag->isChecked());
        }
        next.insert(key, value);
        return next;
    };
    if (enable) connect(enable, &QCheckBox::toggled, this, [this, edited, f] { Commit(edited(), tr("修改%1").arg(Text(f->text))); });
    for (const auto& control : *controls) {
        const auto label = tr("修改%1").arg(Text(control.item->text));
        if (control.number) { UiKit::WatchDraftInput(*control.number); connect(control.number, &QDoubleSpinBox::editingFinished, this, [this, edited, label] { Commit(edited(), label); }); }
        if (control.integer) { UiKit::WatchDraftInput(*control.integer); connect(control.integer, &QSpinBox::editingFinished, this, [this, edited, label] { Commit(edited(), label); }); }
        if (control.choice)
            connect(control.choice, qOverload<int>(&QComboBox::currentIndexChanged), this, [this, edited, label](int) { Commit(edited(), label); });
        if (control.flag) connect(control.flag, &QCheckBox::toggled, this, [this, edited, label](bool) { Commit(edited(), label); });
        if (control.color) {
            const auto* item = control.item;
            connect(control.color, &QPushButton::clicked, this, [this, edited, item, key, label, shownValue] {
                const auto itemKey = Text(item->key);
                const auto picked = QColorDialog::getColor(ColorOf(shownValue().value(itemKey)), this, Text(item->text));
                if (!picked.isValid()) return;
                auto next = edited();
                auto value = next.value(key).toObject();
                // 颜色对话框取的是 8 位分量；描述写了 quantize 时取到那么多位小数（4 位：204 → 0.8）。
                const auto channel = [item](int component) { return Quantized(component / 255.0, item->quantize < 0 ? 17 : item->quantize); };
                value.insert(itemKey, QJsonArray{item->quantize < 0 ? picked.redF() : channel(picked.red()),
                    item->quantize < 0 ? picked.greenF() : channel(picked.green()), item->quantize < 0 ? picked.blueF() : channel(picked.blue())});
                next.insert(key, value);
                Commit(std::move(next), label);
            });
        }
    }
}

void MapPluginSettingsPage::SetRaw(bool raw) {
    raw_ = raw;
    for (const auto& caption : captions_) caption.widget->setText(raw ? caption.raw : caption.display);
    Fill();
}

void MapPluginSettingsPage::Fill() {
    QtCommon::DiagnosticTimingScope refreshTiming("refresh-plugin-settings-page");
    const auto read = project_.QueryPluginMapSettings(pluginId_);
    const bool ok = schema_ && read.Succeeded() && read.value;
    for (const auto& binding : bindings_)
        for (QWidget* widget : binding.widgets) widget->setEnabled(ok);
    for (const auto& [name, table] : tables_) table->SetAvailable(ok);
    if (!ok) {
        problem_->setText(read.diagnostics.empty() ? tr("无法读取插件“%1”的地图设置。").arg(Text(pluginId_))
            : Text(read.diagnostics.front().code + " · " + read.diagnostics.front().message));
        problem_->setVisible(true);
        return;
    }
    currentJson_ = read.value->value;
    current_ = QJsonDocument::fromJson(QByteArray::fromStdString(currentJson_)).object();
    // 不阻止修改的提醒：描述里的检查，加上插件登记的补充逻辑（如按当前地形算不出的云海盒，保存时会拒绝）。
    auto problems = read.value->notes;
    for (const auto& [name, widget] : tooltipTargets_) widget->setToolTip({});
    for (const auto& field : schema_->fields)
        for (const auto& item : field.items)
            if (const auto found = tooltipTargets_.find(field.key + "." + item.key); found != tooltipTargets_.end())
                found->second->setToolTip(Text(item.description));
    if (const auto logic = FindMapSettingsLogic(pluginId_)) {
        auto extra = logic(project_, current_);
        for (const auto& [name, tip] : extra.tooltips)
            if (const auto found = tooltipTargets_.find(name); found != tooltipTargets_.end()) found->second->setToolTip(tip);
        problems.insert(problems.end(), extra.diagnostics.begin(), extra.diagnostics.end());
    }
    QStringList lines;
    for (const auto& problem : problems) lines << Text(problem.code + " · " + problem.message);
    // 地图里有本版描述没有的键（新版插件写的）：原样保留，写出时排在认识的键后面。
    int unknown = 0;
    for (auto it = current_.begin(); it != current_.end(); ++it)
        if (std::none_of(schema_->fields.begin(), schema_->fields.end(), [&](const auto& field) { return Text(field.key) == it.key(); })) ++unknown;
    if (unknown) lines << tr("有 %1 个设置本版插件不认识，原样保留。").arg(unknown);
    problem_->setText(lines.join(QLatin1Char('\n')));
    problem_->setVisible(!lines.isEmpty());
    for (const auto& binding : bindings_) binding.show();
}

void MapPluginSettingsPage::Commit(QJsonObject next, const QString& label) {
    if (next == current_) { Fill(); return; }
    if (const auto reason = blocked_ ? blocked_() : QString{}; !reason.isEmpty()) {
        if (report_) report_(reason);
        Fill();
        return;
    }
    // 发布会让地图设置页重建本页：推迟到事件循环下一轮，不在本页控件的信号处理里删掉自己。
    const auto json = QJsonDocument(next).toJson(QJsonDocument::Compact).toStdString();
    QTimer::singleShot(0, context_, [project = &project_, page = QPointer<MapPluginSettingsPage>(this), pluginId = pluginId_, json, label,
        report = report_] {
        const auto status = project->EditPluginMapSettings(pluginId, json, label);
        if (status.Succeeded()) return;
        if (report && !status.diagnostics.empty())
            report(QString::fromStdString(status.diagnostics.front().code + " · " + status.diagnostics.front().message));
        if (page) page->Fill();
    });
}

} // namespace War3Map::Modules
