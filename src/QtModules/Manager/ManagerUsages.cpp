#include "ManagerRows.h"

#include "EditorProject.h"
#include "ObjectNames.h"
#include "ProjectQuerySources.h"

#include "War3MapCore/ObjectData/LniObjectCodec.h"
#include "War3MapCore/ObjectData/StandardObjectCatalog.h"
#include "War3MapCore/Trigger/TriggerDirectory.h"

#include <QCoreApplication>

#include <algorithm>
#include <map>

namespace War3Map::Modules::Manager {
namespace {

using ObjectData::ObjectType;
using Services::Usage;

QString Tr(const char* text) {
    return QCoreApplication::translate("ObjectManager", text);
}

QString U8(std::string_view text) {
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

} // namespace

std::optional<ResolvedToken> ResolveToken(
    const QtProject::EditorProject& project, const std::string& token, Services::ObjectTypeSet targets) {
    if (targets == 0 && ResolveProjectName(project, token).state == Services::NameResolutionState::Ambiguous) return std::nullopt;
    if (const auto* document = targets == 0 ? project.triggerDocument_.get() : nullptr) {
        if (const auto* trigger = Trigger::TriggerDirectoryEditor::FindTriggerBySymbol(*document, token)) {
            return ResolvedToken{Tr("触发器"), U8(trigger->name.text),
                {"triggers", "trigger", QString::number(trigger->id), {}}};
        }
        for (const auto& variable : document->variables) {
            if (variable.name.text == token || "udg_" + variable.name.text == token) {
                return ResolvedToken{Tr("变量"), U8(variable.name.text), {"variables", "variable", U8(variable.name.text), {}}};
            }
        }
    }
    if (token.size() == 4) {
        const auto sources = QtProject::CaptureProjectObjectSources(project);
        std::optional<ObjectType> candidate;
        for (int type = 0; type < 7; ++type) {
            const auto objectType = static_cast<ObjectType>(type);
            if (!Services::MayTarget(targets, objectType)) continue;
            const auto& source = sources[static_cast<std::size_t>(type)];
            const auto records = std::count_if(source.records.begin(), source.records.end(), [&](const auto& record) {
                return record.key == ObjectData::ObjectKey{objectType, token};
            });
            // 没有参数类型的四字码只能跳到唯一真实定义；未知或部分来源未命中不能证明不存在。
            if (source.state != Services::ProjectSearchState::Ready && source.state != Services::ProjectSearchState::Missing
                && !(source.state == Services::ProjectSearchState::Partial && records == 1)) return std::nullopt;
            if (records > 1) return std::nullopt;
            const bool standard = project.standardCatalog_ && project.standardCatalog_->Find(objectType, token);
            if (records == 0 && !standard) continue;
            if (candidate) return std::nullopt;
            candidate = objectType;
        }
        if (!candidate) return std::nullopt;
        const auto shown = ResolveProjectObjectPresentation(project, {*candidate, token});
        QString label = shown.name == U8(token) ? U8(token) : QStringLiteral("%1 (%2)").arg(shown.name, U8(token));
        if (!shown.issue.isEmpty()) label += QStringLiteral(" · ") + shown.issue;
        return ResolvedToken{ObjectTypeLabel(*candidate), label,
            {"objects", "object", U8(ObjectData::ToString(*candidate)) + ':' + U8(token), {}}};
    }
    return std::nullopt;
}

std::vector<std::pair<std::string, std::size_t>> FunctionsCalledBy(
    const QtProject::EditorProject& project, const std::string& ownerId) {
    std::vector<std::pair<std::string, std::size_t>> result;
    const auto& index = project.References();
    for (const std::string& name : index.CalledFunctions()) {
        std::size_t count = 0;
        for (const Usage* usage : index.CallsOf(name)) count += usage->ownerId == ownerId ? 1 : 0;
        if (count != 0) result.emplace_back(name, count);
    }
    return result;
}

std::vector<OverviewLine> BuildOverview(const QtProject::EditorProject& project) {
    std::vector<OverviewLine> lines;
    const QString summary = Tr("数量");
    static const std::pair<Page, ObjectType> kObjectPages[] = {{Page::Unit, ObjectType::Unit}, {Page::Item, ObjectType::Item},
        {Page::Destructable, ObjectType::Destructable}, {Page::Doodad, ObjectType::Doodad}, {Page::Ability, ObjectType::Ability},
        {Page::Buff, ObjectType::Buff}, {Page::Upgrade, ObjectType::Upgrade}};
    std::size_t unusedObjects = 0;
    std::optional<Page> firstUnusedPage;
    const auto sources = QtProject::CaptureProjectObjectSources(project);
    for (const auto& [page, type] : kObjectPages) {
        std::size_t custom = 0;
        std::size_t modified = 0;
        const auto& source = sources[static_cast<std::size_t>(type)];
        if (source.state == Services::ProjectSearchState::Ready || source.state == Services::ProjectSearchState::Partial)
            for (const auto& record : source.records) (record.parentRawcode ? custom : modified) += 1;
        for (const Row& row : BuildRows(project, page, false)) {
            if (!row.unused) continue;
            ++unusedObjects;
            if (!firstUnusedPage) firstUnusedPage = page;
        }
        QString count = Tr("自定义 %1 · 已修改 %2").arg(custom).arg(modified);
        if (source.state != Services::ProjectSearchState::Ready && source.state != Services::ProjectSearchState::Missing)
            count += Tr("（来源未完整）");
        lines.push_back({summary, PageLabel(page), count, page, {}});
    }
    std::size_t disabled = 0;
    std::size_t closed = 0;
    std::size_t triggers = 0;
    std::size_t unusedVariables = 0;
    if (const auto* document = project.triggerDocument_.get()) {
        triggers = document->triggers.size();
        for (const auto& trigger : document->triggers) {
            disabled += trigger.enabled == 0 ? 1 : 0;
            closed += trigger.enabled != 0 && trigger.initiallyClosed != 0 ? 1 : 0;
        }
        for (const Row& row : BuildRows(project, Page::Variable, false)) unusedVariables += row.unused ? 1 : 0;
        lines.push_back({summary, PageLabel(Page::Trigger), Tr("%1 个 · 初始关闭 %2").arg(triggers).arg(closed), Page::Trigger, {}});
        lines.push_back({summary, PageLabel(Page::Variable), QString::number(document->variables.size()), Page::Variable, {}});
    }
    lines.push_back({summary, PageLabel(Page::Function), Tr("已使用 %1").arg(project.References().CalledFunctions().size()),
        Page::Function, {}});
    const QString cleanup = Tr("静态引用检查");
    lines.push_back({cleanup, Tr("未发现静态引用的变量"), QString::number(unusedVariables),
        unusedVariables ? std::optional<Page>(Page::Variable) : std::nullopt, QStringLiteral("unused")});
    lines.push_back({cleanup, Tr("未发现静态引用的自定义物体"), QString::number(unusedObjects), firstUnusedPage, QStringLiteral("unused")});
    lines.push_back({cleanup, Tr("已禁用的触发器"), QString::number(disabled),
        disabled ? std::optional<Page>(Page::Trigger) : std::nullopt, QStringLiteral("off")});
    return lines;
}

} // namespace War3Map::Modules::Manager
