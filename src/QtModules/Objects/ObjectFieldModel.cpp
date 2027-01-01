#include "ObjectModels.h"
#include "ObjectModelsDetail.h"
#include "Icons/SvgIcons.h"
#include "War3MapCore/ObjectData/LevelCount.h"
#include "War3MapCore/ObjectData/UnsetFields.h"

#include <exception>
#include <numeric>
#include <tuple>
#include <utility>

using namespace War3Map::ObjectData;
using namespace ObjectModelsDetail;

// 地图覆盖字段模型：显示、编辑、重置与撤销。

ObjectFieldModel::ObjectFieldModel(QObject* parent) : QAbstractTableModel(parent) {}
void ObjectFieldModel::SetColourPreviewFactory(ColourPreviewFactory factory) {
    colourPreviewFactory_ = std::move(factory);
    if (rowCount()) emit dataChanged(index(0, 3), index(rowCount() - 1, 3), {Qt::ToolTipRole});
}
War3Map::UiKit::WarcraftTextSourceResolver ObjectFieldModel::PrepareColourPreview() const {
    // 用户打开一个编辑器时才显式准备；普通 data()/刷新从不建立 WTS 快照。
    const auto factory = colourPreviewFactory_;
    try { return factory ? factory() : War3Map::UiKit::WarcraftTextSourceResolver{}; }
    catch (const std::exception&) {
        return [](const QString&) { return War3Map::UiKit::WarcraftTextSource{{},
            QObject::tr("当前 WTS 预览准备失败；原字段值保持不变。"), War3Map::UiKit::WarcraftTextSourceState::Unknown}; };
    }
}
void ObjectFieldModel::SetValuePresentationResolver(ValuePresentationResolver resolver) {
    valuePresentation_ = std::move(resolver);
    if (rowCount()) emit dataChanged(index(0, 2), index(rowCount() - 1, 3), {Qt::DisplayRole});
}
QString ObjectFieldModel::PresentedValue(const ObjectFieldDefinition* definition, const QString& value) const {
    return !showRawFields_ && valuePresentation_ ? valuePresentation_(definition, value) : value;
}

QString ObjectFieldLabel(const ObjectFieldDefinition* definition, bool raw) {
    if (!definition) return {};
    return ToQString(raw || definition->displayName.empty() ? definition->fieldId : definition->displayName);
}

QString ObjectFieldCategory(const ObjectFieldDefinition* definition) {
    if (!definition) return QObject::tr("未分类");
    const auto& category = definition->categoryDisplayName.empty() ? definition->category : definition->categoryDisplayName;
    return category.empty() ? QObject::tr("未分类") : ToQString(category);
}

void ObjectFieldModel::SetDocument(LniObjectDocument* document, const ObjectKey* object) {
    document_ = document;
    object_ = object ? std::optional<ObjectKey>{*object} : std::nullopt;
    RebuildRows();
}

void ObjectFieldModel::SetEditCallback(std::function<void()> callback) { editCallback_ = std::move(callback); }
void ObjectFieldModel::SetFieldFilter(const QString& filter) { fieldFilter_ = filter.trimmed(); RebuildRows(); }
void ObjectFieldModel::SetContext(const StandardObjectCatalog* catalog, const ObjectFieldSchema* schema) {
    catalog_ = catalog;
    schema_ = schema;
    RebuildRows();
}
void ObjectFieldModel::SetShowRawFields(bool raw) { showRawFields_ = raw; RebuildRows(); }
void ObjectFieldModel::SetCategoryFilter(const QString& category) { categoryFilter_ = category; RebuildRows(); }
void ObjectFieldModel::SetUndoStack(QUndoStack* stack) { undoStack_ = stack; }
const ObjectRecord* ObjectFieldModel::CurrentObject() const {
    return document_ && object_ ? document_->FindObject(*object_) : nullptr;
}

