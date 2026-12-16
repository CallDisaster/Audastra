#include "PluginPanelView.h"
#include "War3MapCore/Plugins/PluginConsent.h"
#include <QJsonDocument>
#include <QSettings>

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMouseEvent>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <limits>

namespace War3Map::QtApp {
namespace {

// 一个面板最多建这么多控件、嵌套这么深；超出的部分不建，末尾写一行说明。
constexpr int kMaxWidgets = 2000;
// 列表的行不是控件，单独限量：一张列表最多这么多行，够列出大地图的全部对象。
constexpr int kMaxListRows = 20000;
constexpr int kMaxDepth = 16;

QString TextOf(const QJsonObject& node, const char* key) { return node.value(QLatin1String(key)).toString(); }

QJsonArray ItemsOf(const QJsonObject& node, const char* key) {
    const auto value = node.value(QLatin1String(key));
    return value.isArray() ? value.toArray() : QJsonArray{};
}

} // namespace

PluginPanelView::PluginPanelView(SettingReader reader, QWidget* parent) : QWidget(parent), reader_(std::move(reader)) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    scroll_ = new QScrollArea(this);
    scroll_->setWidgetResizable(true);
    scroll_->setFrameShape(QFrame::NoFrame);
    layout->addWidget(scroll_);
}

void PluginPanelView::Clear() {
    // 重画可能发生在旧控件自己的信号里（按钮、列表双击、属性改动）：先从滚动区取下再延后删除。
    // QScrollArea::setWidget 会当场删掉旧的内容，控件的信号返回后 Qt 还要用它。
    if (content_) {
        if (scroll_->widget() == content_) scroll_->takeWidget();
        content_->hide();
        content_->deleteLater();
    }
    content_ = new QWidget;
    content_->setObjectName(QStringLiteral("pluginPanelContent"));
    widgets_ = 0;
}

void PluginPanelView::ShowError(const QString& message) {
    Clear();
    auto* layout = new QVBoxLayout(content_);
    auto* label = new QLabel(message, content_);
    label->setObjectName(QStringLiteral("pluginPanelError"));
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(label);
    layout->addStretch(1);
    scroll_->setWidget(content_);
}

QJsonValue PluginPanelView::ReadPluginSetting(std::string_view pluginId, const QString& key) {
    const auto full = Plugins::PluginSettingsKey(pluginId, key.toStdString());
    if (!full.Succeeded() || !full.value) return QJsonValue::Undefined;
    const auto stored = QSettings().value(QString::fromStdString(*full.value));
    if (!stored.isValid()) return QJsonValue::Undefined;
    // 存的是一个 JSON 值的文本：包一层数组再取出来，标量也能解析。
    const auto document = QJsonDocument::fromJson("[" + stored.toString().toUtf8() + "]");
    return document.isArray() && document.array().size() == 1 ? document.array().at(0) : QJsonValue(QJsonValue::Undefined);
}

bool PluginPanelView::WritePluginSetting(std::string_view pluginId, const QString& key, const QJsonValue& value) {
    const auto full = Plugins::PluginSettingsKey(pluginId, key.toStdString());
    if (!full.Succeeded() || !full.value) return false;
    auto text = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    text = text.mid(1, text.size() - 2);
    QSettings().setValue(QString::fromStdString(*full.value), QString::fromUtf8(text));
    return true;
}

namespace {

// 画布：按插件给的形状列表画（线、矩形、文字），点击时按矩形从后往前做命中测试。坐标是逻辑像素，高 DPI 由 Qt 处理。
class PluginCanvas final : public QWidget {
public:
    using Clicked = std::function<void(double x, double y, const QJsonValue& id)>;
    static constexpr int kMaxShapes = 5000;

    PluginCanvas(const QJsonObject& item, Clicked clicked, QWidget* parent) : QWidget(parent), clicked_(std::move(clicked)) {
        setObjectName(QStringLiteral("pluginCanvas"));
        const auto width = std::clamp(item.value(QLatin1String("width")).toInt(200), 16, 4096);
        const auto height = std::clamp(item.value(QLatin1String("height")).toInt(120), 16, 4096);
        setFixedSize(width, height);
        background_ = Color(item.value(QLatin1String("background")), palette().color(QPalette::Base));
        for (const auto& value : item.value(QLatin1String("shapes")).toArray()) {
            if (shapes_.size() >= kMaxShapes) break;
            if (value.isObject()) shapes_.push_back(value.toObject());
        }
        if (clicked_) setCursor(Qt::PointingHandCursor);
    }

