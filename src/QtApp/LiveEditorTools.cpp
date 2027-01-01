#include "LiveEditorTools.h"
#include "../QtCommon/DiagnosticTimings.h"
#include "War3MapCore/Feedback/RunLog.h"
#include "LiveEditorAuxiliaryTools.h"
#include "LiveEditorDiskImports.h"
#include "LiveEditorWarVKTools.h"
#include "LiveEditorPluginSettingsTools.h"
#include "McpLuaTestTools.h"
#include "McpLuaFileTools.h"
#include "McpGameUiTools.h"
#include "McpWorldViewportTools.h"
#include "McpCampaignTools.h"
#include "McpTableTools.h"
#include "LiveObjectTools.h"
#include "BundledUiLibrary.h"
#include "EditorProject.h"
#include "TerrainWaterEditPreparation.h"
#include "TerrainResizeEditPreparation.h"
#include "TerrainTextureSlotEditPreparation.h"
#include "ProjectLuaModules.h"
#include "MapFileWatch.h"
#include "ProjectLuaFolder.h"
#include "War3MapCore/Services/LuaFolderSave.h"
#include <QScopedValueRollback>
#include "ObjectNames.h"
#include "McpResources.h"
#include "McpToolInternal.h"
#include "McpTriggerGraphJson.h"
#include "McpObjectTools.h"
#include "EditorPlugins.h"
#include "AbsentPlugins.h"
#include "McpVariableTools.h"
#include "McpMapDataTools.h"
#include "McpMapCustomSettingsTools.h"
#include "ProjectMapCustomSettings.h"
#include "ProjectTriggerCodeIdentity.h"
#include "ProjectRemovalCodeAudit.h"
#include "McpTriggerCodeIdentity.h"
#include "ProjectObjectCatalog.h"
#include "ProjectMinimapPreview.h"
#include "McpMapRuntimeTools.h"
#include "McpImportTools.h"
#include "McpObjectResourceTools.h"
#include "LiveObjectResourceTools.h"
#include "McpPlacementTools.h"
#include "McpAuxiliaryTools.h"
#include "McpTerrainEditTools.h"
#include "McpProductTools.h"
#include "McpCodeCheckTools.h"
#include "McpProjectSearchTools.h"
#include "Commands/MapDataCommands.h"
#include "Commands/TriggerCommands.h"

#include "War3MapCore/Hash.h"
#include "War3MapCore/Plugins/PluginDiagnostics.h"
#include "War3MapCore/Render/ModelGameLimits.h"
#include "War3MapCore/PluginEntries.h"
#include "War3MapCore/MapData/TerrainWorkBudget.h"
#include "War3MapCore/Services/TerrainBoundsEditService.h"
#include "War3MapCore/Services/TerrainPathingSave.h"
#include "War3MapCore/VerifiedFile.h"
#include "War3MapCore/Services/CodeCheckProject.h"
#include "War3MapCore/Trigger/TriggerTextDiff.h"
#include "War3MapCore/MapArchiveSession.h"
#include "War3MapCore/Trigger/TriggerGraphEditing.h"
#include "War3MapCore/Services/ImportPayloadPolicy.h"
#include "War3MapCore/Trigger/UiCatalog.h"
#include "War3MapCore/Workspace.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QMetaObject>
#include <QPointer>
#include <QScopedValueRollback>
#include <QSet>
#include <QStandardItemModel>
#include <QThread>
#include <QTimer>
#include <QUndoCommand>
#include <QUndoStack>
#include <QUuid>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstring>
#include <map>
#include <deque>
#include <set>
#include <span>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace War3Map::QtApp {
namespace {
using QtProject::EditorProject;
using Trigger::TriggerDocument;

struct LiveBoundsPreparation {
    std::shared_ptr<const QtProject::TerrainWaterEditRequest> request;
    MapData::TerrainPathingResources resources;
    Services::PreparedTerrainBoundsEdit prepared;
    std::optional<Services::TerrainSessionResources> structureResources;
};

template<class Output, class Work> Output RunLiveBoundsWorker(Work work) {
    auto result = std::make_shared<Output>();
    QEventLoop loop;
    auto thread = std::unique_ptr<QThread>(QThread::create([result, work = std::move(work)] {
        try { *result = work(); }
        catch (const std::exception&) {
            result->diagnostics = Status::Failure("QtApp.Live", "LIVE_BOUNDS_WORKER_FAILED",
                "地图范围后台读取或准备失败，活动地图未被本次请求修改。").diagnostics;
        }
    }));
    QObject::connect(thread.get(), &QThread::finished, &loop, &QEventLoop::quit, Qt::QueuedConnection);
    thread->start(QThread::LowPriority);
    // 同步工具仍持busy租约；只处理绘制/状态事件，不在等待时接受新GUI手势。
    loop.exec(QEventLoop::ExcludeUserInputEvents);
    thread->wait();
    return std::move(*result);
}

Status VerifyLiveBoundsResources(const QtProject::TerrainWaterEditRequest& request,
    const MapData::TerrainPathingResources* resources = nullptr) {
    // 此处复核原始来源；草稿已有范围修改时，不能按保存输出的After地形验来源。
    if (!QtProject::TerrainWaterEditRequestPathCurrent(request))
        return Status::Failure("QtApp.Live", "LIVE_BOUNDS_SOURCE_CHANGED", "当前地图打开路径不再属于范围来源。");
    if (request.archive) {
        const auto checked = request.archive->VerifyCaptureSource();
        if (!checked.Succeeded()) return checked;
        return resources ? resources->VerifySourceInputs(*request.archive, request.maximumBytes) : Status::Ok();
    }
    if (!request.directory)
        return Status::Failure("QtApp.Live", "LIVE_BOUNDS_SOURCE_REQUIRED", "地图范围缺少实际来源快照。");
    return resources ? resources->VerifySourceInputs(*request.directory, request.maximumBytes) : Status::Ok();
}

Result<LiveBoundsPreparation> PrepareLiveBounds(
    std::shared_ptr<const QtProject::TerrainWaterEditRequest> request,
    std::shared_ptr<const MapData::MapDataEditSession> frozen, const Services::TerrainEditBinding& binding,
    const MapData::TerrainBoundsEditIntent& intent) {
    using Output = Result<LiveBoundsPreparation>;
    auto verified = VerifyLiveBoundsResources(*request);
    if (!verified.Succeeded()) return {{}, verified.diagnostics};
    // 解析工作的额度与界面改范围时相同（WorldTerrainBounds.cpp）。
    const auto ruleBytes = MapData::TerrainParsePeakBytes(request->maximumBytes);
    if (frozen->HasTerrainTypedResizeState()) {
        auto view = request->archive
            ? Services::TerrainSessionResources::Capture(request->archive, frozen, request->gameRoot,
                ruleBytes, request->structureRetainedBytes)
            : Services::TerrainSessionResources::Capture(*request->directory, frozen, request->gameRoot,
                ruleBytes, request->structureRetainedBytes);
        if (!view.Succeeded() || !view.value) return {{}, std::move(view.diagnostics)};
        auto resources = view.value->CaptureNative(*frozen->Terrain(), nullptr, ruleBytes);
        if (!resources.Succeeded() || !resources.value) return {{}, std::move(resources.diagnostics)};
        auto prepared = Services::PrepareTerrainBoundsEdit(*frozen, binding.document, binding, *resources.value, intent);
        if (!prepared.Succeeded() || !prepared.value) return {{}, std::move(prepared.diagnostics)};
        verified = view.value->Verify(*resources.value, ruleBytes);
        if (!verified.Succeeded()) return {{}, verified.diagnostics};
        return Output::Success({std::move(request), std::move(*resources.value), std::move(*prepared.value), std::move(*view.value)});
    }
    Result<std::vector<std::byte>> bytes;
    if (request->archive) {
        const std::array<std::string, 1> names{"war3map.w3e"};
        ArchiveExactMemberLimits limits;
        limits.memberBytes = limits.totalBytes = request->maximumBytes;
        auto members = request->archive->CaptureExactMembers(names, limits);
        if (!members.Succeeded()) return {{}, std::move(members.diagnostics)};
        if (members.value->size() != 1 || !members.value->front().present)
            return Output::Failure("QtApp.Live", "LIVE_BOUNDS_TERRAIN_MISSING", "范围编辑缺少实际来源地形。");
        bytes = Result<std::vector<std::byte>>::Success(std::move(members.value->front().bytes));
    } else {
        const WorkspaceFile* selected = nullptr;
        for (const auto& file : request->directory->files) {
            const auto path = QString::fromStdWString(file.relativePath.generic_wstring()).toCaseFolded();
            if (path != QStringLiteral("war3map.w3e") && path != QStringLiteral("map/war3map.w3e")) continue;
            if (selected) return Output::Failure("QtApp.Live", "LIVE_BOUNDS_TERRAIN_AMBIGUOUS", "目录地形来源有冲突。");
            selected = &file;
        }
        if (!selected || selected->size > request->maximumBytes)
            return Output::Failure("QtApp.Live", "LIVE_BOUNDS_TERRAIN_BUDGET", "目录地形缺失或超出范围读取预算。");
        bytes = ReadVerifiedFile(request->sourcePath / selected->relativePath, selected->sha256, request->maximumBytes);
        if (bytes.Succeeded() && bytes.value->size() != selected->size)
            return Output::Failure("QtApp.Live", "LIVE_BOUNDS_SOURCE_CHANGED", "来源地形长度已经变化。");
    }
    if (!bytes.Succeeded()) return {{}, std::move(bytes.diagnostics)};
    auto terrain = MapData::ParseMapTerrain(*bytes.value);
    if (!terrain.Succeeded()) return {{}, std::move(terrain.diagnostics)};
    auto doodads = frozen->Snapshot(MapDataKind::Doodads, request->maximumBytes);
    if (!doodads.Succeeded()) return {{}, std::move(doodads.diagnostics)};
    const auto& member = doodads.value->Member(MapDataKind::Doodads);
    const std::vector<std::byte>* currentDoodads = nullptr;
    if (member.state == MapDataState::Ready && member.sources.size() == 1) currentDoodads = &member.sources.front().data;
    else if (member.state != MapDataState::Missing || !member.sources.empty())
        return Output::Failure("QtApp.Live", "LIVE_BOUNDS_DOODADS_UNAVAILABLE", "范围编辑需要完整当前装饰物来源。");
    auto resources = request->archive
        ? Services::TerrainPathingSave::CaptureNative(*request->archive, *terrain.value->Snapshot(), *request->terrain,
            request->gameRoot, ruleBytes, currentDoodads)
        : Services::TerrainPathingSave::CaptureNative(*request->directory, *terrain.value->Snapshot(), *request->terrain,
            request->gameRoot, ruleBytes, currentDoodads);
    if (!resources.Succeeded()) return {{}, std::move(resources.diagnostics)};
    auto prepared = Services::PrepareTerrainBoundsEdit(*frozen, binding.document, binding, *resources.value, intent);
    if (!prepared.Succeeded()) return {{}, std::move(prepared.diagnostics)};
    verified = VerifyLiveBoundsResources(*request, &*resources.value);
    if (!verified.Succeeded()) return {{}, std::move(verified.diagnostics)};
    return Output::Success({std::move(request), std::move(*resources.value), std::move(*prepared.value)});
}

// 资源修改被拒：不在的插件的只读数据用它自己的错误码，其余沿用各工具的拒绝码。
QJsonObject AssetRejected(std::string code, const QString& rejected) {
    static const QString readOnly = QStringLiteral("PLUGIN_MEMBER_READONLY · ");
    if (rejected.startsWith(readOnly)) return Mcp::Failure("PLUGIN_MEMBER_READONLY", rejected.mid(readOnly.size()).toStdString());
    return Mcp::Failure(std::move(code), rejected.toStdString());
}
QJsonObject StringSchema() { return {{"type", "string"}}; }
QJsonObject IdentityProperties() {
    return {{"project_identity", StringSchema()},
        {"expected_revision", QJsonObject{{"type", "string"}, {"pattern", "^(0|[1-9][0-9]*)$"}}}};
}
QJsonObject Schema(QJsonObject properties, QJsonArray required = {}) {
    return {{"type", "object"}, {"properties", properties}, {"required", required}, {"additionalProperties", false}};
}
QJsonObject Binding(const Trigger::TriggerGraphBinding& binding) {
    QJsonObject result{{"source_wtg_sha256", QString::fromStdString(binding.sourceWtgSha256)},
        {"source_wct_sha256", QString::fromStdString(binding.sourceWctSha256)},
        {"ui_catalog_sha256", QString::fromStdString(binding.uiCatalogSha256)},
        {"current_wtg_sha256", QString::fromStdString(binding.currentWtgSha256)},
        {"current_wct_sha256", QString::fromStdString(binding.currentWctSha256)}};
    if (!binding.mapObjectReferencesSha256.empty())
        result.insert("map_object_references_sha256", QString::fromStdString(binding.mapObjectReferencesSha256));
    return result;
}

QJsonValue DisplayText(const std::string& text) {
    if (text.size() <= 1024) return QString::fromStdString(text);
    const auto sha = Sha256(std::as_bytes(std::span(text.data(), text.size())));
    if (!sha.Succeeded()) throw std::runtime_error("无法捕获改动文字的身份。");
    return QJsonObject{{"preview", QString::fromUtf8(text.data(), 1024)}, {"bytes", QString::number(text.size())},
        {"sha256", QString::fromStdString(*sha.value)}, {"truncated", true}};
}

QJsonObject Record(const Trigger::CategoryRecord& record) {
    return {{"kind", "category"}, {"id", QString::number(record.id)}, {"name", DisplayText(record.name.text)},
        {"category_id", record.categoryId}, {"comment", record.comment}};
}
QJsonObject Record(const Trigger::VariableRecord& record) {
    return {{"kind", "variable"}, {"id", QString::number(record.id)}, {"name", DisplayText(record.name.text)},
        {"type", DisplayText(record.typeName.text)}, {"is_array", record.isArray}, {"array_size", record.size},
        {"initialized", record.hasDefault}, {"value", DisplayText(record.value.text)}, {"unknown", record.unknown}};
}
QJsonValue Indices(const std::vector<std::uint32_t>& values) {
    if (values.size() > 256) {
        const auto sha = Sha256(std::as_bytes(std::span(values)));
        if (!sha.Succeeded()) throw std::runtime_error("无法捕获改动容器的身份。");
        return QJsonObject{{"count", QString::number(values.size())}, {"sha256", QString::fromStdString(*sha.value)}, {"truncated", true}};
    }
    QJsonArray result; for (const auto value : values) result.append(static_cast<qint64>(value)); return result;
}
// 作者代码不复制到工具日志，只记大小和身份。
void InsertCode(QJsonObject& row, const std::string& text) {
    const auto sha = Sha256(std::as_bytes(std::span(text.data(), text.size())));
    if (!sha.Succeeded()) throw std::runtime_error("无法捕获代码的身份。");
    row.insert("code_bytes", QString::number(text.size()));
    row.insert("code_sha256", QString::fromStdString(*sha.value));
}
QJsonObject HeaderRecord(const TriggerDocument& document) {
    QJsonObject row{{"kind", "map_header"}, {"id", "0"}, {"name", "地图头"}};
    InsertCode(row, document.wct.customCode.text);
    return row;
}
QJsonObject Record(const Trigger::TriggerRecord& record) {
    QJsonObject row{{"kind", "trigger"}, {"id", QString::number(record.id)}, {"name", DisplayText(record.name.text)},
        {"description", DisplayText(record.description.text)}, {"category_id", record.categoryId},
        {"enabled", record.enabled}, {"initially_closed", record.initiallyClosed}, {"run_on_init", record.runOnInit},
        {"type", record.type}, {"custom_text", record.customTextFlag}, {"ecas", Indices(record.ecas)}};
    if (record.customTextFlag) InsertCode(row, record.customText.text);
    return row;
}
QJsonObject Record(const Trigger::EcaNode& record) {
    return {{"kind", "eca"}, {"id", QString::number(record.id)}, {"name", DisplayText(record.name.text)},
        {"trigger_id", QString::number(record.sourceTriggerId)}, {"type", record.type}, {"enabled", record.enabled},
        {"branch", record.childId ? QJsonValue(*record.childId) : QJsonValue(QJsonValue::Null)},
        {"arguments", Indices(record.arguments)}, {"children", Indices(record.children)}};
}
QJsonObject Record(const Trigger::ArgumentNode& record) {
    return {{"kind", "argument"}, {"id", QString::number(record.id)}, {"value", DisplayText(record.value.text)},
        {"type", record.type}, {"insert_call", record.insertCall}, {"insert_index", record.insertIndex},
        {"call", record.callEca ? QJsonValue(static_cast<qint64>(*record.callEca)) : QJsonValue(QJsonValue::Null)},
        {"index", record.indexArgument ? QJsonValue(static_cast<qint64>(*record.indexArgument)) : QJsonValue(QJsonValue::Null)}};
}

bool SameRawFields(const Trigger::CategoryRecord& a, const Trigger::CategoryRecord& b) noexcept {
    return a.id == b.id && a.categoryId == b.categoryId && a.comment == b.comment && a.name.text == b.name.text;
}
bool SameRawFields(const Trigger::VariableRecord& a, const Trigger::VariableRecord& b) noexcept {
    return a.id == b.id && a.isArray == b.isArray && a.size == b.size && a.hasDefault == b.hasDefault
        && a.unknown == b.unknown && a.name.text == b.name.text && a.typeName.text == b.typeName.text
        && a.value.text == b.value.text;
}
bool SameRawFields(const Trigger::TriggerRecord& a, const Trigger::TriggerRecord& b) noexcept {
    return a.id == b.id && a.categoryId == b.categoryId && a.enabled == b.enabled
        && a.initiallyClosed == b.initiallyClosed && a.runOnInit == b.runOnInit && a.type == b.type
        && a.customTextFlag == b.customTextFlag && a.name.text == b.name.text
        && a.description.text == b.description.text && a.customText.text == b.customText.text && a.ecas == b.ecas;
}
bool SameRawFields(const Trigger::EcaNode& a, const Trigger::EcaNode& b) noexcept {
    return a.id == b.id && a.sourceTriggerId == b.sourceTriggerId && a.type == b.type && a.enabled == b.enabled
        && a.childId == b.childId && a.name.text == b.name.text && a.arguments == b.arguments && a.children == b.children;
}
bool SameRawFields(const Trigger::ArgumentNode& a, const Trigger::ArgumentNode& b) noexcept {
    return a.id == b.id && a.type == b.type && a.insertCall == b.insertCall && a.insertIndex == b.insertIndex
        && a.callEca == b.callEca && a.indexArgument == b.indexArgument && a.value.text == b.value.text;
}

struct RecordChanges {
    qint64 added = 0, removed = 0, changed = 0, triggerNodes = 0;
    qsizetype exampleBytes = 0;
    QJsonArray examples;
    template<class T> void Compare(const std::vector<T>& before, const std::vector<T>& after, bool nodes) {
        std::unordered_map<StableId, const T*> old;
        old.reserve(before.size());
        for (const auto& record : before) old.emplace(record.id, &record);
        for (const auto& record : after) {
            const auto found = old.find(record.id);
            if (found == old.end()) {
                ++added; if (nodes) ++triggerNodes;
                if (examples.size() < 32) Example(QJsonValue(QJsonValue::Null), Record(record));
            } else {
                if (!SameRawFields(*found->second, record)) {
                    ++changed; if (nodes) ++triggerNodes;
                    if (examples.size() < 32) Example(Record(*found->second), Record(record));
                }
                old.erase(found);
            }
        }
        for (const auto& [id, record] : old) {
            (void)id;
            ++removed; if (nodes) ++triggerNodes;
            if (examples.size() < 32) Example(Record(*record), QJsonValue(QJsonValue::Null));
        }
    }
    void Example(QJsonValue before, QJsonValue after) {
        if (examples.size() >= 32) return;
        const QJsonObject example{{"before", before}, {"after", after}};
        const auto bytes = QJsonDocument(example).toJson(QJsonDocument::Compact).size();
        if (bytes > 64 * 1024 - exampleBytes) return;
        exampleBytes += bytes;
        examples.append(example);
    }
};

std::unordered_map<StableId, StableId> ArgumentOwners(const TriggerDocument& document) {
    std::unordered_map<StableId, StableId> result;
    result.reserve(document.argumentNodes.size());
    for (const auto& eca : document.ecaNodes) {
        for (auto index : eca.arguments) {
            // 数组下标也是参数节点；嵌套调用的参数由各自 ECA 的真实归属取得。
            // 不根据参数 ID 或位置猜测触发器，异常/歧义归属不给跳转目标。
            for (std::size_t depth = 0; depth <= 128 && index < document.argumentNodes.size(); ++depth) {
                const auto& argument = document.argumentNodes[index];
                const auto [found, inserted] = result.emplace(argument.id, eca.sourceTriggerId);
                if (!inserted && found->second != eca.sourceTriggerId) found->second = 0;
                if (!argument.indexArgument) break;
                index = *argument.indexArgument;
            }
        }
    }
    return result;
}

QString DisplayValue(const QJsonValue& value) {
    return value.isString() ? value.toString() : value.toObject().value("preview").toString();
}

QJsonArray ChangeItems(const RecordChanges& changes, const TriggerDocument& before, const TriggerDocument& after) {
    const bool hasArguments = std::any_of(changes.examples.begin(), changes.examples.end(), [](const QJsonValue& value) {
        const auto example = value.toObject();
        const auto record = example.value(example.value("after").isObject() ? "after" : "before").toObject();
        return record.value("kind") == QStringLiteral("argument");
    });
    const auto oldOwners = hasArguments ? ArgumentOwners(before) : std::unordered_map<StableId, StableId>{};
    const auto newOwners = hasArguments ? ArgumentOwners(after) : std::unordered_map<StableId, StableId>{};
    std::unordered_map<StableId, QString> triggerNames;
    triggerNames.reserve(after.triggers.size());
    for (const auto& trigger : after.triggers) triggerNames.emplace(trigger.id, DisplayValue(DisplayText(trigger.name.text)));
    QJsonArray result;
    for (const auto& exampleValue : changes.examples) {
        const auto example = exampleValue.toObject();
        const bool present = example.value("after").isObject();
        const auto record = example.value(present ? "after" : "before").toObject();
        const auto recordKind = record.value("kind").toString();
        const auto recordId = record.value("id").toString();
        const auto id = static_cast<StableId>(recordId.toULongLong());
        QString kind = recordKind, objectId = present && recordKind != QStringLiteral("map_header") ? recordId : QString{};
        QString title = DisplayValue(record.value("name"));
        if (title.isEmpty()) title = DisplayValue(record.value("value"));
        if (title.isEmpty()) title = recordKind + QLatin1Char(' ') + recordId;
        QString target = title;
        StableId owner = 0;
        if (recordKind == QStringLiteral("eca")) owner = static_cast<StableId>(record.value("trigger_id").toString().toULongLong());
        if (recordKind == QStringLiteral("argument")) {
            const auto& owners = present ? newOwners : oldOwners;
            if (const auto found = owners.find(id); found != owners.end()) owner = found->second;
        }
        if (recordKind == QStringLiteral("eca") || recordKind == QStringLiteral("argument")) {
            objectId.clear();
            if (const auto trigger = triggerNames.find(owner); owner && trigger != triggerNames.end()) {
                kind = QStringLiteral("trigger"); objectId = QString::number(owner);
                target = trigger->second + QStringLiteral(" / ") + title;
            }
        }
        result.append(QJsonObject{{"kind", kind}, {"object_id", objectId}, {"record_kind", recordKind}, {"record_id", recordId},
            {"source_trigger_id", owner ? QString::number(owner) : QString{}}, {"title", title}, {"target", target},
            {"before", example.value("before")}, {"after", example.value("after")}});
    }
    return result;
}

QJsonObject BuildChangesPayload(const TriggerDocument& before, const TriggerDocument& after) {
    RecordChanges changes;
    changes.Compare(before.categories, after.categories, false);
    changes.Compare(before.variables, after.variables, false);
    if (before.wct.customCode.text != after.wct.customCode.text) {
        ++changes.changed; ++changes.triggerNodes;
        changes.Example(HeaderRecord(before), HeaderRecord(after));
    }
    changes.Compare(before.triggers, after.triggers, true);
    changes.Compare(before.ecaNodes, after.ecaNodes, true);
    changes.Compare(before.argumentNodes, after.argumentNodes, true);
    return {{"trigger_nodes", changes.triggerNodes}, {"added_records", changes.added},
        {"removed_records", changes.removed}, {"changed_records", changes.changed}, {"examples", changes.examples},
        {"items", ChangeItems(changes, before, after)},
        {"examples_complete", changes.added + changes.removed + changes.changed == changes.examples.size()}};
}

// 函数表的启用清单有没有变：YDWE 看 config 文件的摘要；游戏自带的函数表没有 config，固定写层名。读不到时返回空。
std::string UiConfigIdentity(const std::filesystem::path& uiRoot) {
    if (uiRoot.empty()) return {};
    if (Trigger::UiCatalog::IsGameRoot(uiRoot)) return std::string(Trigger::kGameUiLayer);
    const auto sha = Sha256File(Trigger::UiCatalog::ResolveUiRoot(uiRoot) / "config");
    return sha.Succeeded() && sha.value ? *sha.value : std::string{};
}

QJsonObject VerifyUiSourcesOnDisk(const std::filesystem::path& uiRoot, const std::string& configSha,
    const std::string& catalogSha, const std::vector<std::string>& catalogLayers) {
    if (configSha.empty() || UiConfigIdentity(uiRoot) != configSha)
        return Mcp::Failure("LIVE_EDITOR_UI_SOURCE_CHANGED", "UI config 来源已变化；重新加载定义后再编辑。");
    // Load 和 LoadLayers 的 config 字节不同：只比较真实对应的 Catalog，
    // 不把用户选定的有效层强行改成磁盘默认层。
    const auto configured = Trigger::UiCatalog::Load(uiRoot);
    const bool direct = configured.Succeeded() && configured.value->Sha256() == catalogSha;
    if (!direct) {
        const auto effective = Trigger::UiCatalog::LoadLayers(uiRoot, catalogLayers);
        if (!effective.Succeeded() || effective.value->Sha256() != catalogSha)
            return Mcp::Failure("LIVE_EDITOR_UI_SOURCE_CHANGED", "生效 UI 定义或遮蔽关系已变化；不能使用旧签名写入。");
    }
    return {{"ok", true}};
}

bool BatchHasRemovalOps(const QJsonObject& request) {
    for (const auto& entry : request.value("operations").toArray()) {
        const auto op = entry.toObject().value("op").toString();
        if (op == QStringLiteral("remove") || op == QStringLiteral("batch_remove")) return true;
    }
    return false;
}

bool CanRunGraphQueryOffThread(const QString& table) {
    // map_objects / variables / arguments 会调用 ResolveProjectName 访问界面工程物编文档，保留在 GUI 线程；
    // 其余表只读触发器快照与 Catalog，可安全在后台线程执行。
    return table != QStringLiteral("map_objects")
        && table != QStringLiteral("variables")
        && table != QStringLiteral("arguments");
}

QJsonArray TriggerDiffRows(const std::vector<Trigger::TriggerTextChange>& list) {
    QJsonArray diffs;
    for (const auto& change : list) {
        QJsonObject row{{"name", QString::fromStdString(change.name)},
            {"status", QString::fromStdString(change.status)}, {"diff", QString::fromStdString(change.diff)}};
        if (change.triggerId) row.insert("trigger_id", QString::number(change.triggerId));
        else row.insert("block_kind", "header");
        if (!change.note.empty()) row.insert("note", QString::fromStdString(change.note));
        diffs.append(row);
    }
    return diffs;
}


const char* RecordKind(Trigger::GraphRecordKind kind) {
    switch (kind) {
    case Trigger::GraphRecordKind::Category: return "category";
    case Trigger::GraphRecordKind::Variable: return "variable";
    case Trigger::GraphRecordKind::Trigger: return "trigger";
    case Trigger::GraphRecordKind::Eca: return "eca";
    case Trigger::GraphRecordKind::Argument: return "argument";
    }
    return "unknown";
}
} // namespace

QJsonObject WithBindingToken(QJsonObject schema, QStringList* tokenFields) {
    auto properties = schema.value("properties").toObject();
    if (!properties.contains("project_identity") || !properties.contains("expected_revision")) return schema;
    properties.insert("binding_token", QJsonObject{{"type", "string"}, {"maxLength", 64},
        {"description", "editor_state 等结果里的 binding_token；可代替 project_identity、expected_revision 和 expected"}});
    schema.insert("properties", properties);
    QJsonArray required;
    for (const auto& field : schema.value("required").toArray()) {
        const auto text = field.toString();
        if (text == "project_identity" || text == "expected_revision" || text == "expected") {
            if (tokenFields) tokenFields->append(text);
        } else required.append(field);
    }
    schema.insert("required", required);
    return schema;
}

class LiveEditorTools::Impl {
public:
    Impl(EditorProject& project, LiveEditorTools& owner) : project_(project), owner_(owner), ownerHandle_(&owner) {
        objectResources_ = std::make_unique<LiveObjectResourceTools>(project_);
        RegisterTools();
        QObject::connect(&project_, &EditorProject::TriggerDocumentChanged, &owner_, [this] {
            InvalidateReadSnapshot();
            emit owner_.Changed();
        });
        QObject::connect(&project_, &EditorProject::ObjectDocumentsReplaced, &owner_, [this] { emit owner_.Changed(); });
        QObject::connect(&project_, &EditorProject::MapDocumentChanged, &owner_, [this] { emit owner_.Changed(); });
        QObject::connect(&project_, &EditorProject::SourceStateChanged, &owner_, [this] { emit owner_.Changed(); });
    }

    void Shutdown() {
        shuttingDown_ = true;
        alive_->store(false, std::memory_order_release);
        auto timers = std::move(activeTimers_);
        activeTimers_.clear();
        for (QTimer* timer : timers) {
            if (timer) { timer->stop(); delete timer; }
        }
        auto workers = std::move(activeWorkers_);
        activeWorkers_.clear();
        for (QThread* worker : workers) {
            if (worker) { worker->wait(); delete worker; }
        }
    }

    Mcp::McpServer& Server() noexcept { return server_; }
    void SetSaveHandler(std::function<bool(const std::filesystem::path&, bool, bool, bool)> handler) { save_ = std::move(handler); }
    void SetValidationSaveHandler(std::function<bool(const std::filesystem::path&)> handler) { validationSave_ = std::move(handler); }
    void SetLuaTestHandler(std::function<QJsonObject(bool)> handler) { luaTest_ = std::move(handler); }
    void SetMapTestHandler(std::function<QJsonObject(const QString&, const QJsonObject&)> handler) { mapTest_ = std::move(handler); }
    void SetWorldViewportHandler(std::function<QJsonObject(const QString&, const QJsonObject&)> handler) {
        worldViewport_ = std::move(handler);
    }
    void SetGameUiHandler(std::function<QJsonObject(const QString&, const QJsonObject&)> handler) {
        gameUi_ = std::move(handler);
    }
    void SetBeforeWrite(std::function<bool()> handler) { beforeWrite_ = std::move(handler); }
    void SetDeletionQuestion(std::function<void(ObjectDeletionRequest, std::function<void(const Status&)>)> ask) { askDeletion_ = std::move(ask); }
    void SetProjectSearchQuery(ProjectSearchRevisionQuery revision, ProjectSearchPageQuery query,
        ProjectSearchPrepare prepare, std::function<bool()> current) {
        // 每次重绑定切换不可复用的 token；执行中的 callback 有自己的拥有副本。
        auto token = std::make_shared<const int>(0);
        projectSearchRevision_ = std::move(revision); projectSearchQuery_ = std::move(query);
        projectSearchPrepare_ = std::move(prepare); projectSearchCurrent_ = std::move(current);
        projectSearchToken_ = std::move(token);
    }
    void SetPolicy(Mcp::ToolPolicy policy) { server_.SetToolPolicy(std::move(policy)); }
    QStringList RegisteredToolNames() const { return registeredNames_; }

    bool RegisterPluginTool(const QString& pluginId, const QString& name, const QString& description,
        Mcp::ToolPermission permission, QJsonObject inputSchema, std::function<QJsonObject(const QJsonObject&)> handler) {
        if (server_.HasTool(name)) return false;
        const auto before = registeredNames_.size();
        toolSource_ = pluginId;
        AddTool(name, description, permission, std::move(inputSchema), std::move(handler));
        toolSource_ = QStringLiteral("core");
        return registeredNames_.size() > before;
    }

