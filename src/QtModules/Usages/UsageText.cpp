#include "UsageText.h"

#include "EditorProject.h"
#include "ObjectNames.h"
#include "ProjectQuerySources.h"

#include "War3MapCore/ObjectData/ObjectFieldSchema.h"
#include "War3MapCore/ObjectData/StandardObjectCatalog.h"
#include "War3MapCore/Trigger/TriggerDocument.h"
#include "War3MapCore/Trigger/TriggerPresentation.h"
#include "War3MapCore/Trigger/UiCatalog.h"

#include <QCoreApplication>

#include <algorithm>

namespace War3Map::Modules {
namespace {

using ObjectData::ObjectType;
using Services::Usage;
using Services::UsageModule;
using Services::UsagePlace;

QString Tr(const char* text) {
    return QCoreApplication::translate("Usages", text);
}

QString U8(std::string_view text) {
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

QString PlaceLabel(UsagePlace place) {
    switch (place) {
    case UsagePlace::Event: return Tr("事件");
    case UsagePlace::Condition: return Tr("条件");
    case UsagePlace::Action: return Tr("动作");
    case UsagePlace::ObjectParent: return Tr("父对象");
    case UsagePlace::ObjectField: return Tr("字段");
    case UsagePlace::Placement: return Tr("放置");
    case UsagePlace::VariableInitial: return Tr("初始值");
    case UsagePlace::SoundFile: return Tr("声音文件");
    case UsagePlace::LoadingScreen: return Tr("载入画面");
    case UsagePlace::Technology: return Tr("科技可用性");
    case UsagePlace::RandomUnits: return Tr("随机单位组");
    case UsagePlace::RandomItems: return Tr("随机物品表");
    default: return {};
    }
}

// 名称取 N1；缺定义时不为不存在的对象生成可跳转结果。
QString ObjectName(const QtProject::EditorProject& project, ObjectType type, const std::string& rawcode) {
    const auto shown = ResolveProjectObjectPresentation(project, {type, rawcode});
    const auto sources = QtProject::CaptureProjectObjectSources(project);
    const auto& source = sources[static_cast<std::size_t>(type)];
    const bool recorded = (source.state == Services::ProjectSearchState::Ready || source.state == Services::ProjectSearchState::Partial)
        && std::any_of(source.records.begin(), source.records.end(), [&](const auto& record) {
            return record.key == ObjectData::ObjectKey{type, rawcode};
        });
    const bool standard = project.standardCatalog_ && project.standardCatalog_->Find(type, rawcode);
    return recorded || standard ? shown.name : QString{};
}

// 字段的中文名；字段目录里没有这个字段时是它的编号。
QString FieldName(const QtProject::EditorProject& project, ObjectType type, const std::string& field) {
    const ObjectData::ObjectFieldDefinition* definition = nullptr;
    if (const auto* schema = project.objectFieldSchema_.get()) {
        definition = schema->FindNative(type, field);
        if (!definition) definition = schema->MatchSourceField(type, field).definition;
    }
    return U8(definition && !definition->displayName.empty() ? definition->displayName : field);
}

bool IsHeader(const Usage& usage) { return usage.ownerId == Services::kHeaderOwnerId; }

} // namespace

QString UsageOwnerLabel(const QtProject::EditorProject& project, const Usage& usage, bool kind) {
    const auto named = [kind](const QString& what, const QString& name) { return kind ? what + QLatin1Char(' ') + name : name; };
    if (usage.module == UsageModule::Objects && usage.ownerObject) {
        const QString name = ObjectName(project, usage.ownerObject->type, usage.ownerObject->rawcode);
        const QString rawcode = U8(usage.ownerObject->rawcode);
        return named(ObjectTypeLabel(usage.ownerObject->type), name.isEmpty() || name == rawcode ? rawcode : QStringLiteral("%1 (%2)").arg(name, rawcode));
    }
    switch (usage.module) {
    case UsageModule::Triggers: return IsHeader(usage) ? Tr("全局自定义代码") : named(Tr("触发器"), U8(usage.owner));
    case UsageModule::Variables: return Tr("变量 %1").arg(U8(usage.owner));
    case UsageModule::Sounds: return named(Tr("声音"), U8(usage.owner));
    case UsageModule::MapSettings: return Tr("地图设置");
    case UsageModule::Files: return named(Tr("文件"), U8(usage.owner));
    default: return U8(usage.owner);
    }
}

QString UsageText(const QtProject::EditorProject& project, const Usage& usage, bool rawValues) {
    QString text;
    switch (usage.module) {
    case UsageModule::Triggers:
        if (usage.place == UsagePlace::CustomCode) text = Tr("自定义代码第 %1 行").arg(U8(usage.detail));
        else if (usage.ecaIndex && project.triggerDocument_ && project.uiCatalog_) {
            Trigger::PresentationOptions options;
            options.referenceResolver = [&project](std::string_view raw, std::string_view type) {
                return ResolveProjectReferencePresentation(project, raw, type);
            };
            options.showRawValues = rawValues;
            text = PlaceLabel(usage.place) + QStringLiteral(" · ") +
                U8(Trigger::PresentEca(*project.triggerDocument_, *usage.ecaIndex, *project.uiCatalog_, options).text);
        }
        break;
    case UsageModule::Objects:
        text = usage.place == UsagePlace::ObjectParent || !usage.ownerObject ? PlaceLabel(usage.place)
            : PlaceLabel(usage.place) + QStringLiteral(" ") + (rawValues ? U8(usage.detail) : FieldName(project, usage.ownerObject->type, usage.detail));
        break;
    case UsageModule::Variables: {
        std::string type;
        if (project.triggerDocument_) {
            const Trigger::VariableRecord* variable = nullptr;
            for (const auto& entry : project.triggerDocument_->variables) {
                if (entry.name.text != usage.owner) continue;
                if (variable) { variable = nullptr; break; } // 同名定义不猜类型。
                variable = &entry;
            }
            if (variable) type = variable->typeName.text;
        }
        text = PlaceLabel(usage.place) + QStringLiteral(" = ") + U8(rawValues ? usage.detail : ResolveProjectName(project, usage.detail, type).displayName);
        break;
    }
    case UsageModule::World:
        text = U8(usage.detail) + (usage.placementIndex ? QStringLiteral(" #%1").arg(*usage.placementIndex) : QString{});
        break;
    case UsageModule::Files:
        text = Tr("写了 %1 次").arg(U8(usage.detail));
        break;
    case UsageModule::Sounds:
    case UsageModule::MapSettings:
        text = PlaceLabel(usage.place);
        if (!usage.detail.empty()) text += QLatin1Char(' ') + U8(ResolveProjectStringText(project, usage.detail).value_or(usage.detail));
        break;
    }
    if (usage.disabled) text += Tr("（已禁用，不生成代码）");
    if (usage.possible) text += Tr("（可能引用：目标类型不唯一）");
    return text;
}

std::optional<Shell::NavigationTarget> UsageTarget(const QtProject::EditorProject& project, const Usage& usage) {
    switch (usage.module) {
    case UsageModule::Triggers:
        if (usage.place == UsagePlace::CustomCode)
            return Shell::NavigationTarget{"triggers", "custom-code",
                IsHeader(usage) ? QString{} : U8(usage.ownerId).section(QLatin1Char(':'), 1), {{"line", U8(usage.detail).toInt()}}};
        if (usage.ecaIndex && project.triggerDocument_ && *usage.ecaIndex < project.triggerDocument_->ecaNodes.size()) {
            return Shell::NavigationTarget{"triggers", "eca",
                QString::number(project.triggerDocument_->ecaNodes[*usage.ecaIndex].id), {}};
        }
        return std::nullopt;
    case UsageModule::Objects:
        if (!usage.ownerObject) return std::nullopt;
        return Shell::NavigationTarget{"objects", "object",
            U8(ObjectData::ToString(usage.ownerObject->type)) + ':' + U8(usage.ownerObject->rawcode), {}};
    case UsageModule::Variables:
        return Shell::NavigationTarget{"variables", "variable", U8(usage.owner), {}};
    case UsageModule::World:
        // 世界页按完整放置身份选中；类型码用十六进制保留原字节。
        if (!usage.placement) return std::nullopt;
        return Shell::NavigationTarget{"world", "placement", QStringLiteral("%1:%2:%3:%4")
            .arg(usage.placement->doodads ? QStringLiteral("doodads") : QStringLiteral("units"))
            .arg(usage.placement->index).arg(usage.placement->creationId)
            .arg(QString::fromLatin1(QByteArray(usage.placement->rawcode.data(),
                static_cast<qsizetype>(usage.placement->rawcode.size())).toHex())), {}};
    case UsageModule::Sounds:
        return Shell::NavigationTarget{"sounds", "sound", U8(usage.owner), {{"sourceIndex", QString::number(usage.placementIndex.value_or(0))}}};
    case UsageModule::MapSettings:
        return Shell::NavigationTarget{"map-settings", usage.place == UsagePlace::LoadingScreen ? "loading" : "tech", {}, {}};
    case UsageModule::Files: {
        const auto path = U8(usage.owner);
        // 地图自己的数据文件（war3mapSkin.txt、地图脚本）没有打开它的页面。
        if (!QtProject::EditorProject::CheckAssetPath(path).isEmpty()) return std::nullopt;
        if (path.endsWith(QLatin1String(".lua"), Qt::CaseInsensitive)) return Shell::NavigationTarget{"triggers", "lua-file", path, {}};
        return Shell::NavigationTarget{"assets", "file", path, {}};
    }
    }
    return std::nullopt;
}

} // namespace War3Map::Modules