void ObjectFieldModel::RebuildRows() {
    beginResetModel();
    rows_.clear();
    visible_.clear();
    levelCount_.reset();
    inheritanceIssue_.clear();
    const ObjectRecord* object = CurrentObject();
    if (object) {
        const ObjectInheritanceChain inheritance = ResolveObjectInheritance(*document_, object->key, catalog_);
        inheritanceIssue_ = inheritance.reason;
        const StandardObjectEntry* base = inheritance.standardBase;
        const auto context = base ? FieldContextOf(object->key, *base, inheritance.records) : ObjectFieldContext{object->key.rawcode};
        const auto makeMapRow = [&](const ObjectModification& modification, const ObjectRecord& owner) {
            FieldRow row;
            row.effective = modification;
            row.canonicalKey = modification.key;
            row.overridden = owner.key == object->key;
            row.valueSource = tr("地图对象 %1").arg(ToQString(owner.key.rawcode));
            if (schema_) {
                auto match = schema_->MatchNativeField(object->key.type, modification.key, context);
                if (!match.definition) match = schema_->MatchSourceField(object->key.type, modification.key.fieldId, context);
                row.definition = match.definition;
                if (match.definition) row.canonicalKey = match.modification;
                row.editable = match.safeToEdit;
                row.reason = ToQString(match.reason);
                if (row.editable && !SchemaValue(row.definition, ToQString(ValueToDisplayString(modification.value)))) {
                    row.editable = false;
                    row.reason = tr("字段值无法按原版元数据类型解析");
                }
            } else {
                // 无游戏资料仍允许已知原生字段的既有值编辑，不创建猜测映射。
                row.editable = IsFieldId(modification.key.fieldId);
                row.reason = tr("未加载字段元数据");
            }
            row.editable = row.editable && !modification.valueWasOpaque &&
                !std::holds_alternative<UnknownBytesValue>(modification.value) && document_->IsStructurallySafe();
            if (!row.overridden && row.definition && row.editable) row.effective.key = row.canonicalKey;
            return row;
        };
        // 保留全部子对象修改的源键与次序；新的继承覆盖使用已确认的原生地址。
        for (const auto& modification : object->modifications) {
            rows_.push_back(makeMapRow(modification, *object));
            rows_.back().stored = true;
        }
        if (base && schema_) {
            // 标准目录是只读字符串快照；只有可靠的 metadata 地址参与继承编辑。
            for (const auto& [sourceKey, sourceValue] : base->fields) {
                const QStringList components = SplitComponents(ToQString(sourceValue));
                std::vector<ObjectFieldMatch> matches;
                auto match = schema_->MatchSourceField(object->key.type, sourceKey, context);
                if (match.definition && match.safeToEdit) matches.push_back(match);
                else {
                    for (qsizetype part = 0; part < components.size(); ++part) {
                        auto indexed = schema_->MatchSourceField(object->key.type, sourceKey, context, static_cast<std::uint32_t>(part));
                        if (indexed.definition && indexed.safeToEdit) matches.push_back(std::move(indexed));
                    }
                }
                for (const auto& field : matches) {
                    QString raw = ToQString(sourceValue);
                    if (field.sourceIndex) {
                        if (*field.sourceIndex >= static_cast<std::uint32_t>(components.size())) continue;
                        raw = components.at(static_cast<qsizetype>(*field.sourceIndex));
                    } else if (ToQString(field.definition->sourceTable).compare(QStringLiteral("profile"), Qt::CaseInsensitive) == 0 && !components.isEmpty()) {
                        raw = components.join(QChar(','));
                    }
                    auto baseline = SchemaValue(field.definition, raw);
                    if (!baseline) continue;
                    auto existing = std::find_if(rows_.begin(), rows_.end(), [&field](const FieldRow& row) {
                        return row.canonicalKey == field.modification;
                    });
                    if (existing != rows_.end()) {
                        if (existing->baseline && *existing->baseline != *baseline) {
                            existing->editable = false;
                            existing->reason = tr("多个原版源字段映射到同一地址且值不一致");
                            continue;
                        }
                        existing->baseline = std::move(baseline);
                        existing->baselineSource = tr("基础对象 %1").arg(ToQString(base->key.rawcode));
                        continue;
                    }
                    FieldRow row;
                    row.canonicalKey = field.modification;
                    row.effective.key = field.modification;
                    row.effective.sourceKey = sourceKey;
                    row.effective.value = *baseline;
                    row.definition = field.definition;
                    row.baseline = std::move(baseline);
                    row.valueSource = row.baselineSource = tr("基础对象 %1").arg(ToQString(base->key.rawcode));
                    row.editable = document_->IsStructurallySafe();
                    rows_.push_back(std::move(row));
                }
            }
        }
        // 远父先合并，近父后覆盖；子对象已有字段只更新其重置目标，不覆盖子值。
        for (std::size_t position = inheritance.records.size(); position > 1; --position) {
            const ObjectRecord& parent = *inheritance.records[position - 1];
            std::vector<ModificationKey> seen;
            for (const auto& modification : parent.modifications) {
                FieldRow parentRow = makeMapRow(modification, parent);
                const bool duplicate = std::find(seen.begin(), seen.end(), parentRow.canonicalKey) != seen.end();
                seen.push_back(parentRow.canonicalKey);
                auto existing = std::find_if(rows_.begin(), rows_.end(), [&](const FieldRow& row) {
                    return row.canonicalKey == parentRow.canonicalKey;
                });
                if (duplicate) {
                    if (existing != rows_.end()) {
                        existing->editable = false;
                        existing->baseline.reset();
                        existing->reason = tr("父对象 %1 有多个字段映射到同一地址").arg(ToQString(parent.key.rawcode));
                    }
                    continue;
                }
                parentRow.baseline = parentRow.effective.value;
                parentRow.baselineSource = parentRow.valueSource;
                if (existing == rows_.end()) rows_.push_back(std::move(parentRow));
                else if (existing->overridden) {
                    existing->baseline = parentRow.effective.value;
                    existing->baselineSource = parentRow.valueSource;
                    // 近父的明确值遮蔽远父的歧义；仍保留子字段自身的类型/地址限制。
                    const FieldRow ownRow = makeMapRow(existing->effective, *object);
                    existing->editable = ownRow.editable && parentRow.editable;
                    existing->reason = ownRow.reason;
                    if (!parentRow.editable) {
                        existing->reason = tr("父对象 %1 的覆盖无法安全解析：%2")
                            .arg(ToQString(parent.key.rawcode), parentRow.reason);
                    }
                } else *existing = std::move(parentRow);
            }
        }
        const auto appearance = appearanceSource_ ? appearanceSource_(object->key.type) : nullptr;
        if (appearance) for (const auto* modification : appearance->Fields(object->key.rawcode, object, document_)) {
            FieldRow skin = makeMapRow(*modification, *object);
            skin.valueSource = tr("地图外观文件（war3mapSkin）");
            skin.appearance = true;
            auto existing = std::find_if(rows_.begin(), rows_.end(), [&](const FieldRow& row) {
                return SameFieldAddress(row.canonicalKey, skin.canonicalKey);
            });
            if (existing == rows_.end()) { rows_.push_back(std::move(skin)); continue; }
            if (existing->appearance) continue;
            // 写入地址仍用普通物编的；显示值换成外观文件里的。
            existing->effective.value = modification->value;
            existing->effective.originalValueToken = modification->originalValueToken;
            existing->valueSource = skin.valueSource;
            existing->appearance = existing->overridden = true;
            existing->editable = existing->editable && skin.editable;
            if (!skin.editable && existing->reason.isEmpty()) existing->reason = skin.reason;
        }
        if (base && schema_) AppendUnsetRows(*base);
        // 老图里不写等级的那一条管着每一级：没有单独写过的各级显示它的值。
        for (std::size_t i = 0; i < rows_.size(); ++i) {
            if (!CoversEveryLevel(object->key.type, rows_[i].canonicalKey)) continue;
            for (auto& row : rows_) if (row.canonicalKey.fieldId == rows_[i].canonicalKey.fieldId && !row.stored) {
                row.effective.value = rows_[i].effective.value;
                row.valueSource = rows_[i].valueSource;
                row.unset = false;
            }
        }
        if (base && !base->nativeOverridesSupported) {
            for (auto& row : rows_) {
                row.editable = false;
                row.reason = tr("基础对象使用地图或战役 SLK/profile；当前只支持读取，尚未支持此来源的原生覆盖写回。");
            }
        }
        if (!inheritance.IsComplete()) {
            for (auto& row : rows_) {
                // 无目录的旧独立LNI文档仍可编辑自身已知值；未提供任何继承值。
                // 已加载目录后的缺失/循环，以及无目录下的多层继承均禁止修改。
                const bool ownValueWithoutCatalog = inheritance.catalogUnavailable &&
                    inheritance.records.size() == 1 && !schema_ && row.overridden &&
                    (!object->parentRawcode || object->parentRawcode->empty() || *object->parentRawcode == object->key.rawcode);
                if (!ownValueWithoutCatalog) row.editable = false;
                row.reason = inheritance.reason;
            }
        }
        // 前 modifications.size() 行仍是子对象自己的修改（文件次序），先在这里查重。
        for (std::size_t i = 0; i < rows_.size(); ++i) {
            for (std::size_t j = i + 1; j < object->modifications.size(); ++j) {
                if (rows_[i].canonicalKey == rows_[j].canonicalKey) {
                    rows_[i].editable = rows_[j].editable = false;
                    rows_[i].reason = rows_[j].reason = tr("多个地图字段映射到同一原生地址");
                }
            }
        }
        // 显示顺序与修改先后无关：已修改和默认字段一起按分类、名称排序，按钮位置 X/Y 这类成对字段始终相邻。
        // 只排列显示行；地图文件里的修改次序不变（写回按字段地址定位）。
        std::vector<QString> titles;
        titles.reserve(rows_.size());
        for (const auto& row : rows_) titles.push_back(ObjectFieldCategory(row.definition) + ObjectFieldLabel(row.definition));
        // 叫法一样的按字段、等级排；没有字段资料的认不出是什么，照地图里的次序。
        const auto place = [this](std::size_t row) {
            const auto& key = rows_[row].canonicalKey;
            return std::tuple(rows_[row].definition ? std::string_view(key.fieldId) : std::string_view{}, key.level, key.dataIndex, key.variation);
        };
        std::vector<std::size_t> order(rows_.size());
        std::iota(order.begin(), order.end(), std::size_t{0});
        std::stable_sort(order.begin(), order.end(), [&](std::size_t left, std::size_t right) {
            return titles[left] != titles[right] ? titles[left] < titles[right] : place(left) < place(right);
        });
        std::vector<FieldRow> sorted;
        sorted.reserve(rows_.size());
        for (const auto position : order) sorted.push_back(std::move(rows_[position]));
        rows_ = std::move(sorted);
        // 技能只显示不超过“等级”的各级，装饰物只显示实有的几种变化；调低后更高的修改仍留在地图里，调回时恢复。
        for (const auto& row : rows_)
            if (row.definition && IsLevelCountField(*row.definition)) { levelCount_ = LevelCountValue(row.effective.value); break; }
        // 同一字段的多个源映射不能静默合并；显示已有记录，新增覆盖由唯一canonical地址定位。
        for (std::size_t i = 0; i < rows_.size(); ++i) {
            const FieldRow& row = rows_[i];
            if (levelCount_ && row.definition && row.definition->repeat > 0 && RepeatIndex(row.canonicalKey) > *levelCount_) continue;
            const QString category = ObjectFieldCategory(row.definition);
            const QString text = ObjectFieldLabel(row.definition) + QChar(' ') +
                ToQString(row.effective.key.fieldId) + QChar(' ') + ToQString(row.effective.sourceKey) +
                QChar(' ') + ToQString(ValueToDisplayString(row.effective.value)) + QChar(' ') + category;
            if ((!categoryFilter_.isEmpty() && category != categoryFilter_) ||
                (!fieldFilter_.isEmpty() && !text.contains(fieldFilter_, Qt::CaseInsensitive))) continue;
            visible_.push_back(i);
        }
    }
    endResetModel();
}