    QJsonObject Invoke(const QString& name, const QJsonObject& arguments) {
        if (QThread::currentThread() != owner_.thread()) return Mcp::Failure("LIVE_EDITOR_THREAD", "活动地图工具必须在编辑器线程执行。");
        const auto response = server_.HandleMessage(QJsonDocument(QJsonObject{{"jsonrpc", "2.0"}, {"id", 1},
            {"method", "tools/call"}, {"params", QJsonObject{{"name", name}, {"arguments", arguments}}}}).toJson(QJsonDocument::Compact));
        if (!response) return Mcp::Failure("LIVE_EDITOR_RESPONSE_MISSING", "工具调用未返回结果。");
        if (response->error) return RpcErrorFailure(*response->error);
        const auto content = response->result.toObject().value("content").toArray();
        if (content.isEmpty()) return Mcp::Failure("LIVE_EDITOR_RESPONSE_MISSING", "工具结果缺少结构化正文。");
        const auto parsed = QJsonDocument::fromJson(content[0].toObject().value("text").toString().toUtf8());
        if (!parsed.isObject()) return Mcp::Failure("LIVE_EDITOR_RESPONSE_INVALID", "工具结果不是结构化对象。");
        auto body = parsed.object();
        for (const auto& block : content) {
            const auto image = block.toObject();
            if (image.value("type") == QJsonValue("image") && image.value("mimeType") == QJsonValue("image/png"))
                body.insert("image", QJsonObject{{"mime_type", "image/png"}, {"encoding", "base64"}, {"data", image.value("data")}});
        }
        return body;
    }

    void InvokeAsync(const QString& name, const QJsonObject& given, std::function<void(QJsonObject)> done) {
        if (!done) return;
        if (QThread::currentThread() != owner_.thread()) {
            done(Mcp::Failure("LIVE_EDITOR_THREAD", "活动地图工具必须在编辑器线程执行。"));
            return;
        }
        const auto* definition = server_.FindTool(name);
        if (!definition || !server_.IsToolEnabled(name) || !toolMeta_.contains(name)) {
            done(Invoke(name, given));
            return;
        }
        const auto arguments = Mcp::DropBlankArguments(given, definition->inputSchema);
        // 后台派发不经 tools/call：先按同一 schema 核对参数（如字符串 "true" 不能当作 dry_run 布尔值而变成正式编辑），
        // 失败结果与同步调用相同（同步调用的 schema 失败同样不产生活动行和运行日志）。
        if (const auto invalid = server_.ValidateToolArguments(name, arguments)) {
            done(RpcErrorFailure(*invalid));
            return;
        }
        if (name == QStringLiteral("editor_query_trigger_graph")) {
            const auto table = arguments.value("table").toString();
            if (CanRunGraphQueryOffThread(table)) {
                InvokeQueryAsync(name, arguments, std::move(done));
                return;
            }
        } else if (name == QStringLiteral("editor_edit_trigger_graph")) {
            if (!Mcp::HasCodeIdentityOperation(arguments)) {
                InvokeEditAsync(name, arguments, std::move(done));
                return;
            }
        } else if (name == QStringLiteral("triggers_batch_delete")) {
            InvokeBatchDeleteAsync(name, arguments, std::move(done));
            return;
        } else if (name == QStringLiteral("editor_check_trigger_graph")) {
            const auto action = arguments.value("action").toString(QStringLiteral("submit"));
            const bool codeId = action == QStringLiteral("submit") && arguments.contains("operations")
                && Mcp::HasCodeIdentityOperation(arguments);
            if (!codeId) {
                InvokeCheckTriggersAsync(name, arguments, std::move(done));
                return;
            }
        } else if (name == QStringLiteral("project_search") && projectSearchPrepare_) {
            InvokeSearchAsync(name, arguments, std::move(done));
            return;
        } else if (name == QStringLiteral("objects_delete") && askDeletion_) {
            InvokeDeleteAsync(name, arguments, std::move(done));
            return;
        }
        done(Invoke(name, arguments));
    }

    QJsonArray Tools() {
        const auto response = server_.HandleMessage(R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})");
        return response ? response->result.toObject().value("tools").toArray() : QJsonArray{};
    }

    void NoteRoomChange(LiveEditorTools::RoomChange change) {
        if (change.before == change.after) return;
        if (roomChanges_.size() >= 4096) roomChanges_.pop_front();
        roomChanges_.push_back(std::move(change));
    }
    [[nodiscard]] bool Writing() const noexcept { return busy_; }
    void SetRoomState(std::function<QJsonObject()> provider) { roomState_ = std::move(provider); }
    void HoldWhile(std::function<bool()> joining, std::function<QString(const QString&)> forbidden) { joining_ = std::move(joining); forbidden_ = std::move(forbidden); }

