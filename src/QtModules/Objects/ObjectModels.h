#pragma once

#include "ObjectNames.h"
#include "Widgets/WarcraftTextPreview.h"
#include "War3MapCore/ObjectData/LevelAutofill.h"
#include "War3MapCore/ObjectData/LniObjectCodec.h"
#include "War3MapCore/ObjectData/ObjectFieldLimits.h"
#include "War3MapCore/ObjectData/ObjectFieldSchema.h"
#include "War3MapCore/ObjectData/SkinFieldOverlay.h"
#include "War3MapCore/ObjectData/StandardObjectCatalog.h"
#include "Widgets/ObjectCatalogWidgets.h"
#include "Widgets/ObjectResourcePicker.h"

#include <QAbstractTableModel>
#include <QIcon>
#include <QPointer>

#include <QtWidgets/QStyledItemDelegate>

#include <functional>
#include <memory>
#include <optional>
#include <unordered_set>

class QUndoStack;
[[nodiscard]] QString ObjectFieldLabel(const War3Map::ObjectData::ObjectFieldDefinition* definition, bool raw = false);
[[nodiscard]] QString ObjectFieldCategory(const War3Map::ObjectData::ObjectFieldDefinition* definition);

class ObjectListModel final : public QAbstractTableModel {
public:
    explicit ObjectListModel(QObject* parent = nullptr);

    void SetDocument(const War3Map::ObjectData::LniObjectDocument* document);
    void MarkNewObject(const std::string& rawcode);
    using PresentationResolver = std::function<std::pair<QString, QIcon>(const War3Map::ObjectData::ObjectRecord&)>;
    void SetPresentationResolver(PresentationResolver resolver);
    void RefreshPresentation();
    [[nodiscard]] const War3Map::ObjectData::ObjectRecord* ObjectAt(int row) const;
    [[nodiscard]] bool IsNewObject(const std::string& rawcode) const;

    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] int columnCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
    [[nodiscard]] QVariant headerData(
        int section,
        Qt::Orientation orientation,
        int role) const override;

private:
    const War3Map::ObjectData::LniObjectDocument* document_ = nullptr;
    std::unordered_set<std::string> newObjects_;
    PresentationResolver presentationResolver_;
};

class ObjectFieldModel final : public QAbstractTableModel {
    Q_OBJECT
public:
    using ValuePresentationResolver = std::function<QString(const War3Map::ObjectData::ObjectFieldDefinition*, const QString&)>;
    void SetValuePresentationResolver(ValuePresentationResolver resolver);
    [[nodiscard]] QString PresentedValue(const War3Map::ObjectData::ObjectFieldDefinition* definition, const QString& value) const;
    // 文本字段的值是字符串表引用时，编辑框显示引用的正文；未改动则保留原引用，改动后写入新文字。
    using StringReferenceResolver = std::function<std::optional<std::string>(std::string_view)>;
    void SetStringReferenceResolver(StringReferenceResolver resolver) { stringReference_ = std::move(resolver); }
    [[nodiscard]] std::optional<std::string> ReferencedTextAt(int row) const;
    using ColourPreviewFactory = std::function<War3Map::UiKit::WarcraftTextSourceResolver()>;
    void SetColourPreviewFactory(ColourPreviewFactory factory);
    [[nodiscard]] War3Map::UiKit::WarcraftTextSourceResolver PrepareColourPreview() const;
    explicit ObjectFieldModel(QObject* parent = nullptr);

