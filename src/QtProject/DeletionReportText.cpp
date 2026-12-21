#include "DeletionReportText.h"

#include "EditorProject.h"

#include "War3MapCore/Trigger/TriggerDataText.h"
#include "War3MapCore/Trigger/TriggerDocument.h"
#include "War3MapCore/Trigger/UiCatalog.h"

#include <QObject>

#include <algorithm>

namespace War3Map::QtProject {
namespace {

QString TriggerName(const EditorProject& project, std::string_view id) {
    if (project.triggerDocument_)
        for (const auto& trigger : project.triggerDocument_->triggers)
            if (std::to_string(trigger.id) == id) return QString::fromUtf8(trigger.name.text);
    return {};
}

} // namespace

QString ScriptPlaceText(const EditorProject& project, std::string_view source, std::size_t line) {
    constexpr std::string_view triggerPrefix = "war3map.wct:trigger:";
    QString place = QString::fromUtf8(source.data(), static_cast<qsizetype>(source.size()));
    if (source == "war3map.wct:header") {
        place = QObject::tr("全局自定义代码");
    } else if (source.starts_with(triggerPrefix)) {
        if (const auto name = TriggerName(project, source.substr(triggerPrefix.size())); !name.isEmpty())
            place = QObject::tr("触发器“%1”的自定义代码").arg(name);
    }
    return QObject::tr("%1 第 %2 行").arg(place).arg(line);
}

QString ComputedIdPlaceText(const EditorProject& project, const Services::ComputedIdPlace& place) {
    if (place.function.empty()) return ScriptPlaceText(project, place.source, place.line);
    QString function = QString::fromUtf8(place.function);
    if (project.uiCatalog_)
        if (const auto* definition = project.uiCatalog_->Find(Trigger::UiDefinitionKind::Call, place.function))
            if (const auto title = Trigger::DefinitionTitle(*project.uiCatalog_, *definition); !title.empty())
                function = QString::fromUtf8(title);
    return QObject::tr("触发器“%1”：%2").arg(TriggerName(project, std::to_string(place.triggerId)), function);
}

} // namespace War3Map::QtProject