void ObjectFieldModel::AppendUnsetRows(const StandardObjectEntry& base) {
    const QString source = tr("基础对象 %1（没有填）").arg(ToQString(base.key.rawcode));
    std::vector<LevelFieldValue> known;
    known.reserve(rows_.size());
    for (auto& row : rows_) {
        if (!row.definition) continue;
        known.push_back({row.canonicalKey, row.definition, row.effective.value});
        if (row.baseline || !row.editable) continue;
        row.baseline = UnsetValue(base, *row.definition, RepeatIndex(row.canonicalKey));
        row.baselineSource = source;
    }
    for (auto& field : FindUnsetFields(*schema_, object_->rawcode, base, known)) {
        FieldRow row;
        row.canonicalKey = row.effective.key = std::move(field.key);
        row.effective.sourceKey = SourceKeyOf(*field.definition, RepeatIndex(row.canonicalKey));
        row.effective.value = std::move(field.value);
        row.definition = field.definition;
        row.baseline = row.effective.value;
        row.valueSource = row.baselineSource = source;
        row.editable = document_->IsStructurallySafe();
        row.unset = true;
        rows_.push_back(std::move(row));
    }
}

const ObjectFieldModel::FieldRow* ObjectFieldModel::RowAt(int row) const {
    return row >= 0 && static_cast<std::size_t>(row) < visible_.size() ? &rows_[visible_[static_cast<std::size_t>(row)]] : nullptr;
}

