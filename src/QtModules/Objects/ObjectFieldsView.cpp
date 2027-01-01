#include "ObjectModule.h"
#include "../../QtCommon/DiagnosticTimings.h"
#include "War3MapCore/Feedback/RunLog.h"
#include "ObjectModuleShared.h"
#include "Widgets/RoundedPopups.h"
#include "Widgets/CellNote.h"
#include "Widgets/TablePopupAnchor.h"

#include "EditorProject.h"
#include "ObjectAppearance.h"
#include "ProjectObjectCatalog.h"
#include "Modules/ModuleHost.h"
#include "LevelAutofillDialog.h"
#include "ObjectModels.h"
#include "ObjectModelsDetail.h"
#include "ObjectNames.h"
#include "ObjectColourPreviewSource.h"
#include "ObjectViewEntries.h"
#include "Widgets/ObjectTreeBrowser.h"

#include "War3MapCore/Game/GameDataSource.h"
#include "War3MapCore/ObjectData/LniObjectCodec.h"
#include "War3MapCore/ObjectData/ObjectFieldSchema.h"
#include "War3MapCore/ObjectData/StandardObjectCatalog.h"
#include "War3MapCore/MapData/MapDataEditSession.h"
#include "War3MapCore/MapDocument.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMimeData>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFrame>
#include <QHeaderView>
#include <QHash>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPersistentModelIndex>
#include <QPushButton>
#include <QRegularExpression>
#include <QScreen>
#include <QScrollBar>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSortFilterProxyModel>
#include <QSplitter>
#include <QStackedWidget>
#include <QStandardItemModel>
#include <QTableView>
#include <QTabWidget>
#include <QTimer>
#include <QUndoStack>
#include <QVariant>
#include <QVBoxLayout>

#include <algorithm>
#include <map>
#include <tuple>

