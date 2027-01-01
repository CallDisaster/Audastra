#include "ObjectModule.h"
#include "../../QtCommon/DiagnosticTimings.h"
#include "ObjectModuleShared.h"

#include "EditorProject.h"
#include "Modules/ModuleHost.h"
#include "ObjectClassification.h"
#include "ObjectModels.h"
#include "Widgets/ObjectTreeBrowser.h"

#include "War3MapCore/ObjectData/LniObjectCodec.h"
#include "War3MapCore/ObjectData/StandardObjectCatalog.h"

#include <QHash>
#include <QCheckBox>
#include <QMenu>
#include <QSortFilterProxyModel>
#include <QTableView>
#include <QTabWidget>

// 原版风格的物体目录树与原有状态控件（标准目录 / 地图物体列表，隐藏）之间的同步。
// 树只负责浏览与选择；字段显示、创建、复制和撤销仍走原来的流程。
namespace War3Map::Modules {

using namespace ObjectData;
using namespace QtApp;
using namespace ObjectDetail;

Plugins::SelectionRecord ObjectModule::CurrentSelection() const {
    Plugins::SelectionRecord record;
    record.module = "objects";
    if (!page_ || currentObjectType_ < 0 || currentObjectType_ >= static_cast<int>(project_->objectDocuments_.size())) return record;
    std::vector<std::string> ids;
    if (objectTree_ != nullptr) {
        for (const auto& selected : objectTree_->SelectedObjects()) ids.push_back(selected.first.toStdString());
    }
    if (ids.empty()) {
        if (const QString current = CurrentObjectRawcode(); !current.isEmpty()) ids.push_back(current.toStdString());
    }
    if (ids.empty()) return record;
    record.kind = "object";
    record.container = Kind(static_cast<ObjectType>(currentObjectType_)).toStdString();
    record.count = ids.size();
    if (ids.size() > Plugins::SelectionBroadcast::kMaxIds) ids.resize(Plugins::SelectionBroadcast::kMaxIds);
    record.ids = std::move(ids);
    return record;
}

void ObjectModule::RebuildObjectTree() {
    selectionReporter_.Queue();
    if (objectTree_ == nullptr || currentObjectType_ < 0 || currentObjectType_ >= 7) {
        return;
    }
    QtCommon::DiagnosticTimingScope timing("object-tree-rebuild");
    const auto type = static_cast<ObjectType>(currentObjectType_);
    const QString kind = Kind(type);
    const auto* document = project_->objectDocuments_[static_cast<std::size_t>(currentObjectType_)].get();
    const auto* catalog = project_->standardCatalog_.get();
    // 地图物体的显示名与图标已在 objectViewEntries_ 中按父链解析好。
    QHash<QString, const ObjectViewEntry*> mapEntries;
    for (const auto& entry : objectViewEntries_) {
        if (entry.kind == kind) mapEntries.insert(entry.id, &entry);
    }
    std::vector<ObjectTreeBrowser::Object> objects;
    // 与原版目录一样，没有自身图标的装饰物/可破坏物显示所在类别的图标。
    const auto categoryIcon = [&](const std::string& category) {
        return showRawFields_->isChecked() ? QIcon{} : project_->iconProvider_->IconForObjectCategory(type, category);
    };
    if (catalog != nullptr) {
        for (const auto& entry : catalog->Entries()) {
            if (entry.key.type != type) continue;
            ObjectTreeBrowser::Object object;
            object.id = U8(entry.key.rawcode);
            const auto* record = document != nullptr ? document->FindObject(entry.key) : nullptr;
            object.modified = record != nullptr && !record->parentRawcode;
            const auto* shown = object.modified ? mapEntries.value(object.id) : nullptr;
            object.name = shown != nullptr ? shown->name : U8(entry.displayName);
            object.searchName = ObjectSearchText(object.name, shown != nullptr ? shown->ownName : U8(entry.nameParts.name));
            if (showRawFields_->isChecked()) object.name = object.id;
            object.iconPath = showRawFields_->isChecked() ? QString{} : shown != nullptr ? shown->iconPath : U8(entry.iconPath);
            if (object.modified) {
                // 和原版编辑器一样按改过以后的值分文件夹：种族改成兽族的圣骑士就在兽族里。
                const auto chain = ResolveObjectInheritance(*document, entry.key, catalog);
                object.folders = ClassifyCustom(chain, type, entry.key.rawcode);
                object.fallbackIcon = categoryIcon(CategoryCode(type, CustomLookup(chain)));
                object.tooltip = tr("已修改 %1 个字段").arg(record->modifications.size());
            } else {
                object.folders = ClassifyStandard(entry);
                object.fallbackIcon = categoryIcon(entry.category);
            }
            objects.push_back(std::move(object));
        }
    }
    if (document != nullptr) {
        for (const auto& record : document->Objects()) {
            const bool standard = catalog != nullptr && catalog->Find(type, record.key.rawcode) != nullptr;
            if (!record.parentRawcode && standard) continue; // 已作为“已修改的标准对象”列出
            ObjectTreeBrowser::Object object;
            object.id = U8(record.key.rawcode);
            object.custom = true;
            const auto* shown = mapEntries.value(object.id);
            const auto presentation = shown ? ObjectPresentation{} : ResolveProjectObjectPresentation(*project_, record.key);
            object.name = shown != nullptr ? shown->name : presentation.name;
            object.searchName = ObjectSearchText(object.name, shown != nullptr ? shown->ownName : presentation.ownName);
            if (showRawFields_->isChecked()) object.name = object.id;
            object.iconPath = showRawFields_->isChecked() ? QString{} : shown != nullptr ? shown->iconPath : presentation.iconPath;
            const auto chain = ResolveObjectInheritance(*document, record.key, catalog);
            object.folders = ClassifyCustom(chain, type, record.key.rawcode);
            object.fallbackIcon = categoryIcon(CategoryCode(type, CustomLookup(chain)));
            object.tooltip = record.parentRawcode ? tr("基于 %1").arg(U8(*record.parentRawcode)) : tr("找不到基础对象");
            if (shown) object.tooltip += QLatin1Char('\n') + shown->details.join(QLatin1Char('\n'));
            else if (!presentation.issue.isEmpty()) object.tooltip += QLatin1Char('\n') + presentation.issue;
            objects.push_back(std::move(object));
        }
    }
    objectTree_->SetObjects(kind, RootLabel(type, false), RootLabel(type, true), std::move(objects));
    SyncObjectTreeSelection();
}

void ObjectModule::OnObjectTreeSelected(const QString& id, bool) {
    const auto type = static_cast<ObjectType>(currentObjectType_);
    const auto* document = project_->objectDocuments_[static_cast<std::size_t>(currentObjectType_)].get();
    syncingObjectTree_ = true;
    if (document != nullptr && document->FindObject({type, id.toStdString()}) != nullptr) {
        // 自定义物体与修改过的标准物体：直接进入可编辑的字段表。
        SelectMapObject(currentObjectType_, id);
    } else {
        objectSourceTabs_->setCurrentIndex(0);
        standardObjectBrowser_->SetCurrentId(id);
        if (const auto entry = standardObjectBrowser_->CurrentEntry()) ShowStandardObject(*entry);
    }
    syncingObjectTree_ = false;
    UpdateObjectFieldControls();
}

void ObjectModule::SyncObjectTreeSelection() {
    if (objectTree_ == nullptr || syncingObjectTree_) {
        return;
    }
    if (objectSourceTabs_->currentIndex() == 1) {
        const QModelIndex proxy = objectListView_->currentIndex();
        const auto* record = proxy.isValid() ? objectListModel_->ObjectAt(objectFilter_->mapToSource(proxy).row()) : nullptr;
        if (record != nullptr) {
            const bool standard = project_->standardCatalog_ != nullptr &&
                project_->standardCatalog_->Find(record->key.type, record->key.rawcode) != nullptr;
            objectTree_->Select(U8(record->key.rawcode), record->parentRawcode.has_value() || !standard);
        }
        return;
    }
    if (const auto entry = standardObjectBrowser_->CurrentEntry()) {
        objectTree_->Select(entry->id, false);
    }
}

} // namespace War3Map::Modules