private:
    // tools/call 的 JSON-RPC 错误对象转成工具失败结构；同步调用与后台派发前的参数核对共用。
    static QJsonObject RpcErrorFailure(const QJsonObject& error) {
        const auto data = error.value("data").toObject();
        const auto code = data.value("code").toString(QStringLiteral("LIVE_EDITOR_RPC_ERROR"));
        return Mcp::Failure(code.toStdString(), error.value("message").toString().toStdString());
    }

    void SyncIdentity() {
        const auto root = project_.projectRoot_.lexically_normal();
        const auto archive = project_.sourceArchivePath_.lexically_normal();
        const auto uiRoot = project_.ResolveUiDataRoot().lexically_normal();
        const auto generation = project_.editRevision_.Generation();
        if (projectIdentity_.isEmpty() || root != root_ || archive != archive_ || generation != generation_ ||
            project_.triggerDocument_.get() != document_ || project_.uiCatalog_.get() != catalog_ || uiRoot != uiRoot_) {
            projectIdentity_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
            root_ = root; archive_ = archive; uiRoot_ = uiRoot; generation_ = generation;
            document_ = project_.triggerDocument_.get(); catalog_ = project_.uiCatalog_.get();
            roomChanges_.clear(); givenTokens_.clear();
            InvalidateReadSnapshot();
            if (batchRemovalCache_) batchRemovalCache_->Clear();
            configSha_ = UiConfigIdentity(uiRoot_);
        }
    }

    QJsonObject State() {
        SyncIdentity();
        const bool opened = project_.archiveSession_ != nullptr || project_.directorySnapshot_ != nullptr;
        const auto sourceSha = project_.archiveSession_ ? project_.archiveSession_->SourceSha256() :
            project_.directorySnapshot_ ? project_.directorySnapshot_->Snapshot().aggregateSha256 : std::string{};
        QJsonObject state{{"ok", true}, {"scope", "gui-live-document"}, {"project_identity", projectIdentity_},
            {"lua_source", QtProject::LuaFolderSourceInfo(project_)},
            {"hlua_project", QtProject::HLuaFolderSourceInfo(project_)},
            {"document_generation", QString::number(generation_)}, {"revision", QString::number(project_.editRevision_.Revision())},
            {"opened", opened}, {"busy", Busy()},
            {"edit_tracking_ready", project_.editTrackingReady_ && !project_.editTrackingFailed_},
            {"trigger_tools_ready", project_.triggerDocument_ != nullptr && project_.uiCatalog_ != nullptr},
            {"map", QString::fromStdWString((archive_.empty() ? root_ : archive_).wstring())},
            {"source_sha256", QString::fromStdString(sourceSha)},
            {"source_change_suspected", project_.sourceChangeSuspected_},
            {"map_file", project_.mapFileWatch_->State() == SourceFileState::Changed ? "changed_outside"
                : project_.mapFileWatch_->State() == SourceFileState::Missing ? "missing" : "as_opened"},
            {"ui_catalog_sha256", catalog_ ? QString::fromStdString(catalog_->Sha256()) : QString{}},
            {"source_checked_in_this_call", false}};
        // 开图回执：图里有不在的插件留下的数据时才多 absent_plugins（按工程身份、修订和来源缓存，轮询不重复扫描）。
        if (opened) {
            const auto key = projectIdentity_ + QLatin1Char('/') + QString::number(project_.editRevision_.Revision())
                + QLatin1Char('/') + QString::fromStdString(sourceSha);
            if (key != absentPluginsKey_) {
                absentPlugins_ = AbsentPluginsJson(AbsentPluginSummaries(project_));
                absentPluginsKey_ = key;
            }
            if (!absentPlugins_.isEmpty()) state.insert("absent_plugins", absentPlugins_);
        }
        if (roomState_)
            if (const auto room = roomState_(); !room.isEmpty()) state.insert("room", room);
        return state;
    }

    QJsonObject CheckContext(const QJsonObject& arguments, bool triggers, bool verifySources, bool uiSources = true) {
        SyncIdentity();
        if (arguments.value("project_identity").toString() != projectIdentity_ ||
            arguments.value("expected_revision").toString() != QString::number(project_.editRevision_.Revision()))
            return Mcp::Failure("LIVE_EDITOR_REVISION_CONFLICT", "活动工程或编辑修订已变化；重新读取 editor_state 和当前图。");
        if (!project_.editTrackingReady_ || project_.editTrackingFailed_ ||
            (!project_.archiveSession_ && !project_.directorySnapshot_))
            return Mcp::Failure("LIVE_EDITOR_NOT_READY", "活动地图缺少可信来源快照或编辑修订。");
        if (triggers && (!project_.triggerDocument_ || !project_.uiCatalog_))
            return Mcp::Failure("LIVE_EDITOR_TRIGGERS_UNAVAILABLE", "当前地图未加载完整的触发器和 UI 定义。");
        if (verifySources) {
            RunLog::SlowScope slowSources("Agent 写入：核对地图来源");
            const auto sources = project_.CheckProjectSources();
            if (!sources.Succeeded()) return Mcp::Failure(sources);
            if (project_.uiCatalog_ && uiSources) {
                const auto uiCheck = VerifyUiSourcesOnDisk(uiRoot_, configSha_, project_.uiCatalog_->Sha256(),
                    project_.uiCatalog_->Layers());
                if (!uiCheck.value("ok").toBool()) return uiCheck;
            }
        }
        return {{"ok", true}};
    }

    // 当前触发器绑定按（工程身份, 修订）缓存；缓存过期只会让令牌代填旧绑定，图编辑仍会按实际绑定拒绝。
    std::optional<Trigger::TriggerGraphBinding> CurrentBinding() {
        if (!project_.triggerDocument_ || !project_.uiCatalog_) return std::nullopt;
        const auto key = projectIdentity_ + QLatin1Char('|') + QString::number(project_.editRevision_.Revision());
        if (bindingKey_ == key && cachedBinding_) return cachedBinding_;
        RunLog::SlowScope slowBinding("Agent 绑定：触发器绑定（含地图物体引用）");
        const auto references = [&] {
            RunLog::SlowScope slowReferences("Agent 绑定：地图物体引用");
            return project_.CaptureTriggerMapObjectReferences();
        }();
        const auto* objects = references.Succeeded() && references.value && !(*references.value)->References().empty()
            ? references.value->get() : nullptr;
        // 改物编、声音等不改触发器的修订：编辑修订里的触发器内容指纹不变，沿用上次整份序列化得到的
        // WTG/WCT 摘要，只换地图物体引用身份。大图触发器有数万节点，整份序列化每次要数百毫秒。
        const auto scopes = project_.editRevision_.Current();
        const auto triggers = scopes.find("triggers");
        const auto& document = *project_.triggerDocument_;
        const auto& catalog = *project_.uiCatalog_;
        const bool tracked = project_.editTrackingReady_ && !project_.editTrackingFailed_ && triggers != scopes.end()
            && document.HasTrustedSourceSeal() && document.UiCatalogSha256() == catalog.Sha256();
        // 键含文档与来源 seal：保存后来源摘要变化、换文档或换 Catalog 都重新整份计算。
        const auto contentKey = tracked ? projectIdentity_ + QLatin1Char('|') + QString::fromStdString(triggers->second)
            + QLatin1Char('|') + QString::fromStdString(std::string(document.SourceWtgSha256()) + ':' + std::string(document.SourceWctSha256())
                + ':' + catalog.Sha256()) + QLatin1Char('|') + QString::number(reinterpret_cast<quintptr>(&document)) : QString{};
        if (tracked && cachedBinding_ && bindingContentKey_ == contentKey) {
            cachedBinding_->mapObjectReferencesSha256 = objects ? objects->Identity() : std::string{};
            bindingKey_ = key;
            return cachedBinding_;
        }
        RunLog::SlowScope slowSerialize("Agent 绑定：整份序列化触发器");
        const auto binding = Trigger::CaptureTriggerGraphBinding(*project_.triggerDocument_, *project_.uiCatalog_, objects);
        if (!binding.Succeeded() || !binding.value) return std::nullopt;
        bindingKey_ = key; bindingContentKey_ = contentKey; cachedBinding_ = *binding.value;
        return cachedBinding_;
    }
    // 绑定令牌：工程身份、修订和触发器绑定合成的短串，写工具可用它代替三项身份参数。
    QString BindingToken() {
        SyncIdentity();
        const auto binding = CurrentBinding();
        const auto text = (projectIdentity_ + QLatin1Char('|') + QString::number(project_.editRevision_.Revision()) + QLatin1Char('|')
            + (binding ? QString::fromUtf8(QJsonDocument(Binding(*binding)).toJson(QJsonDocument::Compact)) : QString{})).toStdString();
        const auto sha = Sha256(std::as_bytes(std::span(text.data(), text.size())));
        if (!sha.Succeeded()) return {};
        auto token = QStringLiteral("bt1-") + QString::fromStdString(sha.value->substr(0, 32));
        if (givenTokens_.empty() || givenTokens_.back().first != token) {
            if (givenTokens_.size() >= 256) givenTokens_.pop_front();
            givenTokens_.emplace_back(token, project_.editRevision_.Revision());
        }
        return token;
    }

    // 正在保存、打开、执行写命令，或刚进联机房间还没对照完：这时不读也不写。
    [[nodiscard]] bool Busy() const { return busy_ || project_.savingMap_ || project_.mapOpening_ > 0 || (joining_ && joining_()); }
    // 后台准备时界面照常处理事件，文件监视可能正好在这期间报一次“可能变化”（比如杀毒软件碰了地图所在的文件夹）。
    // 监视只给出怀疑：回到界面线程后当场核对一遍来源，没变就继续这一笔；真变了由后面的检查照旧拒绝。
    void SettleSourceSuspicion() {
        if (project_.sourceChangeSuspected_ && !project_.sourceChangeConfirmed_ && !project_.savingMap_) (void)project_.CheckProjectSources();
    }
    [[nodiscard]] bool TerrainRequestCurrent(const QtProject::TerrainWaterEditRequest& request, bool enforceWaterLimits = true) {
        SettleSourceSuspicion();
        return QtProject::TerrainWaterEditRequestCurrent(project_, request, enforceWaterLimits);
    }
    // 见 LiveEditorTools::NoteRoomChange。
    bool StaleOnlyByRoom(const QString& tool, std::uint64_t revision, const QJsonObject& arguments) const {
        // 这几类工具不看单位、装饰物、区域、镜头、声音和地图设置；其余的按行号或整份内容认，别人动过就要重新读。
        static constexpr const char* kApart[]{"editor_", "triggers_", "variables_", "object_", "objects_", "imports_", "lua_", "game_ui_"};
        static constexpr const char* kFiles[]{"imports_", "lua_", "game_ui_"};
        const auto among = [&](const auto& prefixes) { return std::ranges::any_of(prefixes, [&](const char* prefix) { return tool.startsWith(QLatin1String(prefix)); }); };
        const bool usesMap = !among(kApart), usesFiles = usesMap || among(kFiles);
        const auto current = project_.editRevision_.Revision();
        std::set<QString> touched;
        std::vector<StableId> triggers;
        for (const auto& change : roomChanges_) {
            if (change.after <= revision) continue;
            if (change.before != revision) return false; // 中间夹着本机自己的修改
            if ((change.map && usesMap) || (change.assets && usesFiles)) return false;
            revision = change.after;
            for (const auto id : change.records) { touched.insert(QString::number(id)); triggers.push_back(id); }
            for (const auto& code : change.objects) touched.insert(code);
        }
        if (revision != current) return false;
        if (const auto* document = project_.triggerDocument_.get()) for (const auto& trigger : document->triggers) {
            if (std::find(triggers.begin(), triggers.end(), trigger.id) == triggers.end()) continue;
            std::vector<std::pair<bool, std::uint32_t>> pending;
            std::set<std::pair<bool, std::uint32_t>> seen;
            for (const auto node : trigger.ecas) pending.emplace_back(false, node);
            while (!pending.empty()) {
                const auto [argument, index] = pending.back();
                pending.pop_back();
                if (!seen.emplace(argument, index).second) continue;
                if (argument) {
                    if (index >= document->argumentNodes.size()) continue;
                    const auto& node = document->argumentNodes[index];
                    touched.insert(QString::number(node.id));
                    if (node.callEca) pending.emplace_back(false, *node.callEca);
                    if (node.indexArgument) pending.emplace_back(true, *node.indexArgument);
                } else {
                    if (index >= document->ecaNodes.size()) continue;
                    const auto& node = document->ecaNodes[index];
                    touched.insert(QString::number(node.id));
                    for (const auto next : node.arguments) pending.emplace_back(true, next);
                    for (const auto next : node.children) pending.emplace_back(false, next);
                }
            }
        }
        const std::function<bool(const QJsonValue&)> mentions = [&](const QJsonValue& value) {
            if (value.isString()) return touched.contains(value.toString());
            if (value.isDouble()) return touched.contains(QString::number(static_cast<qulonglong>((std::max)(0.0, value.toDouble()))));
            if (value.isArray()) { const auto array = value.toArray(); return std::any_of(array.begin(), array.end(), mentions); }
            const auto object = value.toObject();
            return std::any_of(object.begin(), object.end(), mentions);
        };
        return !mentions(QJsonValue(arguments));
    }
    std::optional<std::uint64_t> GivenRevision(const QJsonObject& arguments) const {
        const auto token = arguments.value("binding_token").toString();
        if (token.isEmpty()) {
            if (arguments.value("project_identity").toString() != projectIdentity_) return std::nullopt;
            bool ok = false;
            const auto revision = arguments.value("expected_revision").toString().toULongLong(&ok);
            return ok ? std::optional<std::uint64_t>(revision) : std::nullopt;
        }
        const auto found = std::find_if(givenTokens_.rbegin(), givenTokens_.rend(), [&](const auto& given) { return given.first == token; });
        return found == givenTokens_.rend() ? std::nullopt : std::optional(found->second);
    }
    QJsonObject ExpandBindingToken(const QString& tool, QJsonObject& arguments, bool withBinding, const QStringList& requiredFields) {
        if (const auto why = forbidden_ && editTools_.contains(tool) ? forbidden_(tool) : QString{}; !why.isEmpty())
            return Mcp::Failure("ROOM_NOT_ALLOWED", QStringLiteral("%1要改什么可以在联机聊天里说。").arg(why).toStdString());
        if (!roomChanges_.empty()) {
            SyncIdentity();
            const auto given = GivenRevision(arguments);
            if (given && *given != project_.editRevision_.Revision()) {
                auto named = arguments;
                for (const auto* field : {"binding_token", "project_identity", "expected_revision", "expected"}) named.remove(field);
                if (StaleOnlyByRoom(tool, *given, named)) {
                    for (const auto* field : {"project_identity", "expected_revision", "expected"}) arguments.remove(field);
                    arguments.insert("binding_token", BindingToken());
                }
            }
        }
        const auto given = [&](const QString& field) { return arguments.contains(field); };
        // 只查询的工具一项都没写时，读的就是当前打开的地图；结果里带着它的身份。会改地图的照样要写。
        if (queryTools_.contains(tool) && !requiredFields.isEmpty() && !given("binding_token")
            && std::none_of(requiredFields.begin(), requiredFields.end(), given))
            arguments.insert("binding_token", BindingToken());
        if (!given("binding_token")) {
            for (const auto& field : requiredFields) if (!given(field))
                return Mcp::Failure("LIVE_EDITOR_IDENTITY_REQUIRED", "缺少 " + field.toStdString() + "；也可以只传 binding_token。");
            return {};
        }
        if (!arguments.value("binding_token").isString() || arguments.value("binding_token").toString() != BindingToken())
            return Mcp::Failure("LIVE_EDITOR_REVISION_CONFLICT", "binding_token 已过期：地图已被修改或重新打开；重新读取 editor_state。");
        // 令牌已经包含下面三项。又写了一遍的，和当前的一样就没有歧义；不一样时说出是哪一项。
        const auto differs = [&](const char* field) {
            const auto value = arguments.value(QLatin1String(field));
            if (value.isUndefined()) return false;
            if (QLatin1String(field) == QLatin1String("project_identity")) return value.toString() != projectIdentity_;
            if (QLatin1String(field) == QLatin1String("expected_revision"))
                return value.toVariant().toString() != QString::number(project_.editRevision_.Revision());
            const auto binding = CurrentBinding();
            return !binding || value != QJsonValue(Binding(*binding));
        };
        for (const auto* field : {"project_identity", "expected_revision", "expected"}) {
            if (differs(field)) return Mcp::Failure("LIVE_EDITOR_IDENTITY_AMBIGUOUS",
                std::string("binding_token 是当前的，同时写的 ") + field + " 却不是当前的；只写 binding_token 就行。");
            arguments.remove(QLatin1String(field));
        }
        arguments.remove("binding_token");
        arguments.insert("project_identity", projectIdentity_);
        arguments.insert("expected_revision", QString::number(project_.editRevision_.Revision()));
        if (withBinding) {
            const auto binding = CurrentBinding();
            if (!binding) return Mcp::Failure("LIVE_EDITOR_TRIGGERS_UNAVAILABLE", "当前地图未加载完整的触发器和 UI 定义。");
            arguments.insert("expected", Binding(*binding));
        }
        return {};
    }

    // uiSources=false：写入与触发器定义无关（物编），不从磁盘重新加载整套 UI 定义来核对；保存时仍完整核对。
    // pinSource=true：本次命令内固定源地图（与保存相同的只读固定租约），入口完整散列一次，命令内的提交核对和
    // 新令牌的预放引用捕获复用这次证明；命令结束即释放，交互期间不持有。租约不获准或失效时各处照旧完整核对。
    QJsonObject Write(const QJsonObject& arguments, bool triggers, const std::function<QJsonObject()>& action,
        bool uiSources = true, bool pinSource = false) {
        if (Busy()) return Mcp::Failure("LIVE_EDITOR_BUSY", "地图保存或另一个写命令正在执行。");
        QScopedValueRollback<bool> lease(busy_, true);
        if (beforeWrite_ && !beforeWrite_()) return Mcp::Failure("LIVE_EDITOR_DRAFT_REJECTED", "当前界面草稿未能提交；地图未修改。");
        struct SourcePin {
            std::shared_ptr<MapArchiveSession> archive;
            ~SourcePin() { if (archive) archive->ReleaseSourceCaptureLease(); }
        } sourcePin;
        if (pinSource && project_.archiveSession_ && !project_.archiveSession_->CapturesAreFixed()) {
            RunLog::SlowScope slowPin("Agent 写入：固定并核对源地图");
            // 失败（来源已变、无法打开）不在这里报告：下面的来源核对按原路径完整核对并给出诊断。
            if (project_.archiveSession_->PinSourceForExactCaptures().Succeeded()) sourcePin.archive = project_.archiveSession_;
        }
        // 入口完整核对一次来源；命令内部提交时（如物编提交）复用这次结论，不再整份散列源地图。
        QtProject::EditorProject::SourceCheckReuseScope sourceCheck(project_);
        const auto check = CheckContext(arguments, triggers, true, uiSources);
        if (!check.value("ok").toBool()) return check;
        auto result = action();
        // 固定期间先算好新修订的绑定（缓存按工程身份与修订），工具外层生成令牌时直接命中。
        if (sourcePin.archive && result.value("ok").toBool()) (void)BindingToken();
        return result;
    }

    void InvalidateReadSnapshot() noexcept {
        snapshotContentKey_.clear();
        cachedDoc_.reset();
        cachedCatalog_.reset();
    }

    struct ReadSnapshot {
        std::shared_ptr<const TriggerDocument> document;
        std::shared_ptr<const Trigger::UiCatalog> catalog;
    };

    ReadSnapshot CaptureReadSnapshot() {
        if (!project_.triggerDocument_ || !project_.uiCatalog_) return {};
        const auto scopes = project_.editRevision_.Current();
        const auto triggers = scopes.find("triggers");
        const auto& document = *project_.triggerDocument_;
        const auto& catalog = *project_.uiCatalog_;
        const bool tracked = project_.editTrackingReady_ && !project_.editTrackingFailed_ && triggers != scopes.end()
            && document.HasTrustedSourceSeal() && document.UiCatalogSha256() == catalog.Sha256();
        const auto contentKey = tracked ? projectIdentity_ + QLatin1Char('|') + QString::fromStdString(triggers->second)
            + QLatin1Char('|') + QString::fromStdString(std::string(document.SourceWtgSha256()) + ':' + std::string(document.SourceWctSha256())
                + ':' + catalog.Sha256()) + QLatin1Char('|') + QString::number(reinterpret_cast<quintptr>(&document))
            + QLatin1Char('|') + QString::number(reinterpret_cast<quintptr>(&catalog)) : QString{};
        if (tracked && cachedDoc_ && cachedCatalog_ && snapshotContentKey_ == contentKey) {
            return {cachedDoc_, cachedCatalog_};
        }
        auto docCopy = std::make_shared<const TriggerDocument>(document);
        auto catCopy = std::make_shared<const Trigger::UiCatalog>(catalog);
        if (tracked) {
            snapshotContentKey_ = contentKey;
            cachedDoc_ = docCopy;
            cachedCatalog_ = catCopy;
        }
        return {std::move(docCopy), std::move(catCopy)};
    }

    void SeedBindingCache(const Trigger::TriggerGraphBinding& binding) {
        if (!project_.triggerDocument_ || !project_.uiCatalog_) return;
        const auto scopes = project_.editRevision_.Current();
        const auto triggers = scopes.find("triggers");
        const auto& document = *project_.triggerDocument_;
        const auto& catalog = *project_.uiCatalog_;
        if (!project_.editTrackingReady_ || project_.editTrackingFailed_ || triggers == scopes.end()
            || !document.HasTrustedSourceSeal() || document.UiCatalogSha256() != catalog.Sha256()) return;
        if (binding.sourceWtgSha256 != document.SourceWtgSha256()
            || binding.sourceWctSha256 != document.SourceWctSha256()
            || binding.uiCatalogSha256 != catalog.Sha256()) return;
        bindingKey_ = projectIdentity_ + QLatin1Char('|') + QString::number(project_.editRevision_.Revision());
        bindingContentKey_ = projectIdentity_ + QLatin1Char('|') + QString::fromStdString(triggers->second)
            + QLatin1Char('|') + QString::fromStdString(std::string(document.SourceWtgSha256()) + ':' + std::string(document.SourceWctSha256())
                + ':' + catalog.Sha256()) + QLatin1Char('|') + QString::number(reinterpret_cast<quintptr>(&document));
        cachedBinding_ = binding;
    }

    void LaunchWorker(std::function<void()> task) {
        auto* worker = QThread::create(std::move(task));
        activeWorkers_.push_back(worker);
        const auto self = ownerHandle_;
        QObject::connect(worker, &QThread::finished, &owner_, [this, self, worker] {
            if (!self || shuttingDown_) return;
            activeWorkers_.erase(std::remove(activeWorkers_.begin(), activeWorkers_.end(), worker), activeWorkers_.end());
            worker->deleteLater();
        }, Qt::QueuedConnection);
        worker->start();
    }

    void StartAsyncCheckWait(std::string requestId, int milliseconds, std::function<void()> onReady) {
        const auto limit = std::min(milliseconds, 60000);
        if (limit <= 0 || !codeChecks_.Pending(requestId)) {
            onReady();
            return;
        }
        auto* timer = new QTimer(&owner_);
        timer->setInterval(50);
        activeTimers_.push_back(timer);
        auto elapsed = std::make_shared<QElapsedTimer>();
        elapsed->start();
        const auto self = ownerHandle_;
        QObject::connect(timer, &QTimer::timeout, &owner_,
            [this, self, timer, requestId = std::move(requestId), limit, elapsed, onReady = std::move(onReady)]() mutable {
                if (!self || shuttingDown_) return;
                if (!codeChecks_.Pending(requestId) || elapsed->elapsed() >= limit) {
                    timer->stop();
                    activeTimers_.erase(std::remove(activeTimers_.begin(), activeTimers_.end(), timer), activeTimers_.end());
                    timer->deleteLater();
                    onReady();
                }
            });
        timer->start();
    }

    struct AsyncCallContext {
        QString id;
        QString name;
        QString title;
        std::size_t maxResponseBytes = 0;
        QElapsedTimer timer;
        // 运行日志只记参数名，与 tools/call 相同。
        QStringList argumentNames;
        // 快照捕获时在 GUI 线程固定的工程身份、修订与绑定令牌；基于快照的结果（查询、预演、未改动的编辑）只返回这一组。
        QString snapshotIdentity;
        QString snapshotRevision;
        QString snapshotToken;
    };

    // 结果里 binding_token 的来源：Live 为发布后同步生成的实时令牌；Snapshot 为快照捕获时固定的令牌。
    enum class AsyncToken { Live, Snapshot };

    // 在 GUI 线程固定快照时刻的身份、修订与令牌（绑定按工程身份与修订缓存，入口展开令牌或核对时多已算过）。
    void PinAsyncSnapshot(AsyncCallContext& call, std::uint64_t revision) {
        call.snapshotToken = BindingToken();
        call.snapshotIdentity = projectIdentity_;
        call.snapshotRevision = QString::number(revision);
    }

    // 基于快照的成功回执改用快照时刻的身份与修订，与其中的 before/binding 和快照令牌一致。
    static void ApplySnapshotIdentity(QJsonObject& result, const AsyncCallContext& call) {
        if (!result.value("ok").toBool()) return;
        result.insert("project_identity", call.snapshotIdentity);
        result.insert("revision", call.snapshotRevision);
    }

    // 后台发布：栈位置与修订未变只有在编辑修订跟踪可信时才足以证明 before 未变（工作线程期间事件循环运行了较长时间）；
    // 跟踪未就绪或已失败时修订号不再随改动推进，不给信任捷径，由 Ready() 做完整整图身份核对。
    void TrustFreshBeforeIfTracked(QtProject::TriggerGraphSnapshotUndoCommand& command, int stackIndex, std::uint64_t revision) {
        if (project_.editTrackingReady_ && !project_.editTrackingFailed_) command.TrustFreshBefore(stackIndex, revision);
    }

    void FinishAsyncTool(const AsyncCallContext& call, QJsonObject result, std::function<void(QJsonObject)> done,
        AsyncToken tokenSource = AsyncToken::Live) {
        const auto owner = ownerHandle_;
        if (!owner || shuttingDown_) return;
        try {
            if (result.value("ok").toBool() && result.contains("project_identity") && result.value("content_current").toBool(true)) {
                // 后台计算期间事件循环仍在运行，作者可能已改图：基于快照的结果只配快照时的令牌，
                // 写入口会按过期拒绝它，不能用完成时的实时状态代填新修订去覆盖作者的改动。
                const auto token = tokenSource == AsyncToken::Snapshot ? call.snapshotToken : BindingToken();
                if (!token.isEmpty()) result.insert("binding_token", token);
            }
            if (call.maxResponseBytes > 0) {
                const auto bytes = static_cast<std::size_t>(QJsonDocument(result).toJson(QJsonDocument::Compact).size());
                if (bytes > call.maxResponseBytes)
                    result = Mcp::Failure("MCP_RESPONSE_BUDGET", "工具结果超过单次响应字节预算。");
            }
        } catch (const std::exception& failure) {
            result = Mcp::Failure("LIVE_EDITOR_EXCEPTION", failure.what());
        }
        if (!owner || shuttingDown_) return;
        // 后台派发不经 tools/call，这里按同一格式补记运行日志。
        Mcp::McpServer::LogToolCall(call.name, call.argumentNames,
            result.value("ok").isBool() && !result.value("ok").toBool(), call.timer.elapsed(), Mcp::McpServer::ToolLogDetail(result));
        auto details = result;
        if (details.contains("image")) { details.remove("image"); details.insert("image_returned", true); }
        if (details.contains("rgba_base64")) { details.remove("rgba_base64"); details.insert("rgba_returned", true); }
        emit owner->Activity(QJsonObject{{"type", "tool_end"}, {"id", call.id}, {"tool_name", call.name}, {"title", call.title},
            {"success", result.value("ok").toBool()}, {"is_error", !result.value("ok").toBool()},
            {"elapsed_ms", call.timer.elapsed()}, {"details", details}});
        if (owner && !shuttingDown_ && result.value("ok").toBool() && result.value("changes").isObject()) {
            auto changes = result.value("changes").toObject();
            changes.insert("type", "changes"); changes.insert("tool_call_id", call.id);
            emit owner->Activity(changes);
        }
        if (done) done(std::move(result));
    }

    QJsonObject BuildEditSuccessJson(const Trigger::TriggerGraphEditReceipt& edited,
        const std::vector<Diagnostic>& diagnostics, bool dryRun, bool codeIdentity,
        const Services::TriggerCodeIdentitySummary& summary, const QJsonObject& changes,
        const QJsonArray& diffs = {}) const {
        QJsonObject created;
        for (const auto& [key, ref] : edited.created) created.insert(QString::fromStdString(key),
            QJsonObject{{"kind", RecordKind(ref.kind)}, {"id", QString::number(ref.id)}});
        QJsonObject result{{"ok", true}, {"scope", "gui-visible-document"}, {"project_identity", projectIdentity_},
            {"revision", QString::number(project_.editRevision_.Revision())}, {"before", Binding(edited.before)},
            {"binding", Binding(edited.after)}, {"applied_operations", QString::number(edited.appliedOperations)},
            {"created", created}, {"saved", false}, {"runtime_verified", false}};
        if (codeIdentity) result.insert("code_identity", Mcp::CodeIdentitySummaryJson(summary));
        if (!edited.writtenCode.empty()) result.insert("written_code", Mcp::WrittenCodeJson(edited));
        result.insert("diagnostics", Mcp::DiagnosticsJson(diagnostics).value("diagnostics"));
        result.insert("dry_run", dryRun);
        result.insert("published", !dryRun && (edited.before.currentWtgSha256 != edited.after.currentWtgSha256
            || edited.before.currentWctSha256 != edited.after.currentWctSha256));
        if (!dryRun) {
            result.insert("changes", changes);
            return result;
        }
        result.insert("dry_run", true); result.insert("published", false);
        result.insert("change_summary", changes); result.insert("trigger_diffs", diffs);
        return result;
    }

    QJsonObject BuildBatchDeleteSuccessJson(const Mcp::BatchDeleteTriggerPlan& plan,
        const Trigger::TriggerGraphEditReceipt& edited, const std::vector<Diagnostic>& diagnostics,
        bool dryRun, const QJsonObject& changes) const {
        QJsonArray trigIds, trigNames, catIds, catNames;
        for (const auto id : plan.triggerIds) trigIds.append(QString::number(id));
        for (const auto& name : plan.triggerNames) trigNames.append(QString::fromStdString(name));
        for (const auto id : plan.categoryIds) catIds.append(QString::number(id));
        for (const auto& name : plan.categoryNames) catNames.append(QString::fromStdString(name));
        const bool published = !dryRun && (edited.before.currentWtgSha256 != edited.after.currentWtgSha256
            || edited.before.currentWctSha256 != edited.after.currentWctSha256);
        QJsonObject result{{"ok", true}, {"scope", "gui-visible-document"}, {"project_identity", projectIdentity_},
            {"revision", QString::number(project_.editRevision_.Revision())}, {"before", Binding(edited.before)},
            {"binding", Binding(edited.after)}, {"applied_operations", QString::number(edited.appliedOperations)},
            {"deleted_trigger_ids", trigIds}, {"deleted_trigger_names", trigNames},
            {"deleted_trigger_count", static_cast<qint64>(plan.triggerIds.size())},
            {"deleted_category_ids", catIds}, {"deleted_category_names", catNames},
            {"deleted_category_count", static_cast<qint64>(plan.categoryIds.size())},
            {"dry_run", dryRun}, {"published", published}, {"external_dependencies_verified", false},
            {"saved", false}, {"runtime_verified", false},
            {"diagnostics", Mcp::DiagnosticsJson(diagnostics).value("diagnostics")}};
        if (!dryRun) result.insert("changes", changes);
        else result.insert("change_summary", changes);
        return result;
    }

    void InvokeQueryAsync(const QString& name, const QJsonObject& arguments, std::function<void(QJsonObject)> done) {
        const auto meta = toolMeta_.value(name);
        AsyncCallContext call{QUuid::createUuid().toString(QUuid::WithoutBraces), name, meta.title, meta.maxResponseBytes, {}};
        call.timer.start();
        call.argumentNames = arguments.keys();
        const auto owner = ownerHandle_;
        emit owner->Activity(QJsonObject{{"type", "tool_start"}, {"id", call.id}, {"tool_name", call.name}, {"title", call.title}});
        if (!owner || shuttingDown_) return;
        auto expanded = arguments;
        if (meta.tokenable) {
            const auto rejected = ExpandBindingToken(name, expanded, meta.withBinding, meta.tokenFields);
            if (!rejected.isEmpty()) { FinishAsyncTool(call, rejected, std::move(done)); return; }
        }
        if (Busy()) {
            FinishAsyncTool(call, Mcp::Failure("LIVE_EDITOR_BUSY", "地图写任务正在执行；稍后重新查询。"), std::move(done));
            return;
        }
        const auto check = CheckContext(expanded, true, false);
        if (!check.value("ok").toBool()) { FinishAsyncTool(call, check, std::move(done)); return; }
        auto request = expanded;
        request.remove("project_identity"); request.remove("expected_revision");
        const auto references = project_.CaptureTriggerMapObjectReferences();
        const auto objectsHolder = references.Succeeded() && references.value && !(*references.value)->References().empty()
            ? *references.value : std::shared_ptr<const Trigger::MapObjectReferenceSnapshot>{};
        const auto precomputedBinding = CurrentBinding();
        const auto snap = CaptureReadSnapshot();
        if (!snap.document || !snap.catalog) {
            FinishAsyncTool(call, Mcp::Failure("LIVE_EDITOR_TRIGGERS_UNAVAILABLE", "当前地图未加载完整的触发器和 UI 定义。"), std::move(done));
            return;
        }
        Trigger::TriggerGraphEditLimits limits;
        if (request.value("table") == QStringLiteral("remove_audit"))
            limits.removalPreprocessProvider = Services::MakeProjectRemovalPreprocessProvider(project_.CaptureCodeCheckSnapshot());
        if (request.value("table") == QStringLiteral("batch_remove_audit"))
            limits.batchRemovalPreprocessProvider = Services::MakeProjectBatchRemovalPreprocessProvider(
                project_.CaptureCodeCheckSnapshot(), batchRemovalCache_);
        const QString identity = projectIdentity_;
        const QString revision = QString::number(project_.editRevision_.Revision());
        const QString generation = QString::number(generation_);
        // 令牌与行、绑定、修订同在这一刻固定（绑定已按工程身份与修订缓存）。
        PinAsyncSnapshot(call, project_.editRevision_.Revision());
        const auto refDiagnostics = references.diagnostics;
        QtProject::AddProjectCodeContext(project_, limits);
        const auto keepAlive = owner_.impl_;
        const auto alive = alive_;
        QObject* const target = &owner_;
        LaunchWorker([this, keepAlive, alive, target, call, request = std::move(request), snap, objectsHolder,
                      precomputedBinding, limits = std::move(limits), identity, revision, generation,
                      refDiagnostics, done = std::move(done)]() mutable {
            QJsonObject result;
            try {
                const auto* bindingPtr = precomputedBinding ? &*precomputedBinding : nullptr;
                result = Mcp::QueryGraphDocument(*snap.document, *snap.catalog, objectsHolder.get(), request, {}, limits, bindingPtr);
                result.insert("project_identity", identity);
                result.insert("revision", revision);
                result.insert("document_generation", generation);
                result.insert("content_scope", "gui-visible-document");
                Mcp::InsertMapObjectReferenceDiagnostics(result, refDiagnostics);
            } catch (const std::exception& failure) {
                result = Mcp::Failure("LIVE_EDITOR_EXCEPTION", failure.what());
            } catch (...) {
                result = Mcp::Failure("LIVE_EDITOR_EXCEPTION", "后台触发器查询出现未知异常。");
            }
            if (!alive->load(std::memory_order_acquire)) return;
            QMetaObject::invokeMethod(target, [this, keepAlive, alive, call, result = std::move(result), done = std::move(done)]() mutable {
                (void)keepAlive;
                if (!alive->load(std::memory_order_acquire) || shuttingDown_ || !ownerHandle_) return;
                FinishAsyncTool(call, std::move(result), std::move(done), AsyncToken::Snapshot);
            }, Qt::QueuedConnection);
        });
    }

    void InvokeEditAsync(const QString& name, const QJsonObject& arguments, std::function<void(QJsonObject)> done) {
        const auto meta = toolMeta_.value(name);
        AsyncCallContext call{QUuid::createUuid().toString(QUuid::WithoutBraces), name, meta.title, meta.maxResponseBytes, {}};
        call.timer.start();
        call.argumentNames = arguments.keys();
        const auto owner = ownerHandle_;
        emit owner->Activity(QJsonObject{{"type", "tool_start"}, {"id", call.id}, {"tool_name", call.name}, {"title", call.title}});
        if (!owner || shuttingDown_) return;
        auto expanded = arguments;
        if (meta.tokenable) {
            const auto rejected = ExpandBindingToken(name, expanded, meta.withBinding, meta.tokenFields);
            if (!rejected.isEmpty()) { FinishAsyncTool(call, rejected, std::move(done)); return; }
        }
        if (Busy()) {
            FinishAsyncTool(call, Mcp::Failure("LIVE_EDITOR_BUSY", "地图保存或另一个写命令正在执行。"), std::move(done));
            return;
        }
        busy_ = true;
        auto releaseBusy = [this]() { busy_ = false; };
        if (beforeWrite_ && !beforeWrite_()) {
            releaseBusy();
            FinishAsyncTool(call, Mcp::Failure("LIVE_EDITOR_DRAFT_REJECTED", "当前界面草稿未能提交；地图未修改。"), std::move(done));
            return;
        }
        const auto check = CheckContext(expanded, true, false);
        if (!check.value("ok").toBool()) {
            releaseBusy();
            FinishAsyncTool(call, check, std::move(done));
            return;
        }
        {
            RunLog::SlowScope slowSources("Agent 写入：核对地图来源");
            const auto sources = project_.CheckProjectSources();
            if (!sources.Succeeded()) {
                releaseBusy();
                FinishAsyncTool(call, Mcp::Failure(sources), std::move(done));
                return;
            }
        }
        if (!project_.triggerUndoStack_) {
            releaseBusy();
            FinishAsyncTool(call, Mcp::Failure("LIVE_EDITOR_UNDO_UNAVAILABLE", "当前工程没有共用触发器撤销栈。"), std::move(done));
            return;
        }
        auto request = expanded;
        request.remove("project_identity"); request.remove("expected_revision");
        const bool dryRun = request.value("dry_run").toBool(false);
        request.remove("dry_run");
        const auto snap = CaptureReadSnapshot();
        if (!snap.document || !snap.catalog) {
            releaseBusy();
            FinishAsyncTool(call, Mcp::Failure("LIVE_EDITOR_TRIGGERS_UNAVAILABLE", "当前地图未加载完整的触发器和 UI 定义。"), std::move(done));
            return;
        }
        const auto references = project_.CaptureTriggerMapObjectReferences();
        const auto objectsHolder = references.Succeeded() && references.value && !(*references.value)->References().empty()
            ? *references.value : std::shared_ptr<const Trigger::MapObjectReferenceSnapshot>{};
        const auto diffObjectsHolder = references.Succeeded() && references.value
            ? *references.value : std::shared_ptr<const Trigger::MapObjectReferenceSnapshot>{};
        const auto codeCheckSnap = BatchHasRemovalOps(request) ? project_.CaptureCodeCheckSnapshot() : nullptr;
        const auto batchCache = batchRemovalCache_;
        const auto uiRoot = uiRoot_;
        const auto configSha = configSha_;
        const auto catalogSha = project_.uiCatalog_->Sha256();
        const auto catalogLayers = project_.uiCatalog_->Layers();
        const int copiedStackIndex = project_.triggerUndoStack_->index();
        const auto copiedRevision = project_.editRevision_.Revision();
        const auto copiedGeneration = generation_;
        const TriggerDocument* copiedDocPtr = project_.triggerDocument_.get();
        const Trigger::UiCatalog* copiedCatPtr = project_.uiCatalog_.get();
        PinAsyncSnapshot(call, copiedRevision);
        Trigger::TriggerGraphEditLimits codeLimits;
        QtProject::AddProjectCodeContext(project_, codeLimits);
        const auto keepAlive = owner_.impl_;
        const auto alive = alive_;
        QObject* const target = &owner_;

        struct EditWorkOutput {
            QJsonObject failure;
            Result<Trigger::TriggerGraphEditReceipt> edited;
            QJsonObject changes;
            QJsonArray diffs;
            std::optional<TriggerDocument> beforeCopy;
            std::optional<TriggerDocument> afterCopy;
            std::optional<TriggerDocument> preparedFirst;
            std::optional<Trigger::TriggerGraphReplayIdentity> afterIdentity;
            bool afterIdentityFailed = false;
        };

        LaunchWorker([this, keepAlive, alive, target, call, request = std::move(request), dryRun, snap,
                      referencesSucceeded = references.Succeeded(), refDiagnostics = references.diagnostics,
                      objectsHolder, diffObjectsHolder, codeCheckSnap, batchCache, limits = std::move(codeLimits),
                      uiRoot, configSha, catalogSha, catalogLayers,
                      copiedStackIndex, copiedRevision, copiedGeneration, copiedDocPtr, copiedCatPtr,
                      done = std::move(done)]() mutable {
            auto output = std::make_shared<EditWorkOutput>();
            try {
                const auto uiCheck = VerifyUiSourcesOnDisk(uiRoot, configSha, catalogSha, catalogLayers);
                if (!uiCheck.value("ok").toBool()) {
                    output->failure = uiCheck;
                } else {
                    const auto decoded = Mcp::DecodeGraphBatch(request);
                    if (!decoded.Succeeded()) {
                        output->failure = Mcp::Failure(decoded);
                    } else if (!decoded.value->expected.mapObjectReferencesSha256.empty() && !referencesSucceeded) {
                        Status fail; fail.diagnostics = refDiagnostics;
                        output->failure = Mcp::Failure(fail);
                    } else {
                        if (codeCheckSnap) {
                            limits.removalPreprocessProvider = Services::MakeProjectRemovalPreprocessProvider(codeCheckSnap);
                            limits.batchRemovalPreprocessProvider = Services::MakeProjectBatchRemovalPreprocessProvider(codeCheckSnap, batchCache);
                        }
                        TriggerDocument candidate(*snap.document);
                        output->edited = Trigger::ApplyOwnedTriggerGraphEditBatch(candidate, *snap.catalog, *decoded.value, limits, objectsHolder.get());
                        if (!output->edited.Succeeded()) {
                            output->failure = Mcp::Failure(output->edited);
                        } else {
                            output->changes = BuildChangesPayload(*snap.document, candidate);
                            if (dryRun) {
                                output->diffs = TriggerDiffRows(Trigger::DiffTriggerTexts(
                                    *snap.document, candidate, *snap.catalog, 256U * 1024U, diffObjectsHolder.get()));
                            } else if (output->edited.value->before.currentWtgSha256 != output->edited.value->after.currentWtgSha256
                                || output->edited.value->before.currentWctSha256 != output->edited.value->after.currentWctSha256) {
                                auto captured = Trigger::CaptureTriggerGraphReplayIdentity(candidate, *snap.catalog);
                                if (!captured.Succeeded()) {
                                    output->afterIdentityFailed = true;
                                } else {
                                    output->afterIdentity = std::move(*captured.value);
                                    output->beforeCopy.emplace(*snap.document);
                                    output->preparedFirst.emplace(candidate);
                                    output->afterCopy = std::move(candidate);
                                }
                            }
                        }
                    }
                }
            } catch (const std::exception& failure) {
                output->failure = Mcp::Failure("LIVE_EDITOR_EXCEPTION", failure.what());
            } catch (...) {
                output->failure = Mcp::Failure("LIVE_EDITOR_EXCEPTION", "后台触发器编辑出现未知异常。");
            }
            if (!alive->load(std::memory_order_acquire)) return;
            QMetaObject::invokeMethod(target, [this, keepAlive, alive, call, dryRun, output,
                                               copiedStackIndex, copiedRevision, copiedGeneration, copiedDocPtr, copiedCatPtr,
                                               done = std::move(done)]() mutable {
                (void)keepAlive;
                if (!alive->load(std::memory_order_acquire) || shuttingDown_ || !ownerHandle_) { busy_ = false; return; }
                SettleSourceSuspicion();
                QJsonObject finalResult;
                AsyncToken tokenSource = AsyncToken::Live;
                if (!output->failure.isEmpty()) {
                    finalResult = std::move(output->failure);
                } else if (!dryRun && (output->edited.value->before.currentWtgSha256 != output->edited.value->after.currentWtgSha256
                        || output->edited.value->before.currentWctSha256 != output->edited.value->after.currentWctSha256)) {
                    if (output->afterIdentityFailed || !output->afterIdentity || !output->beforeCopy || !output->afterCopy) {
                        finalResult = Mcp::Failure("TRIGGER_GRAPH_REPLAY_CAPTURE_FAILED",
                            "无法为修改后的触发器生成撤销用的整图身份（不能序列化或超出身份预算）；未发布、未添加撤销命令。");
                    } else if (project_.savingMap_ || !project_.triggerUndoStack_
                        || project_.triggerDocument_.get() != copiedDocPtr || project_.uiCatalog_.get() != copiedCatPtr
                        || project_.editRevision_.Generation() != copiedGeneration
                        || project_.editRevision_.Revision() != copiedRevision
                        || project_.triggerUndoStack_->index() != copiedStackIndex
                        || project_.sourceChangeSuspected_ || project_.sourceChangeConfirmed_) {
                        finalResult = Mcp::Failure("TRIGGER_GRAPH_UNDO_SOURCE_STALE",
                            "来源通知、会话或函数目录已变化；未发布旧事务、未添加撤销命令。");
                    } else {
                        auto command = std::make_unique<QtProject::TriggerGraphSnapshotUndoCommand>(
                            project_, std::move(*output->beforeCopy), std::move(*output->afterCopy),
                            QObject::tr("AI 编辑触发器"), nullptr,
                            std::move(output->afterIdentity), std::move(output->preparedFirst));
                        command->KeepOriginals(*output->edited.value);
                        TrustFreshBeforeIfTracked(*command, copiedStackIndex, copiedRevision);
                        if (command->IdentityCaptureFailed()) {
                            finalResult = Mcp::Failure("TRIGGER_GRAPH_REPLAY_CAPTURE_FAILED",
                                "无法为修改后的触发器生成撤销用的整图身份（不能序列化或超出身份预算）；未发布、未添加撤销命令。");
                        } else if (!command->Ready()) {
                            finalResult = Mcp::Failure("TRIGGER_GRAPH_UNDO_SOURCE_STALE",
                                "来源通知、会话或函数目录已变化；未发布旧事务、未添加撤销命令。");
                        } else {
                            const auto published = command->FirstPublication();
                            project_.triggerUndoStack_->push(command.release());
                            if (!*published) {
                                finalResult = Mcp::Failure("TRIGGER_GRAPH_PUBLISH_FAILED", "完整事务未能发布；未返回成功编辑回执。");
                            } else {
                                SeedBindingCache(output->edited.value->after);
                                finalResult = BuildEditSuccessJson(*output->edited.value, output->edited.diagnostics,
                                    false, false, {}, output->changes);
                            }
                        }
                    }
                } else {
                    // 预演或没有改动：回执描述快照时刻的图，身份、修订和令牌都取快照时刻的值。
                    finalResult = BuildEditSuccessJson(*output->edited.value, output->edited.diagnostics,
                        dryRun, false, {}, output->changes, output->diffs);
                    ApplySnapshotIdentity(finalResult, call);
                    tokenSource = AsyncToken::Snapshot;
                }
                busy_ = false;
                FinishAsyncTool(call, std::move(finalResult), std::move(done), tokenSource);
            }, Qt::QueuedConnection);
        });
    }

    void InvokeBatchDeleteAsync(const QString& name, const QJsonObject& arguments, std::function<void(QJsonObject)> done) {
        const auto meta = toolMeta_.value(name);
        AsyncCallContext call{QUuid::createUuid().toString(QUuid::WithoutBraces), name, meta.title, meta.maxResponseBytes, {}};
        call.timer.start();
        call.argumentNames = arguments.keys();
        const auto owner = ownerHandle_;
        emit owner->Activity(QJsonObject{{"type", "tool_start"}, {"id", call.id}, {"tool_name", call.name}, {"title", call.title}});
        if (!owner || shuttingDown_) return;
        auto expanded = arguments;
        if (meta.tokenable) {
            const auto rejected = ExpandBindingToken(name, expanded, meta.withBinding, meta.tokenFields);
            if (!rejected.isEmpty()) { FinishAsyncTool(call, rejected, std::move(done)); return; }
        }
        if (Busy()) {
            FinishAsyncTool(call, Mcp::Failure("LIVE_EDITOR_BUSY", "地图保存或另一个写命令正在执行。"), std::move(done));
            return;
        }
        busy_ = true;
        auto releaseBusy = [this]() { busy_ = false; };
        if (beforeWrite_ && !beforeWrite_()) {
            releaseBusy();
            FinishAsyncTool(call, Mcp::Failure("LIVE_EDITOR_DRAFT_REJECTED", "当前界面草稿未能提交；地图未修改。"), std::move(done));
            return;
        }
        const auto check = CheckContext(expanded, true, false);
        if (!check.value("ok").toBool()) { releaseBusy(); FinishAsyncTool(call, check, std::move(done)); return; }
        {
            RunLog::SlowScope slowSources("Agent 写入：核对地图来源");
            const auto sources = project_.CheckProjectSources();
            if (!sources.Succeeded()) { releaseBusy(); FinishAsyncTool(call, Mcp::Failure(sources), std::move(done)); return; }
        }
        if (!project_.triggerUndoStack_) {
            releaseBusy();
            FinishAsyncTool(call, Mcp::Failure("LIVE_EDITOR_UNDO_UNAVAILABLE", "当前工程没有共用触发器撤销栈。"), std::move(done));
            return;
        }
        auto request = expanded;
        request.remove("project_identity"); request.remove("expected_revision");
        if (request.contains("dry_run") && !request.value("dry_run").isBool()) {
            releaseBusy();
            FinishAsyncTool(call, Mcp::Failure("TRIGGER_REMOVE_BATCH_ARGUMENT", "dry_run 必须是布尔值。"), std::move(done));
            return;
        }
        const bool dryRun = request.value("dry_run").toBool(false);
        const auto snap = CaptureReadSnapshot();
        if (!snap.document || !snap.catalog) {
            releaseBusy();
            FinishAsyncTool(call, Mcp::Failure("LIVE_EDITOR_TRIGGERS_UNAVAILABLE", "当前地图未加载完整的触发器和 UI 定义。"), std::move(done));
            return;
        }
        const auto references = project_.CaptureTriggerMapObjectReferences();
        const auto objectsHolder = references.Succeeded() && references.value && !(*references.value)->References().empty()
            ? *references.value : std::shared_ptr<const Trigger::MapObjectReferenceSnapshot>{};
        const auto precomputedBinding = CurrentBinding();
        const auto codeCheckSnap = project_.CaptureCodeCheckSnapshot();
        const auto batchCache = batchRemovalCache_;
        const auto uiRoot = uiRoot_;
        const auto configSha = configSha_;
        const auto catalogSha = project_.uiCatalog_->Sha256();
        const auto catalogLayers = project_.uiCatalog_->Layers();
        const int copiedStackIndex = project_.triggerUndoStack_->index();
        const auto copiedRevision = project_.editRevision_.Revision();
        const auto copiedGeneration = generation_;
        const TriggerDocument* copiedDocPtr = project_.triggerDocument_.get();
        const Trigger::UiCatalog* copiedCatPtr = project_.uiCatalog_.get();
        PinAsyncSnapshot(call, copiedRevision);
        const auto keepAlive = owner_.impl_;
        const auto alive = alive_;
        QObject* const target = &owner_;

        struct DeleteWorkOutput {
            QJsonObject failure;
            Result<Mcp::BatchDeleteTriggerPlan> plan;
            Result<Trigger::TriggerGraphEditReceipt> edited;
            QJsonObject changes;
            std::optional<TriggerDocument> beforeCopy;
            std::optional<TriggerDocument> afterCopy;
            std::optional<TriggerDocument> preparedFirst;
            std::optional<Trigger::TriggerGraphReplayIdentity> afterIdentity;
            bool afterIdentityFailed = false;
        };

        LaunchWorker([this, keepAlive, alive, target, call, request = std::move(request), dryRun, snap,
                      objectsHolder, precomputedBinding, codeCheckSnap, batchCache,
                      uiRoot, configSha, catalogSha, catalogLayers,
                      copiedStackIndex, copiedRevision, copiedGeneration, copiedDocPtr, copiedCatPtr,
                      done = std::move(done)]() mutable {
            auto output = std::make_shared<DeleteWorkOutput>();
            try {
                const auto uiCheck = VerifyUiSourcesOnDisk(uiRoot, configSha, catalogSha, catalogLayers);
                if (!uiCheck.value("ok").toBool()) {
                    output->failure = uiCheck;
                } else {
                    const auto* bindingPtr = precomputedBinding ? &*precomputedBinding : nullptr;
                    output->plan = Mcp::BuildTriggerBatchDeletePlan(*snap.document, *snap.catalog, objectsHolder.get(), request, bindingPtr);
                    if (!output->plan.Succeeded()) {
                        output->failure = Mcp::Failure(output->plan);
                    } else {
                        Trigger::TriggerGraphEditLimits limits;
                        if (codeCheckSnap) {
                            limits.removalPreprocessProvider = Services::MakeProjectRemovalPreprocessProvider(codeCheckSnap);
                            limits.batchRemovalPreprocessProvider = Services::MakeProjectBatchRemovalPreprocessProvider(codeCheckSnap, batchCache);
                        }
                        TriggerDocument candidate(*snap.document);
                        output->edited = Trigger::ApplyOwnedTriggerGraphEditBatch(candidate, *snap.catalog, output->plan.value->batch, limits, objectsHolder.get());
                        if (!output->edited.Succeeded()) {
                            output->failure = Mcp::Failure(output->edited);
                        } else {
                            output->changes = BuildChangesPayload(*snap.document, candidate);
                            if (!dryRun && (output->edited.value->before.currentWtgSha256 != output->edited.value->after.currentWtgSha256
                                || output->edited.value->before.currentWctSha256 != output->edited.value->after.currentWctSha256)) {
                                auto captured = Trigger::CaptureTriggerGraphReplayIdentity(candidate, *snap.catalog);
                                if (!captured.Succeeded()) {
                                    output->afterIdentityFailed = true;
                                } else {
                                    output->afterIdentity = std::move(*captured.value);
                                    output->beforeCopy.emplace(*snap.document);
                                    output->preparedFirst.emplace(candidate);
                                    output->afterCopy = std::move(candidate);
                                }
                            }
                        }
                    }
                }
            } catch (const std::exception& failure) {
                output->failure = Mcp::Failure("LIVE_EDITOR_EXCEPTION", failure.what());
            } catch (...) {
                output->failure = Mcp::Failure("LIVE_EDITOR_EXCEPTION", "后台批量删除触发器出现未知异常。");
            }
            if (!alive->load(std::memory_order_acquire)) return;
            QMetaObject::invokeMethod(target, [this, keepAlive, alive, call, dryRun, output,
                                               copiedStackIndex, copiedRevision, copiedGeneration, copiedDocPtr, copiedCatPtr,
                                               done = std::move(done)]() mutable {
                (void)keepAlive;
                if (!alive->load(std::memory_order_acquire) || shuttingDown_ || !ownerHandle_) { busy_ = false; return; }
                SettleSourceSuspicion();
                QJsonObject finalResult;
                AsyncToken tokenSource = AsyncToken::Live;
                if (!output->failure.isEmpty()) {
                    finalResult = std::move(output->failure);
                } else if (!dryRun && (output->edited.value->before.currentWtgSha256 != output->edited.value->after.currentWtgSha256
                        || output->edited.value->before.currentWctSha256 != output->edited.value->after.currentWctSha256)) {
                    if (output->afterIdentityFailed || !output->afterIdentity || !output->beforeCopy || !output->afterCopy) {
                        finalResult = Mcp::Failure("TRIGGER_GRAPH_REPLAY_CAPTURE_FAILED",
                            "无法为修改后的触发器生成撤销用的整图身份（不能序列化或超出身份预算）；未发布、未添加撤销命令。");
                    } else if (project_.savingMap_ || !project_.triggerUndoStack_
                        || project_.triggerDocument_.get() != copiedDocPtr || project_.uiCatalog_.get() != copiedCatPtr
                        || project_.editRevision_.Generation() != copiedGeneration
                        || project_.editRevision_.Revision() != copiedRevision
                        || project_.triggerUndoStack_->index() != copiedStackIndex
                        || project_.sourceChangeSuspected_ || project_.sourceChangeConfirmed_) {
                        finalResult = Mcp::Failure("TRIGGER_GRAPH_UNDO_SOURCE_STALE",
                            "来源通知、会话或函数目录已变化；未发布旧事务、未添加撤销命令。");
                    } else {
                        const auto& plan = *output->plan.value;
                        QString undoLabel;
                        if (!plan.triggerIds.empty() && !plan.categoryIds.empty()) {
                            undoLabel = QObject::tr("AI 批量删除 %1 个触发器、%2 个分类").arg(plan.triggerIds.size()).arg(plan.categoryIds.size());
                        } else if (!plan.triggerIds.empty()) {
                            undoLabel = QObject::tr("AI 批量删除 %1 个触发器").arg(plan.triggerIds.size());
                        } else {
                            undoLabel = QObject::tr("AI 批量删除 %1 个分类").arg(plan.categoryIds.size());
                        }
                        auto command = std::make_unique<QtProject::TriggerGraphSnapshotUndoCommand>(
                            project_, std::move(*output->beforeCopy), std::move(*output->afterCopy),
                            undoLabel, nullptr, std::move(output->afterIdentity), std::move(output->preparedFirst));
                        TrustFreshBeforeIfTracked(*command, copiedStackIndex, copiedRevision);
                        if (command->IdentityCaptureFailed()) {
                            finalResult = Mcp::Failure("TRIGGER_GRAPH_REPLAY_CAPTURE_FAILED",
                                "无法为修改后的触发器生成撤销用的整图身份（不能序列化或超出身份预算）；未发布、未添加撤销命令。");
                        } else if (!command->Ready()) {
                            finalResult = Mcp::Failure("TRIGGER_GRAPH_UNDO_SOURCE_STALE",
                                "来源通知、会话或函数目录已变化；未发布旧事务、未添加撤销命令。");
                        } else {
                            const auto published = command->FirstPublication();
                            project_.triggerUndoStack_->push(command.release());
                            if (!*published) {
                                finalResult = Mcp::Failure("TRIGGER_GRAPH_PUBLISH_FAILED", "完整事务未能发布；未返回成功编辑回执。");
                            } else {
                                SeedBindingCache(output->edited.value->after);
                                finalResult = BuildBatchDeleteSuccessJson(plan, *output->edited.value, output->edited.diagnostics,
                                    false, output->changes);
                            }
                        }
                    }
                } else {
                    // 预演或没有改动：回执描述快照时刻的图，身份、修订和令牌都取快照时刻的值。
                    finalResult = BuildBatchDeleteSuccessJson(*output->plan.value, *output->edited.value, output->edited.diagnostics,
                        dryRun, output->changes);
                    ApplySnapshotIdentity(finalResult, call);
                    tokenSource = AsyncToken::Snapshot;
                }
                busy_ = false;
                FinishAsyncTool(call, std::move(finalResult), std::move(done), tokenSource);
            }, Qt::QueuedConnection);
        });
    }

    void InvokeCheckTriggersAsync(const QString& name, const QJsonObject& arguments, std::function<void(QJsonObject)> done) {
        const auto meta = toolMeta_.value(name);
        AsyncCallContext call{QUuid::createUuid().toString(QUuid::WithoutBraces), name, meta.title, meta.maxResponseBytes, {}};
        call.timer.start();
        call.argumentNames = arguments.keys();
        const auto owner = ownerHandle_;
        emit owner->Activity(QJsonObject{{"type", "tool_start"}, {"id", call.id}, {"tool_name", call.name}, {"title", call.title}});
        if (!owner || shuttingDown_) return;
        auto expanded = arguments;
        if (meta.tokenable) {
            const auto rejected = ExpandBindingToken(name, expanded, meta.withBinding, meta.tokenFields);
            if (!rejected.isEmpty()) { FinishAsyncTool(call, rejected, std::move(done)); return; }
        }
        const auto action = expanded.value("action").toString(QStringLiteral("submit"));
        if (action == QStringLiteral("status") || action == QStringLiteral("cancel")) {
            const auto check = CheckContext(expanded, true, false);
            if (!check.value("ok").toBool()) { FinishAsyncTool(call, check, std::move(done)); return; }
            const auto requestId = expanded.value("request_id").toString().toStdString();
            const int waitMs = action == QStringLiteral("status") ? expanded.value("wait_ms").toInt(0) : 0;
            StartAsyncCheckWait(requestId, waitMs, [this, call, expanded, done = std::move(done)]() mutable {
                const auto snapshot = project_.CaptureCodeCheckSnapshot();
                auto report = codeChecks_.Report(expanded, snapshot ? snapshot->binding : std::string{});
                FinishAsyncTool(call, std::move(report), std::move(done));
            });
            return;
        }
        if (action != QStringLiteral("submit")) {
            FinishAsyncTool(call, Mcp::Failure("TRIGGER_CHECK_ACTION_INVALID", "action 须为 submit、status 或 cancel。"), std::move(done));
            return;
        }
        if (Busy()) {
            FinishAsyncTool(call, Mcp::Failure("LIVE_EDITOR_BUSY", "地图保存或另一个写命令正在执行。"), std::move(done));
            return;
        }
        const auto check = CheckContext(expanded, true, false);
        if (!check.value("ok").toBool()) { FinishAsyncTool(call, check, std::move(done)); return; }
        const bool withEdits = expanded.contains("operations");
        auto enqueueAndMaybeWait = [this, call, expanded, withEdits](std::shared_ptr<const TriggerDocument> document,
                                                                     std::function<void(QJsonObject)> doneCb) mutable {
            const auto snapshot = project_.CaptureCodeCheckSnapshot();
            if (!snapshot || !snapshot->catalog) {
                FinishAsyncTool(call, Mcp::Failure("TRIGGER_CHECK_CONTEXT_UNAVAILABLE", "当前地图没有可冻结的检查来源。"), std::move(doneCb));
                return;
            }
            const auto generation = codeChecks_.ReserveGeneration();
            if (!generation.Succeeded() || !generation.value) {
                FinishAsyncTool(call, Mcp::Failure(generation), std::move(doneCb));
                return;
            }
            Mcp::CodeCheckToolWork work{snapshot->binding, "T/whole-map",
                [snapshot, cache = project_.SharedCodeCheckCache(), document = std::move(document), id = *generation.value](std::stop_token cancel) {
                    return Services::CheckProjectTriggers(snapshot, *cache, document, id, cancel);
                }};
            auto queued = codeChecks_.Enqueue(std::move(work), *generation.value);
            if (!queued.value("ok").toBool()) {
                FinishAsyncTool(call, std::move(queued), std::move(doneCb));
                return;
            }
            const QString candidateLabel = withEdits ? QStringLiteral("operations-applied-privately") : QStringLiteral("current-document");
            queued.insert("candidate", candidateLabel);
            queued.insert("published", false);
            const auto requestId = queued.value("request_id").toString();
            const int waitMs = expanded.value("wait_ms").toInt(0);
            if (waitMs <= 0) {
                FinishAsyncTool(call, std::move(queued), std::move(doneCb));
                return;
            }
            StartAsyncCheckWait(requestId.toStdString(), waitMs,
                [this, call, expanded, requestId, candidateLabel, binding = snapshot->binding, doneCb = std::move(doneCb)]() mutable {
                    QJsonObject status{{"action", "status"}, {"request_id", requestId}};
                    for (const auto* key : {"offset", "limit"}) if (expanded.contains(key)) status.insert(key, expanded.value(key));
                    auto report = codeChecks_.Report(status, binding);
                    report.insert("candidate", candidateLabel);
                    report.insert("published", false);
                    FinishAsyncTool(call, std::move(report), std::move(doneCb));
                });
        };
        const auto snap = CaptureReadSnapshot();
        if (!snap.document || !snap.catalog) {
            FinishAsyncTool(call, Mcp::Failure("LIVE_EDITOR_TRIGGERS_UNAVAILABLE", "当前地图未加载完整的触发器和 UI 定义。"), std::move(done));
            return;
        }
        if (!withEdits) {
            enqueueAndMaybeWait(snap.document, std::move(done));
            return;
        }
        QJsonObject request;
        for (const auto* key : {"expected", "operations", "schema_version", "allow_new_code"})
            if (expanded.contains(key)) request.insert(key, expanded.value(key));
        const auto references = project_.CaptureTriggerMapObjectReferences();
        const auto objectsHolder = references.Succeeded() && references.value && !(*references.value)->References().empty()
            ? *references.value : std::shared_ptr<const Trigger::MapObjectReferenceSnapshot>{};
        const auto codeCheckSnap = BatchHasRemovalOps(request) ? project_.CaptureCodeCheckSnapshot() : nullptr;
        Trigger::TriggerGraphEditLimits codeLimits;
        QtProject::AddProjectCodeContext(project_, codeLimits);
        const auto keepAlive = owner_.impl_;
        const auto alive = alive_;
        QObject* const target = &owner_;
        busy_ = true;
        LaunchWorker([this, keepAlive, alive, target, call, request = std::move(request), snap, objectsHolder, codeCheckSnap,
                      limits = std::move(codeLimits),
                      enqueueAndMaybeWait = std::move(enqueueAndMaybeWait), done = std::move(done)]() mutable {
            QJsonObject failure;
            std::shared_ptr<const TriggerDocument> candidateDoc;
            try {
                const auto decoded = Mcp::DecodeGraphBatch(request);
                if (!decoded.Succeeded()) {
                    failure = Mcp::Failure(decoded);
                } else {
                    if (codeCheckSnap) limits.removalPreprocessProvider = Services::MakeProjectRemovalPreprocessProvider(codeCheckSnap);
                    TriggerDocument candidate(*snap.document);
                    const auto edited = Trigger::ApplyOwnedTriggerGraphEditBatch(candidate, *snap.catalog, *decoded.value, limits, objectsHolder.get());
                    if (!edited.Succeeded()) failure = Mcp::Failure(edited);
                    else candidateDoc = std::make_shared<const TriggerDocument>(std::move(candidate));
                }
            } catch (const std::exception& error) {
                failure = Mcp::Failure("LIVE_EDITOR_EXCEPTION", error.what());
            } catch (...) {
                failure = Mcp::Failure("LIVE_EDITOR_EXCEPTION", "后台准备触发器检查候选出现未知异常。");
            }
            if (!alive->load(std::memory_order_acquire)) return;
            QMetaObject::invokeMethod(target, [this, keepAlive, alive, call, failure = std::move(failure),
                                               candidateDoc = std::move(candidateDoc),
                                               enqueueAndMaybeWait = std::move(enqueueAndMaybeWait),
                                               done = std::move(done)]() mutable {
                (void)keepAlive;
                busy_ = false;
                if (!alive->load(std::memory_order_acquire) || shuttingDown_ || !ownerHandle_) return;
                if (!failure.isEmpty()) {
                    FinishAsyncTool(call, std::move(failure), std::move(done));
                    return;
                }
                enqueueAndMaybeWait(std::move(candidateDoc), std::move(done));
            }, Qt::QueuedConnection);
        });
    }

    QJsonObject Query(const QJsonObject& arguments) {
        if (Busy()) return Mcp::Failure("LIVE_EDITOR_BUSY", "地图写任务正在执行；稍后重新查询。");
        const auto check = CheckContext(arguments, true, false);
        if (!check.value("ok").toBool()) return check;
        auto request = arguments;
        request.remove("project_identity"); request.remove("expected_revision");
        const auto references = project_.CaptureTriggerMapObjectReferences();
        if (request.value("table") == QStringLiteral("map_objects") && !references.Succeeded()) return Mcp::Failure(references);
        const auto* objects = references.Succeeded() && references.value && !(*references.value)->References().empty()
            ? references.value->get() : nullptr;
        Trigger::TriggerGraphEditLimits limits;
        if (request.value("table") == QStringLiteral("remove_audit"))
            limits.removalPreprocessProvider = Services::MakeProjectRemovalPreprocessProvider(project_.CaptureCodeCheckSnapshot());
        if (request.value("table") == QStringLiteral("batch_remove_audit"))
            limits.batchRemovalPreprocessProvider = Services::MakeProjectBatchRemovalPreprocessProvider(
                project_.CaptureCodeCheckSnapshot(), batchRemovalCache_);
        QtProject::AddProjectCodeContext(project_, limits);
        const auto precomputedBinding = CurrentBinding();
        const auto* bindingPtr = precomputedBinding ? &*precomputedBinding : nullptr;
        auto result = Mcp::QueryGraphDocument(*project_.triggerDocument_, *project_.uiCatalog_, objects, request,
            [this](std::string_view raw, std::string_view type) { return ResolveProjectName(project_, raw, type); }, limits, bindingPtr);
        result.insert("project_identity", projectIdentity_);
        result.insert("revision", QString::number(project_.editRevision_.Revision()));
        result.insert("document_generation", QString::number(generation_));
        result.insert("content_scope", "gui-visible-document");
        Mcp::InsertMapObjectReferenceDiagnostics(result, references.diagnostics);
        return result;
    }

    // preview 非空时只在私有副本上应用并把结果交给调用方，不发布、不进撤销栈。
    Result<Trigger::TriggerGraphEditReceipt> ApplyGraphBatch(const Trigger::TriggerGraphEditBatch& batch,
        const Mcp::VariablePrepublishValidator& prepublish = {}, QJsonObject* changesResult = nullptr,
        TriggerDocument* preview = nullptr, const QString& undoLabel = {}) {
        using Receipt = Trigger::TriggerGraphEditReceipt;
        if (!project_.triggerUndoStack_)
            return Result<Receipt>::Failure("QtApp.Live", "LIVE_EDITOR_UNDO_UNAVAILABLE", "当前工程没有共用触发器撤销栈。");
        const auto references = project_.CaptureTriggerMapObjectReferences();
        if (!batch.expected.mapObjectReferencesSha256.empty() && !references.Succeeded()) {
            Result<Receipt> failure; failure.diagnostics = references.diagnostics; return failure;
        }
        const auto* objects = references.Succeeded() && references.value && !(*references.value)->References().empty()
            ? references.value->get() : nullptr;
        const int copiedStackIndex = project_.triggerUndoStack_->index();
        const auto copiedRevision = project_.editRevision_.Revision();
        // dry_run（preview != nullptr）不会改写原文档，直接借用原文档作 before，只复制一份 candidate。
        std::optional<TriggerDocument> ownedBefore;
        if (!preview) ownedBefore.emplace(*project_.triggerDocument_);
        const TriggerDocument& before = preview ? *project_.triggerDocument_ : *ownedBefore;
        TriggerDocument candidate(before);
        // 删除声明与 remove_audit / batch_remove_audit 查询用同一预处理覆盖，查询给出的确认才能在这里提交。
        Trigger::TriggerGraphEditLimits limits;
        limits.removalPreprocessProvider = QtProject::LazyRemovalPreprocessProvider(project_);
        limits.batchRemovalPreprocessProvider = QtProject::LazyBatchRemovalPreprocessProvider(project_, batchRemovalCache_);
        QtProject::AddProjectCodeContext(project_, limits);
        auto edited = Trigger::ApplyOwnedTriggerGraphEditBatch(candidate, *project_.uiCatalog_, batch, limits, objects);
        if (!edited.Succeeded()) return edited;
        const QJsonObject payload = BuildChangesPayload(before, candidate);
        if (prepublish) {
            const auto checked = prepublish(before, candidate, *edited.value, payload);
            if (!checked.Succeeded()) {
                Result<Receipt> failure; failure.diagnostics = checked.diagnostics; return failure;
            }
        }
        if (preview) {
            *preview = std::move(candidate);
            if (changesResult) *changesResult = payload;
            return edited;
        }
        if (edited.value->before.currentWtgSha256 != edited.value->after.currentWtgSha256 ||
            edited.value->before.currentWctSha256 != edited.value->after.currentWctSha256) {
            auto command = std::make_unique<QtProject::TriggerGraphSnapshotUndoCommand>(
                project_, std::move(*ownedBefore), std::move(candidate),
                undoLabel.isEmpty() ? QObject::tr("AI 编辑触发器") : undoLabel);
            command->KeepOriginals(*edited.value);
            if (!prepublish) command->TrustFreshBefore(copiedStackIndex, copiedRevision);
            if (command->IdentityCaptureFailed()) return Result<Receipt>::Failure("QtApp.Live", "TRIGGER_GRAPH_REPLAY_CAPTURE_FAILED",
                "无法为修改后的触发器生成撤销用的整图身份（不能序列化或超出身份预算）；未发布、未添加撤销命令。");
            if (!command->Ready()) return Result<Receipt>::Failure("QtApp.Live", "TRIGGER_GRAPH_UNDO_SOURCE_STALE",
                "来源通知、会话或函数目录已变化；未发布旧事务、未添加撤销命令。");
            const auto published = command->FirstPublication();
            project_.triggerUndoStack_->push(command.release());
            if (!*published) return Result<Receipt>::Failure("QtApp.Live", "TRIGGER_GRAPH_PUBLISH_FAILED",
                "完整事务未能发布；未返回成功编辑回执。");
            SeedBindingCache(edited.value->after);
        }
        if (changesResult) *changesResult = payload;
        return edited;
    }

    QJsonObject Edit(const QJsonObject& arguments) {
        return Write(arguments, true, [&] {
            auto request = arguments;
            request.remove("project_identity"); request.remove("expected_revision");
            const bool dryRun = request.value("dry_run").toBool(false);
            request.remove("dry_run");
            const bool codeIdentity = Mcp::HasCodeIdentityOperation(request);
            if (codeIdentity && !arguments.value("dry_run").isBool()) return Mcp::Failure("TRIGGER_CODE_REQUEST_INVALID", "代码身份编辑必须显式提供dry_run布尔值。");
            Services::TriggerCodeIdentitySummary summary;
            std::optional<Services::PreparedTriggerCodeIdentityEdit> codePrepared;
            Result<Trigger::TriggerGraphEditBatch> decoded;
            if (codeIdentity) {
                auto context = QtProject::CaptureProjectTriggerCodeIdentityContext(project_); if (!context.Succeeded()) return Mcp::Failure(context);
                decoded = Mcp::DecodeCodeIdentityGraphBatch(request, *context.value, dryRun, &summary, &codePrepared);
            } else decoded = Mcp::DecodeGraphBatch(request);
            if (!decoded.Succeeded()) return Mcp::Failure(decoded);
            QJsonObject changes;
            TriggerDocument preview;
            Result<Trigger::TriggerGraphEditReceipt> edited;
            if (codeIdentity && !dryRun) {
                std::vector<Trigger::GraphEditOperation> suffix(decoded.value->operations.begin() + 1, decoded.value->operations.end());
                edited = QtProject::ApplyProjectTriggerCodeIdentity(project_, *codePrepared, QObject::tr("修改自定义触发器身份"),
                    std::move(suffix), decoded.value->allowNewCode);
            } else edited = ApplyGraphBatch(*decoded.value, {}, &changes, dryRun ? &preview : nullptr);
            if (!edited.Succeeded()) return Mcp::Failure(edited);
            QJsonArray diffs;
            if (dryRun) {
                const auto diffObjects = project_.CaptureTriggerMapObjectReferences();
                const auto* objects = diffObjects.Succeeded() && diffObjects.value ? diffObjects.value->get() : nullptr;
                diffs = TriggerDiffRows(Trigger::DiffTriggerTexts(*project_.triggerDocument_, preview, *project_.uiCatalog_, 256U * 1024U, objects));
            }
            return BuildEditSuccessJson(*edited.value, edited.diagnostics, dryRun, codeIdentity, summary, changes, diffs);
        });
    }

    QJsonObject BatchDeleteTriggers(const QJsonObject& arguments) {
        return Write(arguments, true, [&] {
            auto request = arguments;
            request.remove("project_identity"); request.remove("expected_revision");
            if (request.contains("dry_run") && !request.value("dry_run").isBool())
                return Mcp::Failure("TRIGGER_REMOVE_BATCH_ARGUMENT", "dry_run 必须是布尔值。");
            const bool dryRun = request.value("dry_run").toBool(false);
            const auto references = project_.CaptureTriggerMapObjectReferences();
            const auto* objects = references.Succeeded() && references.value && !(*references.value)->References().empty()
                ? references.value->get() : nullptr;
            const auto precomputedBinding = CurrentBinding();
            const auto* bindingPtr = precomputedBinding ? &*precomputedBinding : nullptr;
            const auto plan = Mcp::BuildTriggerBatchDeletePlan(*project_.triggerDocument_, *project_.uiCatalog_, objects, request, bindingPtr);
            if (!plan.Succeeded()) return Mcp::Failure(plan);
            QString undoLabel;
            if (!plan.value->triggerIds.empty() && !plan.value->categoryIds.empty()) {
                undoLabel = QObject::tr("AI 批量删除 %1 个触发器、%2 个分类")
                    .arg(plan.value->triggerIds.size()).arg(plan.value->categoryIds.size());
            } else if (!plan.value->triggerIds.empty()) {
                undoLabel = QObject::tr("AI 批量删除 %1 个触发器").arg(plan.value->triggerIds.size());
            } else {
                undoLabel = QObject::tr("AI 批量删除 %1 个分类").arg(plan.value->categoryIds.size());
            }
            QJsonObject changes;
            TriggerDocument preview;
            const auto edited = ApplyGraphBatch(plan.value->batch, {}, &changes, dryRun ? &preview : nullptr, undoLabel);
            if (!edited.Succeeded()) return Mcp::Failure(edited);
            return BuildBatchDeleteSuccessJson(*plan.value, *edited.value, edited.diagnostics, dryRun, changes);
        });
    }

    // 触发器整图检查：把（可选的）图编辑批次应用到当前文档的私有副本，不发布、不进撤销栈；
    // 后台按保存链生成整图并检查，报错附紧凑 T 行列。status 可带 wait_ms 在编辑器线程上等待结果。
    QJsonObject CheckTriggers(const QJsonObject& arguments) {
        const auto action = arguments.value("action").toString(QStringLiteral("submit"));
        if (action == QStringLiteral("status") || action == QStringLiteral("cancel")) {
            const auto check = CheckContext(arguments, true, false);
            if (!check.value("ok").toBool()) return check;
            const auto requestId = arguments.value("request_id").toString().toStdString();
            WaitForCheck(requestId, arguments.value("wait_ms").toInt(0));
            return codeChecks_.Report(arguments, project_.CaptureCodeCheckSnapshot()->binding);
        }
        if (action != QStringLiteral("submit")) return Mcp::Failure("TRIGGER_CHECK_ACTION_INVALID", "action 须为 submit、status 或 cancel。");
        if (Busy()) return Mcp::Failure("LIVE_EDITOR_BUSY", "地图保存或另一个写命令正在执行。");
        const auto check = CheckContext(arguments, true, false);
        if (!check.value("ok").toBool()) return check;
        TriggerDocument candidate(*project_.triggerDocument_);
        const bool withEdits = arguments.contains("operations");
        if (withEdits) {
            QJsonObject request;
            for (const auto* key : {"expected", "operations", "schema_version", "allow_new_code"})
                if (arguments.contains(key)) request.insert(key, arguments.value(key));
            Result<Trigger::TriggerGraphEditBatch> decoded;
            if (Mcp::HasCodeIdentityOperation(request)) {
                auto context = QtProject::CaptureProjectTriggerCodeIdentityContext(project_); if (!context.Succeeded()) return Mcp::Failure(context);
                decoded = Mcp::DecodeCodeIdentityGraphBatch(request, *context.value, true);
            } else decoded = Mcp::DecodeGraphBatch(request);
            if (!decoded.Succeeded()) return Mcp::Failure(decoded);
            const auto references = project_.CaptureTriggerMapObjectReferences();
            const auto* objects = references.Succeeded() && references.value && !(*references.value)->References().empty()
                ? references.value->get() : nullptr;
            Trigger::TriggerGraphEditLimits limits;
            limits.removalPreprocessProvider = QtProject::LazyRemovalPreprocessProvider(project_);
            QtProject::AddProjectCodeContext(project_, limits);
            const auto edited = Trigger::ApplyOwnedTriggerGraphEditBatch(candidate, *project_.uiCatalog_, *decoded.value, limits, objects);
            if (!edited.Succeeded()) return Mcp::Failure(edited);
        }
        const auto snapshot = project_.CaptureCodeCheckSnapshot();
        if (!snapshot || !snapshot->catalog) return Mcp::Failure("TRIGGER_CHECK_CONTEXT_UNAVAILABLE", "当前地图没有可冻结的检查来源。");
        const auto generation = codeChecks_.ReserveGeneration();
        if (!generation.Succeeded() || !generation.value) return Mcp::Failure(generation);
        auto document = std::make_shared<const TriggerDocument>(std::move(candidate));
        Mcp::CodeCheckToolWork work{snapshot->binding, "T/whole-map",
            [snapshot, cache = project_.SharedCodeCheckCache(), document, id = *generation.value](std::stop_token cancel) {
                return Services::CheckProjectTriggers(snapshot, *cache, document, id, cancel);
            }};
        auto queued = codeChecks_.Enqueue(std::move(work), *generation.value);
        if (!queued.value("ok").toBool()) return queued;
        queued.insert("candidate", withEdits ? "operations-applied-privately" : "current-document");
        queued.insert("published", false);
        const auto requestId = queued.value("request_id").toString();
        const auto wait = arguments.value("wait_ms").toInt(0);
        if (wait <= 0) return queued;
        WaitForCheck(requestId.toStdString(), wait);
        QJsonObject status{{"action", "status"}, {"request_id", requestId}};
        for (const auto* key : {"offset", "limit"}) if (arguments.contains(key)) status.insert(key, arguments.value(key));
        auto report = codeChecks_.Report(status, snapshot->binding);
        report.insert("candidate", queued.value("candidate"));
        report.insert("published", false);
        return report;
    }

    // 在编辑器线程上等待后台检查（最多 60 秒）；只处理非用户输入事件，不能嵌套等待。
    void WaitForCheck(const std::string& requestId, int milliseconds) {
        if (milliseconds <= 0 || waitingForCheck_) return;
        QScopedValueRollback<bool> waiting(waitingForCheck_, true);
        QElapsedTimer timer; timer.start();
        const auto limit = std::min(milliseconds, 60000);
        while (codeChecks_.Pending(requestId) && timer.elapsed() < limit)
            QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents, 50);
    }

    QJsonObject VariableTool(const QString& name, const QJsonObject& arguments, bool write) {
        const auto invoke = [&] {
            Mcp::VariableToolHost host;
            host.identity = [this] { return State(); };
            host.context = [this, write]() -> Result<Mcp::VariableToolContext> {
                Mcp::VariableToolContext context;
                context.document = project_.triggerDocument_.get();
                context.catalog = project_.uiCatalog_.get();
                const auto references = project_.CaptureTriggerMapObjectReferences();
                // 与原 Query/ApplyGraphBatch 使用同一 binding 输入；空资格目录也有 SHA，
                // 但 GUI 原图命令不传空目录，不能由 facade 单独把它算入预期身份。
                if (references.Succeeded() && references.value && !(*references.value)->References().empty())
                    context.mapObjects = *references.value;
                context.precomputedBinding = CurrentBinding();
                if (!write) context.nameResolver = [this](std::string_view raw, std::string_view type) {
                    return ResolveProjectName(project_, raw, type);
                };
                return Result<Mcp::VariableToolContext>::Success(std::move(context));
            };
            host.apply = [this, name](const Trigger::TriggerGraphEditBatch& batch, const Mcp::VariablePrepublishValidator& guard) {
                const QString label = name == QStringLiteral("variables_batch_delete")
                    ? QObject::tr("AI 批量删除变量") : QString{};
                return ApplyGraphBatch(batch, guard, nullptr, nullptr, label);
            };
            return Mcp::InvokeVariableTool(name, arguments, host);
        };
        if (write) return Write(arguments, true, invoke);
        if (Busy()) return Mcp::Failure("LIVE_EDITOR_BUSY", "地图写任务正在执行；稍后重新查询。");
        SyncIdentity();
        if (!project_.editTrackingReady_ || project_.editTrackingFailed_ ||
            (!project_.archiveSession_ && !project_.directorySnapshot_))
            return Mcp::Failure("LIVE_EDITOR_NOT_READY", "活动地图缺少可信来源快照或编辑修订。");
        if (!project_.triggerDocument_ || !project_.uiCatalog_)
            return Mcp::Failure("LIVE_EDITOR_TRIGGERS_UNAVAILABLE", "当前地图未加载完整的触发器和 UI 定义。");
        return invoke();
    }

    Result<Mcp::MapDataToolContext> VisibleMapDataContext() {
        if (!project_.mapDocument_ || !project_.mapEdits_)
            return Result<Mcp::MapDataToolContext>::Failure("QtApp.Live", "LIVE_EDITOR_MAP_DATA_UNAVAILABLE",
                "当前地图没有共用地图文档和原编辑会话。");
        auto visible = MapData::ProjectMapData(*project_.mapDocument_, *project_.mapEdits_);
        if (!visible.Succeeded()) return {{}, visible.diagnostics};
        Mcp::MapDataToolContext context;
        context.original = std::make_shared<const MapDocument>(*project_.mapDocument_);
        context.document = std::make_shared<const MapDocument>(std::move(*visible.value));
        const auto identity = State();
        context.binding = {projectIdentity_.toStdString(), generation_, project_.editRevision_.Revision(),
            identity.value("source_sha256").toString().toStdString()};
        context.hasOpaqueArchiveMembers = project_.archiveSession_ && project_.archiveSession_->HasOpaqueMembers();
        context.includesUnsavedUiRevision = project_.mapEdits_->IsDirty();
        return Result<Mcp::MapDataToolContext>::Success(std::move(context));
    }

    // 现在不能搜索的原因；可以搜索时为空。
    QJsonObject ProjectSearchRefusal(bool& sourceChecked) {
        if (!projectSearchRevision_ || !projectSearchQuery_)
            return Mcp::Failure("PROJECT_SEARCH_HOST_UNAVAILABLE", "没有绑定活动窗口的共用全局搜索查询。");
        if (Busy()) return Mcp::Failure("LIVE_EDITOR_BUSY", "地图写任务正在执行。");
        if (project_.sourceChangeSuspected_ || project_.sourceChangeConfirmed_) {
            // 文件监视只给出“可能变化”；与界面“检查来源”共用同一只读核对，通过即清除提示继续搜索。
            const auto sources = project_.CheckProjectSources();
            if (!sources.Succeeded()) {
                auto status = sources;
                status.diagnostics.insert(status.diagnostics.begin(), Diagnostic{DiagnosticSeverity::Error, "MCP",
                    "PROJECT_SEARCH_SOURCE_CHANGED", "来源核对未通过：地图、工作区或工程文件与打开时不一致；需作者确认或重新打开后再搜索。",
                    std::nullopt});
                return Mcp::Failure(status);
            }
            sourceChecked = true;
        }
        return {};
    }

    // 翻页接着上一次那份内容查，不用重新整理：别人一直在改时也翻得下去。
    bool ContinuesProjectSearch(const QJsonObject& arguments) const {
        const auto cursor = arguments.value("page").toObject().value("cursor").toObject().value("context_revision").toString();
        return !cursor.isEmpty() && cursor.toStdString() == projectSearchRevision_();
    }

    QJsonObject ProjectSearchTool(const QString& name, const QJsonObject& arguments) {
        bool sourceChecked = false;
        if (auto refused = ProjectSearchRefusal(sourceChecked); !refused.isEmpty()) return refused;
        if (!projectSearchPrepare_ || ContinuesProjectSearch(arguments)) return ProjectSearchResult(name, arguments, sourceChecked);
        if (waitingForSearch_) return Mcp::Failure("LIVE_EDITOR_BUSY", "上一次搜索还在整理内容；稍后重新搜索。");
        const auto keepAlive = owner_.impl_;
        const auto token = projectSearchToken_;
        const auto prepare = projectSearchPrepare_;
        auto prepared = std::make_shared<std::optional<Status>>();
        {
            // 在编辑器线程上等内容整理好（最多 60 秒）；不处理用户输入，别人的联机修改照常进来。
            QScopedValueRollback<bool> waiting(waitingForSearch_, true);
            QEventLoop loop;
            const QPointer<QEventLoop> running(&loop);
            prepare([prepared, running](const Status& status) { *prepared = status; if (running) running->quit(); });
            if (!*prepared) {
                QTimer::singleShot(60000, &loop, &QEventLoop::quit);
                QObject::connect(&owner_, &QObject::destroyed, &loop, &QEventLoop::quit);
                loop.exec(QEventLoop::ExcludeUserInputEvents);
            }
        }
        if (!ownerHandle_ || projectSearchToken_ != token) return Mcp::Failure("PROJECT_SEARCH_HOST_CHANGED", "搜索期间宿主或接口已变化。");
        if (!*prepared) return Mcp::Failure("PROJECT_SEARCH_PREPARING", "搜索内容 60 秒还没有整理好；稍后重新搜索。");
        if (!(*prepared)->Succeeded()) return Mcp::Failure(**prepared);
        return ProjectSearchResult(name, arguments, sourceChecked);
    }

    QJsonObject ObjectTool(const QString& name, const QJsonObject& arguments, bool write,
        std::optional<ObjectDeletionRequest>* needsAuthor = nullptr) {
        const auto invoke = [&] { return InvokeLiveObjectTool(project_, name, arguments, State(), needsAuthor); };
        if (write) return Write(arguments, false, invoke, false, true);
        if (Busy()) return Mcp::Failure("LIVE_EDITOR_BUSY", "当前地图正在执行写任务。");
        SyncIdentity();
        if (!project_.editTrackingReady_ || project_.editTrackingFailed_ ||
            (!project_.archiveSession_ && !project_.directorySnapshot_))
            return Mcp::Failure("LIVE_EDITOR_NOT_READY", "活动地图缺少可信来源快照或编辑修订。");
        return invoke();
    }

    // 删自定义物体要作者点头：引用和同步调用一样查，只差作者时去问，作者答了这次调用才完。等的时候不占着写入口。
    void InvokeDeleteAsync(const QString& name, const QJsonObject& arguments, std::function<void(QJsonObject)> done) {
        const auto meta = toolMeta_.value(name);
        AsyncCallContext call{QUuid::createUuid().toString(QUuid::WithoutBraces), name, meta.title, meta.maxResponseBytes, {}};
        call.timer.start();
        call.argumentNames = arguments.keys();
        const auto owner = ownerHandle_;
        emit owner->Activity(QJsonObject{{"type", "tool_start"}, {"id", call.id}, {"tool_name", call.name}, {"title", call.title}});
        if (!owner || shuttingDown_) return;
        auto expanded = arguments;
        if (const auto rejected = ExpandBindingToken(name, expanded, meta.withBinding, meta.tokenFields); !rejected.isEmpty()) {
            FinishAsyncTool(call, rejected, std::move(done));
            return;
        }
        std::optional<ObjectDeletionRequest> request;
        auto refused = ObjectTool(name, expanded, true, &request);
        if (!request) { FinishAsyncTool(call, std::move(refused), std::move(done)); return; }
        // 删掉以后就读不到了，先记下是哪几个。已经不在的物体不带 object_id，改动行上就没有跳不过去的“转到”。
        QJsonArray deleted, items;
        for (const auto& row : request->assessments) {
            const auto id = QString::fromStdString(row.subject.rawcode);
            const auto label = ResolveProjectObjectPresentation(project_, row.subject).name;
            const auto* document = project_.objectDocuments_[static_cast<std::size_t>(row.subject.type)].get();
            const auto* record = document ? document->FindObject(row.subject) : nullptr;
            deleted.append(id);
            items.append(QJsonObject{{"kind", "object"}, {"object_id", ""}, {"object_kind", arguments.value("kind")},
                {"title", label.isEmpty() ? id : label}, {"target", id}, {"before", QJsonObject{{"id", id}, {"name", label},
                    {"parent_id", QString::fromStdString(record ? record->parentRawcode.value_or(std::string{}) : std::string{})}}},
                {"after", QJsonValue(QJsonValue::Null)}});
        }
        const auto asked = project_.editRevision_.Revision();
        PinAsyncSnapshot(call, asked);
        const auto ask = askDeletion_;
        ask(std::move(*request), [this, alive = alive_, call, asked, refused, deleted, items, kind = arguments.value("kind"),
                done = std::move(done)](const Status& answer) {
            if (!alive->load(std::memory_order_acquire) || shuttingDown_ || !ownerHandle_) return;
            QJsonObject result;
            auto tokenSource = AsyncToken::Live;
            if (answer.Succeeded()) {
                SyncIdentity();
                result = {{"ok", true}, {"kind", kind}, {"deleted", deleted}, {"changed", true}, {"saved", false},
                    {"changes", QJsonObject{{"objects", deleted.size()}, {"items", items}}}, {"project_identity", projectIdentity_},
                    {"revision", QString::number(project_.editRevision_.Revision())}};
                // 等的时候作者也可能在改，助手没看过：只多了删除这一步才给现在的令牌，不然照问的时候给，再写之前得重新读。
                if (projectIdentity_ != call.snapshotIdentity || project_.editRevision_.Revision() != asked + 1) {
                    ApplySnapshotIdentity(result, call);
                    tokenSource = AsyncToken::Snapshot;
                }
            } else {
                result = Mcp::Failure(answer);
                for (const auto* key : {"reference_audit", "reference_audits"})
                    if (refused.contains(QLatin1String(key))) result.insert(QLatin1String(key), refused.value(QLatin1String(key)));
            }
            FinishAsyncTool(call, std::move(result), done, tokenSource);
        });
    }

    void InvokeSearchAsync(const QString& name, const QJsonObject& arguments, std::function<void(QJsonObject)> done) {
        const auto meta = toolMeta_.value(name);
        AsyncCallContext call{QUuid::createUuid().toString(QUuid::WithoutBraces), name, meta.title, meta.maxResponseBytes, {}};
        call.timer.start();
        call.argumentNames = arguments.keys();
        const auto owner = ownerHandle_;
        emit owner->Activity(QJsonObject{{"type", "tool_start"}, {"id", call.id}, {"tool_name", call.name}, {"title", call.title}});
        if (!owner || shuttingDown_) return;
        bool sourceChecked = false;
        if (auto refused = ProjectSearchRefusal(sourceChecked); !refused.isEmpty()) { FinishAsyncTool(call, std::move(refused), std::move(done)); return; }
        if (ContinuesProjectSearch(arguments)) { FinishAsyncTool(call, ProjectSearchResult(name, arguments, sourceChecked), std::move(done)); return; }
        const auto prepare = projectSearchPrepare_;
        prepare([this, keepAlive = owner_.impl_, alive = alive_, call, name, arguments, sourceChecked, token = projectSearchToken_,
                    done = std::move(done)](const Status& status) {
            (void)keepAlive;
            if (!alive->load(std::memory_order_acquire) || shuttingDown_ || !ownerHandle_) return;
            FinishAsyncTool(call, !status.Succeeded() ? Mcp::Failure(status)
                : projectSearchToken_ != token ? Mcp::Failure("PROJECT_SEARCH_HOST_CHANGED", "搜索期间宿主或接口已变化。")
                : ProjectSearchResult(name, arguments, sourceChecked), done);
        });
    }

    QJsonObject ProjectSearchResult(const QString& name, const QJsonObject& arguments, bool sourceChecked) {
        const auto owner = ownerHandle_;
        const auto token = projectSearchToken_;
        const auto currentCallback = projectSearchCurrent_;
        const auto revisionCallback = projectSearchRevision_;
        const auto queryCallback = projectSearchQuery_;
        const auto valid = [this, owner, token] { return owner && projectSearchToken_ == token; };
        Mcp::ProjectSearchToolHost host;
        host.identity = [this, valid, revisionCallback] {
            if (!valid()) return QJsonObject{};
            auto identity = State();
            const auto revision = revisionCallback();
            if (!valid()) return QJsonObject{};
            identity.insert("context_revision", QString::fromStdString(revision));
            return identity;
        };
        host.query = [valid, queryCallback](std::string_view revision, std::string_view query,
            const Services::ProjectSearchOptions& options, std::size_t pageLimit,
            const Services::ProjectSearchCursor* cursor) {
            using Page = Result<Services::ProjectSearchPage>;
            if (!valid()) return Page::Failure("QtApp.Live", "PROJECT_SEARCH_HOST_CHANGED", "搜索宿主或接口已变化。");
            auto page = queryCallback(revision, query, options, pageLimit, cursor);
            if (!valid()) return Page::Failure("QtApp.Live", "PROJECT_SEARCH_HOST_CHANGED", "搜索期间宿主或接口已变化。");
            return page;
        };
        auto result = Mcp::InvokeProjectSearchTool(name, arguments, host);
        if (!valid()) return Mcp::Failure("PROJECT_SEARCH_HOST_CHANGED", "搜索期间宿主或接口已变化。");
        result.insert("scope", "gui-live-document"); result.insert("source_checked", sourceChecked);
        result.insert("content_current", !currentCallback || currentCallback());
        return result;
    }

    QJsonObject ImportTool(const QString& name, const QJsonObject& arguments) {
        if (Busy()) return Mcp::Failure("LIVE_EDITOR_BUSY", "地图写任务正在执行。");
        SyncIdentity();
        if (!project_.editTrackingReady_ || project_.editTrackingFailed_ ||
            (!project_.archiveSession_ && !project_.directorySnapshot_))
            return Mcp::Failure("LIVE_EDITOR_NOT_READY", "活动地图缺少可信来源快照或编辑修订。");
        Mcp::ImportToolHost host;
        host.identity = [this] { return State(); };
        host.context = [this]() -> Result<std::shared_ptr<const Services::ImportInventorySnapshot>> {
            const auto identity = State();
            const auto revision = identity.value("revision").toString().toStdString();
            Services::ImportInventoryBinding binding{projectIdentity_.toStdString(), generation_, revision,
                identity.value("source_sha256").toString().toStdString(), revision, "gui-current-path-overlay"};
            Services::ImportInventoryOverlay overlay;
            overlay.includesUnsavedChanges = project_.HasPendingAssetEdits();
            for (const auto& edit : project_.assetEdits_)
                overlay.pathEdits.push_back({edit.from.toStdString(), edit.to.toStdString()});
            for (const auto& pending : project_.pendingImports_) {
                std::optional<std::uint64_t> size;
                if (pending.size >= 0) size = static_cast<std::uint64_t>(pending.size);
                overlay.pending.push_back({pending.archivePath.toStdString(), size});
            }
            if (project_.archiveSession_)
                return Services::CaptureImportInventory(*project_.archiveSession_, std::move(binding), std::move(overlay));
            return Services::CaptureImportInventory(*project_.directorySnapshot_, std::move(binding), std::move(overlay));
        };
        return Mcp::InvokeImportTool(name, arguments, host);
    }

    QJsonObject MapDataTool(const QString& name, const QJsonObject& arguments, bool write) {
        const auto invoke = [&] {
            Mcp::MapDataToolHost host;
            host.identity = [this] { return State(); };
            host.context = [this] { return VisibleMapDataContext(); };
            host.apply = [this](const MapData::PreparedMapDataFields& plan,
                const Mcp::MapDataPrepublishValidator& validate) -> Result<MapData::MapDataEditSession::EditReceipt> {
                using Receipt = MapData::MapDataEditSession::EditReceipt;
                if (!project_.mapEdits_ || !project_.mapDataUndoStack_)
                    return Result<Receipt>::Failure("QtApp.Live", "LIVE_EDITOR_UNDO_UNAVAILABLE",
                        "当前地图没有共用地图数据撤销栈。");
                const auto applied = project_.mapEdits_->ApplyPreparedFields(plan,
                    [&](const auto& before, const auto& after, const auto& receipt) {
                        return validate ? validate(before, after, receipt, {}) : Status::Ok();
                    });
                if (!applied.Succeeded()) return {{}, applied.diagnostics};
                const auto receipt = project_.mapEdits_->LastEdit();
                QtProject::PushMapDataEdit(project_, QObject::tr("AI 修改地图字段"), "MCP 修改原生地图字段");
                (void)project_.ObserveMapDataEdit("MCP 修改原生地图字段");
                emit project_.MapDocumentChanged();
                return Result<Receipt>::Success(receipt);
            };
            return Mcp::InvokeMapDataTool(name, arguments, host);
        };
        if (write) return Write(arguments, false, invoke);
        if (Busy()) return Mcp::Failure("LIVE_EDITOR_BUSY", "地图写任务正在执行。");
        auto bound = arguments;
        if (!bound.contains("project_identity") && !bound.contains("expected_revision")) {
            const auto identity = State();
            bound.insert("project_identity", identity.value("project_identity"));
            bound.insert("expected_revision", identity.value("revision"));
        }
        const auto checked = CheckContext(bound, false, true);
        if (!checked.value("ok").toBool()) return checked;
        return invoke();
    }

    QJsonObject CustomSettingsTool(const QString& name, const QJsonObject& arguments, bool write) {
        const auto invoke = [&] {
            Mcp::MapCustomSettingsToolHost host;
            host.identity = [this] { auto identity = State(); identity.insert("dirty", project_.HasUnsavedMapChanges()); return identity; };
            host.context = [this] { return VisibleMapDataContext(); };
            host.validation = [this] { return QtProject::CaptureProjectMapCustomSettingsValidation(project_); };
            host.apply = [this](const Services::PreparedMapCustomSettingsEdit& plan, const Services::MapCustomSettingsValidation& validation,
                const Mcp::MapDataPrepublishValidator& validate) {
                return QtProject::ApplyProjectMapCustomSettings(project_, plan, validation, QObject::tr("AI 修改地图科技"), "MCP 修改地图科技设置",
                    [&](const auto& before, const auto& after, const auto& receipt) { return validate ? validate(before, after, receipt, {}) : Status::Ok(); });
            };
            return Mcp::InvokeMapCustomSettingsTool(name, arguments, host);
        };
        if (write) return Write(arguments, false, invoke);
        if (Busy()) return Mcp::Failure("LIVE_EDITOR_BUSY", "地图写任务正在执行。");
        const auto checked = CheckContext(arguments, false, true); if (!checked.value("ok").toBool()) return checked;
        return invoke();
    }

    QJsonObject PlacementTool(const QString& name, const QJsonObject& arguments) {
        const auto invoke = [&] {
            Mcp::PlacementToolHost host;
            host.identity = [this] { return State(); };
            host.context = [this] { return VisibleMapDataContext(); };
            host.objectContext = MakeLiveObjectContextProvider(project_, State());
            const auto ground = std::make_shared<Services::PlacementGround>([this](std::uint8_t tileset) {
                using Rules = MapData::TerrainPathingResources;
                constexpr std::size_t budget = 64u * 1024u * 1024u;
                if (project_.archiveSession_) return Rules::CaptureHeightRules(*project_.archiveSession_, tileset, project_.war3GameRoot_, budget);
                if (project_.directorySnapshot_) return Rules::CaptureHeightRules(project_.directorySnapshot_->Snapshot(), tileset, project_.war3GameRoot_, budget);
                return Result<Rules>::Failure("QtApp.Live", "TERRAIN_HEIGHT_RULE_UNAVAILABLE", "没有打开的地图来源。");
            });
            host.terrainPoint = [this, ground](const MapData::TerrainStrokePoint& point) -> Result<MapData::TerrainPointSample> {
                if (!project_.mapEdits_) return Result<MapData::TerrainPointSample>::Failure("QtApp.Live",
                    "ENTITY_CREATE_HOST_UNAVAILABLE", "当前地图没有可用的地形会话。");
                return ground->Sample(*project_.mapEdits_, point);
            };
            host.apply = [this](const MapData::PreparedMapDataPlacement& plan,
                const Mcp::PlacementPrepublishValidator& validate) -> Result<MapData::MapDataEditSession::EditReceipt> {
                using Receipt = MapData::MapDataEditSession::EditReceipt;
                if (!project_.mapEdits_ || !project_.mapDataUndoStack_)
                    return Result<Receipt>::Failure("QtApp.Live", "LIVE_EDITOR_UNDO_UNAVAILABLE",
                        "当前地图没有共用地图数据撤销栈。");
                const auto applied = project_.mapEdits_->ApplyPreparedPlacement(plan,
                    [&](const auto& before, const auto& after, const auto& receipt) {
                        return validate ? validate(before, after, receipt, {}) : Status::Ok();
                    });
                if (!applied.Succeeded()) return {{}, applied.diagnostics};
                const auto receipt = project_.mapEdits_->LastEdit();
                QtProject::PushMapDataEdit(project_, QObject::tr("AI 修改预放实体"), "MCP 共用预放实体命令");
                (void)project_.ObserveMapDataEdit("MCP 共用预放实体命令");
                emit project_.MapDocumentChanged();
                return Result<Receipt>::Success(receipt);
            };
            return Mcp::InvokePlacementTool(name, arguments, host);
        };
        if (arguments.contains("dry_run") && !arguments.value("dry_run").isBool())
            return Mcp::Failure("ENTITY_ARGUMENT_TYPE", "dry_run 须为布尔值。");
        if (!arguments.value("dry_run").toBool()) return Write(arguments, false, invoke);
        // 预览只读当前已提交到工程的 UI 状态，不能因提交草稿而改变修订或撤销历史。
        if (Busy()) return Mcp::Failure("LIVE_EDITOR_BUSY", "地图写任务正在执行。");
        const auto checked = CheckContext(arguments, false, true);
        if (!checked.value("ok").toBool()) return checked;
        return invoke();
    }

    QJsonObject AuxiliaryTool(const QString& name, const QJsonObject& arguments) {
        if (arguments.contains("dry_run") && !arguments.value("dry_run").isBool())
            return Mcp::Failure("AUX_ARGUMENT_TYPE", "dry_run 须为布尔值。");
        const auto invoke = [&] {
            return InvokeLiveAuxiliaryTool(project_, name, arguments, [this] { return State(); },
                [this] { return VisibleMapDataContext(); });
        };
        if (!arguments.value("dry_run").toBool()) return Write(arguments, false, invoke);
        // 与实际命令使用同一来源检查；预览不提交 UI 草稿或取得写租约。
        if (Busy()) return Mcp::Failure("LIVE_EDITOR_BUSY", "地图写任务正在执行。");
        const auto checked = CheckContext(arguments, false, true);
        if (!checked.value("ok").toBool()) return checked;
        return invoke();
    }

    QJsonObject TerrainTool(const QString& name, const QJsonObject& arguments, bool write) {
        const auto context = [this, write, &arguments]() -> Result<Mcp::TerrainEditToolContext> {
            if (!project_.mapEdits_ || !project_.mapEdits_->Terrain())
                return Result<Mcp::TerrainEditToolContext>::Failure("QtApp.Live", "LIVE_EDITOR_TERRAIN_UNAVAILABLE",
                    "当前地图没有可读取的原地形会话。");
            const auto brush = arguments.value("brush").toObject().value("kind").toString();
            if (write && (project_.mapEdits_->HasRealtimePathingView() || brush == "shallow_water"
                || brush == "deep_water" || brush == "cliff_level" || brush == "blight"
                || brush == "corner_ramp" || brush == "straight_ramp")) {
                const auto realtime = project_.ConfigureRealtimeTerrainPathing();
                if (!realtime.Succeeded()) return {{}, realtime.diagnostics};
            }
            const auto identity = State();
            return Result<Mcp::TerrainEditToolContext>::Success({project_.mapEdits_.get(),
                {projectIdentity_.toStdString(), generation_, project_.editRevision_.Revision(),
                    identity.value("source_sha256").toString().toStdString()}, false, project_.mapEdits_->IsDirty()});
        };
        const auto invoke = [&] {
            Mcp::TerrainEditToolHost host;
            std::shared_ptr<const QtProject::TerrainWaterEditCapture> waterCapture;
            std::shared_ptr<const MapData::MapDataEditSession> realtimeFrozen;
            std::shared_ptr<const MapArchiveSession> realtimeReadSource;
            std::size_t realtimeCopied = 0;
            std::shared_ptr<const LiveBoundsPreparation> boundsCapture;
            std::shared_ptr<const QtProject::TerrainResizeEditCapture> resizeCapture;
            bool boundsPublishing = false;
            bool resizePublishing = false;
            const QPointer<EditorProject> boundsProject(&project_);
            QScopedValueRollback<bool> boundsLease(busy_, busy_ || write || name == QStringLiteral("edit_terrain_bounds")
                || name == QStringLiteral("edit_terrain_resize") || name == QStringLiteral("edit_terrain_texture_slot"));
            std::unique_ptr<QObject> terrainCommit;
            if (write) terrainCommit = project_.BeginPendingTerrainCommit();
            const auto prepareReadSource = [&](const MapData::MapDataEditSession& current) -> Status {
                if (realtimeFrozen || !current.HasTerrainPathing()) return Status::Ok();
                auto frozen = current.FreezeForSave(64u * 1024u * 1024u, &realtimeCopied);
                if (!frozen.Succeeded() || !frozen.value) return {std::move(frozen.diagnostics)};
                realtimeFrozen = std::move(*frozen.value);
                auto captured = RunLiveBoundsWorker<Result<std::shared_ptr<const MapArchiveSession>>>([frozen = realtimeFrozen] {
                    QtCommon::DiagnosticTimingScope timing("terrain-live-source-lease");
                    return Services::TerrainPathingSave::CaptureRealtimeReadSource(*frozen);
                });
                if (!captured.Succeeded() || !captured.value) return {std::move(captured.diagnostics)};
                for (const auto& diagnostic : captured.diagnostics)
                    if (diagnostic.code == "TERRAIN_READ_SOURCE_PROOF_STATUS")
                        QtCommon::DiagnosticTimingEvent("terrain-live-source-proof/" + diagnostic.message);
                realtimeReadSource = std::move(*captured.value);
                return Status::Ok();
            };
            const auto loadWater = [&](const Mcp::TerrainEditToolContext& current,
                std::shared_ptr<const QtProject::TerrainWaterEditRequest> request) -> Result<QtProject::TerrainWaterEditCapture> {
                const auto prepared = prepareReadSource(*current.session);
                if (!prepared.Succeeded()) return {{}, prepared.diagnostics};
                return RunLiveBoundsWorker<Result<QtProject::TerrainWaterEditCapture>>(
                    [request = std::move(request), source = realtimeReadSource] {
                        QtCommon::DiagnosticTimingScope timing("terrain-live-water-load");
                        return QtProject::LoadTerrainWaterEditResources(request, {}, source);
                    });
            };
            host.identity = [this] { return State(); };
            host.context = context;
            host.prepareTextureSlot = [this, &waterCapture, boundsProject](const Mcp::TerrainEditToolContext& current,
                const Services::TerrainEditBinding& binding, const Services::TerrainTextureSlotCommand& command)
                -> Result<Services::PreparedTerrainEdit> {
                if (!boundsProject || !ownerHandle_ || project_.mapEdits_.get() != current.session)
                    return Result<Services::PreparedTerrainEdit>::Failure("QtApp.Live", "TERRAIN_EDIT_STALE", "活动贴图槽会话已变化。");
                auto request = QtProject::CaptureTerrainWaterEditRequest(project_, true);
                if (!request.Succeeded()) return {{}, std::move(request.diagnostics)};
                auto frozen = project_.mapEdits_->FreezeForTerrainTextureSlot(64u * 1024u * 1024u);
                if (!frozen.Succeeded()) return {{}, std::move(frozen.diagnostics)};
                const auto owned = std::make_shared<const QtProject::TerrainWaterEditRequest>(std::move(*request.value));
                auto captured = RunLiveBoundsWorker<Result<QtProject::TerrainTextureSlotEditCapture>>([owned,
                    frozen = std::move(*frozen.value), binding, command] {
                    return QtProject::PrepareTerrainTextureSlotEditCapture(owned, frozen, binding, command);
                });
                if (!captured.Succeeded()) return {{}, std::move(captured.diagnostics)};
                if (boundsProject && ownerHandle_) SettleSourceSuspicion();
                const auto mismatch = !boundsProject || !ownerHandle_ ? "owner" : QtProject::TerrainWaterEditRequestMismatch(project_, *owned, true);
                if (*mismatch)
                    return Result<Services::PreparedTerrainEdit>::Failure("QtApp.Live", "TERRAIN_EDIT_STALE",
                        std::string("贴图槽后台准备期间工程或会话已变化。变化条件：") + mismatch);
                waterCapture = std::make_shared<const QtProject::TerrainWaterEditCapture>(std::move(captured.value->resources));
                return Result<Services::PreparedTerrainEdit>::Success(std::move(captured.value->prepared));
            };
            host.prepareWater = [this, &waterCapture, &loadWater](const Mcp::TerrainEditToolContext& current, const auto& binding,
                const auto& options, auto points, bool follow) -> Result<Services::PreparedTerrainEdit> {
                auto request = QtProject::CaptureTerrainWaterEditRequest(project_, options.enforceWaterLimits);
                if (!request.Succeeded() || !request.value) return {{}, request.diagnostics};
                auto loaded = loadWater(current,
                    std::make_shared<const QtProject::TerrainWaterEditRequest>(std::move(*request.value)));
                if (!loaded.Succeeded() || !loaded.value) return {{}, loaded.diagnostics};
                waterCapture = std::make_shared<const QtProject::TerrainWaterEditCapture>(std::move(*loaded.value));
                if (!TerrainRequestCurrent(*waterCapture->request, options.enforceWaterLimits))
                    return Result<Services::PreparedTerrainEdit>::Failure("QtApp.Live", "TERRAIN_EDIT_STALE", "水刷准备期间来源或会话已经变化。");
                return Services::PrepareTerrainWaterEdit(*current.session, current.document, binding,
                    waterCapture->resources, options, points, follow);
            };
            host.verifyWater = [this, &waterCapture, &realtimeReadSource, boundsProject] {
                if (!waterCapture || !TerrainRequestCurrent(*waterCapture->request,
                    waterCapture->request->enforceWaterLimits))
                    return Status::Failure("QtApp.Live", "TERRAIN_EDIT_STALE", "水刷实际来源或会话已变化。");
                const auto verified = RunLiveBoundsWorker<Status>([capture = waterCapture, source = realtimeReadSource] {
                    QtCommon::DiagnosticTimingScope timing("terrain-live-water-verify");
                    return QtProject::VerifyTerrainWaterEditResources(*capture, source);
                });
                if (!verified.Succeeded()) return verified;
                if (!boundsProject || !ownerHandle_ || !TerrainRequestCurrent(*waterCapture->request,
                    waterCapture->request->enforceWaterLimits))
                    return Status::Failure("QtApp.Live", "TERRAIN_EDIT_STALE", "地形来源后台复核期间会话已变化。");
                return Status::Ok();
            };
            host.prepareCliff = [this, &waterCapture, &loadWater](const Mcp::TerrainEditToolContext& current, const auto& binding,
                const MapData::TerrainBrush& brush, auto points, bool follow) -> Result<Services::PreparedTerrainEdit> {
                auto request = QtProject::CaptureTerrainWaterEditRequest(project_, true);
                if (!request.Succeeded() || !request.value) return {{}, request.diagnostics};
                auto loaded = loadWater(current,
                    std::make_shared<const QtProject::TerrainWaterEditRequest>(std::move(*request.value)));
                if (!loaded.Succeeded() || !loaded.value) return {{}, loaded.diagnostics};
                waterCapture = std::make_shared<const QtProject::TerrainWaterEditCapture>(std::move(*loaded.value));
                if (!TerrainRequestCurrent(*waterCapture->request))
                    return Result<Services::PreparedTerrainEdit>::Failure("QtApp.Live", "TERRAIN_EDIT_STALE", "悬崖准备期间来源或会话已经变化。");
                return Services::PrepareTerrainCliffEdit(*current.session, current.document, binding,
                    waterCapture->resources, brush, points, follow);
            };
            host.prepareCornerRamp = [this, &waterCapture, &loadWater](const Mcp::TerrainEditToolContext& current, const auto& binding,
                const MapData::TerrainBrush& brush, auto points, bool follow) -> Result<Services::PreparedTerrainEdit> {
                auto request = QtProject::CaptureTerrainWaterEditRequest(project_, true);
                if (!request.Succeeded() || !request.value) return {{}, request.diagnostics};
                auto loaded = loadWater(current,
                    std::make_shared<const QtProject::TerrainWaterEditRequest>(std::move(*request.value)));
                if (!loaded.Succeeded() || !loaded.value) return {{}, loaded.diagnostics};
                waterCapture = std::make_shared<const QtProject::TerrainWaterEditCapture>(std::move(*loaded.value));
                if (!TerrainRequestCurrent(*waterCapture->request))
                    return Result<Services::PreparedTerrainEdit>::Failure("QtApp.Live", "TERRAIN_EDIT_STALE", "角坡准备期间来源或会话已经变化。");
                return Services::PrepareTerrainCornerRampEdit(*current.session, current.document, binding,
                    waterCapture->resources, brush, points, follow);
            };
            host.prepareStraightRamp = [this, &waterCapture, &loadWater](const Mcp::TerrainEditToolContext& current, const auto& binding,
                const MapData::TerrainBrush& brush, auto points, bool follow,
                MapData::TerrainStraightRampAlgorithm algorithm) -> Result<Services::PreparedTerrainEdit> {
                auto request = QtProject::CaptureTerrainWaterEditRequest(project_, true);
                if (!request.Succeeded() || !request.value) return {{}, request.diagnostics};
                auto loaded = loadWater(current,
                    std::make_shared<const QtProject::TerrainWaterEditRequest>(std::move(*request.value)));
                if (!loaded.Succeeded() || !loaded.value) return {{}, loaded.diagnostics};
                waterCapture = std::make_shared<const QtProject::TerrainWaterEditCapture>(std::move(*loaded.value));
                if (!TerrainRequestCurrent(*waterCapture->request))
                    return Result<Services::PreparedTerrainEdit>::Failure("QtApp.Live", "TERRAIN_EDIT_STALE", "直坡准备期间来源或会话已经变化。");
                return Services::PrepareTerrainStraightRampEdit(*current.session, current.document, binding,
                    waterCapture->resources, brush, points, follow, {}, algorithm);
            };
            host.prepareBlock = [this, &waterCapture, &loadWater](const Mcp::TerrainEditToolContext& current, const auto& binding,
                const MapData::TerrainBlockPasteIntent& intent, bool follow) -> Result<Services::PreparedTerrainEdit> {
                auto request = QtProject::CaptureTerrainWaterEditRequest(project_, true);
                if (!request.Succeeded() || !request.value) return {{}, request.diagnostics};
                auto loaded = loadWater(current,
                    std::make_shared<const QtProject::TerrainWaterEditRequest>(std::move(*request.value)));
                if (!loaded.Succeeded() || !loaded.value) return {{}, loaded.diagnostics};
                waterCapture = std::make_shared<const QtProject::TerrainWaterEditCapture>(std::move(*loaded.value));
                if (!TerrainRequestCurrent(*waterCapture->request))
                    return Result<Services::PreparedTerrainEdit>::Failure("QtApp.Live", "TERRAIN_EDIT_STALE", "地形块准备期间来源或会话已经变化。");
                return Services::PrepareTerrainBlockPasteEdit(*current.session, current.document, binding,
                    waterCapture->resources, intent, follow);
            };
            host.prepareResize = [this, &resizeCapture, boundsProject](const Mcp::TerrainEditToolContext& current,
                const Services::TerrainEditBinding& binding, const MapData::TerrainResizeIntent& intent)
                -> Result<Services::PreparedTerrainResizeEdit> {
                if (!boundsProject || !ownerHandle_ || project_.mapEdits_.get() != current.session)
                    return Result<Services::PreparedTerrainResizeEdit>::Failure("QtApp.Live", "TERRAIN_EDIT_STALE", "活动尺寸会话已经变化。");
                const MapData::TerrainResizeLimits limits;
                auto request = QtProject::CaptureTerrainWaterEditRequest(project_, true, 64u * 1024u * 1024u, false);
                if (!request.Succeeded()) return {{}, std::move(request.diagnostics)};
                auto frozen = project_.mapEdits_->FreezeForSave(limits.maximumCandidateBytes);
                if (!frozen.Succeeded()) return {{}, std::move(frozen.diagnostics)};
                const auto owned = std::make_shared<const QtProject::TerrainWaterEditRequest>(std::move(*request.value));
                auto captured = RunLiveBoundsWorker<Result<QtProject::TerrainResizeEditCapture>>([owned,
                    frozen = std::move(*frozen.value), binding, intent, limits] {
                    return QtProject::PrepareTerrainResizeEditCapture(owned, frozen, binding.document, intent, {}, limits);
                });
                if (!captured.Succeeded() || !captured.value) return {{}, std::move(captured.diagnostics)};
                if (!boundsProject || !ownerHandle_ || !TerrainRequestCurrent(*owned))
                    return Result<Services::PreparedTerrainResizeEdit>::Failure("QtApp.Live", "TERRAIN_EDIT_STALE", "尺寸后台准备期间来源或会话已经变化。");
                resizeCapture = std::make_shared<const QtProject::TerrainResizeEditCapture>(std::move(*captured.value));
                if (!resizeCapture->prepared)
                    return Result<Services::PreparedTerrainResizeEdit>::Failure("QtApp.Live", "TERRAIN_RESIZE_CAPTURE_INVALID", "尺寸候选未完整准备。");
                return Result<Services::PreparedTerrainResizeEdit>::Success(*resizeCapture->prepared);
            };
            host.verifyResize = [this, &resizeCapture, &resizePublishing, boundsProject] {
                const auto capture = resizeCapture;
                const auto current = [&] { return boundsProject && ownerHandle_ && capture && !project_.savingMap_
                    && TerrainRequestCurrent(*capture->request); };
                if (!current()) return Status::Failure("QtApp.Live", "TERRAIN_EDIT_STALE", "尺寸实际来源或会话已经变化。");
                if (resizePublishing) return Status::Ok();
                const auto checked = RunLiveBoundsWorker<Status>([capture] { return QtProject::VerifyTerrainResizeEditCapture(*capture); });
                if (!checked.Succeeded()) return checked;
                return current() ? Status::Ok() : Status::Failure("QtApp.Live", "TERRAIN_EDIT_STALE", "尺寸来源复核期间活动会话已经变化。");
            };
            host.applyResize = [this, &context, &host, &resizeCapture, &resizePublishing, boundsProject](const Services::PreparedTerrainResizeEdit& plan,
                const std::function<Status(const MapData::MapDataEditSession::EditReceipt&)>& validate) -> Status {
                if (!boundsProject || !ownerHandle_ || !project_.mapEdits_ || !project_.mapDataUndoStack_ || !resizeCapture)
                    return Status::Failure("QtApp.Live", "LIVE_EDITOR_UNDO_UNAVAILABLE", "尺寸会话或共用撤销栈不可用。");
                const auto verified = host.verifyResize(); if (!verified.Succeeded()) return verified;
                const auto current = context(); if (!current.Succeeded()) return {current.diagnostics};
                QScopedValueRollback<bool> publishing(resizePublishing, true);
                const auto before = project_.mapEdits_->Revision();
                std::unique_ptr<QtProject::MapDataEditCommand> undo;
                const auto applied = Services::ApplyTerrainResizeEdit(*project_.mapEdits_, current.value->document, plan,
                    [&](const auto& receipt) {
                        if (validate) { const auto accepted = validate(receipt); if (!accepted.Succeeded()) return accepted; }
                        if (!boundsProject || !ownerHandle_ || !QtProject::TerrainWaterEditRequestCurrent(project_, *resizeCapture->request, true))
                            return Status::Failure("QtApp.Live", "TERRAIN_EDIT_STALE", "尺寸发布前活动会话已经变化。");
                        try { undo = std::make_unique<QtProject::MapDataEditCommand>(project_, receipt,
                            QObject::tr("AI 地图尺寸"), "MCP 调整地图尺寸"); }
                        catch (const std::exception&) { return Status::Failure("QtApp.Live", "LIVE_RESIZE_UNDO_FAILED", "无法准备共用撤销记录，尺寸未修改。"); }
                        return Status::Ok();
                    });
                if (!applied.Succeeded() || project_.mapEdits_->Revision() == before) return applied;
                (void)project_.ObserveMapDataEdit("MCP 调整地图尺寸"); project_.mapDataUndoStack_->push(undo.release());
                if (ownerHandle_) emit owner_.Changed(); return applied;
            };
            host.prepareBounds = [this, &boundsCapture, boundsProject](const Mcp::TerrainEditToolContext& current,
                const Services::TerrainEditBinding& binding, const MapData::TerrainBoundsEditIntent& intent)
                -> Result<Services::PreparedTerrainBoundsEdit> {
                if (!boundsProject || !ownerHandle_ || project_.mapEdits_.get() != current.session)
                    return Result<Services::PreparedTerrainBoundsEdit>::Failure("QtApp.Live", "TERRAIN_EDIT_STALE", "活动范围会话已经变化。");
                auto request = QtProject::CaptureTerrainWaterEditRequest(project_, true);
                if (!request.Succeeded()) return {{}, std::move(request.diagnostics)};
                auto frozen = request.value->structureSnapshot
                    ? Result<std::shared_ptr<const MapData::MapDataEditSession>>::Success(request.value->structureSnapshot)
                    : project_.mapEdits_->FreezeForSave(512u * 1024u * 1024u);
                if (!frozen.Succeeded()) return {{}, std::move(frozen.diagnostics)};
                const auto owned = std::make_shared<const QtProject::TerrainWaterEditRequest>(std::move(*request.value));
                auto loaded = RunLiveBoundsWorker<Result<LiveBoundsPreparation>>([owned,
                    frozen = std::move(*frozen.value), binding, intent] { return PrepareLiveBounds(owned, frozen, binding, intent); });
                if (!loaded.Succeeded()) return {{}, std::move(loaded.diagnostics)};
                if (!boundsProject || !ownerHandle_ || !TerrainRequestCurrent(*owned))
                    return Result<Services::PreparedTerrainBoundsEdit>::Failure("QtApp.Live", "TERRAIN_EDIT_STALE", "范围后台准备期间来源或会话已经变化。");
                boundsCapture = std::make_shared<const LiveBoundsPreparation>(std::move(*loaded.value));
                return Result<Services::PreparedTerrainBoundsEdit>::Success(boundsCapture->prepared);
            };
            host.verifyBounds = [this, &boundsCapture, &boundsPublishing, boundsProject] {
                const auto capture = boundsCapture;
                const auto current = [&] {
                    return boundsProject && ownerHandle_ && capture && !project_.savingMap_
                        && TerrainRequestCurrent(*capture->request);
                };
                if (!current()) return Status::Failure("QtApp.Live", "TERRAIN_EDIT_STALE", "范围实际来源或会话已经变化。");
                // 最后一次实际回读已在进入Core Apply前完成；命令栈内只同步CAS，
                // 不能让事件循环替换正在提交的unique_ptr会话。
                if (boundsPublishing) return Status::Ok();
                const auto checked = RunLiveBoundsWorker<Status>([capture] {
                    if (capture->structureResources) {
                        const auto path = VerifyLiveBoundsResources(*capture->request);
                        return path.Succeeded() ? capture->structureResources->Verify(capture->resources,
                            MapData::TerrainParsePeakBytes(capture->request->maximumBytes)) : path;
                    }
                    return VerifyLiveBoundsResources(*capture->request, &capture->resources);
                });
                if (!checked.Succeeded()) return checked;
                return current() ? Status::Ok() : Status::Failure("QtApp.Live", "TERRAIN_EDIT_STALE", "范围来源复核期间会话已经变化。");
            };
            host.applyBounds = [this, &context, &host, &boundsCapture, &boundsPublishing, boundsProject](const Services::PreparedTerrainBoundsEdit& plan,
                const std::function<Status(const MapData::MapDataEditSession::EditReceipt&)>& validate) -> Status {
                if (!boundsProject || !ownerHandle_ || !project_.mapEdits_ || !project_.mapDataUndoStack_ || !boundsCapture)
                    return Status::Failure("QtApp.Live", "LIVE_EDITOR_UNDO_UNAVAILABLE", "范围会话或共用地图撤销栈不可用。");
                const auto verified = host.verifyBounds();
                if (!verified.Succeeded()) return verified;
                const auto current = context();
                if (!current.Succeeded()) return {current.diagnostics};
                QScopedValueRollback<bool> publishing(boundsPublishing, true);
                const auto before = project_.mapEdits_->Revision();
                std::unique_ptr<QtProject::MapDataEditCommand> undo;
                const auto applied = Services::ApplyTerrainBoundsEdit(*project_.mapEdits_, current.value->document, plan,
                    [&](const auto& receipt) {
                        if (validate) {
                            const auto accepted = validate(receipt);
                            if (!accepted.Succeeded()) return accepted;
                        }
                        if (!boundsProject || !ownerHandle_ || !QtProject::TerrainWaterEditRequestCurrent(project_, *boundsCapture->request, true))
                            return Status::Failure("QtApp.Live", "TERRAIN_EDIT_STALE", "范围发布前活动会话已经变化。");
                        try { undo = std::make_unique<QtProject::MapDataEditCommand>(project_, receipt,
                            QObject::tr("AI 地图可玩范围"), "MCP 修改地图可玩范围"); }
                        catch (const std::exception&) { return Status::Failure("QtApp.Live", "LIVE_BOUNDS_UNDO_FAILED", "无法准备共用撤销记录，范围未修改。"); }
                        return Status::Ok();
                    });
                if (!applied.Succeeded() || project_.mapEdits_->Revision() == before) return applied;
                (void)project_.ObserveMapDataEdit("MCP 修改地图可玩范围");
                project_.mapDataUndoStack_->push(undo.release());
                if (ownerHandle_) emit owner_.Changed();
                return applied;
            };
            host.apply = [this, &context, &prepareReadSource, &realtimeFrozen, &realtimeReadSource, &realtimeCopied, boundsProject](const Services::PreparedTerrainEdit& plan,
                const std::function<Status(const MapData::MapDataEditSession::EditReceipt&)>& validate)
                -> Result<MapData::TerrainStrokeResult> {
                if (!project_.mapEdits_ || !project_.mapDataUndoStack_)
                    return Result<MapData::TerrainStrokeResult>::Failure("QtApp.Live", "LIVE_EDITOR_UNDO_UNAVAILABLE",
                        "当前地图没有共用地图数据撤销栈。");
                const auto current = context();
                if (!current.Succeeded()) return {{}, current.diagnostics};
                auto qualified = Result<Services::PreparedTerrainEdit>::Success(plan);
                if (Services::TerrainPathingSave::NeedsRealtimePathing(*current.value->session, plan)) {
                    const auto ready = prepareReadSource(*current.value->session);
                    if (!ready.Succeeded()) return {{}, ready.diagnostics};
                    qualified = RunLiveBoundsWorker<Result<Services::PreparedTerrainEdit>>(
                        [frozen = realtimeFrozen, plan, source = realtimeReadSource, bytes = realtimeCopied] {
                            QtCommon::DiagnosticTimingScope timing("terrain-live-native-prepare");
                            return Services::TerrainPathingSave::CompleteRealtimeTerrainEdit(*frozen, plan, source, bytes);
                        });
                    if (!qualified.Succeeded()) return {{}, std::move(qualified.diagnostics)};
                }
                if (!boundsProject || !ownerHandle_ || project_.mapEdits_.get() != current.value->session)
                    return Result<MapData::TerrainStrokeResult>::Failure("QtApp.Live", "TERRAIN_EDIT_STALE", "后台通行准备期间活动会话已变化。");
                QtCommon::DiagnosticTimingScope commitTiming("terrain-live-commit");
                const auto applied = Services::ApplyTerrainEdit(*project_.mapEdits_, current.value->document, *qualified.value, validate);
                commitTiming.Finish();
                if (!applied.Succeeded()) return applied;
                (void)project_.ObserveMapDataEdit("MCP 修改地形");
                // 原世界页监听此撤销栈的 indexChanged，按同一地形快照增量重建；不发整图重新加载信号。
                QtProject::PushMapDataEdit(project_, QObject::tr("AI 地形笔刷"), "MCP 修改地形");
                emit owner_.Changed();
                return applied;
            };
            return Mcp::InvokeTerrainEditTool(name, arguments, host);
        };
        // 预览不触发界面草稿提交；dry_run 无效时也不能先写入再由 façade 拒绝。
        const auto dryRun = arguments.value("dry_run");
        if (write && dryRun.isBool() && !dryRun.toBool()) return Write(arguments, false, invoke);
        if (Busy()) return Mcp::Failure("LIVE_EDITOR_BUSY", "地图写任务正在执行。");
        auto bound = arguments;
        if (!bound.contains("project_identity") && !bound.contains("expected_revision")) {
            const auto identity = State();
            bound.insert("project_identity", identity.value("project_identity"));
            bound.insert("expected_revision", identity.value("revision"));
        }
        const auto checked = CheckContext(bound, false, true);
        if (!checked.value("ok").toBool()) return checked;
        return invoke();
    }

    QJsonObject Save(const QJsonObject& arguments) {
        return Write(arguments, false, [&] {
            QScopedValueRollback approval(project_.LuaSaveConsent().deletionSha256, arguments.value("lua_delete_sha256").toString().toStdString());
            QScopedValueRollback prompt(project_.LuaSaveConsent().allowPrompt, false);
            const auto purpose = arguments.value("runtime_purpose").toString("normal");
            if (purpose != "normal" && purpose != "internal_validation") return Mcp::Failure("RUNTIME_SAVE_PURPOSE_INVALID", "活动保存只支持normal或internal_validation。");
            const bool validation = purpose == "internal_validation";
            if (validation ? !validationSave_ : !save_) return Mcp::Failure("LIVE_EDITOR_SAVE_UNAVAILABLE", "宿主尚未接通相应用途的原地图保存服务。");
            const bool inPlace = arguments.value("in_place").toBool(false);
            if (validation && inPlace) return Mcp::Failure("RUNTIME_INTERNAL_COPY_REQUIRED", "内部验收只允许独立新副本，不能写回地图。");
            const auto pathText = arguments.value("path").toString();
            if (pathText.contains(QChar::Null)) return Mcp::Failure("LIVE_EDITOR_SAVE_PATH", "保存路径不能包含 NUL。");
            auto path = std::filesystem::path(pathText.toStdWString());
            std::error_code error;
            if (inPlace) {
                if (!project_.archiveSession_ || project_.sourceArchivePath_.empty())
                    return Mcp::Failure("LIVE_EDITOR_SAVE_PATH", "当前地图没有可写回的已绑定归档来源。");
                if (!path.empty() && path.lexically_normal() != project_.sourceArchivePath_.lexically_normal()
                    && (!std::filesystem::equivalent(path, project_.sourceArchivePath_, error) || error))
                    return Mcp::Failure("LIVE_EDITOR_SAVE_PATH", "写回路径必须是当前打开的地图。");
                path = project_.sourceArchivePath_;
            } else {
                const auto extension = QString::fromStdWString(path.extension().wstring()).toLower();
                if (!path.is_absolute() || (extension != QStringLiteral(".w3x") && extension != QStringLiteral(".w3m")))
                    return Mcp::Failure("LIVE_EDITOR_SAVE_PATH", "另存地图须使用完整的 .w3x/.w3m 路径。");
                const auto parent = path.parent_path();
                if (parent.empty() || !std::filesystem::is_directory(parent, error) || error)
                    return Mcp::Failure("LIVE_EDITOR_SAVE_PATH", "另存目标所在目录不存在或无法访问；请改用已存在的目录，或先创建目录后再保存。");
                error.clear();
                if (std::filesystem::exists(path, error) || error)
                    return Mcp::Failure("LIVE_EDITOR_SAVE_PATH", "另存目标已存在或无法确认；请使用新的独立路径。");
            }
            QJsonValue previous(QJsonValue::Null);
            if (inPlace && std::filesystem::exists(path, error)) {
                const auto original = Sha256File(path);
                if (!original.Succeeded()) return Mcp::Failure(original);
                previous = QJsonObject{{"path", QString::fromStdWString(path.wstring())}, {"sha256", QString::fromStdString(*original.value)}};
            }
            const int firstDiagnostic = project_.diagnosticsModel_ ? project_.diagnosticsModel_->rowCount() : 0;
            const auto keepMinimap = arguments.value("keep_original_minimap");
            if (!keepMinimap.isUndefined() && !keepMinimap.isBool())
                return Mcp::Failure("LIVE_EDITOR_SAVE_ARGUMENT", "keep_original_minimap 须为布尔值。");
            if (validation && keepMinimap.toBool(false))
                return Mcp::Failure("LIVE_EDITOR_SAVE_ARGUMENT", "内部验收副本不接受 keep_original_minimap。");
            const auto shadow = arguments.value("rebuild_terrain_shadow");
            if ((!shadow.isUndefined() && !shadow.isBool()) || (validation && shadow.toBool(false)))
                return Mcp::Failure("LIVE_EDITOR_SAVE_ARGUMENT", "rebuild_terrain_shadow 须为布尔值，且仅支持正常地图保存。");
            const auto stock = arguments.value("accept_stock_functions");
            if (!stock.isUndefined() && !stock.isBool())
                return Mcp::Failure("LIVE_EDITOR_SAVE_ARGUMENT", "accept_stock_functions 须为布尔值。");
            const auto replaceChanged = arguments.value("replace_changed_file");
            if (!replaceChanged.isUndefined() && !replaceChanged.isBool())
                return Mcp::Failure("LIVE_EDITOR_SAVE_ARGUMENT", "replace_changed_file 须为布尔值。");
            // 只对这一次保存有效；作者自己在界面上同意过的照旧有效。
            QScopedValueRollback changedFile(project_.replaceChangedMapFile_, replaceChanged.toBool(false));
            QScopedValueRollback stockFunctions(project_.StockFunctionsAccepted(), project_.StockFunctionsAccepted() || stock.toBool(false));
            const bool succeeded = validation ? validationSave_(path)
                : save_(path, inPlace, keepMinimap.toBool(false), shadow.toBool(false));
            if (!succeeded) {
                // 保存链写进诊断表的错误一并带回，Agent 不用看界面也知道原因。
                Status rejected = Status::Failure("MCP", "LIVE_EDITOR_SAVE_REJECTED", "原地图保存服务拒绝写出。");
                const auto* model = project_.diagnosticsModel_;
                for (int row = firstDiagnostic; model && row < model->rowCount() && rejected.diagnostics.size() <= 16; ++row) {
                    if (model->index(row, 0).data().toString() != QStringLiteral("错误")) continue;
                    rejected.diagnostics.push_back({DiagnosticSeverity::Error, model->index(row, 1).data().toString().toStdString(),
                        model->index(row, 2).data().toString().toStdString(), model->index(row, 3).data().toString().left(4096).toStdString(), std::nullopt});
                }
                // 只差作者同意：说清下一步，免得助手原样重试。
                const auto refusedFor = [&](std::string_view code) {
                    return std::any_of(rejected.diagnostics.begin(), rejected.diagnostics.end(), [&](const auto& diagnostic) {
                        return (diagnostic.code + diagnostic.message).find(code) != std::string::npos; });
                };
                if (refusedFor("SCRIPT_STOCK_FUNCTIONS_CONFIRM_REQUIRED"))
                    rejected.diagnostics.push_back({DiagnosticSeverity::Error, "MCP", "SCRIPT_STOCK_FUNCTIONS_NEXT_STEP",
                        "先把上面说的变化告诉作者。作者同意换回暴雪原版，就在保存时传 accept_stock_functions=true；想保留 YDWE 的写法，请作者先在设置里选择 YDWE 目录。", std::nullopt});
                if (refusedFor("MAP_FILE_CHANGED_OUTSIDE"))
                    rejected.diagnostics.push_back({DiagnosticSeverity::Error, "MCP", "MAP_FILE_CHANGED_NEXT_STEP",
                        "先告诉作者：打开以后别的程序存过这张地图，那边的改动不在编辑器里。作者要留编辑器里的，就在保存时传 replace_changed_file=true（文件现在的样子会先备份）；要留文件里的，请作者点提示条上的“重新载入”。", std::nullopt});
                if (refusedFor("RUNTIME_CONSENT_REQUIRED"))
                    rejected.diagnostics.push_back({DiagnosticSeverity::Error, "MCP", "RUNTIME_CONSENT_NEXT_STEP",
                        "先问作者是否同意把运行库放进这张地图。同意后用 map_runtime_query 读出当前修订和可用的包，用 map_runtime_set 批准，再保存；没有批准之前重试保存不会成功。", std::nullopt});
                return Mcp::Failure(rejected);
            }
            const auto sha = Sha256File(path);
            if (!sha.Succeeded()) return Mcp::Failure("LIVE_EDITOR_SAVE_OUTPUT_MISSING", "宿主报告成功，但无法读取输出身份。");
            SyncIdentity();
            emit owner_.Changed();
            // 保存准备阶段写进问题列表的不拦截提醒（模型几何体超出游戏上限、官方签名不带入）一并带回；
            // 插件（保存参与者、脚本段）报的警告也带回，并注明是哪个插件。两类各自限量、编辑器的在前，
            // 插件警告再多也挤不掉编辑器的提醒；超出的只计数（warnings_omitted）。插件的名额按插件 id 轮流分，
            // 省略了插件警告时另给各插件的省略数（warnings_omitted_by_plugin）。
            constexpr qsizetype kReceiptWarnings = 32;
            QJsonArray warnings;
            std::vector<QJsonObject> pluginWarnings;
            std::vector<std::string> warningPlugins;
            qsizetype omittedWarnings = 0;
            if (const auto* model = project_.diagnosticsModel_)
                for (int row = firstDiagnostic; row < model->rowCount(); ++row) {
                    const auto code = model->index(row, 2).data().toString().toStdString();
                    QJsonObject warning{{"code", QString::fromStdString(code)}, {"message", model->index(row, 3).data().toString().left(4096)}};
                    auto* target = &warnings;
                    if (code != Render::kGeosetOverGameLimitCode && code != kStrongSignatureDroppedCode) {
                        if (model->index(row, 0).data().toString() != QtProject::EditorProject::DiagnosticLevel(DiagnosticSeverity::Warning))
                            continue;
                        const auto plugin = Plugins::PluginOfSubsystem(model->index(row, 1).data().toString().toStdString());
                        if (!plugin) continue;
                        warning.insert("plugin", QString::fromStdString(*plugin));
                        pluginWarnings.push_back(std::move(warning));
                        warningPlugins.push_back(*plugin);
                        continue;
                    }
                    if (target->size() < kReceiptWarnings) target->append(warning);
                    else ++omittedWarnings;
                }
            const auto selected = Plugins::SelectPluginWarnings(warningPlugins, kReceiptWarnings);
            for (const auto index : selected.kept) warnings.append(pluginWarnings[index]);
            QJsonObject omittedByPlugin;
            for (const auto& [plugin, count] : selected.omitted) {
                omittedByPlugin.insert(QString::fromStdString(plugin), static_cast<qint64>(count));
                omittedWarnings += static_cast<qsizetype>(count);
            }
            const QJsonObject output{{"path", QString::fromStdWString(path.wstring())}, {"sha256", QString::fromStdString(*sha.value)}};
            const QJsonObject item{{"kind", "file"}, {"object_id", ""}, {"title", QString::fromStdWString(path.filename().wstring())},
                {"target", QString::fromStdWString(path.wstring())}, {"before", previous}, {"after", output}};
            QJsonObject receipt{{"ok", true}, {"saved", true}, {"in_place", inPlace},
                {"runtime_purpose", purpose}, {"project_baseline_changed", !validation},
                {"path", QString::fromStdWString(path.wstring())}, {"sha256", QString::fromStdString(*sha.value)},
                {"project_identity", projectIdentity_}, {"revision", QString::number(project_.editRevision_.Revision())},
                {"save_evidence", "host-common-save-handler"}, {"game_verified", false}, {"warnings", warnings},
                {"changes", QJsonObject{{"files", 1}, {"items", QJsonArray{item}}}}};
            if (omittedWarnings > 0) receipt.insert("warnings_omitted", omittedWarnings);
            if (!omittedByPlugin.isEmpty()) receipt.insert("warnings_omitted_by_plugin", omittedByPlugin);
            return receipt;
        });
    }

    // 与代码编辑器相同：Lua 检查另做 jass.* 用法与 require 检查；current 不计入模块。
    Services::CodeCheckLuaSources LuaCheckSources(const QString& current) {
        Services::CodeCheckLuaSources sources;
        sources.catalog = project_.LuaRuntimeCatalog();
        const auto modules = QtProject::CaptureLuaModules(project_, current);
        sources.modules.insert(modules->begin(), modules->end());
        return sources;
    }

    // 参数已由 InvokeLuaFileTool 校验；写入已在 Write 门内。
    QJsonObject LuaFile(const QString& name, const QJsonObject& arguments) {
        project_.LuaFolderSource().Refresh();
        const auto path = arguments.value("path").toString();
        if (name == "lua_folder_review" || name == "lua_folder_link") {
            const auto review = project_.LuaFolderSource().Review(std::filesystem::path(arguments.value("folder_path").toString().toStdWString()));
            if (!review.Succeeded()) return Mcp::Failure(review);
            if (name == "lua_folder_link") {
                if (arguments.value("expected_folder_sha256").toString().toStdString() != review.value->folder.sha256)
                    return Mcp::Failure("LUA_FOLDER_CHANGED", "审阅后文件夹已改变，请重新审阅差异。");
                const auto text = arguments.value("choice").toString();
                const auto choice = text == "folder" ? Services::LuaFolderChoice::Folder : text == "map" ? Services::LuaFolderChoice::Map : Services::LuaFolderChoice::Cancel;
                if (choice == Services::LuaFolderChoice::Cancel) return QJsonObject{{"ok", true}, {"cancelled", true}, {"map_undo", false}, {"disk_written", false}};
                const auto applied = project_.LuaFolderSource().Associate(*review.value, choice);
                if (!applied.Succeeded()) return Mcp::Failure(applied);
            }
            const auto array = [](const auto& values) { QJsonArray result; for (const auto& value : values) result.append(QString::fromStdString(value)); return result; };
            const auto deletion = Services::LuaFolderDeletionIdentity(review.value->map, review.value->folder);
            if (!deletion.Succeeded()) return Mcp::Failure(deletion);
            return QJsonObject{{"ok", true}, {"folder_sha256", QString::fromStdString(review.value->folder.sha256)},
                {"delete_confirmation_sha256", QString::fromStdString(*deletion.value)},
                {"map_only", array(review.value->difference.mapOnly)}, {"folder_only", array(review.value->difference.folderOnly)}, {"different", array(review.value->difference.different)},
                {"empty_directory", review.value->emptyDirectory}, {"lua_source", QtProject::LuaFolderSourceInfo(project_)}, {"disk_writes_in_map_undo", false}};
        }
        if (name == "lua_folder_unlink") {
            const auto result = project_.LuaFolderSource().Unlink();
            return result.Succeeded() ? QJsonObject{{"ok", true}, {"lua_source", QtProject::LuaFolderSourceInfo(project_)}, {"map_undo", true}} : Mcp::Failure(result);
        }
        if (name == "lua_folder_reconnect") {
            project_.LuaFolderSource().Refresh();
            return QJsonObject{{"ok", true}, {"lua_source", QtProject::LuaFolderSourceInfo(project_)}};
        }
        if (name == "lua_files_list") {
            const auto& source = project_.LuaFolderSource();
            if (source.Linked() && !source.Missing() && !source.Active())
                return Mcp::Failure(War3Map::Status{source.Diagnostics()});
            const auto rows = QtProject::ListLuaScripts(project_);
            if (rows.size() > 2147483647u)
                return Mcp::Failure("LUA_FILES_CATALOG_BUDGET", "Lua目录条目超出分页索引容量，未返回不完整前缀。");
            const int total = static_cast<int>(rows.size());
            const int offset = arguments.contains("offset") ? arguments.value("offset").toInt() : 0;
            const int limit = arguments.contains("limit") ? arguments.value("limit").toInt() : 64;
            if (offset > total)
                return Mcp::Failure("LUA_FILES_OFFSET_RANGE", "offset 超出当前Lua目录条目总数，请从0重新列出。");
            const int count = std::min(limit, total - offset);
            QJsonArray files;
            for (int i = offset; i < offset + count; ++i) {
                const auto& entry = rows[static_cast<std::size_t>(i)];
                files.append(QJsonObject{{"path", entry.path}, {"state", entry.state}, {"size", entry.size}});
            }
            const bool complete = offset + count == total;
            return QJsonObject{{"ok", true}, {"files", files},
                {"project_identity", projectIdentity_}, {"revision", QString::number(project_.editRevision_.Revision())},
                {"offset", offset}, {"limit", limit}, {"total", total},
                {"next_offset", complete ? QJsonValue(QJsonValue::Null) : QJsonValue(offset + count)},
                {"complete", complete}, {"scope", source.Active() ? "external-lua-snapshot" : "captured-assets-and-overlay"},
                {"source_checked_in_this_call", source.Active()}, {"lua_source", QtProject::LuaFolderSourceInfo(project_)}};
        }
        if (name == "lua_file_read") {
            auto read = QtProject::ReadLuaScript(project_, path);
            if (!read.Succeeded()) return Mcp::Failure(read);
            return QJsonObject{{"ok", true}, {"path", path}, {"text", read.value->text},
                {"sha256", QString::fromStdString(read.value->sha256)}, {"revision", QString::number(project_.editRevision_.Revision())}};
        }
        if (name == "lua_file_write") {
            const auto entries = QtProject::ListLuaScripts(project_);
            const auto key = QtProject::EditorProject::AssetKey(path);
            const auto existing = std::find_if(entries.begin(), entries.end(), [&](const auto& entry) {
                return QtProject::EditorProject::AssetKey(entry.path) == key;
            });
            const auto before = QtProject::ReadLuaScript(project_, path);
            if (existing != entries.end()) {
                if (std::any_of(before.diagnostics.begin(), before.diagnostics.end(), [](const auto& diagnostic) {
                    return diagnostic.code == "ASSET_SOURCE_AMBIGUOUS";
                })) return Mcp::Failure("LUA_FILE_WRITE_REJECTED", "该路径有多份来源，未选择其中一份覆盖。");
                if (!before.Succeeded()) return Mcp::Failure(before);
                if (!arguments.contains("expected_sha256"))
                    return Mcp::Failure("LUA_FILE_WRITE_REJECTED", "替换已有 Lua 文件必须给出读取时的 sha256。");
            } else {
                if (!project_.archiveSession_)
                    return Mcp::Failure("LUA_FILE_WRITE_REJECTED", "当前来源不能证明 Lua 路径不存在，未按新文件写入。");
                if (!project_.LuaFolderSource().Active()) {
                    const std::array<std::string, 1> names{path.toStdString()};
                    const auto exact = project_.archiveSession_->CaptureExactMembers(names);
                    if (!exact.Succeeded()) return Mcp::Failure(exact);
                    if (exact.value->size() != 1 || exact.value->front().present)
                        return Mcp::Failure("LUA_FILE_WRITE_REJECTED", "归档中的 Lua 路径不能证明不存在，未按新文件写入。");
                }
            }
            const QJsonValue previous = existing != entries.end()
                ? QJsonValue(QString::fromStdString(before.value->sha256)) : QJsonValue(QJsonValue::Null);
            const auto rejected = QtProject::WriteLuaScript(project_, path, arguments.value("text").toString(),
                arguments.value("expected_sha256").toString().toStdString(), QObject::tr("AI 修改 Lua：%1").arg(path));
            if (!rejected.isEmpty()) return AssetRejected("LUA_FILE_WRITE_REJECTED", rejected);
            const auto after = QtProject::ReadLuaScript(project_, path);
            if (!after.Succeeded()) return Mcp::Failure(after);
            SyncIdentity();
            emit owner_.Changed();
            const auto sha = QString::fromStdString(after.value->sha256);
            const QJsonObject item{{"kind", "lua"}, {"object_id", ""}, {"title", path}, {"target", path},
                {"before", previous}, {"after", sha}};
            return QJsonObject{{"ok", true}, {"path", path}, {"sha256", sha}, {"created", existing == entries.end()}, {"saved", false},
                {"disk_written", project_.LuaFolderSource().Active()}, {"map_undo", !project_.LuaFolderSource().Active()},
                {"project_identity", projectIdentity_}, {"revision", QString::number(project_.editRevision_.Revision())},
                {"changes", QJsonObject{{"files", 1}, {"items", QJsonArray{item}}}}};
        }
        if (name == "lua_files_delete") {
            const bool allowReferenced = arguments.value("allow_referenced").toBool(false);
            const bool dryRun = arguments.value("dry_run").toBool(false);
            auto& folder = project_.LuaFolderSource();
            const bool externalMode = folder.Linked() && !folder.Missing();
            if (externalMode && !folder.Active())
                return Mcp::Failure(War3Map::Status{folder.Diagnostics()});

            QStringList resolvedPaths;
            QSet<QString> requestedKeys;
            std::vector<Services::LuaFolderFile> externalTargets;
            QJsonArray deletedRows, items;

            if (externalMode) {
                const auto& files = folder.Snapshot()->files;
                for (const auto& item : arguments.value("paths").toArray()) {
                    const auto reqPath = item.toString();
                    const auto key = QtProject::EditorProject::AssetKey(reqPath);
                    if (requestedKeys.contains(key))
                        return Mcp::Failure("LUA_FILES_DELETE_REJECTED", "同一 Lua 路径出现多次：" + reqPath.toStdString());
                    requestedKeys.insert(key);
                    const auto found = std::find_if(files.begin(), files.end(), [&](const Services::LuaFolderFile& f) {
                        return QtProject::EditorProject::AssetKey(QString::fromStdString(f.path)) == key;
                    });
                    if (found == files.end())
                        return Mcp::Failure("LUA_FILES_DELETE_REJECTED", "找不到外部 Lua 文件：" + reqPath.toStdString());
                    const auto actual = QString::fromStdString(found->path);
                    resolvedPaths << actual;
                    externalTargets.push_back(*found);
                    deletedRows.append(QJsonObject{{"path", actual}, {"sha256", QString::fromStdString(found->sha256)},
                        {"source", "external-folder"}});
                    if (items.size() < 64) {
                        items.append(QJsonObject{{"kind", "lua"}, {"object_id", ""}, {"title", actual},
                            {"target", actual}, {"before", QString::fromStdString(found->sha256)}, {"after", QJsonValue::Null}});
                    }
                }
            } else {
                const auto entries = project_.AssetEntries();
                for (const auto& item : arguments.value("paths").toArray()) {
                    const auto reqPath = item.toString();
                    if (const auto problem = QtProject::EditorProject::CheckAssetPath(reqPath); !problem.isEmpty())
                        return Mcp::Failure("LUA_FILES_DELETE_REJECTED", (reqPath + QStringLiteral("：") + problem).toStdString());
                    const auto key = QtProject::EditorProject::AssetKey(reqPath);
                    if (requestedKeys.contains(key))
                        return Mcp::Failure("LUA_FILES_DELETE_REJECTED", "同一 Lua 路径出现多次：" + reqPath.toStdString());
                    requestedKeys.insert(key);
                    const auto entry = std::find_if(entries.begin(), entries.end(), [&](const QtProject::AssetEntry& value) {
                        return QtProject::EditorProject::AssetKey(value.path) == key;
                    });
                    if (entry == entries.end())
                        return Mcp::Failure("LUA_FILES_DELETE_REJECTED", "找不到地图 Lua 文件：" + reqPath.toStdString());
                    if (entry->ambiguous)
                        return Mcp::Failure("LUA_FILES_DELETE_REJECTED", "该 Lua 路径有多份来源，未删除：" + reqPath.toStdString());
                    resolvedPaths << entry->path;
                    deletedRows.append(QJsonObject{{"path", entry->path}, {"pending", entry->Pending()},
                        {"in_source_map", !entry->originalPath.isEmpty()}, {"source", "map-asset"}});
                    if (items.size() < 64) {
                        items.append(QJsonObject{{"kind", "lua"}, {"object_id", ""}, {"title", entry->path},
                            {"target", entry->path}, {"before", entry->path}, {"after", QJsonValue::Null}});
                    }
                }
            }

            // 路径和模块名（require、exec-lua）都查；同批要删的文件自己不算。
            const auto scan = project_.FindAssetMentions(resolvedPaths);

            QString foundText;
            int listed = 0;
            for (int index = 0; index < resolvedPaths.size(); ++index) {
                QJsonArray mentions;
                int totalForFile = 0;
                for (const auto& mention : scan.mentions[static_cast<std::size_t>(index)]) {
                    const auto member = QString::fromStdString(mention.member);
                    if (requestedKeys.contains(QtProject::EditorProject::AssetKey(member))) continue;
                    const auto kind = QString::fromStdString(mention.kind);
                    ++totalForFile;
                    if (mentions.size() < 16)
                        mentions.append(QJsonObject{{"member", member}, {"kind", kind}, {"count", static_cast<qint64>(mention.count)}});
                    if (listed++ < 16)
                        foundText += QStringLiteral("\n  %1 ← %2（%3 ×%4）").arg(resolvedPaths[index], member, kind).arg(mention.count);
                }
                auto row = deletedRows[index].toObject();
                row.insert("mentioned_in", mentions);
                if (totalForFile > mentions.size()) row.insert("mention_count", totalForFile);
                deletedRows[index] = row;
            }
            if (listed != 0 && !allowReferenced)
                return Mcp::Failure("LUA_FILES_DELETE_REFERENCED", QStringLiteral("要删除的 Lua 文件仍出现在 %1 处，确认要删时加 "
                    "allow_referenced=true：%2").arg(listed).arg(foundText).toStdString());

            QJsonArray unread;
            for (const auto& source : scan.unread) unread.append(source);
            if (dryRun) {
                return QJsonObject{{"ok", true}, {"dry_run", true}, {"deleted", deletedRows},
                    {"deleted_count", deletedRows.size()}, {"referenced_count", listed},
                    {"saved", false}, {"disk_written", false}, {"map_undo", !externalMode},
                    {"references_checked", false}, {"unread_sources", unread},
                    {"project_identity", projectIdentity_}, {"revision", QString::number(project_.editRevision_.Revision())}};
            }

            if (externalMode) {
                const auto verified = Services::VerifyLuaFolder(*folder.Snapshot());
                if (!verified.Succeeded()) return Mcp::Failure(verified);
                int removedCount = 0;
                const bool permanent = arguments.value("permanent").toBool(false);
                for (const auto& target : externalTargets) {
                    const auto removed = Services::RemoveLuaFolderFile(folder.Root(), target,
                        permanent ? Services::LuaFileRemoval::Permanent : Services::LuaFileRemoval::RecycleBin);
                    if (!removed.Succeeded()) {
                        folder.Refresh();
                        SyncIdentity();
                        emit owner_.Changed();
                        auto failure = Mcp::Failure(removed);
                        failure.insert("partially_deleted_count", removedCount);
                        return failure;
                    }
                    ++removedCount;
                }
                folder.Refresh();
                SyncIdentity();
                emit owner_.Changed();
                return QJsonObject{{"ok", true}, {"dry_run", false}, {"deleted", deletedRows},
                    {"deleted_count", deletedRows.size()}, {"saved", false}, {"disk_written", true}, {"recycled", !permanent},
                    {"map_undo", false}, {"references_checked", false}, {"unread_sources", unread},
                    {"lua_source", QtProject::LuaFolderSourceInfo(project_)},
                    {"project_identity", projectIdentity_}, {"revision", QString::number(project_.editRevision_.Revision())},
                    {"changes", QJsonObject{{"files", deletedRows.size()}, {"items", items}}}};
            }

            const auto rejected = project_.RecordAssetEdit(QObject::tr("AI 批量删除 %1 个 Lua 文件").arg(resolvedPaths.size()),
                [&](QtProject::AssetState& state) -> QString {
                    for (const auto& target : resolvedPaths)
                        if (const auto problem = project_.RemoveAsset(state, target); !problem.isEmpty()) return problem;
                    return {};
                });
            if (!rejected.isEmpty()) return AssetRejected("LUA_FILES_DELETE_REJECTED", rejected);
            SyncIdentity();
            emit owner_.Changed();
            return QJsonObject{{"ok", true}, {"dry_run", false}, {"deleted", deletedRows},
                {"deleted_count", deletedRows.size()}, {"saved", false}, {"disk_written", false},
                {"map_undo", true}, {"references_checked", false}, {"unread_sources", unread},
                {"project_identity", projectIdentity_}, {"revision", QString::number(project_.editRevision_.Revision())},
                {"changes", QJsonObject{{"files", deletedRows.size()}, {"items", items}}}};
        }
        if (name == "imports_add") {
            std::vector<QtProject::EditorProject::ImportPayload> payloads;
            if (auto failed = ReadDiskImports(arguments.value("files").toArray(), payloads)) return *failed;
            const auto rejected = project_.AddImportPayloads(payloads, arguments.value("replace_existing").toBool(false),
                QObject::tr("AI 导入 %1 个文件").arg(payloads.size()));
            if (!rejected.isEmpty()) return AssetRejected("IMPORTS_ADD_REJECTED", rejected);
            SyncIdentity();
            emit owner_.Changed();
            QJsonArray added, items, warnings;
            for (const auto& payload : payloads) {
                const auto sha = Sha256(*payload.bytes);
                const auto shaText = sha.Succeeded() && sha.value ? QString::fromStdString(*sha.value) : QString();
                QJsonObject row{{"archive_path", payload.archivePath},
                    {"size", static_cast<qint64>(payload.bytes->size())}, {"sha256", shaText}, {"replaced", payload.replaced}};
                // 模型几何体超出游戏上限：只提醒，照常导入。
                const auto archivePath = payload.archivePath.toStdString();
                if (Render::IsMdxPath(archivePath))
                    if (auto limits = Render::GeosetGameLimitWarnings(*payload.bytes, archivePath); !limits.empty()) {
                        QJsonArray rowWarnings;
                        for (const auto& limit : limits) {
                            const QJsonObject warning{{"code", QString::fromStdString(limit.code)},
                                {"message", QString::fromStdString(limit.message)}};
                            rowWarnings.append(warning); warnings.append(warning);
                        }
                        row.insert("warnings", rowWarnings);
                        project_.AddDiagnostics(std::move(limits));
                    }
                added.append(row);
                items.append(QJsonObject{{"kind", "import"}, {"object_id", ""}, {"title", payload.archivePath},
                    {"target", payload.archivePath}, {"before", QJsonValue::Null}, {"after", shaText}});
            }
            return QJsonObject{{"ok", true}, {"added", added}, {"warnings", warnings}, {"saved", false},
                {"project_identity", projectIdentity_}, {"revision", QString::number(project_.editRevision_.Revision())},
                {"changes", QJsonObject{{"files", added.size()}, {"items", items}}}};
        }
        if (name == "imports_remove") {
            // 与资源页的删除同一路径：已有成员记为删除改动，待导入文件直接移出队列；整批一个撤销步骤。
            const auto entries = project_.AssetEntries();
            QStringList paths;
            QSet<QString> requested;
            QJsonArray removed, items;
            for (const auto& item : arguments.value("archive_paths").toArray()) {
                const auto path = item.toString();
                if (const auto problem = QtProject::EditorProject::CheckAssetPath(path); !problem.isEmpty())
                    return Mcp::Failure("IMPORTS_REMOVE_REJECTED", (path + QStringLiteral("：") + problem).toStdString());
                const auto key = QtProject::EditorProject::AssetKey(path);
                if (requested.contains(key)) return Mcp::Failure("IMPORTS_REMOVE_REJECTED", "同一路径出现多次：" + path.toStdString());
                requested.insert(key);
                const auto entry = std::find_if(entries.begin(), entries.end(),
                    [&](const QtProject::AssetEntry& value) { return QtProject::EditorProject::AssetKey(value.path) == key; });
                if (entry == entries.end()) return Mcp::Failure("IMPORTS_REMOVE_REJECTED", "找不到资源：" + path.toStdString());
                paths << entry->path;
                removed.append(QJsonObject{{"archive_path", entry->path}, {"pending", entry->Pending()},
                    {"in_source_map", !entry->originalPath.isEmpty()}});
                if (items.size() < 64) {
                    items.append(QJsonObject{{"kind", "import"}, {"object_id", ""}, {"title", entry->path},
                        {"target", entry->path}, {"before", entry->path}, {"after", QJsonValue::Null}});
                }
            }
            // 与独立 MCP 的 archive_members_remove 同一查找规则，只是按当前（含未保存修改）内容查；跳过同批待删文件自身提及。
            const auto scan = project_.FindAssetMentions(paths);
            QString found;
            int listed = 0;
            for (int index = 0; index < paths.size(); ++index) {
                QJsonArray mentions;
                int totalForFile = 0;
                for (const auto& mention : scan.mentions[static_cast<std::size_t>(index)]) {
                    const auto member = QString::fromStdString(mention.member), kind = QString::fromStdString(mention.kind);
                    if (requested.contains(QtProject::EditorProject::AssetKey(member))) continue;
                    ++totalForFile;
                    // 暂停图标、头像、装饰物各种变化的模型没有人直接写，写着的是它们跟着的那个文件。
                    const auto via = QString::fromStdString(mention.via);
                    if (mentions.size() < 16) {
                        QJsonObject place{{"member", member}, {"kind", kind}, {"count", static_cast<qint64>(mention.count)}};
                        if (!via.isEmpty()) place.insert("via", via);
                        mentions.append(place);
                    }
                    if (listed++ < 16)
                        found += QStringLiteral("\n  %1 ← %2（%3 ×%4%5）").arg(paths[index], member, kind, QString::number(mention.count),
                            via.isEmpty() ? QString{} : QStringLiteral("，写着 ") + via);
                }
                auto row = removed[index].toObject();
                row.insert("mentioned_in", mentions);
                if (totalForFile > mentions.size()) row.insert("mention_count", totalForFile);
                if (project_.ReplacesGameFile(paths[index])) {
                    row.insert("replaces_game_file", true);
                    if (listed++ < 16) found += QStringLiteral("\n  %1：代替游戏自带的同名文件").arg(paths[index]);
                }
                removed[index] = row;
            }
            if (listed != 0 && !arguments.value("allow_referenced").toBool(false))
                return Mcp::Failure("IMPORTS_REMOVE_REFERENCED", QStringLiteral("要删除的文件还有 %1 处在用，确认要删时加 "
                    "allow_referenced=true：%2").arg(listed).arg(found).toStdString());
            QJsonArray unread;
            for (const auto& source : scan.unread) unread.append(source);
            const auto rejected = project_.RecordAssetEdit(QObject::tr("AI 删除 %1 个导入文件").arg(paths.size()),
                [&](QtProject::AssetState& state) -> QString {
                    for (const auto& path : paths)
                        if (const auto problem = project_.RemoveAsset(state, path); !problem.isEmpty()) return problem;
                    return {};
                });
            if (!rejected.isEmpty()) return AssetRejected("IMPORTS_REMOVE_REJECTED", rejected);
            SyncIdentity();
            emit owner_.Changed();
            return QJsonObject{{"ok", true}, {"removed", removed}, {"saved", false}, {"references_checked", false},
                {"unread_sources", unread},
                {"project_identity", projectIdentity_}, {"revision", QString::number(project_.editRevision_.Revision())},
                {"changes", QJsonObject{{"files", removed.size()}, {"items", items}}}};
        }
        return ForwardMapTest(name, arguments);
    }

    // 地图测试工具交给宿主（主窗口）执行；宿主只给 code/message 时转成统一的失败格式。
    QJsonObject ForwardMapTest(const QString& name, const QJsonObject& arguments) {
        if (!mapTest_) return Mcp::Failure("MAP_TEST_UNAVAILABLE", "宿主尚未接通地图测试。");
        QScopedValueRollback approval(project_.LuaSaveConsent().deletionSha256, arguments.value("lua_delete_sha256").toString().toStdString());
        QScopedValueRollback allowPrompt(project_.LuaSaveConsent().allowPrompt, false);
        auto result = mapTest_(name, arguments);
        if (result.value("ok").toBool() || result.contains("diagnostics")) return result;
        // 宿主只给 code/message 时转成统一的失败格式，保留其余字段（如已执行步骤的输出）。
        auto failure = Mcp::Failure(result.value("code").toString(QStringLiteral("MAP_TEST_REJECTED")).toStdString(),
            result.value("message").toString().toStdString());
        for (auto it = result.begin(); it != result.end(); ++it) if (!failure.contains(it.key())) failure.insert(it.key(), it.value());
        return failure;
    }

    QJsonObject Catalog(const QJsonObject& arguments) {
        if (Busy()) return Mcp::Failure("LIVE_EDITOR_BUSY", "当前地图正在写入。");
        const auto check = CheckContext(arguments, true, false);
        if (!check.value("ok").toBool()) return check;
        // 不给 kind 时按事件、条件、动作、函数依次搜索全部种类；签名前缀标明种类。
        std::vector<Trigger::UiDefinitionKind> kinds;
        const auto kindText = arguments.value("kind").toString();
        if (kindText.isEmpty()) kinds = {Trigger::UiDefinitionKind::Event, Trigger::UiDefinitionKind::Condition,
            Trigger::UiDefinitionKind::Action, Trigger::UiDefinitionKind::Call};
        else if (kindText == QStringLiteral("event")) kinds = {Trigger::UiDefinitionKind::Event};
        else if (kindText == QStringLiteral("condition")) kinds = {Trigger::UiDefinitionKind::Condition};
        else if (kindText == QStringLiteral("action")) kinds = {Trigger::UiDefinitionKind::Action};
        else if (kindText == QStringLiteral("call")) kinds = {Trigger::UiDefinitionKind::Call};
        else return Mcp::Failure("LIVE_EDITOR_CATALOG_KIND", "仅支持 event/condition/action/call。");
        const int start = arguments.value("start").toInt(0), limit = arguments.value("limit").toInt(64);
        const QString search = arguments.value("search").toString();
        if (start < 0 || limit < 1 || limit > 128 || search.size() > 256)
            return Mcp::Failure("LIVE_EDITOR_QUERY_BUDGET", "目录分页要求 start>=0、limit=1..128、search<=256字符。");
        QJsonArray rows;
        qint64 matched = 0;
        for (const auto kind : kinds) for (const auto* definition : project_.uiCatalog_->Definitions(kind)) {
            const auto name = QString::fromStdString(definition->name);
            if (!name.contains(search, Qt::CaseInsensitive)) continue;
            const auto index = matched++;
            if (index < start || index >= static_cast<qint64>(start) + limit) continue;
            QJsonArray parameters;
            for (const auto& argument : definition->Active().arguments)
                parameters.append(QJsonObject{{"type", QString::fromStdString(argument.type)}, {"default", QString::fromStdString(argument.defaultValue)}});
            rows.append(QJsonObject{{"name", name}, {"signature", QString::fromStdString(definition->Signature())},
                {"layer", QString::fromStdString(definition->Active().layer)}, {"arguments", parameters}});
        }
        return {{"ok", true}, {"project_identity", projectIdentity_}, {"revision", QString::number(project_.editRevision_.Revision())},
            {"ui_catalog_sha256", QString::fromStdString(project_.uiCatalog_->Sha256())}, {"rows", rows},
            {"total", QString::number(matched)}, {"eof", static_cast<qint64>(start) + rows.size() >= matched}};
    }

    void AddTool(QString name, QString title, Mcp::ToolPermission permission, QJsonObject schema,
        std::function<QJsonObject(const QJsonObject&)> handler, std::size_t maxRequestIdBytes = 0,
        std::size_t maxResponseBytes = 1024 * 1024, bool pngImageResult = false) {
        const QString registeredName = name;
        if (permission == Mcp::ToolPermission::Edit) editTools_.insert(name); else editTools_.remove(name);
        if (permission == Mcp::ToolPermission::Query) queryTools_.insert(name); else queryTools_.remove(name);
        Mcp::ToolDefinition tool;
        tool.name = name; tool.description = title; tool.permission = permission; tool.inputSchema = std::move(schema);
        tool.maxResponseBytes = maxResponseBytes;
        tool.maxRequestIdBytes = maxRequestIdBytes;
        tool.pngImageResult = pngImageResult;
        tool.source = toolSource_;
        // 带身份的工具都可改用 binding_token：schema 里这几个字段不再必填，缺失时由下面的入口检查。
        QStringList tokenFields;
        tool.inputSchema = WithBindingToken(std::move(tool.inputSchema), &tokenFields);
        const auto properties = tool.inputSchema.value("properties").toObject();
        const bool tokenable = properties.contains("binding_token");
        const bool withBinding = properties.contains("expected");
        const ToolMeta meta{title, tokenable, withBinding, tokenFields, maxResponseBytes};
        tool.handler = [this, name = std::move(name), title = std::move(title), handler = std::move(handler),
                           tokenable, withBinding, tokenFields](const QJsonObject& arguments) -> QJsonValue {
            const auto owner = ownerHandle_;
            const auto invoke = handler;
            const auto toolName = name; const auto toolTitle = title;
            if (!owner) return Mcp::Failure("LIVE_EDITOR_HOST_UNAVAILABLE", "活动地图工具宿主已关闭。");
            if (QThread::currentThread() != owner->thread()) return Mcp::Failure("LIVE_EDITOR_THREAD", "活动地图工具必须在编辑器线程执行。");
            const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
            emit owner->Activity(QJsonObject{{"type", "tool_start"}, {"id", id}, {"tool_name", toolName}, {"title", toolTitle}});
            if (!owner) return Mcp::Failure("LIVE_EDITOR_HOST_UNAVAILABLE", "活动地图工具宿主已关闭。");
            QElapsedTimer timer; timer.start();
            const auto slowName = "Agent 工具：" + toolName.toStdString();
            RunLog::SlowScope slowTool(slowName);
            QJsonObject result;
            try {
                auto expanded = arguments;
                const auto rejected = tokenable ? ExpandBindingToken(toolName, expanded, withBinding, tokenFields) : QJsonObject{};
                result = rejected.isEmpty() ? invoke(expanded) : rejected;
                if (owner && result.value("ok").toBool() && result.contains("project_identity") && result.value("content_current").toBool(true)) {
                    RunLog::SlowScope slowToken("Agent 工具：生成新的绑定令牌");
                    const auto token = BindingToken();
                    if (!token.isEmpty()) result.insert("binding_token", token);
                }
            }
            catch (const std::exception& failure) { result = Mcp::Failure("LIVE_EDITOR_EXCEPTION", failure.what()); }
            if (!owner) return result;
            // 图像仅交付请求方；活动日志不再次复制像素传输正文。
            auto details = result;
            if (details.contains("image")) {
                details.remove("image");
                details.insert("image_returned", true);
            }
            if (details.contains("rgba_base64")) {
                details.remove("rgba_base64");
                details.insert("rgba_returned", true);
            }
            emit owner->Activity(QJsonObject{{"type", "tool_end"}, {"id", id}, {"tool_name", toolName}, {"title", toolTitle},
                {"success", result.value("ok").toBool()}, {"is_error", !result.value("ok").toBool()},
                {"elapsed_ms", timer.elapsed()}, {"details", details}});
            if (owner && result.value("ok").toBool() && result.value("changes").isObject()) {
                auto changes = result.value("changes").toObject();
                changes.insert("type", "changes"); changes.insert("tool_call_id", id);
                emit owner->Activity(changes);
            }
            return result;
        };
        if (server_.RegisterTool(std::move(tool))) {
            registeredNames_.append(registeredName);
            toolMeta_.insert(registeredName, meta);
        }
    }

    QJsonObject RuntimeTool(const QString& name, const QJsonObject& arguments) {
        const bool write = name == QStringLiteral("map_runtime_set");
        return Mcp::InvokeMapRuntimeTool(name, arguments, {[&](const QString&, const QJsonObject&) {
            const auto query = [&]() -> QJsonObject {
                const auto state = project_.QueryMapRuntimeState();
                if (!state.Succeeded()) return Mcp::Failure(state);
                auto result = State();
                const auto mode = state.value->settings.mode;
                result.insert("mode", mode == Services::MapRuntimeMode::Automatic ? "automatic"
                    : mode == Services::MapRuntimeMode::Enabled ? "enabled" : "disabled");
                result.insert("package_sha256", QString::fromStdString(state.value->settings.packageSha256));
                result.insert("approved", state.value->approved);
                QJsonArray packages;
                for (const auto& package : state.value->packages) {
                    const auto diagnostics = Mcp::Failure(Status{package.diagnostics}).value("diagnostics");
                    packages.append(QJsonObject{{"package_sha256", QString::fromStdString(package.packageSha256)},
                        {"id", QString::fromStdString(package.id)}, {"version", QString::fromStdString(package.version)},
                        {"payload_sha256", QString::fromStdString(package.payloadSha256)},
                        {"module_payload_sha256", QString::fromStdString(package.modulePayloadSha256)}, {"internal_only", package.internalOnly},
                        {"available", package.available}, {"diagnostics", diagnostics},
                        {"classification", package.current ? "current" : "legacy"},
                        {"client_sha256", QString::fromStdString(package.clientSha256)},
                        {"selectable", package.available && (package.current || package.packageSha256 == state.value->settings.packageSha256)}});
                }
                result.insert("packages", packages);
                const auto missing = QtProject::BundledUiLibraryProblem(project_.uiCatalog_.get());
                result.insert("library_installed", missing.isEmpty());
                if (!missing.isEmpty() && mode != Services::MapRuntimeMode::Disabled)
                    result.insert("warnings", QJsonArray{QJsonObject{{"severity", "warning"}, {"code", "RUNTIME_LIBRARY_MISSING"},
                        {"message", missing + QStringLiteral("没有它，启用了运行库的地图存不了，也测试不了。")}}});
                return result;
            };
            if (write) return Write(arguments, true, [&]() -> QJsonObject {
                const auto mode = arguments.value("mode").toString();
                const Services::MapRuntimeSettings settings{mode == "automatic" ? Services::MapRuntimeMode::Automatic
                    : mode == "enabled" ? Services::MapRuntimeMode::Enabled : Services::MapRuntimeMode::Disabled,
                    arguments.value("package_sha256").toString().toStdString()};
                const auto edited = QtProject::PublishMapRuntimeSettings(project_, settings, QObject::tr("设置地图运行库"));
                if (!edited.Succeeded()) return Mcp::Failure(edited);
                return query();
            });
            if (Busy()) return Mcp::Failure("LIVE_EDITOR_BUSY", "地图写任务正在执行。");
            auto bound = arguments;
            if (!bound.contains("project_identity") && !bound.contains("expected_revision")) {
                const auto state = State(); bound.insert("project_identity", state.value("project_identity"));
                bound.insert("expected_revision", state.value("revision"));
            }
            const auto checked = CheckContext(bound, false, true);
            return checked.value("ok").toBool() ? query() : checked;
        }});
    }

    void RegisterTools() {
        {
            const auto definition = Mcp::MinimapPreviewToolDefinition();
            AddTool(definition.name, definition.description, definition.permission, definition.inputSchema,
                [this, handler = definition.handler](const QJsonObject& arguments) {
                    if (Busy()) return Mcp::Failure("LIVE_EDITOR_BUSY", "地图保存或另一个写命令正在执行。");
                    const bool current = arguments.value("source").toString("saved") == "current";
                    const auto path = Mcp::ParseAbsolutePath(arguments, "source_path");
                    if (!path.Succeeded())
                        return Mcp::Failure(path);
                    const bool activeSaved =
                        arguments.value("source").toString("saved") == "saved" && project_.archiveSession_ &&
                        path.value->lexically_normal() == project_.sourceArchivePath_.lexically_normal() &&
                        arguments["expected_source_sha256"].toString().toStdString() ==
                            project_.archiveSession_->SourceSha256();
                    if (current || activeSaved) {
                        if (current || arguments.contains("project_identity") ||
                            arguments.contains("expected_revision")) {
                            const auto check = CheckContext(arguments, false, false);
                            if (!check["ok"].toBool())
                                return check;
                        }
                        if (!project_.archiveSession_ ||
                            path.value->lexically_normal() != project_.sourceArchivePath_.lexically_normal() ||
                            arguments["expected_source_sha256"].toString().toStdString() !=
                                project_.archiveSession_->SourceSha256())
                            return Mcp::Failure("MINIMAP_PREVIEW_STALE", "来源与活动工程不一致。");
                        auto input = Mcp::ParseMinimapPreviewArguments(arguments);
                        if (!input.Succeeded())
                            return Mcp::Failure(input);
                        if (arguments.contains("game_root"))
                            return Mcp::Failure("MINIMAP_PREVIEW_ARGUMENT", "活动工程只使用已配置的游戏目录。");
                        QtProject::MinimapPreviewOptions options;
                        options.current = current;
                        options.layers = input.value->layers;
                        options.units = input.value->units;
                        options.starts = input.value->starts;
                        options.icons = input.value->icons;
                        auto &preview = QtProject::AgentMinimapPreview(project_);
                        preview.Request(options);
                        if (preview.Pending())
                            return QJsonObject{
                                {"ok", true},
                                {"pending", true},
                                {"read_only", true},
                                {"document_revision", QString::number(project_.editRevision_.Revision())}};
                        if (!preview.ResultValue())
                            return Mcp::Failure("MINIMAP_PREVIEW_PENDING", "当前预览未就绪。");
                        if (!preview.ResultValue()->Succeeded())
                            return Mcp::Failure(*preview.ResultValue());
                        auto result =
                            Mcp::MinimapPreviewJson(*preview.ResultValue(), arguments["include_rgba"].toBool());
                        // 已保存像素可复用；文档修订标明本次查询上下文，不重开整个归档。
                        result.insert("document_revision", QString::number(project_.editRevision_.Revision()));
                        return result;
                    }
                    return handler(arguments).toObject();
                }, definition.maxRequestIdBytes, definition.maxResponseBytes);
        }
        for (auto definition : Mcp::MapRuntimeToolDefinitions()) {
            const auto name = definition.name;
            AddTool(name, definition.description, definition.permission, definition.inputSchema,
                [this, name](const QJsonObject& args) { return RuntimeTool(name, args); },
                definition.maxRequestIdBytes, definition.maxResponseBytes);
        }
        for (auto definition : Mcp::WorldViewportToolDefinitions()) {
            const auto name = definition.name;
            AddTool(name, definition.description, definition.permission, definition.inputSchema,
                [this, name](const QJsonObject& args) {
                    // 散布会改地图：与其他地图编辑一样先核对来源快照，成功后带回新的编辑修订。
                    const bool edits = name == "world_scatter_stroke";
                    const auto check = CheckContext(args, false, edits);
                    if (!check.value("ok").toBool()) return check;
                    auto result = Mcp::InvokeWorldViewportTool(name, args, {worldViewport_});
                    if (edits && result.value("ok").toBool()) {
                        const auto revision = QString::number(project_.editRevision_.Revision());
                        result.insert("document_revision", revision);
                        result.insert("revision", revision);
                    }
                    return result;
                }, definition.maxRequestIdBytes, definition.maxResponseBytes, definition.pngImageResult);
        }
        for (auto definition : Mcp::GameUiToolDefinitions()) {
            const auto name = definition.name;
            AddTool(name, definition.description, definition.permission, definition.inputSchema,
                [this, name](const QJsonObject& args) {
                    const auto check = CheckContext(args, false, false);
                    if (!check.value("ok").toBool()) return check;
                    return Mcp::InvokeGameUiTool(name, args, {gameUi_});
                }, definition.maxRequestIdBytes, definition.maxResponseBytes, definition.pngImageResult);
        }
        for (auto definition : Mcp::LuaTestToolDefinitions()) {
            const auto name = definition.name;
            AddTool(name, definition.description, definition.permission, definition.inputSchema,
                [this, name](const QJsonObject& args) {
                    const auto check = CheckContext(args, true, name == "lua_test_hot_reload");
                    if (!check.value("ok").toBool()) return check;
                    return Mcp::InvokeLuaTestTool(name, args, {luaTest_});
                }, definition.maxRequestIdBytes, definition.maxResponseBytes);
        }
        for (auto definition : Mcp::LuaFileToolDefinitions()) {
            const auto name = definition.name;
            AddTool(name, definition.description, definition.permission, definition.inputSchema,
                [this, name](const QJsonObject& args) -> QJsonObject {
                    const Mcp::LuaFileToolHost host{[this](const QString& tool, const QJsonObject& arguments) { return LuaFile(tool, arguments); }};
                    // 写入走共同写门：先提交界面草稿，再核对工程身份与修订。
                    if (name == "lua_file_write" || name == "imports_add" || name == "imports_remove" || name == "lua_folder_unlink"
                        || (name == "lua_files_delete" && !(args.value("dry_run").isBool() && args.value("dry_run").toBool()))
                        || (name == "lua_folder_link" && args.value("choice") != QJsonValue("cancel")))
                        return Write(args, false, [&] { return Mcp::InvokeLuaFileTool(name, args, host); });
                    if (Busy()) return Mcp::Failure("LIVE_EDITOR_BUSY", "地图保存或另一个写命令正在执行。");
                    const auto check = CheckContext(args, false, false);
                    if (!check.value("ok").toBool()) return check;
                    return Mcp::InvokeLuaFileTool(name, args, host);
                }, definition.maxRequestIdBytes, definition.maxResponseBytes);
        }
        for (auto definition : Mcp::CampaignToolDefinitions(server_)) {
            AddTool(definition.name, definition.description, definition.permission, definition.inputSchema,
                [handler = definition.handler](const QJsonObject& arguments) { return handler(arguments).toObject(); },
                definition.maxRequestIdBytes, definition.maxResponseBytes);
        }
        // 读表只读本机文件，不碰地图，不需要地图上下文或写锁。
        for (auto definition : Mcp::TableToolDefinitions()) {
            AddTool(definition.name, definition.description, definition.permission, definition.inputSchema,
                [handler = definition.handler](const QJsonObject& arguments) { return handler(arguments).toObject(); },
                definition.maxRequestIdBytes, definition.maxResponseBytes);
        }
        for (auto definition : Mcp::ProjectSearchToolDefinitions()) {
            const auto name = definition.name;
            AddTool(name, definition.description, definition.permission, definition.inputSchema,
                [this, name](const QJsonObject& arguments) { return ProjectSearchTool(name, arguments); },
                definition.maxRequestIdBytes, definition.maxResponseBytes);
        }
        const auto productHost = Mcp::DefaultProductToolHost();
        for (auto definition : Mcp::ProductToolDefinitions()) {
            const auto name = definition.name;
            AddTool(name, definition.description, definition.permission, definition.inputSchema,
                [name, productHost](const QJsonObject& arguments) { return Mcp::InvokeProductTool(name, arguments, productHost); },
                definition.maxRequestIdBytes, definition.maxResponseBytes);
        }
        AddTool("editor_state", "读取当前编辑器地图与修订", Mcp::ToolPermission::Query, Schema({}),
            [this](const QJsonObject&) { return State(); });
        AddTool("editor_plugins_list",
            "列出插件：内置插件和插件目录里找到的插件，含版本、来源（builtin/installed/user）、状态、原因诊断和各自登记的 MCP 工具数，"
            "以及安装目录、用户目录与是否安全模式。外部插件本版本只列出、不加载",
            Mcp::ToolPermission::Query, Schema({}),
            [this](const QJsonObject&) {
                return PluginCatalogJson(ScanEditorPlugins(project_.sourceArchivePath_), server_.ToolCountsBySource());
            });
        {
            auto removeData = IdentityProperties();
            removeData.insert("plugin", QJsonObject{{"type", "string"}, {"pattern", "^[a-z][a-z0-9]{1,31}$"}});
            removeData.insert("confirm", QJsonObject{{"type", "boolean"}});
            AddTool("editor_plugin_data_remove",
                "移除不在的插件留在当前地图里的全部数据：audastra\\<插件 id>\\ 下的成员（含它的脚本段缓存）和它登记的旧成员。"
                "整批进资源撤销栈，保存地图时生效；之后保存按没有这个插件真正重建脚本。插件在时拒绝。必须传 confirm=true",
                Mcp::ToolPermission::Edit, Schema(removeData, {"project_identity", "expected_revision", "plugin", "confirm"}),
                [this](const QJsonObject& arguments) {
                    return Write(arguments, false, [&]() -> QJsonObject {
                        if (arguments.value("confirm") != QJsonValue(true))
                            return Mcp::Failure("PLUGIN_DATA_REMOVE_UNCONFIRMED", "移除插件数据要传 confirm=true。");
                        const auto plugin = arguments.value("plugin").toString();
                        QStringList members;
                        bool cached = false;
                        for (const auto& data : project_.PluginDataInMap())
                            if (data.pluginId == plugin) { members = data.members; cached = data.hasCache; }
                        const auto rejected = project_.RemovePluginData(plugin);
                        if (!rejected.isEmpty()) return AssetRejected("PLUGIN_DATA_REMOVE_REJECTED", rejected);
                        SyncIdentity();
                        emit owner_.Changed();
                        return QJsonObject{{"ok", true}, {"plugin", plugin}, {"removed", QJsonArray::fromStringList(members)},
                            // 有缓存时保存会重新生成脚本、去掉它的段；没有缓存时编辑器认不出它以前写进脚本的代码，原脚本照旧保留。
                            {"saved", false}, {"script_rebuild_on_save", cached}, {"has_script_cache", cached},
                            {"project_identity", projectIdentity_}, {"revision", QString::number(project_.editRevision_.Revision())}};
                    });
                });
        }
        {
            auto definition = Mcp::CodeCheckToolDefinition();
            auto schema = definition.inputSchema;
            auto properties = schema.value("properties").toObject();
            properties.insert("expected_revision", IdentityProperties().value("expected_revision"));
            schema.insert("properties", properties);
            AddTool(definition.name, definition.description, definition.permission, schema,
                [this](const QJsonObject& arguments) {
                    const auto checked = CheckContext(arguments, arguments.value("source_kind").toString() == "block", false);
                    if (!checked.value("ok").toBool()) return checked;
                    Mcp::CodeCheckToolHost host;
                    host.currentBinding = [this] { return project_.CaptureCodeCheckSnapshot()->binding; };
                    host.capture = [this](Mcp::CodeCheckToolInput input) -> Result<Mcp::CodeCheckToolWork> {
                        const auto snapshot = project_.CaptureCodeCheckSnapshot();
                        if (!input.block) {
                            Services::CodeCheckRequest request;
                            request.source = {input.sourceName, std::move(input.text)}; request.language = input.language;
                            request.generation = input.generation; request.context.binding = snapshot->binding;
                            request.context.reason = "独立文本未放入地图作者代码块，仅检查正文语法。";
                            // 地图 Lua 文件用同名路径检查时，以本次正文替代地图里的旧内容。
                            auto luaSources = request.language == Services::CodeLanguage::Lua53
                                ? LuaCheckSources(QString::fromStdString(input.sourceName)) : Services::CodeCheckLuaSources{};
                            return Result<Mcp::CodeCheckToolWork>::Success({snapshot->binding, input.sourceName,
                                [snapshot, request = std::move(request), luaSources = std::move(luaSources)](std::stop_token cancel) {
                                    return request.language == Services::CodeLanguage::Lua53
                                        ? Services::CheckProjectLuaSource(snapshot, request, cancel, luaSources)
                                        : Services::CheckCode(request, cancel);
                                }});
                        }
                        if (!snapshot->triggers || !snapshot->catalog) return Result<Mcp::CodeCheckToolWork>::Failure(
                            "MCP", "CODE_CHECK_BLOCK_UNAVAILABLE", "当前地图没有冻结的作者代码来源。");
                        const Trigger::RawText* text = nullptr;
                        if (input.target.kind == Trigger::CodeBlockKind::GlobalHeader) text = &snapshot->triggers->wct.customCode;
                        else for (const auto& trigger : snapshot->triggers->triggers)
                            if (trigger.id == input.target.triggerId && trigger.customTextFlag != 0) { text = &trigger.customText; break; }
                        if (!text) return Result<Mcp::CodeCheckToolWork>::Failure("MCP", "CODE_CHECK_BLOCK_MISSING", "作者代码块不存在或仍为GUI触发器。");
                        const bool lua = snapshot->map && snapshot->map->Settings() && snapshot->map->Settings()->scriptLanguage == 1;
                        if (lua != (input.language == Services::CodeLanguage::Lua53)) return Result<Mcp::CodeCheckToolWork>::Failure(
                            "MCP", "CODE_CHECK_LANGUAGE_MISMATCH", "代码块语言与当前地图语言不同；未把JASS当Lua或反向检查。");
                        if (!input.hasText) input.text = Trigger::TriggerCodeEditor::NormalizedText(*text);
                        auto cache = project_.SharedCodeCheckCache();
                        const auto key = Services::CodeCheckTargetSourceName(input.target);
                        // 与代码编辑器相同：Lua 代码块另做 jass.* 用法与 require 检查。
                        auto luaSources = lua ? LuaCheckSources({}) : Services::CodeCheckLuaSources{};
                        return Result<Mcp::CodeCheckToolWork>::Success({snapshot->binding, key,
                            [snapshot, cache, input = std::move(input), luaSources = std::move(luaSources)](std::stop_token cancel) {
                                return Services::CheckProjectCode(snapshot, *cache, input.target, input.text,
                                    input.language, input.generation, cancel, luaSources);
                            }});
                    };
                    return codeChecks_.Invoke(arguments, host);
                }, definition.maxRequestIdBytes, definition.maxResponseBytes);
        }
        for (auto definition : Mcp::ImportToolDefinitions()) {
            const auto name = definition.name;
            AddTool(name, definition.description, definition.permission, definition.inputSchema,
                [this, name](const QJsonObject& arguments) { return ImportTool(name, arguments); },
                definition.maxRequestIdBytes, definition.maxResponseBytes);
        }
        for (auto definition : Mcp::ObjectResourceToolDefinitions()) {
            const auto name = definition.name;
            AddTool(name, definition.description, definition.permission, definition.inputSchema,
                [this, name](const QJsonObject& arguments) {
                    if (Busy()) return Mcp::Failure("LIVE_EDITOR_BUSY", "地图写任务正在执行。");
                    return objectResources_->Invoke(name, arguments, [this] { return State(); });
                }, definition.maxRequestIdBytes, definition.maxResponseBytes);
        }
        for (auto definition : Mcp::VariableToolDefinitions()) {
            const auto name = definition.name;
            const bool write = definition.permission == Mcp::ToolPermission::Edit;
            AddTool(name, definition.description, definition.permission, definition.inputSchema,
                [this, name, write](const QJsonObject& arguments) { return VariableTool(name, arguments, write); },
                definition.maxRequestIdBytes);
        }
        for (auto definition : Mcp::MapDataToolDefinitions()) {
            const auto name = definition.name;
            const bool write = definition.permission == Mcp::ToolPermission::Edit;
            AddTool(name, definition.description, definition.permission, definition.inputSchema,
                [this, name, write](const QJsonObject& arguments) { return MapDataTool(name, arguments, write); },
                definition.maxRequestIdBytes);
        }
        for (auto definition : Mcp::MapCustomSettingsToolDefinitions()) {
            const auto name = definition.name; const bool write = definition.permission == Mcp::ToolPermission::Edit;
            AddTool(name, definition.description, definition.permission, definition.inputSchema,
                [this, name, write](const QJsonObject& arguments) { return CustomSettingsTool(name, arguments, write); }, definition.maxRequestIdBytes);
        }
        for (auto definition : Mcp::PlacementToolDefinitions()) {
            const auto name = definition.name;
            AddTool(name, definition.description, definition.permission, definition.inputSchema,
                [this, name](const QJsonObject& arguments) { return PlacementTool(name, arguments); },
                definition.maxRequestIdBytes);
        }
        for (auto definition : Mcp::AuxiliaryToolDefinitions()) {
            const auto name = definition.name;
            AddTool(name, definition.description, definition.permission, definition.inputSchema,
                [this, name](const QJsonObject& arguments) { return AuxiliaryTool(name, arguments); },
                definition.maxRequestIdBytes, definition.maxResponseBytes);
        }
        for (auto definition : Mcp::TerrainEditToolDefinitions()) {
            const auto name = definition.name;
            const bool write = definition.permission == Mcp::ToolPermission::Edit;
            AddTool(name, definition.description, definition.permission, definition.inputSchema,
                [this, name, write](const QJsonObject& arguments) { return TerrainTool(name, arguments, write); },
                definition.maxRequestIdBytes, definition.maxResponseBytes);
        }
        {
            auto queryMarkers = IdentityProperties();
            queryMarkers.insert("offset", QJsonObject{{"type", "integer"}, {"minimum", 0}, {"maximum", 65536}});
            AddTool("editor_query_minimap_markers", "列出当前小地图图标的原始类型、坐标、BGRA 和来源，每页最多 256 条。",
                Mcp::ToolPermission::Query, Schema(queryMarkers, {"project_identity", "expected_revision"}),
                [this](const QJsonObject& arguments) -> QJsonObject {
                    if (Busy()) return Mcp::Failure("LIVE_EDITOR_BUSY", "地图写任务正在执行。");
                    const auto check = CheckContext(arguments, false, false);
                    if (!check.value("ok").toBool()) return check;
                    const int offset = arguments.contains("offset") ? arguments.value("offset").toInt(-1) : 0;
                    if (offset < 0 || offset > 65536) return Mcp::Failure("MINIMAP_MARKER_VALUE", "offset 超出范围。");
                    const auto view = project_.QueryMinimapMarkers();
                    if (!view.Succeeded() || !view.value) return Mcp::Failure(view);
                    QJsonArray rows;
                    const auto count = view.value->records.size();
                    const auto end = std::min(count, static_cast<std::size_t>(offset) + 256);
                    for (auto i = static_cast<std::size_t>(offset); i < end; ++i) {
                        const auto& marker = view.value->records[i];
                        QJsonArray bgra;
                        for (auto byte : marker.colorBgra) bgra.append(static_cast<int>(byte));
                        rows.append(QJsonObject{{"row", int(i)}, {"type", marker.typeRaw},
                            {"x", marker.positionRaw[0]}, {"y", marker.positionRaw[1]}, {"bgra", bgra},
                            {"origin", view.value->origins[i] == Services::MinimapMarkerOrigin::Generated ? "generated" :
                                view.value->origins[i] == Services::MinimapMarkerOrigin::Author ? "author" : "legacy"}});
                    }
                    return {{"ok", true}, {"count", int(count)}, {"rows", rows}, {"next_offset", int(end)},
                        {"legacy_preserved", view.value->legacy}, {"marker_revision", QString::fromStdString(view.value->revision)}};
                });
            auto editMarkers = IdentityProperties();
            editMarkers.insert("operation", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"add", "move", "remove", "reset"}},
                {"description", "reset 丢掉手动图标，全部改回按单位自动生成；不用填行号和坐标。"}});
            editMarkers.insert("marker_revision", QJsonObject{{"type", "string"}, {"minLength", 64}, {"maxLength", 64}});
            for (auto key : {"row", "type", "x", "y"}) editMarkers.insert(key, QJsonObject{{"type", "integer"}, {"minimum", 0}});
            editMarkers.insert("bgra", QJsonObject{{"type", "array"}, {"minItems", 4}, {"maxItems", 4},
                {"items", QJsonObject{{"type", "integer"}, {"minimum", 0}, {"maximum", 255}}}});
            AddTool("editor_edit_minimap_marker", "按查询所得图标修订增删移一个图标，或者全部恢复成自动图标，使用编辑器的资源撤销栈。",
                Mcp::ToolPermission::Edit, Schema(editMarkers, {"project_identity", "expected_revision", "marker_revision", "operation"}),
                [this](const QJsonObject& arguments) {
                    return Write(arguments, false, [&]() -> QJsonObject {
                        using namespace Services;
                        MinimapMarkerEdit edit{};
                        const auto operation = arguments.value("operation").toString();
                        const auto row = arguments.value("row").toInt(-1);
                        if (operation == "add") edit.operation = MinimapMarkerOperation::Add;
                        else if (operation == "move" && row >= 0) edit.operation = MinimapMarkerOperation::Move;
                        else if (operation == "remove" && row >= 0) edit.operation = MinimapMarkerOperation::Remove;
                        else if (operation == "reset") edit.operation = MinimapMarkerOperation::Reset;
                        else return Mcp::Failure("MINIMAP_MARKER_VALUE", "操作不明或缺少有效行号。");
                        edit.row = row < 0 ? 0 : static_cast<std::size_t>(row);
                        edit.value.typeRaw = arguments.value("type").toInt(-1);
                        edit.value.positionRaw = {arguments.value("x").toInt(-1), arguments.value("y").toInt(-1)};
                        if (edit.operation == MinimapMarkerOperation::Add) {
                            const auto color = arguments.value("bgra").toArray();
                            if (color.size() != 4) return Mcp::Failure("MINIMAP_MARKER_VALUE", "BGRA 需要四个整数。");
                            for (int i = 0; i < 4; ++i) {
                                const auto byte = color[i].toInt(-1);
                                if (byte < 0 || byte > 255) return Mcp::Failure("MINIMAP_MARKER_VALUE", "BGRA 每项须在 0 至 255 内。");
                                edit.value.colorBgra[i] = static_cast<std::uint8_t>(byte);
                            }
                        }
                        const auto status = project_.EditMinimapMarkers(arguments.value("marker_revision").toString().toStdString(),
                            std::span(&edit, 1));
                        if (!status.Succeeded()) return Mcp::Failure(status);
                        return {{"ok", true}, {"revision", QString::number(project_.editRevision_.Revision())}};
                    });
                });
        }
        // 参数转换型的地图工具（LiveEditorWarVKTools.h）：补上身份与修订参数，写命令走统一写锁。
        const auto addLiveTool = [this](const LiveWarVKTool& definition) {
            auto properties = IdentityProperties();
            for (auto field = definition.properties.begin(); field != definition.properties.end(); ++field)
                properties.insert(field.key(), field.value());
            auto required = definition.required;
            required.prepend("expected_revision"); required.prepend("project_identity");
            AddTool(definition.name, definition.description, definition.permission, Schema(properties, required),
                [this, definition](const QJsonObject& arguments) -> QJsonObject {
                    if (definition.handler) return Write(arguments, false, [&] { return definition.handler(project_, arguments); });
                    if (Busy()) return Mcp::Failure("LIVE_EDITOR_BUSY", "地图写任务正在执行。");
                    const auto check = CheckContext(arguments, false, false);
                    return check.value("ok").toBool() ? definition.query(project_, arguments) : check;
                });
        };
        // 官方插件包的原生 Agent 工具（R4 第 3 项）：名字、说明和参数来自包里的 tools/*.json，处理函数按（插件 id，工具名）
        // 在下面这张表里查（允许清单 Plugins/OfficialNativeParts.h，R5 搬进 WarVK 的原生 DLL 后删除）。插件包没装、装坏了
        // 或作者关了入口时不登记；地图里已有的数据照常保存。
        auto nativeHandlers = WarVKNativeToolHandlers();
        // 只准备、不启动的联动测试：转给测试服务（MapTestAgentActions.cpp）。
        nativeHandlers.push_back({War3Map::Plugins::kWarVKPluginId, "map_test_prepare_warvk_link", {}, {},
            [this](const QJsonObject& arguments) -> QJsonObject {
                if (Busy()) return Mcp::Failure("LIVE_EDITOR_BUSY", "地图保存或另一个写命令正在执行。");
                const auto check = CheckContext(arguments, false, false);
                if (!check.value("ok").toBool()) return check;
                return ForwardMapTest("map_test_prepare_warvk_link", arguments);
            }});
        for (const auto& package : War3Map::Plugins::RegisteredInstalledPluginPackages().packages) {
            if (!War3Map::Plugins::PluginEntriesShown(package.id)) continue;
            toolSource_ = QString::fromStdString(package.id);
            for (const auto& declared : package.nativeTools) {
                const auto name = QString::fromStdString(declared.name);
                const auto found = std::find_if(nativeHandlers.begin(), nativeHandlers.end(),
                    [&](const NativeToolHandler& item) { return item.pluginId == package.id && item.name == name; });
                if (found == nativeHandlers.end()) continue;  // 扫描时已逐项核对过，到这里不会缺
                LiveWarVKTool definition;
                definition.name = name;
                definition.description = QString::fromStdString(declared.description);
                definition.permission = declared.permission == "edit" ? Mcp::ToolPermission::Edit
                    : declared.permission == "external" ? Mcp::ToolPermission::External : Mcp::ToolPermission::Query;
                definition.properties = QJsonDocument::fromJson(QByteArray::fromStdString(declared.properties)).object();
                for (const auto& key : declared.required) definition.required.append(QString::fromStdString(key));
                definition.query = found->query;
                definition.handler = found->handler;
                if (!found->invoke) {
                    addLiveTool(definition);
                    continue;
                }
                auto properties = IdentityProperties();
                for (auto field = definition.properties.begin(); field != definition.properties.end(); ++field)
                    properties.insert(field.key(), field.value());
                auto required = definition.required;
                required.prepend("expected_revision"); required.prepend("project_identity");
                AddTool(name, definition.description, definition.permission, Schema(properties, required), found->invoke);
            }
        }
        toolSource_ = QStringLiteral("core");
        // 插件的地图设置（R4）：通用读写，不随某个插件登记；插件不在时工具只读原字节。
        for (const auto& definition : LivePluginMapSettingsTools()) addLiveTool(definition);
        for (auto definition : Mcp::ObjectToolDefinitions()) {
            const auto name = definition.name;
            const bool write = definition.permission == Mcp::ToolPermission::Edit;
            AddTool(name, definition.description, definition.permission, definition.inputSchema,
                [this, name, write](const QJsonObject& arguments) { return ObjectTool(name, arguments, write); });
        }
        auto query = IdentityProperties();
        const auto graphQuery = Mcp::GraphQueryProperties();
        for (auto it = graphQuery.begin(); it != graphQuery.end(); ++it) query.insert(it.key(), it.value());
        AddTool("editor_query_trigger_graph",
            "查询作者当前可见的触发器（T）结构；ecas 表可用 functions（精确函数名）或 ui_layer（函数库层，如 WarVK）筛选；"
            "trigger_text 表配 trigger_id 把整个触发器导出为紧凑 T 写法；feature_text 表配 category_id 把整个类别导出为功能写法；"
            "code 表列出作者自己写的代码（地图头与自定义代码触发器，match 找含某段文字的行），配 trigger_id 或 block_kind=header 按行给正文，"
            "T 触发器加 generated=true 给出它保存时会生成的代码；"
            "presets 表（可配 type）列预设；function_examples 表配 functions 给出本图里的真实用法原句；"
            "outline 表列出全部类别和触发器的名字与编号，可用 match 按名字筛选，也可用 start/limit 分页；"
            "batch_remove_audit 表配 trigger_ids/category_ids/variable_ids 一次对整批待删目标做删除审计（只预处理整图一次，同批互相引用不误报）；"
            "legacy_trigger_references 表（可配 trigger_id）列出旧版本编辑器写法的触发器引用，附带可直接交给 editor_edit_trigger_graph 的改正 operations", Mcp::ToolPermission::Query,
            Mcp::WithGraphQueryDefinitions(Schema(query, {"project_identity", "expected_revision", "table"})),
            [this](const QJsonObject& arguments) { return Query(arguments); });
        auto edit = Mcp::GraphOperationSchema();
        auto properties = edit.value("properties").toObject();
        const auto identity = IdentityProperties();
        for (auto it = identity.begin(); it != identity.end(); ++it) properties.insert(it.key(), it.value());
        edit.insert("properties", properties);
        properties.insert("dry_run", QJsonObject{{"type", "boolean"}, {"default", false}});
        edit.insert("properties", properties);
        edit.insert("required", QJsonArray{"project_identity", "expected_revision", "expected", "operations"});
        AddTool("editor_edit_trigger_graph", "在共用撤销栈中整批编辑触发器（T）；insert_text / replace_trigger_text 可用紧凑 T 写法一次写入整段逻辑，apply_feature_text 一次写入一个功能的变量与多个触发器；"
            "patch_code 按行局部改作者已有的代码（行号取自 code 表），只在作者要求改这段代码时用，新逻辑仍写 T；"
            "作者明确要求写代码时，整批带 allow_new_code=true：自定义代码语句可以写新代码（一条一行），replace_trigger_code 把整个触发器写成代码"
            "（不给 text 就照保存时生成的代码原样转，作者能再转回 T）",
            Mcp::ToolPermission::Edit, edit,
            [this](const QJsonObject& arguments) { return Edit(arguments); });
        {
            auto batchDeleteProps = IdentityProperties();
            const auto extra = Mcp::TriggerBatchDeleteProperties();
            for (auto it = extra.begin(); it != extra.end(); ++it) batchDeleteProps.insert(it.key(), it.value());
            AddTool("triggers_batch_delete",
                "在共用撤销栈中一次原子批量删除触发器（最多512个）与分类（最多128个）；delete_category_triggers=true（默认）时自动连同分类内全部触发器一并删除。"
                "先用 editor_query_trigger_graph 的 batch_remove_audit 一次取证，再用 code_audits 提交整批确认；同批内互相引用不误报，外部存活引用或证据缺口时整批拒绝。dry_run=true 只预检不发布",
                Mcp::ToolPermission::Edit, Schema(batchDeleteProps, {"project_identity", "expected_revision"}),
                [this](const QJsonObject& arguments) { return BatchDeleteTriggers(arguments); });
        }
        {
            // 与 editor_edit_trigger_graph 相同的批次字段，另加检查任务字段；批次只用于私有候选，不发布。
            auto checkSchema = Mcp::GraphOperationSchema();
            auto checkProperties = checkSchema.value("properties").toObject();
            for (auto it = identity.begin(); it != identity.end(); ++it) checkProperties.insert(it.key(), it.value());
            const auto codeCheck = Mcp::CodeCheckToolDefinition().inputSchema.value("properties").toObject();
            for (const auto* key : {"action", "request_id", "offset", "limit"}) checkProperties.insert(key, codeCheck.value(key));
            checkProperties.insert("wait_ms", QJsonObject{{"type", "integer"}, {"minimum", 0}, {"maximum", 60000}});
            checkSchema.insert("properties", checkProperties);
            checkSchema.insert("required", QJsonArray{"project_identity", "expected_revision"});
            AddTool("editor_check_trigger_graph",
                "按保存链生成整图脚本并做同一 JASS 检查（模板与函数库同保存）；可附 operations 批次，只在私有副本上应用、不发布。"
                "submit 返回 request_id，status 读取结果，wait_ms 可直接等待；报错落在 T 语句上时带 t 字段（trigger_text 导出的行列与函数名）",
                Mcp::ToolPermission::Query, checkSchema, [this](const QJsonObject& arguments) { return CheckTriggers(arguments); });
        }
        auto save = IdentityProperties(); save.insert("path", StringSchema()); save.insert("in_place", QJsonObject{{"type", "boolean"}, {"default", false}});
        save.insert("runtime_purpose", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"normal", "internal_validation"}}, {"default", "normal"}});
        save.insert("keep_original_minimap", QJsonObject{{"type", "boolean"}, {"default", false}});
        save.insert("rebuild_terrain_shadow", QJsonObject{{"type", "boolean"}, {"default", false}});
        save.insert("accept_stock_functions", QJsonObject{{"type", "boolean"}, {"default", false}});
        save.insert("replace_changed_file", QJsonObject{{"type", "boolean"}, {"default", false}});
        save.insert("lua_delete_sha256", QJsonObject{{"type", "string"}, {"pattern", "^[0-9a-f]{64}$"}});
        AddTool("editor_save_map", "通过原编辑器地图保存服务写回或另存；只因小地图无法生成而失败（MINIMAP_RISK_SAVE_AVAILABLE）时，"
            "作者同意后可传 keep_original_minimap=true 保留原小地图继续保存；rebuild_terrain_shadow=true 通过同一保存链重算阴影。"
            "没有 YDWE 时要把脚本里 YDWE 的写法换回暴雪原版（SCRIPT_STOCK_FUNCTIONS_CONFIRM_REQUIRED），作者同意后传 accept_stock_functions=true。"
            "打开以后别的程序存过这张图时，写回会被拒绝（MAP_FILE_CHANGED_OUTSIDE）；作者同意换掉它才传 replace_changed_file=true，它现在的样子会先备份。"
            "源图是带官方签名的原版地图时，保存结果不带签名，warnings 里有 MAP_SAVE_STRONG_SIGNATURE_DROPPED", Mcp::ToolPermission::Save,
            Schema(save, {"project_identity", "expected_revision"}), [this](const QJsonObject& arguments) { return Save(arguments); });
        auto catalog = IdentityProperties();
        catalog.insert("kind", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"event", "condition", "action", "call"}}});
        catalog.insert("search", StringSchema()); catalog.insert("start", QJsonObject{{"type", "integer"}});
        catalog.insert("limit", QJsonObject{{"type", "integer"}, {"minimum", 1}, {"maximum", 128}});
        AddTool("editor_get_ui_catalog", "查询当前地图实际生效的 T 函数签名；不给 kind 时搜索事件、条件、动作和函数全部种类", Mcp::ToolPermission::Query,
            Schema(catalog, {"project_identity", "expected_revision"}), [this](const QJsonObject& arguments) { return Catalog(arguments); });
        registeredNames_.sort();
    }

    EditorProject& project_;
    LiveEditorTools& owner_;
    QPointer<LiveEditorTools> ownerHandle_;
    Mcp::McpServer server_;
    std::function<bool(const std::filesystem::path&, bool, bool, bool)> save_;
    std::function<bool(const std::filesystem::path&)> validationSave_;
    std::function<bool()> beforeWrite_;
    std::function<void(ObjectDeletionRequest, std::function<void(const Status&)>)> askDeletion_;
    std::function<QJsonObject(bool)> luaTest_;
    std::function<QJsonObject(const QString&, const QJsonObject&)> mapTest_;
    std::function<QJsonObject(const QString&, const QJsonObject&)> worldViewport_;
    std::function<QJsonObject(const QString&, const QJsonObject&)> gameUi_;
    ProjectSearchRevisionQuery projectSearchRevision_;
    ProjectSearchPageQuery projectSearchQuery_;
    ProjectSearchPrepare projectSearchPrepare_;
    std::function<bool()> projectSearchCurrent_;
    bool waitingForSearch_ = false;
    std::shared_ptr<const int> projectSearchToken_;
    std::function<QJsonObject()> roomState_;
    std::function<bool()> joining_;
    std::function<QString(const QString&)> forbidden_;
    QSet<QString> editTools_, queryTools_; // 会改地图的工具、只查询的工具
    std::deque<LiveEditorTools::RoomChange> roomChanges_; // 联机时别人的修改，按先后；只留最近的
    std::deque<std::pair<QString, std::uint64_t>> givenTokens_; // 最近给出过的令牌各对应哪一版
    QString bindingKey_, bindingContentKey_;
    std::optional<Trigger::TriggerGraphBinding> cachedBinding_;
    QString snapshotContentKey_;
    std::shared_ptr<const TriggerDocument> cachedDoc_;
    std::shared_ptr<const Trigger::UiCatalog> cachedCatalog_;
    struct ToolMeta {
        QString title;
        bool tokenable = false;
        bool withBinding = false;
        QStringList tokenFields;
        std::size_t maxResponseBytes = 0;
    };
    QHash<QString, ToolMeta> toolMeta_;
    std::vector<QThread*> activeWorkers_;
    std::vector<QTimer*> activeTimers_;
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
    bool shuttingDown_ = false;
    QStringList registeredNames_;
    // 正在登记的工具属于哪个插件；内置为 core。
    QString toolSource_ = QStringLiteral("core");
    bool busy_ = false;
    QString projectIdentity_;
    std::filesystem::path root_, archive_, uiRoot_;
    QString absentPluginsKey_;
    QJsonArray absentPlugins_;
    std::uint64_t generation_ = 0;
    TriggerDocument* document_ = nullptr;
    Trigger::UiCatalog* catalog_ = nullptr;
    std::string configSha_;
    Mcp::CodeCheckToolSession codeChecks_;
    std::shared_ptr<Services::BatchRemovalPreprocessCache> batchRemovalCache_ =
        std::make_shared<Services::BatchRemovalPreprocessCache>();
    bool waitingForCheck_ = false;
    std::unique_ptr<LiveObjectResourceTools> objectResources_;
};