QStringList ObjectFieldModel::Categories() const {
    QStringList result;
    for (const auto& row : rows_) {
        const QString category = ObjectFieldCategory(row.definition);
        if (!result.contains(category)) result.append(category);
    }
    result.sort();
    return result;
}
int ObjectFieldModel::FieldCount() const { return static_cast<int>(rows_.size()); }
QString ObjectFieldModel::ViewKey() const {
    return !object_ ? QString{} : QStringList{QString::number(static_cast<int>(object_->type)), ToQString(object_->rawcode),
        categoryFilter_, fieldFilter_}.join(QChar('\n'));
}

std::string ObjectFieldModel::FieldAt(int row) const {
    const auto* field = RowAt(row);
    return field ? FieldText(field->effective.key) : std::string{};
}

std::string ObjectFieldModel::FieldText(const ModificationKey& key) {
    return key.fieldId + ":" + std::to_string(key.level.value_or(0)) + ":" + std::to_string(key.dataIndex.value_or(0)) + ":" + std::to_string(key.variation.value_or(0));
}

int ObjectFieldModel::RowOf(std::string_view field) const {
    for (int row = 0; row < rowCount(); ++row) if (FieldAt(row) == field) return row;
    return -1;
}

int ObjectFieldModel::rowCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : static_cast<int>(visible_.size()); }
int ObjectFieldModel::columnCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : 5; }
const ObjectModification* ObjectFieldModel::ModificationAt(int row) const {
    const auto* field = RowAt(row);
    return field ? &field->effective : nullptr;
}
const ObjectFieldDefinition* ObjectFieldModel::DefinitionAt(int row) const {
    const auto* field = RowAt(row);
    return field ? field->definition : nullptr;
}
std::optional<std::string> ObjectFieldModel::ReferencedTextAt(int row) const {
    const auto* field = RowAt(row);
    if (!field || !stringReference_ || !std::holds_alternative<std::string>(field->effective.value)) return std::nullopt;
    return stringReference_(std::get<std::string>(field->effective.value));
}

