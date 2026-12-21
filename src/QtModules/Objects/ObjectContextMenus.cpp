// 物编模块的三个右键菜单（对象列表、原版风格目录树、字段表）。菜单项不在弹出时手写进 QMenu，
// 而是登记到各自的插槽（来源 core），弹出时由插槽宿主按分组和顺序填进去，分隔线由分组决定。
// 每一项弹出时现建：能不能点、标题里的数量都按当时的选中算；选中后要做的事在 exec 返回之后运行。
#include "ObjectModule.h"
#include "ObjectModuleShared.h"
#include "EditorProject.h"
#include "Modules/ModuleHost.h"
#include "ObjectModels.h"
#include "Widgets/ObjectTreeBrowser.h"
#include "War3MapCore/ObjectData/LniObjectCodec.h"
#include "War3MapCore/ObjectData/ObjectFieldSchema.h"
#include "War3MapCore/Plugins/CoreSlots.h"

#include <QMenu>
#include <QSortFilterProxyModel>
#include <QTableView>

#include <string>
#include <string_view>
#include <utility>

namespace War3Map::Modules {

using ObjectData::ObjectType;
using ObjectDetail::Kind;
using QtPlugins::SlotContext;
using QtPlugins::SlotMenus;

void ObjectModule::RegisterContextMenus() {
    // 页面万一重建，登记只做一次：各项只记了 this，不记具体控件。
    if (std::exchange(contextMenusRegistered_, true)) return;
    namespace SlotId = Plugins::SlotId;
    namespace Group = Plugins::SlotGroup;
    SlotMenus& menus = slotMenus_.Get();
    // 组内顺序按登记的先后给，所以下面写的先后就是菜单里的先后。
    std::string lastSlot;
    std::string lastGroup;
    int next = 10;
    const auto add = [&](std::string_view slot, std::string_view group, std::string_view id, const QString& title, SlotMenus::Build build) {
        if (lastSlot != slot || lastGroup != group) {
            lastSlot = std::string(slot);
            lastGroup = std::string(group);
            next = 10;
        }
        Plugins::SlotItem describe;
        describe.title = title.toStdString();
        const auto status = menus.AddBuilder(slot, group, next, std::string(id), std::move(build), std::move(describe));
        // 内置菜单登记不上是这张表自己写错了，启动即暴露。
        if (!status.Succeeded())
            qFatal("object context menus: %s", status.diagnostics.empty() ? "registration failed" : status.diagnostics.front().message.c_str());
        next += 10;
    };

    // ---- 对象列表 ----
    const auto listObject = [this] {
        const QModelIndex selected = objectListView_->currentIndex();
        return selected.isValid() && objectFilter_ ? objectListModel_->ObjectAt(objectFilter_->mapToSource(selected).row()) : nullptr;
    };
    const auto listObjectIsCustom = [listObject] {
        const auto* object = listObject();
        return object != nullptr && object->parentRawcode.has_value();
    };
    add(SlotId::kContextObjectsItem, Group::kObjectsReferences, "references", tr("查看引用（物体管理）"),
        [this, listObject](QMenu& menu, const SlotContext&) {
            auto* action = menu.addAction(tr("查看引用（物体管理）"));
            action->setEnabled(listObject() != nullptr && host_ != nullptr);
            menuRuns_.Bind(action, [this, listObject] {
                if (const auto* object = listObject(); object != nullptr)
                    host_->Navigate({"manager", "object", Kind(object->key.type) + ':' + QString::fromStdString(object->key.rawcode), {}});
            });
        });
    add(SlotId::kContextObjectsItem, Group::kObjectsCreate, "new", tr("新建自定义物体"), [this](QMenu& menu, const SlotContext&) {
        menuRuns_.Bind(menu.addAction(tr("新建自定义物体")), [this] { CreateNewCustomObject(); });
    });
    add(SlotId::kContextObjectsItem, Group::kObjectsCreate, "clone", tr("复制自定义物体"),
        [this, listObjectIsCustom](QMenu& menu, const SlotContext&) {
            auto* action = menu.addAction(tr("复制自定义物体"));
            action->setEnabled(listObjectIsCustom());
            menuRuns_.Bind(action, [this] { DuplicateSelectedCustomObject(); });
        });
    add(SlotId::kContextObjectsItem, Group::kObjectsDelete, "delete", tr("删除选中物体"),
        [this, listObjectIsCustom](QMenu& menu, const SlotContext&) {
            auto* action = menu.addAction(tr("删除选中物体"));
            action->setEnabled(listObjectIsCustom());
            menuRuns_.Bind(action, [this] { DeleteSelectedObject(); });
        });

    // ---- 目录树 ----
    // 当前项在地图物编文档里的记录；标准对象（还没改过）没有记录。
    const auto treeRecord = [this]() -> const ObjectData::ObjectRecord* {
        const auto current = objectTree_->Current();
        const auto* document = project_->objectDocuments_[static_cast<std::size_t>(currentObjectType_)].get();
        return current && document != nullptr
            ? document->FindObject({static_cast<ObjectType>(currentObjectType_), current->first.toStdString()}) : nullptr;
    };
    add(SlotId::kContextObjectsTree, Group::kObjectsReferences, "references", tr("查看引用（物体管理）"),
        [this](QMenu& menu, const SlotContext&) {
            auto* action = menu.addAction(tr("查看引用（物体管理）"));
            action->setEnabled(objectTree_->Current().has_value() && host_ != nullptr);
            menuRuns_.Bind(action, [this] {
                if (const auto current = objectTree_->Current(); current.has_value())
                    host_->Navigate({"manager", "object", Kind(static_cast<ObjectType>(currentObjectType_)) + ':' + current->first, {}});
            });
        });
    add(SlotId::kContextObjectsTree, Group::kObjectsCreate, "new", tr("新建自定义物体…"), [this](QMenu& menu, const SlotContext&) {
        menuRuns_.Bind(menu.addAction(tr("新建自定义物体…")), [this] { CreateNewCustomObject(); });
    });
    add(SlotId::kContextObjectsTree, Group::kObjectsCreate, "clone", tr("复制自定义物体"),
        [this, treeRecord](QMenu& menu, const SlotContext&) {
            const auto customSelection = SelectedCustomObjects();
            auto* action = menu.addAction(customSelection.size() > 1
                ? tr("复制 %1 个自定义物体").arg(customSelection.size()) : tr("复制自定义物体"));
            const auto* record = treeRecord();
            action->setEnabled(customSelection.size() > 1 || (record != nullptr && record->parentRawcode.has_value()));
            menuRuns_.Bind(action, [this] { DuplicateSelectedCustomObject(); });
        });
    // 只对还没改过的标准对象显示。
    add(SlotId::kContextObjectsTree, Group::kObjectsCreate, "modify", tr("修改此对象"),
        [this, treeRecord](QMenu& menu, const SlotContext&) {
            if (!objectTree_->Current().has_value() || treeRecord() != nullptr) return;
            menuRuns_.Bind(menu.addAction(tr("修改此对象")), [this] { EditSelectedStandardObject(); });
        });
    // 多选了两个以上地图对象时提供批量修改，对话框预先勾选这些对象。
    add(SlotId::kContextObjectsTree, Group::kObjectsCreate, "batch", tr("批量修改物体…"), [this](QMenu& menu, const SlotContext&) {
        const auto type = static_cast<ObjectType>(currentObjectType_);
        const auto* document = project_->objectDocuments_[static_cast<std::size_t>(currentObjectType_)].get();
        qsizetype mapSelection = 0;
        if (document != nullptr) {
            for (const auto& selected : objectTree_->SelectedObjects())
                if (document->FindObject({type, selected.first.toStdString()}) != nullptr) ++mapSelection;
        }
        if (mapSelection <= 1) return;
        menuRuns_.Bind(menu.addAction(tr("批量修改 %1 个物体…").arg(mapSelection)), [this] { BatchEditObjects(); });
    });
    add(SlotId::kContextObjectsTree, Group::kObjectsDelete, "delete", tr("删除"), [this](QMenu& menu, const SlotContext&) {
        const auto customSelection = SelectedCustomObjects();
        auto* action = menu.addAction(customSelection.size() > 1
            ? tr("删除 %1 个自定义物体").arg(customSelection.size()) : tr("删除"));
        action->setEnabled(!customSelection.isEmpty());
        menuRuns_.Bind(action, [this] { DeleteSelectedObject(); });
    });

    // ---- 字段表 ----
    add(SlotId::kContextObjectsField, Group::kFieldClipboard, "copy", tr("复制值"), [this](QMenu& menu, const SlotContext&) {
        auto* action = menu.addAction(tr("复制值"));
        action->setShortcut(QKeySequence::Copy);
        menuRuns_.Bind(action, [this] { CopyObjectFieldValue(); });
    });
    add(SlotId::kContextObjectsField, Group::kFieldClipboard, "paste", tr("粘贴值"), [this](QMenu& menu, const SlotContext&) {
        auto* action = menu.addAction(tr("粘贴值"));
        action->setShortcut(QKeySequence::Paste);
        action->setEnabled(objectFieldModel_->flags(objectFieldView_->currentIndex().siblingAtColumn(3)).testFlag(Qt::ItemIsEditable));
        menuRuns_.Bind(action, [this] { PasteObjectFieldValue(); });
    });
    add(SlotId::kContextObjectsField, Group::kFieldEdit, "autofill", tr("自动填充等级…"), [this](QMenu& menu, const SlotContext&) {
        const int row = objectFieldView_->currentIndex().row();
        auto* action = menu.addAction(tr("自动填充等级…"));
        action->setEnabled(objectFieldModel_->LevelAutofillKindAt(row).has_value());
        menuRuns_.Bind(action, [this, row] { AutofillObjectFieldLevels(row); });
    });
    add(SlotId::kContextObjectsField, Group::kFieldEdit, "reset", tr("重置字段"), [this](QMenu& menu, const SlotContext&) {
        const int row = objectFieldView_->currentIndex().row();
        auto* action = menu.addAction(tr("重置字段"));
        action->setEnabled(objectFieldModel_->CanReset(row));
        menuRuns_.Bind(action, [this, row] { objectFieldModel_->ResetField(row); });
    });
}

void ObjectModule::ShowObjectListContextMenu(const QPoint& pos) {
    const QModelIndex underCursor = objectListView_->indexAt(pos);
    if (underCursor.isValid()) objectListView_->setCurrentIndex(underCursor);
    const QModelIndex selected = objectListView_->currentIndex();
    const auto* object = selected.isValid() && objectFilter_
        ? objectListModel_->ObjectAt(objectFilter_->mapToSource(selected).row()) : nullptr;
    SlotContext context;
    if (object != nullptr) {
        context.insert(QStringLiteral("object_type"), Kind(object->key.type));
        context.insert(QStringLiteral("object_id"), QString::fromStdString(object->key.rawcode));
        context.insert(QStringLiteral("custom"), object->parentRawcode.has_value());
    }
    context.insert(QStringLiteral("document_revision"), project_->DocumentRevisionText());
    QMenu menu(page_);
    menuRuns_.Clear();
    (void)slotMenus_.Get().Populate(menu, Plugins::SlotId::kContextObjectsItem, context);
    menuRuns_.Run(menu.exec(objectListView_->viewport()->mapToGlobal(pos)));
}

// 目录里的当前对象：目录右键菜单和页头按钮条给插件的上下文是同一份。
SlotContext ObjectModule::ObjectTreeContext() const {
    SlotContext context;
    context.insert(QStringLiteral("object_type"), Kind(static_cast<ObjectType>(currentObjectType_)));
    if (const auto current = objectTree_->Current(); current.has_value()) {
        context.insert(QStringLiteral("object_id"), current->first);
        context.insert(QStringLiteral("custom"), current->second);
    }
    context.insert(QStringLiteral("selection_count"), static_cast<qlonglong>(objectTree_->SelectedObjects().size()));
    context.insert(QStringLiteral("document_revision"), project_->DocumentRevisionText());
    return context;
}

void ObjectModule::ShowObjectTreeMenu(const QPoint& globalPos) {
    QMenu menu(page_);
    menuRuns_.Clear();
    (void)slotMenus_.Get().Populate(menu, Plugins::SlotId::kContextObjectsTree, ObjectTreeContext());
    menuRuns_.Run(menu.exec(globalPos));
}

void ObjectModule::ShowObjectFieldContextMenu(const QPoint& pos) {
    const QModelIndex index = objectFieldView_->indexAt(pos);
    if (!index.isValid()) return;
    objectFieldView_->setCurrentIndex(index);
    SlotContext context;
    context.insert(QStringLiteral("object_type"), Kind(static_cast<ObjectType>(currentObjectType_)));
    context.insert(QStringLiteral("object_id"), CurrentObjectRawcode());
    if (const auto* definition = objectFieldModel_->DefinitionAt(index.row()); definition != nullptr)
        context.insert(QStringLiteral("field_id"), QString::fromStdString(definition->fieldId));
    context.insert(QStringLiteral("document_revision"), project_->DocumentRevisionText());
    QMenu menu(objectFieldView_);
    menuRuns_.Clear();
    (void)slotMenus_.Get().Populate(menu, Plugins::SlotId::kContextObjectsField, context);
    menuRuns_.Run(menu.exec(objectFieldView_->viewport()->mapToGlobal(pos)));
    UpdateObjectFieldControls();
}

} // namespace War3Map::Modules