    [[nodiscard]] qsizetype ShapeCount() const noexcept { return shapes_.size(); }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.fillRect(rect(), background_);
        const auto text = palette().color(QPalette::Text);
        for (const auto& shape : shapes_) {
            const auto kind = shape.value(QLatin1String("kind")).toString();
            const auto number = [&shape](const char* key) { return shape.value(QLatin1String(key)).toDouble(0.0); };
            const auto width = std::clamp(shape.value(QLatin1String("width")).toDouble(1.0), 0.5, 32.0);
            if (kind == QLatin1String("line")) {
                painter.setPen(QPen(Color(shape.value(QLatin1String("color")), text), width));
                painter.drawLine(QPointF(number("x1"), number("y1")), QPointF(number("x2"), number("y2")));
            } else if (kind == QLatin1String("rect")) {
                const QRectF area(number("x"), number("y"), number("w"), number("h"));
                if (shape.contains(QLatin1String("fill"))) painter.fillRect(area, Color(shape.value(QLatin1String("fill")), text));
                if (shape.contains(QLatin1String("stroke"))) {
                    painter.setPen(QPen(Color(shape.value(QLatin1String("stroke")), text), width));
                    painter.setBrush(Qt::NoBrush);
                    painter.drawRect(area);
                }
            } else if (kind == QLatin1String("text")) {
                painter.setPen(Color(shape.value(QLatin1String("color")), text));
                painter.drawText(QPointF(number("x"), number("y")), shape.value(QLatin1String("text")).toString().left(256));
            }
        }
    }

    void mousePressEvent(QMouseEvent* event) override {
        if (!clicked_ || event->button() != Qt::LeftButton) return QWidget::mousePressEvent(event);
        const auto point = event->position();
        QJsonValue hit = QJsonValue::Null;
        for (auto it = shapes_.crbegin(); it != shapes_.crend(); ++it) {
            if (it->value(QLatin1String("kind")).toString() != QLatin1String("rect") || !it->contains(QLatin1String("id"))) continue;
            const QRectF area(it->value(QLatin1String("x")).toDouble(), it->value(QLatin1String("y")).toDouble(),
                it->value(QLatin1String("w")).toDouble(), it->value(QLatin1String("h")).toDouble());
            if (area.normalized().contains(point)) { hit = it->value(QLatin1String("id")); break; }
        }
        clicked_(point.x(), point.y(), hit);
    }

private:
    // "#rrggbb" 或 "#aarrggbb"；写错时用 fallback。
    static QColor Color(const QJsonValue& value, const QColor& fallback) {
        const QColor color(value.toString());
        return value.isString() && color.isValid() ? color : fallback;
    }

    Clicked clicked_;
    QColor background_;
    QList<QJsonObject> shapes_;
};

} // namespace

void PluginPanelView::SetLayout(const QJsonObject& root) {
    Clear();
    auto* layout = new QVBoxLayout(content_);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(6);
    Build(root, *layout, 0);
    if (widgets_ >= kMaxWidgets)
        layout->addWidget(new QLabel(tr("面板内容太多，后面的没有显示。"), content_));
    layout->addStretch(1);
    scroll_->setWidget(content_);
}