std::optional<Value> ObjectFieldModel::EditorValueAt(int row) const {
    const auto* field = RowAt(row);
    if (!field) return {};
    if (field->definition) {
        auto typed = SchemaValue(field->definition, ToQString(ValueToDisplayString(field->effective.value)));
        if (typed) {
            if (IsBoolean(field->definition)) return Value{std::get<std::int32_t>(*typed) != 0};
            return typed;
        }
    }
    return field->effective.value;
}

QVariant ObjectFieldModel::data(const QModelIndex& index, int role) const {
    const auto* field = RowAt(index.row());
    if (!field || !index.isValid()) return {};
    const QString raw = ToQString(field->effective.key.fieldId);
    const QString label = field->definition ? ObjectFieldLabel(field->definition, showRawFields_) : raw;
    if (role == Qt::UserRole) return raw;
    if (role == Qt::ForegroundRole) {
        if (!field->editable) return QBrush(QColor(QStringLiteral("#8996a5")));
        if (field->overridden) return QBrush(QColor(0xd8, 0x6c, 0xd8)); // 与原版一致：修改过的字段为品红色
        return {};
    }
    // 填了负数、而且游戏里试过会出问题的数值，前面放一个警告图标；说明在悬停提示里。按钮位置看的是 X 和 Y 合起来会不会崩溃。
    const auto risk = [this, field]() -> QString {
        const auto tip = field->definition ? NegativeValueTip(*field->definition) : std::string_view{};
        const auto* number = std::get_if<std::int32_t>(&field->effective.value);
        if (tip.empty() || !number) return {};
        bool bad = *number < 0;
        if (const auto button = ButtonOf(*field->definition)) {
            ButtonPosition position;
            for (const auto& row : rows_) if (row.definition) position.Read(*button, *row.definition, row.effective.value);
            bad = position.Where() == ButtonPosition::Place::Crash;
        }
        return bad ? ToQString(std::string(tip)) : QString{};
    };
    if (role == Qt::DecorationRole && index.column() == 3 && !risk().isEmpty()) {
        static const QIcon warning = War3Map::UiKit::SvgIcon(QStringLiteral("lucide/triangle-alert"), QColor(0xe3, 0xb3, 0x41));
        return warning;
    }
    if (role == Qt::ToolTipRole) {
        QString tooltip = tr("%1\n字段: %2\n索引: %3\n继承值: %4\n当前来源: %5\n继承来源: %6\n%7%8")
            .arg(label, raw, IndexText(field->canonicalKey),
                field->baseline ? ToQString(ValueToDisplayString(*field->baseline)) : tr("未解析"),
                field->valueSource,
                field->baselineSource.isEmpty() ? tr("未解析") : field->baselineSource,
                field->overridden ? tr("已修改") : tr("默认"),
                field->editable ? QString{} : QChar('\n') + (field->reason.isEmpty() ? tr("只读") : field->reason));
        if (field->definition)
            if (const auto limits = LimitsOf(*field->definition); limits && !limits->Empty())
                tooltip += tr("\n范围: %1").arg(ToQString(LimitsText(*limits)));
        if (const auto text = risk(); !text.isEmpty()) tooltip += tr("\n\n注意: %1").arg(text);
        if (const auto tip = field->definition ? ValueTip(*field->definition, field->effective.value) : std::string_view{}; !tip.empty())
            tooltip += tr("\n\n注意: %1").arg(ToQString(std::string(tip)));
        if (IsMultilineTextField(field->definition, EditorValueAt(index.row()))) {
            const auto referenced = ReferencedTextAt(index.row());
            tooltip += tr("\n\n完整内容:\n%1").arg(ToQString(referenced ? *referenced : ValueToDisplayString(field->effective.value)));
        }
        return tooltip;
    }
    if (role != Qt::DisplayRole && role != Qt::EditRole) return {};
    switch (index.column()) {
    case 0:
        return showRawFields_ ? raw + LevelSuffix(field->canonicalKey)
            : FieldTitle(ObjectFieldCategory(field->definition), label, field->canonicalKey);
    case 1: return IndexText(field->canonicalKey);
    case 2: {
        const auto value = field->baseline ? ToQString(ValueToDisplayString(*field->baseline)) : ToQString(field->effective.originalValueToken);
        return role == Qt::DisplayRole ? PresentedValue(field->definition, value) : value;
    }
    case 3:
        if (role == Qt::DisplayRole && IsBoolean(field->definition)) {
            const auto value = EditorValueAt(index.row());
            if (value && std::holds_alternative<bool>(*value)) return std::get<bool>(*value) ? tr("是") : tr("否");
        }
        if (role == Qt::DisplayRole && IsMultilineTextField(field->definition, EditorValueAt(index.row()))) {
            QString preview = PresentedValue(field->definition, ToQString(ValueToDisplayString(field->effective.value)));
            return preview.replace(QStringLiteral("\r\n"), QStringLiteral("\n"))
                .replace(QChar('\n'), QStringLiteral("  ↵  "));
        }
        return role == Qt::DisplayRole ? PresentedValue(field->definition, ToQString(ValueToDisplayString(field->effective.value)))
            : ToQString(ValueToDisplayString(field->effective.value));
    case 4: return !field->editable ? tr("只读") : field->overridden ? tr("已修改") : tr("默认");
    default: return {};
    }
}

