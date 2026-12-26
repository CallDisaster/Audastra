#include "EditorProject.h"
#include "../QtCommon/OwnedWork.h"
#include "../QtCommon/DiagnosticTimings.h"
#include "MapSaveJob.h"

#include "War3MapCore/MapData/MapDataEditSession.h"
#include "War3MapCore/Parallel.h"
#include "War3MapCore/PluginEntries.h"
#include "War3MapCore/Plugins/PluginMapData.h"
#include "War3MapCore/Script/ScriptPipeline.h"
#include "War3MapCore/Services/ScriptSavePreparation.h"
#include "War3MapCore/Text/SourceEncoding.h"
#include "War3MapCore/Trigger/TriggerDocument.h"
#include "War3MapCore/Trigger/UiCatalog.h"

#include <utility>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>

#include <algorithm>

// 界面线程仅冻结当前工程文档；工具链、游戏数据与工作目录由无 Qt 的共用服务准备。
namespace War3Map::QtProject {
namespace {

// 与 MapCopySave.cpp 的 kObjectTypes 同序：单位、技能、物品、魔法效果、科技、装饰物、可破坏物。
constexpr std::size_t kUnitIndex = 0;
constexpr std::size_t kAbilityIndex = 1;
constexpr std::size_t kItemIndex = 2;

struct ScriptSourceDeclarations {
    std::vector<Script::ScriptProfileSourceEncoding> encodings;
    std::vector<Script::ScriptProfileIncludeAccess> access;
};
Result<ScriptSourceDeclarations> ReadSourceDeclarations(const QString& fileName) {
    using Output = Result<ScriptSourceDeclarations>;
    const auto path = std::filesystem::path(fileName.toStdWString());
    const auto fail = [&](std::string message) {
        auto result = Output::Failure("ScriptSave.Prepare", "SCRIPT_SOURCE_ENCODINGS_FILE_INVALID", std::move(message));
        result.diagnostics.back().origin = OriginSpan{path}; return result;
    };
    if (!path.is_absolute()) return fail("来源编码声明文件须为明确绝对路径。");
    QFile file(fileName);
    if (!file.open(QIODevice::ReadOnly)) return fail("无法读取来源编码声明文件，未退回默认编码。");
    constexpr qint64 limit = 1024 * 1024;
    if (file.size() < 0 || file.size() > limit) return fail("来源编码声明文件超过1MiB预算。");
    const auto bytes = file.read(limit + 1);
    if (bytes.size() > limit || file.error() != QFileDevice::NoError) return fail("声明文件读取失败或超过预算。");
    const std::string_view text(bytes.constData(), static_cast<std::size_t>(bytes.size()));
    for (std::uint32_t at = 0; at < text.size();) {
        auto scalar = Text::ReadSourceScalar(text, at, Text::SourceEncoding::Utf8);
        if (!scalar.Succeeded() || !scalar.value) return fail("来源编码声明文件必须为有效UTF-8 JSON。");
        at += scalar.value->bytes;
    }
    QJsonParseError error;
    const auto json = QJsonDocument::fromJson(bytes, &error);
    if (error.error != QJsonParseError::NoError || !json.isObject()) return fail("来源编码声明文件须为JSON对象。");
    const auto object = json.object();
    if (object.isEmpty() || object.size() != static_cast<int>(object.contains("source_encodings"))
        + static_cast<int>(object.contains("include_access"))
        || (object.contains("source_encodings") && !object.value("source_encodings").isArray())
        || (object.contains("include_access") && !object.value("include_access").isArray()))
        return fail("声明文件仅允许source_encodings与include_access数组，不允许工具、版本或UI覆盖字段。");
    const auto entries = object.value("source_encodings").toArray();
    if (entries.size() > 1024) return fail("来源编码声明超过1024项。");
    std::vector<Script::ScriptProfileSourceEncoding> declarations;
    for (const auto& entry : entries) {
        if (!entry.isObject()) return fail("来源编码声明项须为对象。");
        const auto item = entry.toObject();
        if (item.size() != 2 || !item.value("path").isString() || !item.value("encoding").isString())
            return fail("来源声明项只接受path与encoding字符串。");
        auto declaration = Services::ParseScriptSourceEncodingDeclaration(
            std::filesystem::path(item.value("path").toString().toStdWString()), item.value("encoding").toString().toStdString());
        if (!declaration.Succeeded() || !declaration.value) return {{}, std::move(declaration.diagnostics)};
        declarations.push_back(std::move(*declaration.value));
    }
    auto normalized = Services::NormalizeScriptSourceEncodingDeclarations(std::move(declarations));
    if (!normalized.Succeeded() || !normalized.value) return {{}, std::move(normalized.diagnostics)};
    const auto accessEntries = object.value("include_access").toArray();
    if (accessEntries.size() > 128) return fail("普通include范围声明超过128项。");
    std::vector<Script::ScriptProfileIncludeAccess> access;
    for (const auto& entry : accessEntries) {
        if (!entry.isObject()) return fail("include范围声明项须为对象。");
        const auto item = entry.toObject();
        if (item.size() != 3 + static_cast<int>(item.contains("required"))
            || !item.value("path").isString() || !item.value("kind").isString() || !item.value("encoding").isString()
            || (item.contains("required") && !item.value("required").isBool()))
            return fail("include范围项只接受path、kind、encoding字符串与可选required布尔值。");
        auto declaration = Services::ParseScriptIncludeAccessDeclaration(
            std::filesystem::path(item.value("path").toString().toStdWString()),
            item.value("kind").toString().toStdString(), item.value("encoding").toString().toStdString(),
            item.value("required").toBool(true));
        if (!declaration.Succeeded() || !declaration.value) return {{}, std::move(declaration.diagnostics)};
        access.push_back(std::move(*declaration.value));
    }
    auto normalizedAccess = Services::NormalizeScriptIncludeAccessDeclarations(std::move(access));
    if (!normalizedAccess.Succeeded() || !normalizedAccess.value) return {{}, std::move(normalizedAccess.diagnostics)};
    return Output::Success({std::move(*normalized.value), std::move(*normalizedAccess.value)});
}

} // namespace

EditorProject::ScriptRebuild EditorProject::PrepareScriptRebuild(MapSaveJob& job) {
    QtCommon::DiagnosticTimingScope declarationsTiming("save-prepare-script-declarations");
    Services::ScriptSaveInputSources sources;
    if (luaMapTarget_) {
        if (luaMapTargetSource_ != sourceArchivePath_) {
            AddDiagnostic(tr("错误"), tr("构建"), tr("LUA_MAP_TARGET_SOURCE_CHANGED"),
                tr("当前Lua档案属于另一张地图，请为当前地图重新选择或清除档案。"));
            return ScriptRebuild::Failed;
        }
        sources.luaTarget = luaMapTarget_;
    }
    sources.documentRevision = editRevision_.Revision();
    // 仅进程读取；文件是提交配置，任务拥有其typed声明，不声称编译期仍持有文件租约。
    const auto processFile = qEnvironmentVariable("FORGE_SCRIPT_SOURCE_ENCODINGS_FILE");
    const auto declarationFile = processFile.isEmpty()
        ? QSettings{}.value("script/sourceEncodingsFile").toString() : processFile;
    if (!declarationFile.isEmpty()) {
        auto declarations = ReadSourceDeclarations(declarationFile);
        AddDiagnostics(declarations.diagnostics);
        if (!declarations.Succeeded() || !declarations.value) return ScriptRebuild::Failed;
        scriptSourceEncodings_ = std::move(declarations.value->encodings);
        scriptSourceIncludeAccess_ = std::move(declarations.value->access);
        scriptSourceEncodingsFile_ = std::filesystem::path(declarationFile.toStdWString());
    } else if (!scriptSourceEncodingsFile_.empty()) {
        scriptSourceEncodings_.clear();
        scriptSourceIncludeAccess_.clear();
        scriptSourceEncodingsFile_.clear();
    }
    sources.sourceEncodings = scriptSourceEncodings_;
    declarationsTiming.Finish();
    QtCommon::DiagnosticTimingScope cloneTiming("save-prepare-script-clones");
    sources.includeAccess = scriptSourceIncludeAccess_;
    // 触发器、函数目录和各类物编各复制一份给后台用；只读、互不相关，分给各核同时复制。
    const auto records = [&job](std::size_t index) {
        std::vector<ObjectData::ObjectRecord> objects;
        if (job.nextBaselines[index]) {
            objects.assign(job.nextBaselines[index]->Objects().begin(), job.nextBaselines[index]->Objects().end());
        }
        return objects;
    };
    const auto editableInput = [&](std::size_t index) -> std::unique_ptr<ObjectData::LniObjectDocument> {
        if (!objectDocuments_[index]) return {};
        // 能修改不等于模板可以整类替换（第 3 版、带有认不出的字段结尾标记的）。脚本查询仍读取当前值，
        // 模板的完整基线资格单独检查，不能从一般编辑能力推定。
        if (job.nextBaselines[index]
            && !job.nextBaselines[index]->Supports(ObjectData::NativeObjectOperation::ReplaceFromTemplate)) return {};
        const auto type = static_cast<ObjectData::ObjectType>(index);
        if (!job.nextBaselines[index] && job.archive
            && job.archive->HasMember(ObjectData::NativeFileName(type))) return {};
        return std::make_unique<ObjectData::LniObjectDocument>(*objectDocuments_[index]);
    };
    ParallelForIndex(kObjectTypeCount + 5, [&](std::size_t task) {
        if (task < kObjectTypeCount) sources.editableInputs[task] = editableInput(task);
        else if (task == kObjectTypeCount) {
            if (triggerDocument_) sources.triggers = std::make_unique<Trigger::TriggerDocument>(*triggerDocument_);
        } else if (task == kObjectTypeCount + 1) {
            if (uiCatalog_) sources.catalog = std::make_unique<Trigger::UiCatalog>(*uiCatalog_);
        } else if (task == kObjectTypeCount + 2) sources.units = records(kUnitIndex);
        else if (task == kObjectTypeCount + 3) sources.items = records(kItemIndex);
        else sources.abilities = records(kAbilityIndex);
    });
    sources.documentRevision = editRevision_.Revision();
    if (sources.catalog) sources.layers = sources.catalog->Layers();
    if (!uiLibraryPackages_.empty()) {
        sources.expectedEffectiveLayers = UiLibrary::EffectiveLayers(
            uiLibraryGlobal_, uiLibraryMapOnly_, uiLibraryPackages_);
    }

    testScenarioPlan_.reset();
    if (testScenario_) {
        // 测试场景只加进本次生成用的副本，必须真正重建脚本，不能沿用源脚本把场景丢掉。
        auto request = std::move(*testScenario_);
        testScenario_.reset();
        if (!sources.triggers || !sources.catalog) {
            AddDiagnostic(tr("错误"), tr("测试"), QStringLiteral("MAP_TEST_SCENARIO_INPUT"), tr("缺少已解析的触发器或函数目录，测试场景没有编入。"));
            return ScriptRebuild::Failed;
        }
        const auto mapObjects = CaptureTriggerMapObjectReferences();
        auto plan = Services::AddMapTestScenarioTrigger(*sources.triggers, *sources.catalog, request,
            mapObjects.Succeeded() && mapObjects.value ? mapObjects.value->get() : nullptr);
        AddDiagnostics(plan.diagnostics);
        if (!plan.Succeeded() || !plan.value) return ScriptRebuild::Failed;
        testScenarioPlan_ = std::move(*plan.value);
    }
    cloneTiming.Finish();
    QtCommon::DiagnosticTimingScope optionsTiming("save-prepare-script-options");
    // 恢复的工程编辑内嵌定义，但各界面层的 jass（注入与 include）只在本机数据根里，与 YDWE 按层加 include 一致。
    sources.toolRoot = ScriptToolRoot();
    sources.uiRoot = ScriptToolRoot();
    sources.gameRoot = war3GameRoot_;
    if (job.archive) sources.scriptMember = Script::MapScriptMemberName(*job.archive);
    // 触发器和地图初始化有修改时必须真正重建；不能把 WTG 已保存冒充游戏脚本已更新。
    // 登记为“影响脚本”的自有成员（WarVK 设置等）有待保存的修改时同样：受管初始化段只存在于生成的脚本里。
    // 不在的插件的成员只有“移除插件数据”（和恢复）能动：源脚本里可能还带着它按缓存插回的段，同样要真正重建。
    const auto ownedRegistry = Plugins::RuntimeOwnedMembers();
    const auto& owned = *ownedRegistry;
    const auto affectsScript = [&](const QString& path) {
        if (path.isEmpty()) return false;
        const auto name = path.toStdString();
        if (owned.AffectsScript(name)) return true;
        const auto plugin = Plugins::PluginOfMember(name, &owned);
        return plugin && !Plugins::PluginPresent(*plugin);
    };
    const bool ownedScriptPending = std::any_of(pendingImports_.begin(), pendingImports_.end(),
            [&](const PendingImport& item) { return affectsScript(item.archivePath); })
        || std::any_of(assetEdits_.begin(), assetEdits_.end(),
            [&](const AssetEdit& edit) { return affectsScript(edit.from) || affectsScript(edit.to); });
    // 联动测试的副本要真正重建受管初始化段（去掉点光），不能沿用源脚本。
    sources.omitWarVKObjects = testOmitWarVKObjects_;
    sources.allowMissingToolchain = !testScenarioPlan_ && !triggerDirty_ && !(mapEdits_ && mapEdits_->IsDirty()) && !ownedScriptPending
        && !testOmitWarVKObjects_ && !testRebuildScript_;
    if (!triggerDocument_) sources.unreadTriggers = triggerStatus_.toStdString();

    job.preserveUnaffectedScript = !testScenarioPlan_;
    optionsTiming.Finish();
    // job和sources均已自持有深副本；worker不读取this、QSettings或当前工程文档。
    auto prepared = QtCommon::RunOwnedWork([&job, sources = std::move(sources)]() mutable {
        QtCommon::DiagnosticTimingScope captureTiming("save-prepare-script-capture");
        return Services::PrepareScriptSaveInputs(job, std::move(sources));
    });
    AddDiagnostics(prepared.diagnostics);
    if (!prepared.Succeeded() || !prepared.value) return ScriptRebuild::Failed;
    return *prepared.value == Services::ScriptSavePreparationState::Skipped
        ? ScriptRebuild::Skipped : ScriptRebuild::Rebuilt;
}

} // namespace War3Map::QtProject