    void SetDocument(
        War3Map::ObjectData::LniObjectDocument* document,
        const War3Map::ObjectData::ObjectKey* object);
    // 新版地图另存在 war3mapSkin.* 里的名称、图标等字段：显示时叠加，改动和恢复时写回普通物编并记下来。
    // 每次重建字段时现取：撤销可能退回到更早的保存，那时的外观不同。
    using AppearanceSource = std::function<std::shared_ptr<const War3Map::ObjectData::SkinFieldOverlay>(War3Map::ObjectData::ObjectType)>;
    void SetAppearanceSource(AppearanceSource source) { appearanceSource_ = std::move(source); }
    void SetEditCallback(std::function<void()> callback);
    // 宿主在每次发布前复核有效目录；无宿主的离线模型只执行字段与结构校验。
    void SetWriteGate(std::function<bool()> gate) { writeGate_ = std::move(gate); }
    void SetFieldFilter(const QString& filter);
    void SetContext(const War3Map::ObjectData::StandardObjectCatalog* catalog,
        const War3Map::ObjectData::ObjectFieldSchema* schema);
    void SetShowRawFields(bool raw);
    void SetCategoryFilter(const QString& category);
    void SetUndoStack(QUndoStack* stack);
    [[nodiscard]] QStringList Categories() const;
    [[nodiscard]] int FieldCount() const;
    // 正显示着哪个物体、按什么筛选；没有物体时为空。两次重读之间没变，就还是同一张表。
    [[nodiscard]] QString ViewKey() const;
    [[nodiscard]] bool HasDefinitions() const noexcept { return schema_ != nullptr; }
    [[nodiscard]] QString InheritanceIssue() const { return inheritanceIssue_; }
    [[nodiscard]] bool CanReset(int row) const;
    bool ResetField(int row);
    [[nodiscard]] const War3Map::ObjectData::ObjectFieldDefinition* DefinitionAt(int row) const;
    [[nodiscard]] std::optional<War3Map::ObjectData::Value> EditorValueAt(int row) const;
    // 字段地址写成一串字（编号:等级:数据列:变体），联机时用它说停在哪一格。
    [[nodiscard]] static std::string FieldText(const War3Map::ObjectData::ModificationKey& key);
    [[nodiscard]] std::string FieldAt(int row) const;
    [[nodiscard]] int RowOf(std::string_view field) const; // 没有或被筛掉时为 -1

    // 自动填充等级：同一字段（字段编号、数据列、变体相同）在当前对象上的各等级，不受搜索/分类过滤影响。
    // 不是多等级字段或字段不能按数值/文本填充时无类型。
    [[nodiscard]] std::optional<War3Map::ObjectData::LevelAutofillKind> LevelAutofillKindAt(int row) const;
    [[nodiscard]] std::vector<std::pair<std::uint32_t, QString>> LevelValuesOf(int row) const;
    // 一次撤销写入多个等级；任一等级只读、缺失或值不符合字段类型与范围时整批不写，返回原因（成功为空）。
    // range 为 Forced 时不受字段表上下限限制（作者按住 Shift 打开）。
    QString SetLevelValues(int row, const std::vector<std::pair<std::uint32_t, QString>>& values, const QString& label,
        War3Map::ObjectData::FieldRange range = War3Map::ObjectData::FieldRange::Listed);
    // 写入编辑框里的值；没写入时返回给作者看的原因，成功为空。setData 是它的 Listed 版本。
    QString WriteText(int row, const QVariant& input,
        War3Map::ObjectData::FieldRange range = War3Map::ObjectData::FieldRange::Listed);

    // 字段值复制粘贴：复制当前值（字符串表引用取正文）和字段值类型；粘贴走与手动修改相同的类型、范围与撤销路径。
    struct FieldClipboard {
        QString text;
        QString valueType;  // 空表示外部纯文本，只按目标字段校验
        QString field;      // 从哪个字段复制来的；粘到同一个字段（别的等级、别的物体）时不再查范围
    };
    [[nodiscard]] std::optional<FieldClipboard> CopyValueAt(int row) const;
    // 成功返回空；只读、类型不同或值不合法时返回原因，不写入。
    QString PasteValueAt(int row, const FieldClipboard& value);

    // 获取指定模型行对应的修改记录（过滤模式下自动映射）。
    [[nodiscard]] const War3Map::ObjectData::ObjectModification* ModificationAt(
        int row) const;

    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] int columnCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
    [[nodiscard]] QVariant headerData(
        int section,
        Qt::Orientation orientation,
        int role) const override;
    [[nodiscard]] Qt::ItemFlags flags(const QModelIndex& index) const override;
    bool setData(const QModelIndex& index, const QVariant& value, int role) override;

