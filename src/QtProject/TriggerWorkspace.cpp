#include "EditorProject.h"
#include "PreparedTriggerLoad.h"
#include "../QtCommon/DiagnosticTimings.h"
#include "War3MapCore/Feedback/RunLog.h"
#include "ProjectDocumentHistory.h"

#include "ProjectFileIO.h"

#include "War3MapCore/Trigger/TriggerCodec.h"
#include "War3MapCore/Trigger/UiCatalog.h"

#include <QUndoStack>

#include <algorithm>

// 触发器工作区：按 UI 数据根载入函数目录并解析 WTG/WCT。界面在 TriggerWorkspaceChanged 后重新绑定。
namespace War3Map::QtProject {

bool EditorProject::HasUiCatalogConfig(const std::filesystem::path& candidate) {
    if (candidate.empty()) {
        return false;
    }
    std::error_code error;
    try {
        return std::filesystem::is_regular_file(
            Trigger::UiCatalog::ResolveUiRoot(candidate) / "config", error);
    } catch (const std::filesystem::filesystem_error&) {
        return false;
    }
}

std::filesystem::path EditorProject::ResolveUiDataRoot() const {
    // 本次显式选择的根必须立即生效，不被项目层覆盖。
    if (HasUiCatalogConfig(activeUiDataRoot_) || Trigger::UiCatalog::IsGameRoot(activeUiDataRoot_)) {
        return activeUiDataRoot_;
    }
    // 展开地图可自带 ui/config，作为项目级 Catalog 层优先于全局后备。
    if (HasUiCatalogConfig(projectRoot_)) {
        return projectRoot_;
    }
    if (HasUiCatalogConfig(uiDataRoot_)) {
        return uiDataRoot_;
    }
    return GameUiRoot();
}

std::filesystem::path EditorProject::GameUiRoot() const {
    return uiDataRoot_.empty() && unavailableUiDataRoot_.empty() && Trigger::UiCatalog::IsGameRoot(war3GameRoot_)
        ? war3GameRoot_ : std::filesystem::path{};
}

// 分类与函数分类取自 Catalog（各层 define.txt 已在其中按层序合并），不再另读文件。
// 第三方层可以任意命名且可缺失，这里不包含任何库名或函数名白名单。
void EditorProject::RefreshUiIconMappings() {
    if (iconProvider_ == nullptr) {
        return;
    }
    iconProvider_->SetUiToolRoot(UiToolRoot());
    if (uiCatalog_ != nullptr) {
        iconProvider_->MergeCatalogCategories(*uiCatalog_);
    }
}

void EditorProject::ReplaceTriggerWorkspace(std::shared_ptr<Trigger::UiCatalog> catalog,
    std::unique_ptr<Trigger::TriggerDocument> document) {
    // 目录与文档一起替换：先通知界面解除对旧目录 / 文档的引用，再释放旧对象。
    emit TriggerDocumentAboutToChange();
    guiConversionSnapshots_.Clear();
    if (catalog) ApplyWorldEditStrings(*catalog);
    triggerDocument_ = std::move(document);
    uiCatalog_ = std::move(catalog);
    documentUndoHistory_->ResetTriggers();
    emit TriggerDocumentChanged();
}

Result<EditorProject::TriggerSource> EditorProject::ReadTriggerSource() const {
    TriggerSource source;
    const std::filesystem::path wtgPath = projectRoot_ / "map" / "war3map.wtg";
    const std::filesystem::path wctPath = projectRoot_ / "map" / "war3map.wct";
    std::error_code fileError;
    // 展开目录与打开时的来源成员一致，是否有触发器按它判断；内容按当前来源读。
    if (!std::filesystem::is_regular_file(wtgPath, fileError) || fileError ||
        !std::filesystem::is_regular_file(wctPath, fileError) || fileError) {
        return Result<TriggerSource>::Success(std::move(source));
    }
    source.present = true;
    if (archiveSession_ || readOnlyArchive_) {
        auto wtg = ReadMapMember("war3map.wtg");
        if (!wtg.Succeeded() || !wtg.value) return {{}, std::move(wtg.diagnostics)};
        auto wct = ReadMapMember("war3map.wct");
        if (!wct.Succeeded() || !wct.value) return {{}, std::move(wct.diagnostics)};
        source.wtg = std::move(*wtg.value);
        source.wct = std::move(*wct.value);
    } else {
        auto wtg = ReadProjectFileBytes(wtgPath);
        auto wct = ReadProjectFileBytes(wctPath);
        if (!wtg || !wct) return Result<TriggerSource>::Failure("Trigger", "TRIGGER_READ_FAILED", "WTG 或 WCT 不可读。");
        source.wtg = std::move(*wtg);
        source.wct = std::move(*wct);
    }
    return Result<TriggerSource>::Success(std::move(source));
}

Result<EditorProject::TriggerSource> EditorProject::ReadArchiveTriggerSource(const std::filesystem::path& workRoot,
    MapArchiveSession* session, const MpqWorkspace* readOnly) {
    TriggerSource source;
    std::error_code fileError;
    if (!std::filesystem::is_regular_file(workRoot / "map" / "war3map.wtg", fileError) || fileError ||
        !std::filesystem::is_regular_file(workRoot / "map" / "war3map.wct", fileError) || fileError) {
        return Result<TriggerSource>::Success(std::move(source));
    }
    source.present = true;
    const auto read = [&](const std::string& name) {
        return session ? ReadArchiveSessionMember(*session, name)
            : readOnly ? ReadReadOnlyArchiveMember(*readOnly, name)
            : Result<std::vector<std::byte>>::Failure("MapData", "MAP_MEMBER_UNAVAILABLE", "地图归档会话不可用，不能读取 " + name + "。");
    };
    auto wtg = read("war3map.wtg");
    if (!wtg.Succeeded() || !wtg.value) return {{}, std::move(wtg.diagnostics)};
    auto wct = read("war3map.wct");
    if (!wct.Succeeded() || !wct.value) return {{}, std::move(wct.diagnostics)};
    source.wtg = std::move(*wtg.value);
    source.wct = std::move(*wct.value);
    return Result<TriggerSource>::Success(std::move(source));
}

bool EditorProject::LoadTriggers(PreparedTriggerLoad* prepared) {
    War3Map::RunLog::SlowScope slowScope("触发器：载入");
    if (triggerUndoStack_ != nullptr) {
        triggerUndoStack_->clear();
        triggerUndoStack_->setClean();
    }
    triggerDirty_ = false;
    ReplaceTriggerWorkspace(nullptr, nullptr);
    if (iconProvider_ != nullptr) {
        // 先移除上一个 Catalog 的映射；删库或切层后不得残留旧函数。
        iconProvider_->ResetUiMappings();
    }
    const auto fail = [this](const QString& status) {
        triggerStatus_ = status;
        emit TriggerDocumentChanged();
        return false;
    };

    const std::filesystem::path uiRoot = ResolveUiDataRoot();
    // 预备结果只在数据根、字符串表与“仅本图启用”都和当场读取一致时使用，否则当场重读。
    if (prepared && (uiRoot.empty() || prepared->uiRoot != uiRoot || prepared->mapOnly != uiLibraryMapOnly_
            || prepared->strings != CurrentWorldEditStrings())) prepared = nullptr;
    auto source = prepared ? std::move(prepared->source) : ReadTriggerSource();
    if (source.Succeeded() && source.value && !source.value->present) {
        AddDiagnostic(tr("信息"), tr("触发器"), tr("TRIGGER_FILES_MISSING"),
            tr("未找到完整 WTG/WCT；物体数据仍可独立使用。"));
        return fail(tr("当前工作区没有完整的 map/war3map.wtg 与 war3map.wct。"));
    }

    if (uiRoot.empty()) {
        const auto unavailable = QString::fromStdWString(unavailableUiDataRoot_.wstring());
        const QString reason = unavailable.isEmpty()
            ? tr("还没有触发器的函数表。请设置游戏目录；地图用到 YDWE / KKWE 的函数时，再设置 YDWE / KKWE 目录。")
            : tr("设置里的 YDWE / KKWE 目录现在读不到函数表：%1。请在“设置 → YDWE / 触发器定义目录…”中重新选择；"
                 "没用到 YDWE / KKWE 的地图，也可以在那里选游戏目录，改用游戏自带的函数表。").arg(unavailable);
        AddDiagnostic(tr("警告"), tr("触发器"), tr("UI_CATALOG_NOT_FOUND"), reason);
        return fail(reason);
    }
    activeUiDataRoot_ = uiRoot;

    QtCommon::DiagnosticTimingScope catalogTiming("triggers-catalog");
    Result<Trigger::UiCatalog> loadedCatalog;
    if (prepared) {
        uiLibraryPackages_ = std::move(prepared->packages);
        uiLibraryGlobal_ = std::move(prepared->global);
        loadedCatalog = std::move(prepared->catalog);
    } else loadedCatalog = LoadEffectiveUiCatalog(uiRoot);
    catalogTiming.Finish();
    QtCommon::DiagnosticTimingScope diagnosticsTiming("triggers-diagnostics");
    AddDiagnostics(loadedCatalog.diagnostics);
    diagnosticsTiming.Finish();
    QtCommon::DiagnosticTimingScope watchTiming("triggers-watch-libraries");
    WatchUiLibraries(); // 热重载：按本次扫描到的包重新挂监视
    watchTiming.Finish();
    if (!loadedCatalog.Succeeded()) {
        return fail(tr("UI Catalog 加载失败；请查看诊断中的原始路径与层名称。"));
    }
    // 目录先生效（与旧行为一致：WTG 解析失败时仍保留已载入的目录）。
    QtCommon::DiagnosticTimingScope installTiming("triggers-install-catalog");
    ReplaceTriggerWorkspace(std::make_unique<Trigger::UiCatalog>(std::move(*loadedCatalog.value)), nullptr);
    installTiming.Finish();

    // 仅从当前 Catalog 动态补充函数→分类与分类→纹理映射。
    // 未安装的库不会被虚构，WTG 缺失定义诊断仍保留原函数名。
    if (iconProvider_ != nullptr) {
        QtCommon::DiagnosticTimingScope iconTiming("triggers-icon-mappings");
        RefreshUiIconMappings();
        AddDiagnostic(tr("信息"), tr("游戏资源"), tr("ICON_MAPPING_SUMMARY"),
            tr("已按当前 UI Catalog 动态合并图标映射：函数 %1 项 · 分类 %2 项。")
                .arg(iconProvider_->FunctionCategoryCount())
                .arg(iconProvider_->CategoryCount()));
    }

    AddDiagnostics(source.diagnostics);
    if (!source.Succeeded() || !source.value || source.value->wtg.empty() || source.value->wct.empty()) {
        AddDiagnostic(tr("错误"), tr("触发器"), tr("TRIGGER_READ_FAILED"),
            tr("WTG 或 WCT 为空/不可读，已停止解析。"));
        return fail(tr("无法完整读取 WTG/WCT。"));
    }
    const auto* wtg = &source.value->wtg;
    const auto* wct = &source.value->wct;

    Trigger::WtgWctCodec codec;
    QtCommon::DiagnosticTimingScope parseTiming("triggers-parse");
    const bool preparsed = prepared && prepared->parsed;
    auto parsed = preparsed ? std::move(*prepared->parsed) : codec.Parse(*wtg, *wct, *uiCatalog_);
    if (!parsed.Succeeded() && std::any_of(parsed.diagnostics.begin(), parsed.diagnostics.end(),
            [](const Diagnostic& diagnostic) { return diagnostic.code == "wtg.missing-ui-definition"; })) {
        std::optional<ParsedTriggers> retried;
        if (!preparsed) retried = ParseWithLocallyDisabledLibraries(uiRoot, *wtg, *wct);
        else if (prepared->retried) {
            AdoptMapOnlyLibraries(std::move(prepared->retriedMapOnly));
            retried = std::move(prepared->retried);
        }
        if (retried) {
            ReplaceTriggerWorkspace(std::move(retried->catalog), nullptr);
            parsed = Result<Trigger::TriggerDocument>::Success(std::move(*retried->document));
        }
    }
    parseTiming.Finish();
    AddDiagnostics(parsed.diagnostics);
    if (!parsed.Succeeded()) {
        const auto reason = std::ranges::find(parsed.diagnostics, DiagnosticSeverity::Error, &Diagnostic::severity);
        const bool missingFunction = std::any_of(parsed.diagnostics.begin(), parsed.diagnostics.end(),
            [](const Diagnostic& diagnostic) { return diagnostic.code == "wtg.missing-ui-definition"; });
        return fail(missingFunction && uiCatalog_ && uiCatalog_->FromGame()
            ? tr("这张地图用到了游戏没有自带的函数（名称见错误列表），多半来自 YDWE / KKWE。请在“设置 → YDWE / 触发器定义目录…”中选择 YDWE / KKWE 目录。")
            : missingFunction ? tr("WTG 引用了未安装的 UI 函数；诊断保留原函数名，请删除对应节点或补回库。")
            : tr("触发器读不出来，现在只能看：%1").arg(reason == parsed.diagnostics.end() ? tr("原因不明") : QString::fromStdString(reason->message)));
    }
    triggerStatus_.clear();
    auto catalog = std::move(uiCatalog_);
    QtCommon::DiagnosticTimingScope documentTiming("triggers-install-document");
    ReplaceTriggerWorkspace(std::move(catalog), std::make_unique<Trigger::TriggerDocument>(std::move(*parsed.value)));
    documentTiming.Finish();

    QtCommon::DiagnosticTimingScope inspectTiming("triggers-library-usage-and-inspect");
    RecordUiLibraryUsage();
    const Trigger::TriggerInspection inspection = codec.Inspect(*triggerDocument_);
    inspectTiming.Finish();
    AddDiagnostic(tr("信息"), tr("触发器"), tr("WTG_WCT_OPENED"),
        tr("WTG/WCT 已按当前动态 UI Catalog 打开：%1 个触发器、%2 个 ECA、%3 个参数；普通 GUI 节点可编辑。")
            .arg(inspection.triggerCount).arg(inspection.ecaCount).arg(inspection.argumentCount));
    AddDiagnostic(tr("信息"), tr("UI Catalog"), tr("UI_CATALOG_LOADED"),
        tr("已启用 %1 个层，解析 %2 个现有 TXT；未安装的可选层不会被硬编码补齐。")
            .arg(uiCatalog_->Layers().size()).arg(uiCatalog_->Documents().size()));
    if (triggerUndoStack_ != nullptr) {
        triggerUndoStack_->clear();
        triggerUndoStack_->setClean();
    }
    triggerDirty_ = false;
    return true;
}

} // namespace War3Map::QtProject