QVariant ObjectFieldModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole) return QAbstractTableModel::headerData(section, orientation, role);
    static const QStringList headers{tr("字段"), tr("索引"), tr("继承值"), tr("值"), tr("状态")};
    return section >= 0 && section < headers.size() ? headers[section] : QVariant{};
}

Qt::ItemFlags ObjectFieldModel::flags(const QModelIndex& index) const {
    auto result = QAbstractTableModel::flags(index);
    const auto* field = RowAt(index.row());
    if (field && field->editable && index.column() == 3) result |= Qt::ItemIsEditable;
    return result;
}

void ObjectFieldModel::CommitSnapshot(LniObjectDocument next, const QString& label) {
    const QPointer<ObjectFieldModel> guard(this);
    LniObjectDocument* target = document_;
    auto apply = [guard, target](const LniObjectDocument& snapshot) {
        if (!guard) return;
        *target = snapshot; // 指针稳定：视图/保存基线不悬空。宿主须在销毁文档前清对应撤销栈。
        if (guard->document_ == target) guard->RebuildRows();
        if (guard->editCallback_) guard->editCallback_();
    };
    if (undoStack_) undoStack_->push(new ObjectSnapshotCommand(*document_, std::move(next), std::move(apply), label));
    else apply(next);
}

std::optional<Value> ObjectFieldModel::ConvertedValue(const FieldRow& field, const QVariant& input,
    FieldRange range, QString& problem) const {
    auto converted = field.definition ? SchemaValue(field.definition, input) : ConvertEditedValue(field.effective.value, input);
    if (!converted) {
        const QString type = ValueTypeOf(field);
        problem = type == QStringLiteral("int") ? tr("这一项要填整数，没有写入。")
            : type == QStringLiteral("real") ? tr("这一项要填数字，没有写入。") : tr("值不符合这一项的类型，没有写入。");
        return std::nullopt;
    }
    if (field.definition && (std::holds_alternative<std::int32_t>(*converted) || std::holds_alternative<float>(*converted))) {
        const double numeric = std::holds_alternative<float>(*converted) ? std::get<float>(*converted) : std::get<std::int32_t>(*converted);
        // 本来就在范围以外的值，打开后原样确认不算超出范围。
        const bool unchanged = ValueToDisplayString(*converted) == ValueToDisplayString(field.effective.value);
        if (const auto limits = LimitsOf(*field.definition, range); limits && !unchanged && !limits->Contains(numeric)) {
            problem = OutOfRangeNote(*field.definition, range, numeric);
            return std::nullopt;
        }
    }
    // 既有bool文档保留值类型；native bool是整数。
    if (std::holds_alternative<bool>(field.effective.value) && IsBoolean(field.definition))
        converted = Value{std::get<std::int32_t>(*converted) != 0};
    return WithEditorLineBreaks(std::move(*converted), &field.effective.value); // 编辑框交回来的换行是 \n
}

std::vector<std::size_t> ObjectFieldModel::LevelFamily(const FieldRow& field) const {
    std::vector<std::size_t> family;
    const auto& key = field.canonicalKey;
    if (!key.level || *key.level == 0) return family;
    for (std::size_t i = 0; i < rows_.size(); ++i) {
        const auto& other = rows_[i].canonicalKey;
        if (other.fieldId == key.fieldId && other.dataIndex == key.dataIndex && other.variation == key.variation
            && other.level && *other.level > 0 && (!levelCount_ || *other.level <= *levelCount_)) family.push_back(i);
    }
    std::stable_sort(family.begin(), family.end(), [this](std::size_t left, std::size_t right) {
        return *rows_[left].canonicalKey.level < *rows_[right].canonicalKey.level;
    });
    return family;
}