LiveEditorTools::LiveEditorTools(QtProject::EditorProject& project, QObject* parent)
    : QObject(parent), impl_(std::make_shared<Impl>(project, *this)) {}
LiveEditorTools::~LiveEditorTools() {
    if (impl_) impl_->Shutdown();
}
Mcp::McpServer& LiveEditorTools::Server() noexcept { return impl_->Server(); }
void LiveEditorTools::SetSaveHandler(std::function<bool(const std::filesystem::path&, bool, bool, bool)> handler) { impl_->SetSaveHandler(std::move(handler)); }
void LiveEditorTools::SetValidationSaveHandler(std::function<bool(const std::filesystem::path&)> handler) { impl_->SetValidationSaveHandler(std::move(handler)); }
void LiveEditorTools::SetLuaTestHandler(std::function<QJsonObject(bool)> handler) { impl_->SetLuaTestHandler(std::move(handler)); }
void LiveEditorTools::SetMapTestHandler(std::function<QJsonObject(const QString&, const QJsonObject&)> handler) { impl_->SetMapTestHandler(std::move(handler)); }
void LiveEditorTools::SetWorldViewportHandler(std::function<QJsonObject(const QString&, const QJsonObject&)> handler) {
    impl_->SetWorldViewportHandler(std::move(handler));
}
void LiveEditorTools::SetGameUiHandler(std::function<QJsonObject(const QString&, const QJsonObject&)> handler) {
    impl_->SetGameUiHandler(std::move(handler));
}
void LiveEditorTools::SetBeforeWrite(std::function<bool()> handler) { impl_->SetBeforeWrite(std::move(handler)); }
void LiveEditorTools::SetDeletionQuestion(std::function<void(ObjectDeletionRequest, std::function<void(const Status&)>)> ask) {
    impl_->SetDeletionQuestion(std::move(ask));
}
void LiveEditorTools::SetProjectSearchQuery(ProjectSearchRevisionQuery revision, ProjectSearchPageQuery query,
    ProjectSearchPrepare prepare, std::function<bool()> current) {
    impl_->SetProjectSearchQuery(std::move(revision), std::move(query), std::move(prepare), std::move(current));
}
void LiveEditorTools::SetPolicy(Mcp::ToolPolicy policy) { impl_->SetPolicy(std::move(policy)); }
void LiveEditorTools::SetSkillRoot(const std::filesystem::path& root) { Mcp::RegisterAllResources(impl_->Server(), root); }
QJsonObject LiveEditorTools::Invoke(const QString& name, const QJsonObject& arguments) {
    const auto invocation = impl_; // 仅当前 Invoke 保住原 server/handler，退出后按原 shutdown 语义释放。
    return invocation->Invoke(name, arguments);
}
void LiveEditorTools::InvokeAsync(const QString& name, const QJsonObject& arguments, std::function<void(QJsonObject)> done) {
    const auto invocation = impl_;
    invocation->InvokeAsync(name, arguments, std::move(done));
}
QJsonArray LiveEditorTools::Tools() { return impl_->Tools(); }
QStringList LiveEditorTools::RegisteredToolNames() const { return impl_->RegisteredToolNames(); }
void LiveEditorTools::NoteRoomChange(RoomChange change) { impl_->NoteRoomChange(std::move(change)); }
bool LiveEditorTools::Writing() const noexcept { return impl_->Writing(); }
void LiveEditorTools::SetRoomState(std::function<QJsonObject()> provider) { impl_->SetRoomState(std::move(provider)); }
void LiveEditorTools::HoldWhile(std::function<bool()> joining, std::function<QString(const QString& tool)> forbidden) { impl_->HoldWhile(std::move(joining), std::move(forbidden)); }

bool LiveEditorTools::RegisterPluginTool(const QString& pluginId, const QString& name, const QString& description,
    Mcp::ToolPermission permission, QJsonObject inputSchema, std::function<QJsonObject(const QJsonObject&)> handler) {
    return impl_->RegisterPluginTool(pluginId, name, description, permission, std::move(inputSchema), std::move(handler));
}

} // namespace War3Map::QtApp