// 字段展示：原版目录字段表、地图覆盖字段、分类筛选与控件状态。
namespace War3Map::Modules {

using namespace ObjectData;
using namespace QtApp;
using namespace ObjectDetail;

namespace {
constexpr int kStandardDisplayRole = Qt::UserRole + 42;
constexpr int kStandardObjectRole = Qt::UserRole + 43;
constexpr int kStandardEditableRole = Qt::UserRole + 44;
constexpr int kStandardReferenceRole = Qt::UserRole + 45;
constexpr int kStandardRawValueRole = Qt::UserRole + 46;
constexpr int kStandardFieldRole = Qt::UserRole + 47; // 字段地址（ObjectFieldModel::FieldText），不能改的为空
}


void ObjectModule::RefreshStandardCatalog(bool forceReload) {
    // 名称与字段显示走统一字符串表（YDWE 覆盖层 → 游戏 → 英文原版）；载入期间持有共享指针。
    const auto strings = project_->CurrentWorldEditStrings();
    auto loaded = QtProject::EnsureProjectObjectCatalog(*project_, forceReload);
    // 复核发现来源已变（或之前没载成）时照旧强制重读，行为与原来的强制刷新一致。
    if (!forceReload && (!loaded.Succeeded() || !project_->standardCatalog_))
        loaded = QtProject::EnsureProjectObjectCatalog(*project_, true);
    for (const auto& diagnostic : loaded.diagnostics) {
        project_->AddDiagnostic(tr("信息"), tr("物体目录"), U8(diagnostic.code), U8(diagnostic.message));
    }
    if (!loaded.Succeeded() || !project_->standardCatalog_) {
        objectFieldModel_->SetContext(nullptr, nullptr);
        project_->standardCatalog_.reset();
        project_->objectFieldSchema_.reset();
        UpdateObjectReferenceEntries();
        standardObjectBrowser_->SetCatalogStatus(tr("无法读取有效物体目录"));
        emit DocumentsChanged();
        return;
    }
    objectFieldModel_->SetContext(nullptr, nullptr);
    ObjectFieldSchemaOptions schemaOptions;
    schemaOptions.strings = strings.get();
    // 字段地址和类型只由可信游戏元数据提供，地图表只贡献对象值。
    auto mounted = War3Map::Game::GameDataSource::MountStrict(project_->war3GameRoot_);
    auto schema = mounted.Succeeded() ? ObjectFieldSchema::Load(*mounted.value, schemaOptions)
        : Result<ObjectFieldSchema>{{}, mounted.diagnostics};
    project_->objectFieldSchema_.reset();
    for (const auto& diagnostic : schema.diagnostics)
        project_->AddDiagnostic(tr("信息"), tr("字段定义"), U8(diagnostic.code), U8(diagnostic.message));
    if (schema.Succeeded() && schema.value)
        project_->objectFieldSchema_ = std::make_unique<ObjectFieldSchema>(std::move(*schema.value));
    objectFieldModel_->SetContext(project_->standardCatalog_.get(), project_->objectFieldSchema_.get());
    UpdateObjectReferenceEntries();
    standardObjectBrowser_->SetCatalogStatus(tr("Warcraft III · %1 个有效对象")
        .arg(project_->standardCatalog_->Entries().size()));
    ShowStatus(tr("已读取 %1 个有效对象 · 地图/战役 SLK 基础数据只读")
        .arg(project_->standardCatalog_->Entries().size()));
    emit DocumentsChanged();
}


void ObjectModule::EnsureObjectReferenceEntries() {
    if (page_ && referencesBuilt_ && referencesBuiltSerial_ == project_->mapDocumentChangeSerial_
        && referencesBuiltCatalog_ == project_->standardCatalog_.get()
        && referencesBuiltIcons_ == project_->iconProvider_.get()) return;
    UpdateObjectReferenceEntries();
}

void ObjectModule::UpdateObjectReferenceEntries() {
    War3Map::RunLog::SlowScope slowScope("物编页：更新引用目录");
    QVector<ObjectViewEntry> standardEntries;
    QtCommon::DiagnosticTimingScope buildTiming("object-entries-build");
    objectViewEntries_ = QtApp::BuildObjectViewEntries(*project_, &standardEntries);
    objectViewIndex_.clear();
    objectViewIndex_.reserve(objectViewEntries_.size());
    for (qsizetype index = 0; index < objectViewEntries_.size(); ++index) {
        const QString key = objectViewEntries_[index].kind + QChar(':') + objectViewEntries_[index].id;
        if (!objectViewIndex_.contains(key)) objectViewIndex_.insert(key, index);
    }
    buildTiming.Finish();
    if (objectFieldModel_) {
        const QPointer<QtProject::EditorProject> project(project_);
        objectFieldModel_->SetWriteGate([project] {
            if (!project) return false;
            const auto status = QtProject::VerifyProjectObjectCatalog(*project);
            project->AddDiagnostics(status.diagnostics);
            return status.Succeeded();
        });
        const auto previewFactory = [project] {
            return project ? CaptureObjectColourPreviewSource(*project)
                : UiKit::WarcraftTextSourceResolver{};
        };
        objectFieldModel_->SetColourPreviewFactory(previewFactory);
        objectFieldModel_->SetAppearanceSource([project](ObjectType type) {
            return project ? QtProject::ProjectObjectAppearance(*project, type) : nullptr;
        });
        objectFieldModel_->SetStringReferenceResolver([project = project_](std::string_view raw) -> std::optional<std::string> {
            return project ? ResolveProjectStringText(*project, raw) : std::nullopt;
        });
        if (!objectFieldModel_->property("colourPreviewSourceWatch").toBool()) {
            objectFieldModel_->setProperty("colourPreviewSourceWatch", true);
            const QPointer<ObjectFieldModel> model(objectFieldModel_);
            connect(project_, &QtProject::EditorProject::SourceStateChanged, objectFieldModel_, [model, previewFactory] {
                if (model) model->SetColourPreviewFactory(previewFactory); // 仅通知已打开预览核修订，不建立新快照。
            });
        }
        QHash<QString, QString> names;
        for (const auto& entry : objectViewEntries_) names.insert(entry.kind + QChar(':') + entry.id, entry.name);
        objectFieldModel_->SetValuePresentationResolver([names = std::move(names), project = project_]
            (const ObjectFieldDefinition* definition, const QString& value) {
            if (Services::StringReferenceId(value.toStdString()))
                return U8(ResolveProjectName(*project, value.toStdString()).displayName);
            if (definition && !definition->referenceTypes.empty() && !value.isEmpty() && value != QStringLiteral("_")) {
                QStringList labels;
                for (const auto& id : value.split(',', Qt::KeepEmptyParts)) {
                    QString label;
                    for (const auto type : definition->referenceTypes) {
                        const auto found = names.constFind(Kind(type) + QChar(':') + id.trimmed());
                        if (found != names.cend()) { label = *found; break; }
                    }
                    labels.push_back(label.isEmpty() ? id : label);
                }
                return labels.join(QStringLiteral("、"));
            }
            if (definition) for (const auto& choice : definition->choices)
                if (U8(choice.value) == value) return U8(choice.displayName);
            return value;
        });
    }
    QtCommon::DiagnosticTimingScope browserTiming("object-entries-browser");
    if (standardObjectBrowser_) standardObjectBrowser_->SetEntries(std::move(standardEntries));
    browserTiming.Finish();
    QtCommon::DiagnosticTimingScope listTiming("object-entries-list");
    if (objectFieldDelegate_) objectFieldDelegate_->SetReferenceContext(project_->iconProvider_.get(), objectViewEntries_);
    if (objectListModel_) objectListModel_->RefreshPresentation();
    if (objectSourceTabs_ && objectSourceTabs_->currentIndex() == 1) ShowSelectedObject();
    listTiming.Finish();
    RebuildObjectTree();
    // 只有页面在时才把这次结果当作页面状态：没有页面时浏览器、委托都没拿到条目。
    referencesBuilt_ = page_ != nullptr;
    referencesBuiltSerial_ = project_->mapDocumentChangeSerial_;
    referencesBuiltCatalog_ = project_->standardCatalog_.get();
    referencesBuiltIcons_ = project_->iconProvider_.get();
}


// 装饰物和可破坏物没有自己的图标：和左边的目录一样，显示所在类别的图标。
void ObjectModule::ShowPreviewIcon(const QString& texture, const std::string& category) {
    QIcon icon = project_->iconProvider_->IconForTexture(texture);
    if (icon.isNull()) icon = project_->iconProvider_->IconForObjectCategory(static_cast<ObjectType>(currentObjectType_), category);
    objectPreviewIcon_->setPixmap(icon.pixmap(64, 64));
    if (icon.isNull()) objectPreviewIcon_->setText(tr("无图标"));
}

void ObjectModule::ShowStandardObject(const ObjectViewEntry& entry) {
    selectionReporter_.Queue();
    if (!project_->standardCatalog_ || !standardFieldModel_ || objectSourceTabs_->currentIndex() != 0) return;
    const auto* object = project_->standardCatalog_->Find(static_cast<ObjectType>(currentObjectType_), entry.id.toStdString());
    if (!object) return;
    RememberStandardFieldSpot();
    shownFieldView_.clear();
    objectPreviewName_->setText(showRawFields_->isChecked() ? entry.id : entry.name);
    objectPreviewSource_->setText(tr("%1 · 标准对象").arg(entry.id));
    objectPreviewSource_->setToolTip(entry.iconPath);
    ShowPreviewIcon(entry.iconPath, object->category);
    ShowObjectTip(entry.id);
    standardFieldModel_->removeRows(0, standardFieldModel_->rowCount());
    const bool raw = showRawFields_->isChecked();
    standardFieldModel_->setHorizontalHeaderLabels({raw ? tr("原始字段") : tr("字段"), tr("默认值")});
    struct DisplayField {
        QString key, address, title, label, value, rawValue, category, tip;
        QIcon icon;
        bool editable = false;
        bool reference = false;
    };
    QVector<DisplayField> display;
    const auto effective = QtProject::ProjectEffectiveObjectCatalog(*project_);
    const bool writable = object->nativeOverridesSupported && !project_->projectRoot_.empty();
    // address 为空的只能看：原始模式里引擎自己用的列、还不会写回的字段。
    std::map<std::string, int> shared; // 一个键里写着几个字段：按钮位置的 X 和 Y、各级的说明文字
    const auto append = [&](const std::string& key, const std::string& value, const ObjectFieldDefinition* definition,
                            const ModificationKey& field, const QString& address, bool unset) {
        const QString category = definition ? ObjectFieldCategory(definition) : tr("其他");
        QString title = raw || !definition || definition->displayName.empty() ? U8(key) : U8(definition->displayName);
        QString label = title;
        if (raw && definition) {
            const auto part = project_->objectFieldSchema_->MatchNativeField(object->key.type, field).sourceIndex;
            if (part && shared[key] > 1) label += QStringLiteral("[%1]").arg(*part);
        } else if (definition) label = ::ObjectModelsDetail::FieldTitle(category, label, field);
        QString shownValue = U8(value);
        QIcon referenceIcon;
        if (!raw && definition) {
            shownValue = objectFieldModel_->PresentedValue(definition, shownValue);
            if (definition->valueType == "bool") {
                if (value == "1") shownValue = tr("是");
                else if (value == "0") shownValue = tr("否");
            }
            for (const auto& choice : definition->choices)
                if (choice.value == value) { shownValue = U8(choice.displayName); break; }
            if (!definition->referenceTypes.empty() && !value.empty() && value != "_") {
                const auto ids = U8(value).split(',', Qt::KeepEmptyParts);
                for (const auto& id : ids) {
                    for (const auto type : definition->referenceTypes) {
                        const auto* target = project_->standardCatalog_->Find(type, id.trimmed().toStdString());
                        if (target) {
                            if (referenceIcon.isNull()) referenceIcon = project_->iconProvider_->IconForTexture(U8(target->iconPath));
                            break;
                        }
                    }
                }
            }
        }
        QString tip = tr("原始字段：%1\n原始值：%2").arg(U8(key), unset ? tr("没有填") : U8(value));
        const auto file = object->fieldSourceFiles.find(key);
        const auto* input = !effective || file == object->fieldSourceFiles.end() ? nullptr : effective->Input(file->second);
        if (input) tip += tr("\n对象值来源：%1 · %2\n成员：%3\nSHA-256：%4")
            .arg(U8(input->location.sourceId), U8(input->containerIdentity), U8(input->location.sourcePath), U8(input->sha256));
        if (!object->nativeOverridesSupported) tip += tr("\n地图/战役 SLK 基础数据只读，未授予原生覆盖写回资格");
        if (definition) tip += tr("\n字段 ID：%1\n类型：%2\n来源：%3")
            .arg(U8(definition->fieldId), U8(definition->valueType), U8(definition->sourceTable));
        if (const auto note = definition ? ValueTip(*definition, Value{value}) : std::string_view{}; !note.empty())
            tip += tr("\n\n注意: %1").arg(U8(std::string(note)));
        const bool changeable = writable && definition && !address.isEmpty();
        const bool picked = changeable && (!definition->referenceTypes.empty()
            || (resourcePickerFactory_ && Services::DescribeObjectResourceField(*definition).has_value()));
        if (changeable) tip += tr("\n双击修改：首次提交时自动建立地图覆盖");
        display.push_back({U8(key), address, title, label, shownValue, U8(value), category, tip, referenceIcon, changeable && !picked, picked});
    };
    // 和地图里的物体同一张字段表：分等级的、按钮位置的 X 和 Y 各占一行，原版没有填的也列出来。
    auto untouched = EmptyObjectDocument(object->key.type);
    ObjectFieldModel fields;
    if (untouched && project_->objectFieldSchema_ && untouched->AddOriginalObject(object->key.rawcode).Succeeded()) {
        fields.SetContext(project_->standardCatalog_.get(), project_->objectFieldSchema_.get());
        fields.SetDocument(&*untouched, &object->key);
    }
    for (int row = 0; row < fields.rowCount(); ++row) ++shared[fields.ModificationAt(row)->sourceKey];
    for (int row = 0; row < fields.rowCount(); ++row) {
        const auto* definition = fields.DefinitionAt(row);
        const auto* field = fields.ModificationAt(row);
        if (!definition || !field) continue;
        const bool editable = fields.flags(fields.index(row, 3)).testFlag(Qt::ItemIsEditable);
        append(field->sourceKey, ValueToDisplayString(field->value), definition, field->key,
            editable ? U8(ObjectFieldModel::FieldText(field->key)) : QString{}, !object->fields.contains(field->sourceKey));
    }
    // 上面没有的：原始模式全部列出，普通模式只列认得、可是还不会写回的字段。没有字段资料时都照原样列。
    const auto context = FieldContextOf(object->key, *object);
    for (const auto& [key, value] : object->fields) {
        if (shared.contains(key)) continue;
        const auto match = project_->objectFieldSchema_ ? project_->objectFieldSchema_->MatchSourceField(object->key.type, key, context) : ObjectFieldMatch{};
        if (project_->objectFieldSchema_ && !raw && (!match.definition || match.safeToEdit)) continue;
        append(key, value, match.definition, match.modification, {}, false);
    }
    std::stable_sort(display.begin(), display.end(), [](const auto& left, const auto& right) {
        return std::tie(left.category, left.title) < std::tie(right.category, right.title);
    });
    for (const auto& field : display) {
        auto* keyItem = new QStandardItem(field.label);
        keyItem->setEditable(false);
        keyItem->setData(field.category, kFieldCategoryRole);
        keyItem->setData(field.key, Qt::UserRole);
        keyItem->setData(field.address, kStandardFieldRole);
        keyItem->setToolTip(field.tip);
        auto* valueItem = new QStandardItem(field.icon, field.value);
        valueItem->setEditable(field.editable);
        valueItem->setData(field.value, kStandardDisplayRole);
        valueItem->setData(entry.id, kStandardObjectRole);
        valueItem->setData(field.editable, kStandardEditableRole);
        valueItem->setData(field.reference, kStandardReferenceRole);
        valueItem->setData(field.rawValue, kStandardRawValueRole);
        valueItem->setToolTip(field.tip);
        standardFieldModel_->appendRow({keyItem, valueItem});
    }
    RebuildObjectFieldCategories();
    RestoreStandardFieldSpot();
    UpdateObjectFieldControls();
    SyncObjectTreeSelection();
}

void ObjectModule::ShowObjectTip(const QString& rawcode) {
    const auto text = rawcode.isEmpty() ? std::string{} : project_->ObjectTip(static_cast<ObjectType>(currentObjectType_), rawcode.toStdString());
    objectTip_->setText(text.empty() ? QString{} : tr("YDWE 提示：%1").arg(U8(text)));
    objectTip_->setVisible(!text.empty());
}

const ObjectFieldDefinition* ObjectModule::StandardFieldDefinition(const QString& field) const {
    return !project_->objectFieldSchema_ ? nullptr : project_->objectFieldSchema_->FindNative(
        static_cast<ObjectType>(currentObjectType_), field.section(QLatin1Char(':'), 0, 0).toStdString());
}

void ObjectModule::EditStandardField(const QModelIndex& proxyIndex, bool forced) {
    auto* view = qobject_cast<QTableView*>(objectDetailPages_->widget(0));
    if (!view || !proxyIndex.isValid()) return;
    standardEditRange_ = forced ? FieldRange::Forced : FieldRange::Listed;
    view->edit(proxyIndex);
    if (!forced) return;
    // 说明贴在正编辑的格子旁边：平时的范围，以及填负数会怎样。
    const auto* keyItem = standardFieldModel_->item(standardFieldFilter_->mapToSource(proxyIndex).row(), 0);
    const auto* definition = keyItem ? StandardFieldDefinition(keyItem->data(kStandardFieldRole).toString()) : nullptr;
    if (definition && definition->nativeValueType && *definition->nativeValueType != NativeValueType::String)
        UiKit::CellNote::Show(*view, proxyIndex, ::ObjectModelsDetail::ForcedEditNote(*definition), UiKit::CellNote::Kind::Editing);
}

void ObjectModule::OnStandardFieldChanged(QStandardItem* item) {
    if (!item || item->column() != 1 || !item->data(kStandardEditableRole).toBool()) return;
    const QString previous = item->data(kStandardDisplayRole).toString();
    if (item->text() == previous) return;
    const QString submitted = item->text();
    const QString rawcode = item->data(kStandardObjectRole).toString();
    const auto* keyItem = standardFieldModel_->item(item->row(), 0);
    const QString field = keyItem ? keyItem->data(kStandardFieldRole).toString() : QString{};
    const int type = currentObjectType_;
    const auto range = standardEditRange_;
    const QPersistentModelIndex pending(standardFieldModel_->indexFromItem(item));
    // 提交后会重建对象目录和属性模型，不能在 itemChanged 调用栈中销毁当前 item。
    QTimer::singleShot(0, this, [this, pending, previous, submitted, rawcode, field, type, range] {
        const auto selected = standardObjectBrowser_->CurrentEntry();
        QString problem;
        if (type == currentObjectType_ && selected && selected->id == rawcode &&
            objectSourceTabs_->currentIndex() == 0 &&
            CommitStandardFieldValue(rawcode, field, submitted, range, &problem)) return;
        if (pending.isValid() && pending.data(kStandardObjectRole).toString() == rawcode) {
            {
                const QSignalBlocker restoring(standardFieldModel_);
                standardFieldModel_->setData(pending, previous, Qt::EditRole);
            }
            if (auto* view = qobject_cast<QTableView*>(objectDetailPages_->widget(0)); view && !problem.isEmpty())
                UiKit::CellNote::Show(*view, standardFieldFilter_->mapFromSource(pending), problem, UiKit::CellNote::Kind::Problem, 9000);
        }
        ShowStatus(tr("字段未修改"), 7000);
    });
}

void ObjectModule::BeginStandardReferenceEdit(const QModelIndex& proxyIndex) {
    if (proxyIndex.column() != 1 || objectSourceTabs_->currentIndex() != 0 ||
        !project_->standardCatalog_ || !project_->objectFieldSchema_) return;
    const QModelIndex source = standardFieldFilter_->mapToSource(proxyIndex);
    auto* valueItem = standardFieldModel_->item(source.row(), 1);
    auto* keyItem = standardFieldModel_->item(source.row(), 0);
    const auto selected = standardObjectBrowser_->CurrentEntry();
    if (!valueItem || !keyItem || !valueItem->data(kStandardReferenceRole).toBool() || !selected) return;
    const QString rawcode = valueItem->data(kStandardObjectRole).toString();
    if (selected->id != rawcode) return;
    const QString field = keyItem->data(kStandardFieldRole).toString();
    const auto* definition = StandardFieldDefinition(field);
    if (!definition) return;

    QVector<ObjectViewEntry> candidates;
    for (const auto& entry : objectViewEntries_) {
        for (const auto accepted : definition->referenceTypes) {
            if (entry.kind == Kind(accepted)) {
                candidates.push_back(entry);
                break;
            }
        }
    }
    auto* view = qobject_cast<QTableView*>(objectDetailPages_->widget(0));
    if (!view || !view->screen()) return;
    const QString rawValue = valueItem->data(kStandardRawValueRole).toString();
    const int typeIndex = currentObjectType_;
    const auto stillSelected = [this, rawcode, typeIndex] {
        const auto now = standardObjectBrowser_->CurrentEntry();
        return currentObjectType_ == typeIndex && objectSourceTabs_->currentIndex() == 0 &&
            now && now->id == rawcode;
    };
    if (const auto resource = resourcePickerFactory_ ? Services::DescribeObjectResourceField(*definition) : std::nullopt) {
        const QPointer<ObjectModule> self(this);
        const QPointer<QTableView> viewGuard(view);
        const QPersistentModelIndex persistent(proxyIndex);
        const auto factory = resourcePickerFactory_;
        auto services = factory();
        if (!self || !viewGuard || !persistent.isValid() || !stillSelected()) return;
        auto* picker = new ObjectResourcePicker(*resource, rawValue, std::move(services), view);
        picker->SetCommit([self, stillSelected, rawcode, field](const QString& submitted) {
            return self && stillSelected() && self->CommitStandardFieldValue(rawcode, field, submitted);
        });
        picker->show(); UiKit::AnchorTablePopup(picker, view, proxyIndex); picker->raise(); return;
    }
    if (definition->referenceTypes.empty()) return;
    if (!definition->isList) {
        auto* picker = new ObjectPickerPopup(project_->iconProvider_.get(), view);
        picker->setAttribute(Qt::WA_DeleteOnClose);
        picker->SetEntries(candidates);
        picker->SetTitle(U8(definition->displayName));
        picker->SetCurrentId(rawValue);
        connect(picker, &ObjectPickerPopup::EntryChosen, picker,
            [this, picker, stillSelected, rawcode, field, rawValue](const ObjectViewEntry& entry) {
                if (stillSelected() && (entry.id == rawValue || CommitStandardFieldValue(rawcode, field, entry.id)))
                    picker->close();
            });
        auto* cellAnchor = new QWidget(view->viewport());
        cellAnchor->setGeometry(view->visualRect(proxyIndex));
        cellAnchor->setAttribute(Qt::WA_TransparentForMouseEvents);
        connect(picker, &QObject::destroyed, cellAnchor, &QObject::deleteLater);
        picker->OpenAt(cellAnchor);
        UiKit::AnchorTablePopup(picker, view, proxyIndex, cellAnchor);
        return;
    }

    auto* panel = new QFrame(view, Qt::Tool | Qt::FramelessWindowHint);
    panel->setObjectName(QStringLiteral("standardReferenceEditor"));
    panel->setWindowModality(Qt::NonModal);
    panel->setAttribute(Qt::WA_DeleteOnClose);
    auto* layout = new QVBoxLayout(panel);
    layout->addWidget(new QLabel(U8(definition->displayName), panel));
    auto* list = new OrderedObjectListWidget(project_->iconProvider_.get(), panel);
    list->SetEntries(candidates);
    list->SetKnownEntries(objectViewEntries_);
    if (definition->referenceTypes.size() == 1)
        list->SetKindFilter(Kind(definition->referenceTypes.front()));
    list->SetIds(rawValue.isEmpty() || rawValue == QStringLiteral("_")
        ? QStringList{} : rawValue.split(QChar(','), Qt::KeepEmptyParts));
    list->SetInlineCatalogEnabled(true);
    layout->addWidget(list, 1);
    auto* actions = new QDialogButtonBox(QDialogButtonBox::Apply | QDialogButtonBox::Cancel, panel);
    layout->addWidget(actions);
    connect(actions->button(QDialogButtonBox::Apply), &QPushButton::clicked, panel,
        [this, panel, list, stillSelected, rawcode, field, rawValue] {
            const QString submitted = list->Ids().join(QChar(','));
            if (stillSelected() && (submitted == rawValue || CommitStandardFieldValue(rawcode, field, submitted)))
                panel->close();
        });
    connect(actions, &QDialogButtonBox::rejected, panel, &QWidget::close);
    auto* escape = new QShortcut(QKeySequence(Qt::Key_Escape), panel);
    connect(escape, &QShortcut::activated, panel, &QWidget::close);
    const QRect available = view->screen()->availableGeometry();
    const QSize size = QSize(860, 500).boundedTo(available.size());
    const QPoint origin = view->viewport()->mapToGlobal(view->visualRect(proxyIndex).topRight());
    panel->setGeometry(QRect(QPoint(std::clamp(origin.x(), available.left(), available.right() - size.width() + 1),
        std::clamp(origin.y(), available.top(), available.bottom() - size.height() + 1)), size));
    War3Map::UiKit::ConfigureRoundedPopup(*panel);
    panel->show();
    UiKit::AnchorTablePopup(panel, view, proxyIndex);
    panel->raise();
}

void ObjectModule::RefreshObjectFieldPresentation() {
    objectFieldModel_->SetShowRawFields(showRawFields_->isChecked());
    objectListModel_->RefreshPresentation();
    RebuildObjectTree();
    if (objectSourceTabs_->currentIndex() == 1) ShowSelectedObject();
    if (objectSourceTabs_->currentIndex() == 0) {
        if (const auto entry = standardObjectBrowser_->CurrentEntry()) ShowStandardObject(*entry);
    }
    RebuildObjectFieldCategories();
    UpdateObjectFieldControls();
}


void ObjectModule::RebuildObjectFieldCategories() {
    if (!objectFieldCategory_) return;
    const auto previous = objectFieldCategory_->currentData().toString();
    QStringList categories;
    if (objectSourceTabs_->currentIndex() == 0) {
        for (int row = 0; row < standardFieldModel_->rowCount(); ++row) {
            const auto category = standardFieldModel_->item(row, 0)->data(kFieldCategoryRole).toString();
            if (!category.isEmpty() && !categories.contains(category)) categories.push_back(category);
        }
    } else categories = objectFieldModel_->Categories();
    categories.sort();
    const QSignalBlocker blocker(objectFieldCategory_);
    objectFieldCategory_->clear();
    objectFieldCategory_->addItem(tr("全部分类"), QString{});
    for (const auto& category : categories) objectFieldCategory_->addItem(category, category);
    objectFieldCategory_->setCurrentIndex(std::max(0, objectFieldCategory_->findData(previous)));
    const auto category = objectFieldCategory_->currentData().toString();
    static_cast<StandardFieldFilter*>(standardFieldFilter_)->SetCategory(category);
    objectFieldModel_->SetCategoryFilter(category);
}


namespace {
bool HasFocusInside(const QWidget& widget) {
    const auto* focus = QApplication::focusWidget();
    return focus && (focus == &widget || widget.isAncestorOf(focus));
}

int TopRow(const QTableView& view) { return std::max(0, view.rowAt(0)); }

// 这一行上面还露着几行；它自己滚到看不见的地方时算 0。
int RowsAbove(const QTableView& view, const QModelIndex& index) {
    const bool seen = index.isValid() && view.viewport()->rect().intersects(view.visualRect(index));
    return seen ? std::max(0, index.row() - TopRow(view)) : 0;
}
} // namespace

QTableView* ObjectModule::StandardFieldTable() const {
    return objectDetailPages_ ? qobject_cast<QTableView*>(objectDetailPages_->widget(0)) : nullptr;
}

bool ObjectModule::ShowingMapFields() const {
    return objectDetailPages_ != nullptr && objectDetailPages_->currentIndex() == 1;
}

QString ObjectModule::FieldViewKey() const {
    if (currentObjectType_ < 0 || currentObjectType_ >= 7) return {};
    const QString category = objectFieldCategory_ ? objectFieldCategory_->currentData().toString() : QString{};
    const QString filter = objectFieldSearch_ ? objectFieldSearch_->text().trimmed() : QString{};
    return QStringList{QString::number(currentObjectType_), category, filter}.join(QChar('\n'));
}

std::string ObjectModule::StandardFieldAt(int proxyRow) const {
    if (!standardFieldFilter_ || proxyRow < 0 || proxyRow >= standardFieldFilter_->rowCount()) return {};
    return standardFieldFilter_->index(proxyRow, 0).data(kStandardFieldRole).toString().toStdString();
}

int ObjectModule::StandardRowOf(std::string_view field) const {
    if (!standardFieldFilter_ || field.empty()) return -1;
    const auto rows = standardFieldFilter_->match(standardFieldFilter_->index(0, 0), kStandardFieldRole, U8(field), 1, Qt::MatchExactly);
    return rows.isEmpty() ? -1 : rows.front().row();
}

void ObjectModule::RememberActiveFieldSpot() {
    if (ShowingMapFields()) RememberFieldSpot();
    else RememberStandardFieldSpot();
}

void ObjectModule::RememberFieldSpot() {
    if (shownFieldView_.isEmpty() || !ShowingMapFields() || !objectFieldView_ || !objectFieldModel_) return; // 重读分几步走，或正从标准表切过来：以第一步之前的为准
    const auto current = objectFieldView_->currentIndex();
    fieldSpot_ = {.view = shownFieldView_, .current = objectFieldModel_->FieldAt(current.row()),
        .valueColumn = current.column() == 3,
        .top = TopRow(*objectFieldView_), .above = RowsAbove(*objectFieldView_, current),
        .focused = HasFocusInside(*objectFieldView_)};
    fieldSpot_.anchor = objectFieldModel_->FieldAt(fieldSpot_.top + fieldSpot_.above);
}

void ObjectModule::RememberStandardFieldSpot() {
    if (shownFieldView_.isEmpty() || ShowingMapFields()) return;
    auto* view = StandardFieldTable();
    if (!view || !standardFieldFilter_) return;
    const auto current = view->currentIndex();
    fieldSpot_ = {.view = shownFieldView_, .current = StandardFieldAt(current.row()),
        .valueColumn = current.column() == 1,
        .top = TopRow(*view), .above = RowsAbove(*view, current),
        .focused = HasFocusInside(*view)};
    fieldSpot_.anchor = StandardFieldAt(fieldSpot_.top + fieldSpot_.above);
}

ObjectModule::FieldSpot ObjectModule::StandardFieldSpot(const QString& field) const {
    const auto* view = StandardFieldTable();
    const auto rows = standardFieldFilter_->match(standardFieldFilter_->index(0, 0), kStandardFieldRole, field, 1, Qt::MatchExactly);
    const auto text = field.toStdString();
    return {.view = FieldViewKey(), .current = text, .valueColumn = true, .anchor = text,
        .above = view && !rows.isEmpty() ? RowsAbove(*view, rows.front()) : 0,
        .focused = view && HasFocusInside(*view)};
}

void ObjectModule::RestoreFieldSpot() {
    if (!ShowingMapFields()) return;
    const bool whole = objectFieldModel_->rowCount() > 0 && objectFieldModel_->HasDefinitions();
    shownFieldView_ = whole ? FieldViewKey() : QString{};
    if (!whole) return;
    if (shownFieldView_ == fieldSpot_.view) PlaceField(fieldSpot_);
    else objectFieldView_->scrollToTop(); // 换了物体类别或筛选：滚动条不会随着重置回到开头
}

void ObjectModule::RestoreStandardFieldSpot() {
    if (ShowingMapFields()) return;
    auto* view = StandardFieldTable();
    const bool whole = view && standardFieldFilter_ && standardFieldFilter_->rowCount() > 0 && project_->objectFieldSchema_;
    shownFieldView_ = whole ? FieldViewKey() : QString{};
    if (!whole) return;
    if (shownFieldView_ == fieldSpot_.view) PlaceStandardField(fieldSpot_);
    else view->scrollToTop();
}

namespace {
void ApplyFieldScroll(QTableView& view, int rowCount, int anchorRow, int fallbackTop, int above, bool focused) {
    view.doItemsLayout(); // 重置后的排版是延后做的；滚动条要先有新的范围
    const int top = std::max(0, anchorRow < 0 ? fallbackTop : anchorRow - above);
    view.verticalScrollBar()->setValue(view.verticalScrollMode() == QAbstractItemView::ScrollPerItem
        ? top : view.verticalHeader()->sectionPosition(std::min(top, rowCount - 1)));
    if (focused) view.setFocus(); // 编辑框在重置时收掉，焦点会跑到别处；接着按方向键还应当在表里走
}
} // namespace

void ObjectModule::PlaceField(const FieldSpot& spot) {
    if (objectFieldModel_->rowCount() <= 0) return;
    if (const int row = objectFieldModel_->RowOf(spot.current); row >= 0)
        objectFieldView_->setCurrentIndex(objectFieldModel_->index(row, spot.valueColumn ? 3 : 0));
    ApplyFieldScroll(*objectFieldView_, objectFieldModel_->rowCount(),
        objectFieldModel_->RowOf(spot.anchor), spot.top, spot.above, spot.focused);
}

void ObjectModule::PlaceStandardField(const FieldSpot& spot) {
    auto* view = StandardFieldTable();
    if (!view || !standardFieldFilter_ || standardFieldFilter_->rowCount() <= 0) return;
    if (const int row = StandardRowOf(spot.current); row >= 0)
        view->setCurrentIndex(standardFieldFilter_->index(row, spot.valueColumn ? 1 : 0));
    ApplyFieldScroll(*view, standardFieldFilter_->rowCount(),
        StandardRowOf(spot.anchor), spot.top, spot.above, spot.focused);
}

void ObjectModule::UpdateObjectFieldControls() {
    if (!objectFieldCount_ || !objectFieldModel_) return;
    const bool map = objectSourceTabs_->currentIndex() == 1;
    const bool project = !project_->projectRoot_.empty();
    const auto selected = standardObjectBrowser_->CurrentEntry();
    editStandardObject_->setVisible(!map);
    editStandardObject_->setEnabled(project && selected.has_value());
    const bool hasOverride = selected && project_->objectDocuments_[currentObjectType_]
        && project_->objectDocuments_[currentObjectType_]->FindObject(
            {static_cast<ObjectType>(currentObjectType_), selected->id.toStdString()});
    editStandardObject_->setText(hasOverride ? tr("打开") : tr("修改此对象"));
    editStandardObject_->setToolTip(project ? tr("修改保存在本地图中，标准数据不变") : tr("先打开地图"));
    if (auto* create = createObjectButton_) {
        create->setEnabled(project && project_->standardCatalog_ && !project_->standardCatalog_->Entries().empty());
        create->setToolTip(project ? tr("选择基础对象并创建") : tr("先打开地图"));
    }
    const int count = map ? objectFieldModel_->rowCount() : standardFieldFilter_->rowCount();
    const int total = map ? objectFieldModel_->FieldCount() : standardFieldModel_->rowCount();
    const auto issue = map ? objectFieldModel_->InheritanceIssue() : QString{};
    const auto countText = count == total ? tr("%1 个字段").arg(count) : tr("%1 / %2 个字段").arg(count).arg(total);
    objectFieldCount_->setText(!issue.isEmpty() ? countText + tr(" · 继承异常 · 只读")
        : !map ? countText + tr(" · 标准对象") : countText);
    objectFieldCount_->setToolTip(issue);
    const auto* stack = project_->objectUndoStacks_[currentObjectType_];
    undoObjectEdit_->setEnabled(map && stack && stack->canUndo());
    redoObjectEdit_->setEnabled(map && stack && stack->canRedo());
    resetObjectField_->setEnabled(map && objectFieldModel_->CanReset(objectFieldView_->currentIndex().row()));
    UpdatePluginInspector();
}

namespace {
constexpr auto kObjectFieldMime = "application/x-audastra-object-field";
}

void ObjectModule::CopyObjectFieldValue() {
    const auto value = objectFieldModel_->CopyValueAt(objectFieldView_->currentIndex().row());
    if (!value) return;
    auto* mime = new QMimeData;
    mime->setText(value->text);
    mime->setData(QString::fromLatin1(kObjectFieldMime), QJsonDocument(QJsonObject{
        {QStringLiteral("type"), value->valueType}, {QStringLiteral("text"), value->text},
        {QStringLiteral("field"), value->field}}).toJson(QJsonDocument::Compact));
    QGuiApplication::clipboard()->setMimeData(mime);
}

void ObjectModule::PasteObjectFieldValue() {
    const int row = objectFieldView_->currentIndex().row();
    const auto* mime = QGuiApplication::clipboard()->mimeData();
    if (row < 0 || !mime) return;
    ObjectFieldModel::FieldClipboard value;
    if (mime->hasFormat(QString::fromLatin1(kObjectFieldMime))) {
        const auto json = QJsonDocument::fromJson(mime->data(QString::fromLatin1(kObjectFieldMime))).object();
        value = {json.value(QStringLiteral("text")).toString(), json.value(QStringLiteral("type")).toString(),
            json.value(QStringLiteral("field")).toString()};
    } else if (mime->hasText()) {
        value.text = mime->text();
    } else {
        return;
    }
    const QString error = objectFieldModel_->PasteValueAt(row, value);
    if (!error.isEmpty()) ShowStatus(error, 5000);
    UpdateObjectFieldControls();
}

void ObjectModule::AutofillObjectFieldLevels(int row) {
    const auto range = QGuiApplication::keyboardModifiers().testFlag(Qt::ShiftModifier) ? FieldRange::Forced : FieldRange::Listed;
    const auto kind = objectFieldModel_->LevelAutofillKindAt(row);
    const auto levels = objectFieldModel_->LevelValuesOf(row);
    const auto* definition = objectFieldModel_->DefinitionAt(row);
    if (!kind || levels.empty() || !definition) return;
    const QString name = ObjectFieldLabel(definition, showRawFields_->isChecked());
    LevelAutofillDialog dialog(name, *kind, ::ObjectModelsDetail::IsMultilineTextField(definition, objectFieldModel_->EditorValueAt(row)),
        levels, [this, row, definition, name, range](const LevelAutofillDialog::Values& values) {
            // 表单打开期间字段表可能因来源变化重建；行号不再指向同一字段时不写。
            if (objectFieldModel_->DefinitionAt(row) != definition) return tr("字段列表已变化，请重新打开自动填充。");
            return objectFieldModel_->SetLevelValues(row, values, tr("自动填充 %1").arg(name), range);
        }, objectFieldView_->window());
    dialog.exec();
}

} // namespace War3Map::Modules
