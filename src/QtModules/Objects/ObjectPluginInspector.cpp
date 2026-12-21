// 物体编辑器里插件地图设置的对象勾选：插件的地图设置描述里，rawcodes 字段写了 inspector 时，
// 在这一类对象上显示一个勾选（当前对象在不在集合里），例如 WarVK 的“远景”。改动走插件地图设置
// （EditPluginMapSettings），和地图设置页、Agent 命令是同一条撤销；超过集合上限时整次拒绝并提示，不截断。
#include "ObjectModule.h"
#include "EditorProject.h"
#include "ObjectModels.h"
#include "War3MapCore/PluginEntries.h"
#include "War3MapCore/Plugins/PluginMapSettings.h"
#include "../../QtCommon/DiagnosticTimings.h"

#include <QCheckBox>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalBlocker>
#include <QSortFilterProxyModel>
#include <QTabWidget>
#include <QTableView>
#include <QTimer>
#include <QUndoStack>

#include <algorithm>

namespace War3Map::Modules {
namespace {
std::string_view ObjectTypeName(int type) {
    switch (static_cast<ObjectData::ObjectType>(type)) {
    case ObjectData::ObjectType::Unit: return "unit";
    case ObjectData::ObjectType::Ability: return "ability";
    case ObjectData::ObjectType::Item: return "item";
    case ObjectData::ObjectType::Buff: return "buff";
    case ObjectData::ObjectType::Upgrade: return "upgrade";
    case ObjectData::ObjectType::Doodad: return "doodad";
    case ObjectData::ObjectType::Destructable: return "destructable";
    }
    return {};
}

// 插件现在显示的勾选：官方插件关掉入口时不显示，地图里的集合照常保存。
std::vector<std::pair<const Plugins::PluginMapSettingsEntry*, const Plugins::MapSettingField*>> ShownInspectorFields(
    const Plugins::PluginMapSettingsEntries& entries) {
    std::vector<std::pair<const Plugins::PluginMapSettingsEntry*, const Plugins::MapSettingField*>> fields;
    for (const auto& entry : entries) {
        if (Plugins::IsOfficialPlugin(entry.pluginId) && !Plugins::PluginEntriesShown(entry.pluginId)) continue;
        for (const auto& field : entry.schema.fields)
            if (field.type == Plugins::MapSettingType::Rawcodes && !field.inspectorText.empty()) fields.emplace_back(&entry, &field);
    }
    return fields;
}
} // namespace

QWidget* ObjectModule::BuildPluginInspector() {
    pluginInspector_ = new QWidget;
    pluginInspector_->setObjectName(QStringLiteral("objectPluginInspector"));
    auto* layout = new QHBoxLayout(pluginInspector_);
    layout->setContentsMargins(0, 0, 0, 0);
    connect(project_, &QtProject::EditorProject::ImportsChanged, this, &ObjectModule::UpdatePluginInspector);
    if (auto* stack = project_->mapSettingsUndoStack_)
        connect(stack, &QUndoStack::indexChanged, this, &ObjectModule::UpdatePluginInspector);
    UpdatePluginInspector();
    return pluginInspector_;
}

QString ObjectModule::CurrentObjectRawcode() const {
    if (objectSourceTabs_ && objectSourceTabs_->currentIndex() == 1) {
        if (!objectListView_ || !objectFilter_ || !objectListModel_) return {};
        const auto index = objectListView_->currentIndex();
        if (!index.isValid()) return {};
        const auto* object = objectListModel_->ObjectAt(objectFilter_->mapToSource(index).row());
        return object ? QString::fromStdString(object->key.rawcode) : QString{};
    }
    const auto entry = standardObjectBrowser_ ? standardObjectBrowser_->CurrentEntry() : std::nullopt;
    return entry ? entry->id : QString{};
}

void ObjectModule::UpdatePluginInspector() {
    QtCommon::DiagnosticTimingScope refreshTiming("refresh-object-plugin-inspector");
    if (!pluginInspector_) return;
    const auto entries = Plugins::RuntimePluginMapSettings();
    const auto fields = ShownInspectorFields(*entries);
    // 插件加载或开关变了（勾选的组成不同）时重建勾选；平时只刷新状态。
    const bool same = fields.size() == inspectorToggles_.size()
        && std::equal(fields.begin(), fields.end(), inspectorToggles_.begin(), [](const auto& field, const InspectorToggle& toggle) {
               return field.first->pluginId == toggle.pluginId && field.second->key == toggle.key && toggle.box; });
    if (!same) {
        for (auto& toggle : inspectorToggles_) if (toggle.box) toggle.box->deleteLater();
        inspectorToggles_.clear();
        for (const auto& [entry, field] : fields) {
            auto* box = new QCheckBox(QString::fromStdString(field->inspectorText), pluginInspector_);
            if (!field->inspectorObjectName.empty()) box->setObjectName(QString::fromStdString(field->inspectorObjectName));
            box->setVisible(false);
            pluginInspector_->layout()->addWidget(box);
            InspectorToggle toggle{entry->pluginId, field->key, field->objectType, QString::fromStdString(field->inspectorText), box};
            connect(box, &QCheckBox::clicked, this, [this, pluginId = toggle.pluginId, key = toggle.key, text = toggle.text](bool on) {
                const auto code = CurrentObjectRawcode();
                if (code.isEmpty()) { UpdatePluginInspector(); return; }
                // 发布会同步通知导入变化；推迟到事件循环下一轮，不在勾选框的信号处理里重建界面。
                QTimer::singleShot(0, this, [this, pluginId, key, text, code, on] {
                    const auto read = project_->QueryPluginMapSettings(pluginId);
                    if (!read.Succeeded() || !read.value) {
                        if (!read.diagnostics.empty()) ShowStatus(QString::fromStdString(read.diagnostics.front().message), 8000);
                        UpdatePluginInspector();
                        return;
                    }
                    auto value = QJsonDocument::fromJson(QByteArray::fromStdString(read.value->value)).object();
                    const auto field = QString::fromStdString(key);
                    auto codes = value.value(field).toArray();
                    for (qsizetype index = codes.size() - 1; index >= 0; --index)
                        if (codes.at(index).toString() == code) codes.removeAt(index);
                    if (on) codes.append(code);
                    if (codes.isEmpty()) value.remove(field);
                    else value.insert(field, codes);
                    const auto status = project_->EditPluginMapSettings(pluginId,
                        QJsonDocument(value).toJson(QJsonDocument::Compact).toStdString(),
                        on ? tr("标为%1 %2").arg(text, code) : tr("取消%1 %2").arg(text, code));
                    if (!status.Succeeded() && !status.diagnostics.empty())
                        ShowStatus(QString::fromStdString(status.diagnostics.front().message), 8000);
                    UpdatePluginInspector();
                });
            });
            inspectorToggles_.push_back(std::move(toggle));
        }
    }
    const auto type = ObjectTypeName(currentObjectType_);
    const auto code = CurrentObjectRawcode();
    for (const auto& toggle : inspectorToggles_) {
        if (!toggle.box) continue;
        const bool shown = toggle.objectType == type && !project_->projectRoot_.empty();
        toggle.box->setVisible(shown);
        if (!shown) continue;
        const QSignalBlocker blocker(toggle.box);
        const auto* entry = Plugins::FindPluginMapSettings(*entries, toggle.pluginId);
        const auto title = entry && !entry->title.empty() ? QString::fromStdString(entry->title) : QString::fromStdString(toggle.pluginId);
        if (code.isEmpty()) {
            toggle.box->setEnabled(false);
            toggle.box->setChecked(false);
            continue;
        }
        const auto read = project_->QueryPluginMapSettings(toggle.pluginId);
        const bool ok = read.Succeeded() && read.value;
        toggle.box->setEnabled(ok);
        bool checked = false;
        if (ok) {
            const auto codes = QJsonDocument::fromJson(QByteArray::fromStdString(read.value->value)).object()
                .value(QString::fromStdString(toggle.key)).toArray();
            checked = std::any_of(codes.begin(), codes.end(), [&](const QJsonValue& item) { return item.toString() == code; });
        }
        toggle.box->setChecked(checked);
        toggle.box->setToolTip(!ok && !read.diagnostics.empty() ? QString::fromStdString(read.diagnostics.front().message)
            : tr("%1 · 地图设置 → %2").arg(toggle.text, title));
    }
}

} // namespace War3Map::Modules