std::optional<LevelAutofillKind> ObjectFieldModel::LevelAutofillKindAt(int row) const {
    const auto* field = RowAt(row);
    if (!field || !field->editable || !field->definition || !field->definition->nativeValueType) return std::nullopt;
    const auto* definition = field->definition;
    if (IsBoolean(definition) || definition->isList || !definition->referenceTypes.empty() || !definition->choices.empty())
        return std::nullopt;
    if (LevelFamily(*field).empty()) return std::nullopt;
    switch (*definition->nativeValueType) {
    case NativeValueType::Int32: return LevelAutofillKind::Integer;
    case NativeValueType::Real:
    case NativeValueType::Unreal: return LevelAutofillKind::Real;
    case NativeValueType::String: return LevelAutofillKind::Text;
    }
    return std::nullopt;
}

std::vector<std::pair<std::uint32_t, QString>> ObjectFieldModel::LevelValuesOf(int row) const {
    std::vector<std::pair<std::uint32_t, QString>> values;
    if (const auto* field = RowAt(row)) {
        for (const auto member : LevelFamily(*field))
            values.emplace_back(*rows_[member].canonicalKey.level, ToQString(ValueToDisplayString(rows_[member].effective.value)));
    }
    return values;
}

QString ObjectFieldModel::SetLevelValues(int row, const std::vector<std::pair<std::uint32_t, QString>>& values, const QString& label,
    FieldRange range) {
    if (writeGate_ && !writeGate_()) return tr("物编目录校验未通过，未写入；原因见问题列表。");
    const auto* field = RowAt(row);
    if (!field || !document_ || !object_) return tr("没有选中字段。");
    const auto family = LevelFamily(*field);
    LniObjectDocument next = *document_;
    bool changed = false;
    for (const auto& [level, text] : values) {
        const auto member = std::find_if(family.begin(), family.end(), [&](std::size_t index) {
            return *rows_[index].canonicalKey.level == level;
        });
        if (member == family.end()) return tr("当前对象没有第 %1 级。").arg(level);
        const FieldRow& target = rows_[*member];
        if (!target.editable) return tr("第 %1 级只读：%2").arg(level).arg(target.reason.isEmpty() ? tr("不可编辑") : target.reason);
        QString problem;
        const auto converted = ConvertedValue(target, text, range, problem);
        if (!converted) return tr("第 %1 级是 %2：%3").arg(level).arg(text, problem);
        if (ValueToDisplayString(*converted) == ValueToDisplayString(target.effective.value)) continue;
        if (!StoreValue(next, target, *converted)) return tr("第 %1 级写入失败。").arg(level);
        changed = true;
    }
    if (changed) CommitSnapshot(std::move(next), label);
    return {};
}

bool ObjectFieldModel::setData(const QModelIndex& index, const QVariant& input, int role) {
    return role == Qt::EditRole && index.column() == 3 && WriteText(index.row(), input).isEmpty();
}

QString ObjectFieldModel::WriteText(int row, const QVariant& input, FieldRange range) {
    if (writeGate_ && !writeGate_()) return tr("物编目录校验未通过，未写入；原因见问题列表。");
    return WriteValue(row, input, range);
}

QString ObjectFieldModel::ValueTypeOf(const FieldRow& field) {
    if (field.definition && !field.definition->valueType.empty()) {
        const QString type = ToQString(field.definition->valueType).toLower();
        return type == QStringLiteral("unreal") ? QStringLiteral("real") : type;
    }
    if (std::holds_alternative<std::int32_t>(field.effective.value)) return QStringLiteral("int");
    if (std::holds_alternative<float>(field.effective.value)) return QStringLiteral("real");
    if (std::holds_alternative<bool>(field.effective.value)) return QStringLiteral("bool");
    if (std::holds_alternative<std::string>(field.effective.value)) return QStringLiteral("string");
    return QStringLiteral("value-%1").arg(field.effective.value.index());
}

std::optional<ObjectFieldModel::FieldClipboard> ObjectFieldModel::CopyValueAt(int row) const {
    const auto* field = RowAt(row);
    if (!field) return std::nullopt;
    const auto referenced = ReferencedTextAt(row);
    return FieldClipboard{ToQString(referenced ? *referenced : ValueToDisplayString(field->effective.value)), ValueTypeOf(*field),
        ToQString(field->canonicalKey.fieldId)};
}