void PluginPanelView::Build(const QJsonObject& node, QLayout& into, int depth) {
    if (depth > kMaxDepth) return;
    const auto children = ItemsOf(node, "items");
    for (const auto& value : children) {
        if (++widgets_ > kMaxWidgets) return;
        const auto item = value.toObject();
        const auto kind = TextOf(item, "kind");
        QWidget* parent = into.parentWidget() ? into.parentWidget() : content_;
        if (kind == QLatin1String("label")) {
            auto* label = new QLabel(TextOf(item, "text"), parent);
            label->setWordWrap(true);
            label->setTextFormat(Qt::PlainText);
            label->setTextInteractionFlags(Qt::TextSelectableByMouse);
            const auto style = TextOf(item, "style");
            if (style == QLatin1String("heading")) {
                auto font = label->font();
                font.setBold(true);
                label->setFont(font);
            } else if (style == QLatin1String("muted")) {
                label->setEnabled(false);
            }
            into.addWidget(label);
        } else if (kind == QLatin1String("separator")) {
            auto* line = new QFrame(parent);
            line->setFrameShape(QFrame::HLine);
            line->setFrameShadow(QFrame::Sunken);
            into.addWidget(line);
        } else if (kind == QLatin1String("button")) {
            const auto op = TextOf(item, "operator");
            auto* button = new QPushButton(item.value(QLatin1String("text")).isString() ? TextOf(item, "text") : op, parent);
            button->setObjectName(QStringLiteral("pluginButton_%1").arg(op));
            if (item.value(QLatin1String("enabled")).isBool()) button->setEnabled(item.value(QLatin1String("enabled")).toBool());
            const auto args = item.value(QLatin1String("args"));
            connect(button, &QPushButton::clicked, this, [this, op, args] { emit OperatorRequested(op, args); });
            into.addWidget(button);
        } else if (kind == QLatin1String("prop")) {
            const auto key = TextOf(item, "key");
            const auto type = TextOf(item, "type");
            auto current = reader_ ? reader_(key) : QJsonValue(QJsonValue::Undefined);
            if (current.isUndefined() || current.isNull()) current = item.value(QLatin1String("default"));
            const auto text = item.value(QLatin1String("text")).isString() ? TextOf(item, "text") : key;
            auto* row = new QWidget(parent);
            auto* rowLayout = new QHBoxLayout(row);
            rowLayout->setContentsMargins(0, 0, 0, 0);
            if (type == QLatin1String("bool")) {
                auto* box = new QCheckBox(text, row);
                box->setObjectName(QStringLiteral("pluginProp_%1").arg(key));
                box->setChecked(current.toBool());
                connect(box, &QCheckBox::toggled, this, [this, key](bool checked) { emit SettingChanged(key, checked); });
                rowLayout->addWidget(box);
            } else {
                rowLayout->addWidget(new QLabel(text, row));
                if (type == QLatin1String("integer")) {
                    auto* spin = new QSpinBox(row);
                    spin->setObjectName(QStringLiteral("pluginProp_%1").arg(key));
                    const auto min = item.value(QLatin1String("min")).toDouble(std::numeric_limits<int>::min());
                    const auto max = item.value(QLatin1String("max")).toDouble(std::numeric_limits<int>::max());
                    spin->setRange(static_cast<int>(std::clamp(min, -2.0e9, 2.0e9)), static_cast<int>(std::clamp(max, -2.0e9, 2.0e9)));
                    spin->setSingleStep(std::max(1, item.value(QLatin1String("step")).toInt(1)));
                    spin->setValue(current.toInt());
                    connect(spin, &QSpinBox::editingFinished, this, [this, key, spin] { emit SettingChanged(key, spin->value()); });
                    rowLayout->addWidget(spin, 1);
                } else if (type == QLatin1String("number")) {
                    auto* spin = new QDoubleSpinBox(row);
                    spin->setObjectName(QStringLiteral("pluginProp_%1").arg(key));
                    spin->setDecimals(4);
                    spin->setRange(item.value(QLatin1String("min")).toDouble(-1.0e12), item.value(QLatin1String("max")).toDouble(1.0e12));
                    spin->setSingleStep(item.value(QLatin1String("step")).toDouble(1.0));
                    spin->setValue(current.toDouble());
                    connect(spin, &QDoubleSpinBox::editingFinished, this, [this, key, spin] { emit SettingChanged(key, spin->value()); });
                    rowLayout->addWidget(spin, 1);
                } else if (type == QLatin1String("enum")) {
                    auto* combo = new QComboBox(row);
                    combo->setObjectName(QStringLiteral("pluginProp_%1").arg(key));
                    for (const auto& entry : ItemsOf(item, "items")) {
                        const auto object = entry.toObject();
                        const auto data = entry.isObject() ? object.value(QLatin1String("value")) : entry;
                        const auto label = entry.isObject() && object.value(QLatin1String("text")).isString()
                            ? object.value(QLatin1String("text")).toString() : data.toVariant().toString();
                        combo->addItem(label, data.toVariant());
                        if (data == current) combo->setCurrentIndex(combo->count() - 1);
                    }
                    connect(combo, &QComboBox::activated, this, [this, key, combo](int index) {
                        emit SettingChanged(key, QJsonValue::fromVariant(combo->itemData(index)));
                    });
                    rowLayout->addWidget(combo, 1);
                } else {
                    auto* edit = new QLineEdit(current.toString(), row);
                    edit->setObjectName(QStringLiteral("pluginProp_%1").arg(key));
                    connect(edit, &QLineEdit::editingFinished, this, [this, key, edit] { emit SettingChanged(key, edit->text()); });
                    rowLayout->addWidget(edit, 1);
                }
            }
            into.addWidget(row);
        } else if (kind == QLatin1String("list")) {
            auto* list = new QListWidget(parent);
            list->setObjectName(QStringLiteral("pluginList"));
            const auto rows = ItemsOf(item, "rows");
            list->setUniformItemSizes(true);
            int rowCount = 0;
            for (const auto& entry : rows) {
                if (++rowCount > kMaxListRows) break;
                const auto object = entry.toObject();
                auto* row = new QListWidgetItem(entry.isObject() ? object.value(QLatin1String("text")).toString() : entry.toVariant().toString(), list);
                if (entry.isObject() && object.value(QLatin1String("operator")).isString()) {
                    row->setData(Qt::UserRole, object.value(QLatin1String("operator")).toString());
                    row->setData(Qt::UserRole + 1, object.value(QLatin1String("args")).toVariant());
                }
            }
            const int height = item.value(QLatin1String("height")).toInt(0);
            if (height > 0) list->setFixedHeight(std::clamp(height, 40, 2000));
            connect(list, &QListWidget::itemActivated, this, [this](QListWidgetItem* row) {
                const auto op = row->data(Qt::UserRole).toString();
                if (!op.isEmpty()) emit OperatorRequested(op, QJsonValue::fromVariant(row->data(Qt::UserRole + 1)));
            });
            into.addWidget(list);
        } else if (kind == QLatin1String("progress")) {
            auto* bar = new QProgressBar(parent);
            const double max = item.value(QLatin1String("max")).toDouble(100.0);
            const double value = item.value(QLatin1String("value")).toDouble(0.0);
            bar->setRange(0, 1000);
            bar->setValue(max > 0 && std::isfinite(value) ? static_cast<int>(std::clamp(value / max, 0.0, 1.0) * 1000.0) : 0);
            if (item.value(QLatin1String("text")).isString()) bar->setFormat(TextOf(item, "text"));
            into.addWidget(bar);
        } else if (kind == QLatin1String("canvas")) {
            const auto op = TextOf(item, "operator");
            PluginCanvas::Clicked clicked;
            if (!op.isEmpty())
                clicked = [this, op](double x, double y, const QJsonValue& id) {
                    QJsonObject args{{"x", x}, {"y", y}};
                    if (!id.isNull() && !id.isUndefined()) args.insert(QStringLiteral("id"), id);
                    emit OperatorRequested(op, args);
                };
            into.addWidget(new PluginCanvas(item, std::move(clicked), parent));
        } else if (kind == QLatin1String("row") || kind == QLatin1String("column") || kind == QLatin1String("box")) {
            QWidget* holder = nullptr;
            if (kind == QLatin1String("box")) holder = new QGroupBox(TextOf(item, "title"), parent);
            else holder = new QWidget(parent);
            QBoxLayout* inner = kind == QLatin1String("row") ? static_cast<QBoxLayout*>(new QHBoxLayout(holder))
                                                              : static_cast<QBoxLayout*>(new QVBoxLayout(holder));
            if (kind != QLatin1String("box")) inner->setContentsMargins(0, 0, 0, 0);
            inner->setSpacing(6);
            Build(item, *inner, depth + 1);
            into.addWidget(holder);
        }
        // 不认识的控件不建：新版插件在旧编辑器里只少显示一部分。
    }
}

} // namespace War3Map::QtApp