private:
    struct FieldRow {
        War3Map::ObjectData::ObjectModification effective;
        War3Map::ObjectData::ModificationKey canonicalKey;
        const War3Map::ObjectData::ObjectFieldDefinition* definition = nullptr;
        std::optional<War3Map::ObjectData::Value> baseline;
        QString valueSource;
        QString baselineSource;
        bool overridden = false;
        bool editable = false;
        QString reason;
        bool appearance = false; // 当前值来自外观文件
        bool stored = false;     // 普通物编里有这个字段的记录
        bool unset = false;      // 原版和地图里都没有写值，列出来给作者填
    };
    [[nodiscard]] const War3Map::ObjectData::ObjectRecord* CurrentObject() const;
    // 字段写入的唯一出口：写普通物编；原来显示的是外观文件的值时，同时记下作者改过它。
    [[nodiscard]] bool StoreValue(War3Map::ObjectData::LniObjectDocument& next, const FieldRow& field, War3Map::ObjectData::Value value) const;
    void RebuildRows();
    // 补上原版没有写值的字段；地图里改过、原版没有写的，恢复时回到没有填的样子。
    void AppendUnsetRows(const War3Map::ObjectData::StandardObjectEntry& base);
    void CommitSnapshot(War3Map::ObjectData::LniObjectDocument next, const QString& label);
    [[nodiscard]] const FieldRow* RowAt(int row) const;
    [[nodiscard]] std::vector<std::size_t> LevelFamily(const FieldRow& field) const;
    // 编辑文本按字段元数据转换并检查范围；单格与多等级写入共用。不合适时 problem 写明原因。
    [[nodiscard]] std::optional<War3Map::ObjectData::Value> ConvertedValue(const FieldRow& field, const QVariant& input,
        War3Map::ObjectData::FieldRange range, QString& problem) const;
    // WriteText 与粘贴共用的写入；调用前已过写入门。返回没写入的原因，成功为空。
    QString WriteValue(int row, const QVariant& input, War3Map::ObjectData::FieldRange range);
    // 复制粘贴比较用的值类型：元数据类型（unreal 与 real 视为同类），无元数据时按值的存储类型。
    [[nodiscard]] static QString ValueTypeOf(const FieldRow& field);

    War3Map::ObjectData::LniObjectDocument* document_ = nullptr;
    std::optional<War3Map::ObjectData::ObjectKey> object_;
    std::function<void()> editCallback_;
    std::function<bool()> writeGate_;
    QString fieldFilter_;
    QString categoryFilter_;
    QString inheritanceIssue_;
    bool showRawFields_ = false;
    ValuePresentationResolver valuePresentation_;
    ColourPreviewFactory colourPreviewFactory_;
    StringReferenceResolver stringReference_;
    const War3Map::ObjectData::StandardObjectCatalog* catalog_ = nullptr;
    const War3Map::ObjectData::ObjectFieldSchema* schema_ = nullptr;
    AppearanceSource appearanceSource_;
    QPointer<QUndoStack> undoStack_;
    std::vector<FieldRow> rows_;
    std::vector<std::size_t> visible_;
    // 技能“等级”字段的当前值：只显示不超过它的各级。
    std::optional<std::uint32_t> levelCount_;
};

// 按字段值类型提供合适编辑器（int→SpinBox, float→DoubleSpinBox, bool→CheckBox, 其余→LineEdit）。
class ObjectFieldDelegate final : public QStyledItemDelegate {
public:
    explicit ObjectFieldDelegate(QObject* parent = nullptr);
    void SetReferenceContext(War3Map::QtApp::IconProvider* icons,
        const QVector<War3Map::QtApp::ObjectViewEntry>& entries);
    void SetResourcePickerFactory(War3Map::Modules::ObjectResourcePickerFactory factory) { resourcePickerFactory_ = std::move(factory); }

    [[nodiscard]] QWidget* createEditor(
        QWidget* parent,
        const QStyleOptionViewItem& option,
        const QModelIndex& index) const override;
    void setEditorData(QWidget* editor, const QModelIndex& index) const override;
    void setModelData(
        QWidget* editor,
        QAbstractItemModel* model,
        const QModelIndex& index) const override;
    bool editorEvent(QEvent* event, QAbstractItemModel* model,
        const QStyleOptionViewItem& option, const QModelIndex& index) override;
    bool eventFilter(QObject* object, QEvent* event) override;
private:
    War3Map::QtApp::IconProvider* icons_ = nullptr;
    QVector<War3Map::QtApp::ObjectViewEntry> entries_;
    QPointer<QWidget> referenceEditor_;
    War3Map::Modules::ObjectResourcePickerFactory resourcePickerFactory_;
    // 这次是按住 Shift 打开的（双击、F2、回车）：数值不受字段表上下限限制，与原版编辑器相同。
    mutable bool openForced_ = false;
};