QString ObjectFieldModel::PasteValueAt(int row, const FieldClipboard& value) {
    const auto* field = RowAt(row);
    if (!field || !document_ || !object_) return tr("没有选中字段。");
    if (!field->editable) return field->reason.isEmpty() ? tr("该字段只读。") : field->reason;
    const QString target = ValueTypeOf(*field);
    if (!value.valueType.isEmpty() && value.valueType != target) {
        const auto name = [](const QString& type) {
            if (type == QStringLiteral("string")) return tr("文本");
            if (type == QStringLiteral("int")) return tr("整数");
            if (type == QStringLiteral("real")) return tr("小数");
            if (type == QStringLiteral("bool")) return tr("是/否");
            return type;
        };
        return tr("类型不同（%1 → %2），未粘贴。").arg(name(value.valueType), name(target));
    }
    if (writeGate_ && !writeGate_()) return tr("物编目录校验未通过，未写入；原因见问题列表。");
    const bool same = !value.field.isEmpty() && value.field == ToQString(field->canonicalKey.fieldId);
    return WriteValue(row, value.text, same ? FieldRange::Forced : FieldRange::Listed);
}

bool ObjectFieldModel::StoreValue(LniObjectDocument& next, const FieldRow& field, Value value) const {
    if (!next.SetModification(*object_, field.effective.key, std::move(value)).Succeeded()) return false;
    if (field.appearance) next.MarkAppearanceFieldEdited(object_->rawcode, field.effective.key);
    return true;
}

QString ObjectFieldModel::WriteValue(int row, const QVariant& input, FieldRange range) {
    const auto* field = RowAt(row);
    if (!field || !document_ || !object_) return tr("没有选中字段。");
    if (!field->editable) return field->reason.isEmpty() ? tr("该字段只读。") : field->reason;
    const QModelIndex index = this->index(row, 3);
    // 编辑框里是引用的正文；原样提交表示没有修改，保留 TRIGSTR 引用。
    if (const auto referenced = ReferencedTextAt(index.row());
        referenced && input.metaType().id() == QMetaType::QString && input.toString().toStdString() == *referenced) return {};
    QVariant value = input;
    if (field->definition && !field->definition->referenceTypes.empty()) {
        const QStringList ids = input.metaType().id() == QMetaType::QStringList ? input.toStringList()
            : input.toString().isEmpty() ? QStringList{} : input.toString().split(QChar(','), Qt::KeepEmptyParts);
        // 既有未知ID保留；新增只能是四字节ASCII标识，不去重、不改变次序。
        const QStringList oldIds = ReferenceIds(field->effective.value);
        if (ids == oldIds) return {};
        for (const auto& id : ids)
            if (!ValidRawcode(id) && !oldIds.contains(id)) return tr("“%1”不是四位编号，没有写入。").arg(id);
        if (!field->definition->isList && ids.size() > 1) return tr("这一项只能填一个编号，没有写入。");
        value = ids.join(QChar(','));
    }
    QString problem;
    const auto converted = ConvertedValue(*field, value, range, problem);
    if (!converted) return problem;
    if (ValueToDisplayString(*converted) == ValueToDisplayString(field->effective.value)) return {};
    const QString failed = tr("字段未写入；当前值或字段结构无法安全编辑。");
    LniObjectDocument next = *document_;
    if (!StoreValue(next, *field, *converted)) return failed;
    // 提高技能等级数：新等级沿用上一级的值一起写入，同一步撤销。
    if (field->definition && IsLevelCountField(*field->definition)) {
        const auto before = LevelCountValue(field->effective.value);
        const auto after = LevelCountValue(*converted);
        if (before && after && *after > *before) {
            std::vector<LevelFieldValue> known;
            for (const auto& other : rows_)
                if (other.definition && !other.unset && IsPerLevelField(*other.definition, other.canonicalKey))
                    known.push_back({other.canonicalKey, other.definition, other.effective.value});
            for (const auto& fill : FillAddedLevels(known, *before, *after))
                if (!next.SetModification(*object_, fill.key, fill.value).Succeeded()) return failed;
        }
    }
    CommitSnapshot(std::move(next), tr("修改 %1").arg(field->definition ? ObjectFieldLabel(field->definition) : ToQString(field->effective.key.fieldId)));
    return {};
}

bool ObjectFieldModel::CanReset(int row) const {
    const auto* field = RowAt(row);
    return field && field->overridden && field->editable && field->baseline.has_value();
}
bool ObjectFieldModel::ResetField(int row) {
    if (writeGate_ && !writeGate_()) return false;
    if (!CanReset(row) || !document_ || !object_) return false;
    const auto* field = RowAt(row);
    LniObjectDocument next = *document_;
    if (field->stored && !next.RemoveModification(*object_, field->effective.key).Succeeded()) return false;
    if (field->appearance) next.MarkAppearanceFieldEdited(object_->rawcode, field->effective.key);
    CommitSnapshot(std::move(next), tr("恢复继承值"));
    return true;
}

