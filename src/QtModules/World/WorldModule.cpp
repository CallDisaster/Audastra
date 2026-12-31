#include "WorldModule.h"
#include "Widgets/BackgroundTasks.h"
#include "../../QtCommon/DiagnosticTimings.h"
#include "War3MapCore/DiagnosticTrace.h"
#include "War3MapCore/Feedback/RunLog.h"
#include "WorldDiagnosticJson.h"
#include "WorldSelectionPresenter.h"
#include "WorldBuildingSplatPresenter.h"
#include "WorldPremPresenter.h"
#include "WorldPathingHelperPresenter.h"
#include "WorldViewport.h"
#include "WorldAnimationPlayer.h"
#include "WorldPlacementPreview.h"
#include "WorldTerrainAssets.h"
#include "WorldTerrainBuild.h"
#include "WorldCliffLayer.h"
#include "WorldPathingSlabLayer.h"
#include "WorldSkyLayer.h"
#include "WorldShoreLayer.h"
#include "WorldPlacementModels.h"
#include "WorldAssetBrowser.h"
#include "EditorProject.h"
#include "WorldPickBroker.h"
#include "ObjectNames.h"
#include "ProjectSurfaceMaterials.h"
#include "SlotLayout.h"
#include "WorldSurfaceMaterialPanel.h"
#include "Commands/MapDataCommands.h"
#include "War3MapCore/Render/EditorOverlay.h"
#include "War3MapCore/Render/ModelPicking.h"
#include "War3MapCore/MapArchiveSession.h"
#include "War3MapCore/MapDocument.h"
#include "War3MapCore/MapData/MapDataEditSession.h"
#include "War3MapCore/MapData/TerrainSavePlan.h"
#include "War3MapCore/MapData/TerrainCliffEditing.h"
#include "War3MapCore/MapData/TerrainRampEditing.h"
#include "War3MapCore/Render/SceneEnvironment.h"
#include "War3MapCore/Render/SurfaceMaterialTable.h"
#include "War3MapCore/Plugins/CoreSlots.h"
#include "War3MapCore/Plugins/UiContributions.h"

#include "Icons/SvgIcons.h"
#include "Widgets/ElidedLabel.h"

#include <QFile>
#include <QFileInfo>
#include <QEvent>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QElapsedTimer>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QKeyEvent>
#include <QLabel>
#include <QLocale>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QDockWidget>
#include <QMainWindow>
#include <QTabWidget>
#include <QThread>
#include <QToolButton>
#include <QTreeView>
#include <QTimer>
#include <QUndoStack>
#include <QVariant>
#include <QVariantAnimation>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <exception>
#include <memory>
#include <tuple>

namespace War3Map::Modules {
namespace {

QString Count(std::size_t value) { return QLocale().toString(static_cast<qulonglong>(value)); }

// 静态模型场景里按路径汇总的结论：哪些模型没显示、哪些贴图没上传、悬崖是否超预算。
bool StaticModelSummaryCode(std::string_view code) {
    return code == "WORLD_MODEL_UNAVAILABLE" || code == "WORLD_MODEL_BUDGET" || code == "WORLD_MODEL_TEXTURE_UNAVAILABLE"
        || code == "WORLD_MODEL_TEXTURE_BUDGET" || code == "WORLD_BAKED_BUDGET";
}

WorldShadowContext ShadowContextFor(const QtProject::EditorProject& project, const MapData::TerrainGridSnapshot* source,
    WorldShadowRelationMemo& memo) {
    WorldShadowContext context;
    if (const auto* edits = project.MapEdits()) {
        const auto changed = memo.Query(*edits, source, [](const auto& current) {
            // 首个新修订复用唯一公开净变化比较器（含WPM）；同修订水帧/preview只读memo。
            return MapData::TerrainSavePlan::HasTerrainChanges(current);
        });
        if (changed) {
            context.terrainRelation = *changed ? WorldShadowTerrainRelation::TerrainOrPathingEdited
                : WorldShadowTerrainRelation::TerrainAndPathingUnchanged;
            context.sessionIdentity = edits->SessionIdentity(); context.revision = edits->Revision();
            context.terrainSourceRevision = edits->TerrainSourceRevision();
        }
    }
    const auto isShadow = [](const QString& path) {
        auto canonical = path; canonical.replace(QLatin1Char('\\'), QLatin1Char('/'));
        return canonical.compare(QLatin1String("war3map.shd"), Qt::CaseInsensitive) == 0;
    };
    context.pendingSourceChanges = std::any_of(project.pendingImports_.begin(), project.pendingImports_.end(),
        [&](const auto& entry) { return isShadow(entry.archivePath); })
        || std::any_of(project.assetEdits_.begin(), project.assetEdits_.end(),
            [&](const auto& entry) { return isShadow(entry.from) || isShadow(entry.to); });
    return context;
}

// 属性栏的悬崖一行：短句给数量，悬停给逐项原因。
QString CliffSummary(const Render::TerrainCliffs* cliffs) {
    if (!cliffs) return QObject::tr("未显示");
    if (cliffs->cliffTiles == 0) return QObject::tr("无");
    QString text = QObject::tr("%1 格").arg(Count(cliffs->placedTiles));
    if (cliffs->rampPieces != 0) text += QObject::tr(" · 坡道 %1 处").arg(Count(cliffs->rampPieces));
    if (const auto skipped = cliffs->cliffTiles - cliffs->placedTiles; skipped != 0)
        text += QObject::tr(" · %1 格按高度色").arg(Count(skipped));
    return text;
}

QString CliffDetails(const Render::TerrainCliffs* cliffs) {
    if (!cliffs || cliffs->cliffTiles == 0) return {};
    QString text = QObject::tr("原版悬崖模型 %1 格；坡道边 %2 处、坡道面 %3 格")
        .arg(Count(cliffs->placedTiles), Count(cliffs->rampPieces), Count(cliffs->rampSurfaceTiles));
    if (const auto skipped = cliffs->cliffTiles - cliffs->placedTiles; skipped != 0)
        text += QObject::tr("\n%1 格按高度色：缺模型 %2、类型无效 %3、层差过大 %4").arg(Count(skipped),
            Count(cliffs->missingModelTiles), Count(cliffs->unknownTypeTiles), Count(cliffs->tooHighTiles));
    return text;
}

// 荒芜：图集材质、近似色调与高度色回退三类格数（blightTiles 含全部带荒芜角的格）。
std::size_t BlightTiles(const Render::TerrainGroundMesh& ground) {
    const auto represented = ground.blightTexturedTiles + ground.blightApproximationTiles;
    return std::max(represented, ground.fallback.blightTiles);
}

QString BlightDetails(const Render::TerrainGroundMesh& ground) {
    QStringList segments;
    if (ground.blightTexturedTiles != 0)
        segments << QObject::tr("荒芜图集材质 %1 格").arg(Count(ground.blightTexturedTiles));
    if (ground.blightApproximationTiles != 0)
        segments << QObject::tr("荒芜 %1 格近似色调（非原版材质）").arg(Count(ground.blightApproximationTiles));
    const auto represented = ground.blightTexturedTiles + ground.blightApproximationTiles;
    if (ground.fallback.blightTiles > represented)
        segments << QObject::tr("荒芜 %1 格保留高度色回退（非原版材质）").arg(Count(ground.fallback.blightTiles - represented));
    return segments.join(QLatin1Char('\n'));
}

QJsonObject GroundBudgetJson(const Render::TerrainGroundMesh& ground) {
    struct Omission {
        Render::TerrainGroundOmissionReason reason;
        const char* code;
    };
    static constexpr Omission omissions[]{
        {Render::TerrainGroundOmissionReason::MissingWaterStyle, "missing-water-style"},
        {Render::TerrainGroundOmissionReason::MissingBlightAtlas, "missing-blight-atlas"},
        {Render::TerrainGroundOmissionReason::InvalidBlightAtlas, "invalid-blight-atlas"},
        {Render::TerrainGroundOmissionReason::TextureSlots, "texture-slots"},
        {Render::TerrainGroundOmissionReason::TextureDimension, "texture-dimension"},
        {Render::TerrainGroundOmissionReason::TextureBytes, "texture-bytes"},
        {Render::TerrainGroundOmissionReason::TextureChainBytes, "texture-chain-bytes"},
        {Render::TerrainGroundOmissionReason::RgbaBytes, "rgba-bytes"},
        {Render::TerrainGroundOmissionReason::Vertices, "vertex-budget"},
        {Render::TerrainGroundOmissionReason::Indices, "index-budget"},
        {Render::TerrainGroundOmissionReason::Batches, "batch-budget"},
        {Render::TerrainGroundOmissionReason::WorkingBytes, "working-bytes"}};
    const auto counts = [](const Render::TerrainGroundLayerCounts& value) {
        QJsonArray reasons;
        for (const auto& omission : omissions)
            if (value.omissionReasons & static_cast<std::uint32_t>(omission.reason)) reasons.append(QString::fromLatin1(omission.code));
        return QJsonObject{{"requested", static_cast<qint64>(value.requested)},
            {"displayed", static_cast<qint64>(value.displayed)}, {"omitted", static_cast<qint64>(value.omitted)},
            {"no_contribution", static_cast<qint64>(value.noContribution)},
            {"omission_reasons", reasons}, {"resource_admission_checked", value.resourceAdmissionChecked},
            {"texture_slots_before_admission", static_cast<qint64>(value.textureSlotsBeforeAdmission)}};
    };
    const auto& budget = ground.budget;
    return {{"policy", budget.policy == Render::TerrainGroundBudgetPolicy::PreserveBasePreview ? "preserve-base-preview" : "strict"},
        {"reduced", budget.reduced}, {"reduced_scope", "geometry-batches-working-bytes"},
        {"shared_base_blight", ground.blightPolicy == Render::TerrainGroundBlightPolicy::SharedBase},
        {"shared_grid", ground.representation == Render::TerrainGroundRepresentation::SharedGrid},
        {"grid_vertex_count", static_cast<qint64>(ground.groundGrid.size())},
        {"base_quad_count", static_cast<qint64>(ground.baseQuads.size())},
        {"water_quad_count", static_cast<qint64>(ground.waterQuads.size())},
        {"blight_index_count", static_cast<qint64>(ground.blightIndices.size())},
        {"blight_batch_count", static_cast<qint64>(ground.blightBatches.size())},
        {"base", counts(budget.base)}, {"transitions", counts(budget.transitions)},
        {"blight", counts(budget.blight)}, {"water", counts(budget.water)},
        {"resource_state", QJsonObject{{"requested_ground_texture_slots", static_cast<qint64>(budget.requestedGroundTextureSlots)},
            {"ground_texture_slots", static_cast<qint64>(budget.groundTextureSlots)},
            {"final_texture_slots", static_cast<qint64>(budget.finalTextureSlots)},
            {"texture_slot_limit", static_cast<qint64>(budget.textureSlotLimit)},
            {"water_style_available", budget.waterStyleAvailable},
            {"water_source_texture_available", budget.waterSourceTextureAvailable},
            {"blight_atlas_available", budget.blightAtlasAvailable},
            {"blight_atlas_validation_performed", budget.blightAtlasValidationPerformed},
            {"blight_atlas_valid", budget.blightAtlasValid}}},
        {"hidden_base_tiles", static_cast<qint64>(ground.hiddenTileCount)}};
}

QString GroundOmissionDetails(const Render::TerrainGroundLayerCounts& value) {
    QStringList reasons;
    const auto add = [&](Render::TerrainGroundOmissionReason reason, const QString& text) {
        if (value.omissionReasons & static_cast<std::uint32_t>(reason)) reasons << text;
    };
    add(Render::TerrainGroundOmissionReason::MissingWaterStyle, QObject::tr("缺少水面样式"));
    add(Render::TerrainGroundOmissionReason::MissingBlightAtlas, QObject::tr("缺少荒芜图集"));
    add(Render::TerrainGroundOmissionReason::InvalidBlightAtlas, QObject::tr("荒芜图集无效"));
    add(Render::TerrainGroundOmissionReason::TextureSlots, QObject::tr("纹理槽已满"));
    add(Render::TerrainGroundOmissionReason::TextureDimension, QObject::tr("纹理尺寸超过预算"));
    add(Render::TerrainGroundOmissionReason::TextureBytes, QObject::tr("纹理 mip0 字节超过预算"));
    add(Render::TerrainGroundOmissionReason::TextureChainBytes, QObject::tr("纹理 mip 链字节超过预算"));
    add(Render::TerrainGroundOmissionReason::RgbaBytes, QObject::tr("RGBA 总量超过预算"));
    add(Render::TerrainGroundOmissionReason::Vertices, QObject::tr("顶点超过预算"));
    add(Render::TerrainGroundOmissionReason::Indices, QObject::tr("索引超过预算"));
    add(Render::TerrainGroundOmissionReason::Batches, QObject::tr("批次超过预算"));
    add(Render::TerrainGroundOmissionReason::WorkingBytes, QObject::tr("整体工作载荷超过预算"));
    if (reasons.isEmpty()) return {};
    QString result = reasons.join(QObject::tr("、"));
    if (value.resourceAdmissionChecked)
        result += QObject::tr("（资源准入前已用 %1 个纹理槽）").arg(Count(value.textureSlotsBeforeAdmission));
    return result;
}

QString GroundBudgetDetails(const Render::TerrainGroundMesh& ground) {
    const auto counts = [](const QString& name, const Render::TerrainGroundLayerCounts& value) {
        QString text = QObject::tr("%1：请求 %2、显示 %3、质量省略 %4、零贡献 %5")
            .arg(name, Count(value.requested), Count(value.displayed), Count(value.omitted), Count(value.noContribution));
        if (const auto reason = GroundOmissionDetails(value); !reason.isEmpty()) text += QObject::tr("；原因：%1").arg(reason);
        return text;
    };
    const auto& budget = ground.budget;
    QStringList lines{QObject::tr("基础层：请求 %1、保留 %2、省略 %3（悬崖模型另覆盖 %4 格）")
        .arg(Count(budget.base.requested), Count(budget.base.displayed), Count(budget.base.omitted), Count(ground.hiddenTileCount)),
        counts(QObject::tr("普通过渡遮罩"), budget.transitions), counts(QObject::tr("精确荒芜遮罩"), budget.blight),
        counts(QObject::tr("水面"), budget.water)};
    if (budget.reduced)
        lines << QObject::tr("基础贴图预算预览：完整基础层 → 全图水面 → 全图普通过渡 → 精确荒芜遮罩；每类全留或全省略，不代表完整原版保真。");
    else if (budget.water.omitted || budget.blight.omitted || budget.transitions.omitted)
        lines << QObject::tr("未触发几何预览降级；资源省略仍见各层原因，不代表完整原版保真。");
    lines << QObject::tr("纹理槽：请求地表预检 %1，保留地表 %2，最终全部 %3，上限 %4")
        .arg(Count(budget.requestedGroundTextureSlots), Count(budget.groundTextureSlots),
            Count(budget.finalTextureSlots), Count(budget.textureSlotLimit));
    return lines.join(QLatin1Char('\n'));
}

QString EnvironmentSummary(const Render::SceneEnvironment* environment, const WorldShadowObservation& shadow) {
    if (!environment) return QObject::tr("默认光照 · ") + WorldShadowSummary(shadow, nullptr);
    const auto& v = environment->values;
    QString text = v.fogMode == WAR3_RENDER_FOG_NONE ? QObject::tr("无雾")
        : QObject::tr("雾 %1–%2").arg(static_cast<double>(v.fogStart), 0, 'f', 0).arg(static_cast<double>(v.fogEnd), 0, 'f', 0);
    text += QStringLiteral(" · ") + WorldShadowSummary(shadow, environment);
    return text;
}

QString SourceLine(const std::string& path, const std::string& sha) {
    return QString::fromUtf8(path) + QStringLiteral(" · ") + QString::fromStdString(sha);
}

QString DiagnosticText(const std::vector<Diagnostic>& diagnostics) { return WorldDiagnosticText(diagnostics); }
} // namespace

QString WorldDiagnosticText(const std::vector<Diagnostic>& diagnostics) {
    for (const auto& diagnostic : diagnostics) if (diagnostic.severity == DiagnosticSeverity::Error)
        return QString::fromUtf8(diagnostic.message);
    return QObject::tr("地形数据不可用");
}

Result<WorldTerrainMesh> BuildWorldTerrainMesh(const MapData::TerrainGridSnapshot& terrain) {
    return Render::BuildTerrainPreviewMesh(terrain);
}

WorldModule::WorldModule(QtProject::EditorProject& project, const War3RenderPluginApiV2* backend)
    : project_(project), backend_(backend) {
    selectionReporter_.Bind(this, [this] { return CurrentSelection(); });
    connect(&project_, &QtProject::EditorProject::MapDocumentChanged, this, &WorldModule::OnMapDocumentChanged);
    connect(&project_, &QtProject::EditorProject::RoomSeatChanged, this, [this] { UpdateInspector(false); });
    connect(&project_, &QtProject::EditorProject::ImportsChanged, this, [this] {
        // 只动了界面描述、脚本或声音时场景不变，不整体重读（重读会清掉全部地形与模型）。
        using Use = QtProject::EditorProject::ImportUse;
        if (project_.ImportChangeOnly({Use::UiDescription, Use::Script, Use::Sound})) return;
        // 只改了 WarVK 设置（点光、天空、太阳……）：不重读地形与模型。
        if (project_.ImportChangeOnly({Use::UiDescription, Use::Script, Use::Sound, Use::WarVKSettings})) { ReloadWarVKSettings(); return; }
        // 只改了材质表：重读表，模型按新材质换变体，地形不动。
        if (project_.ImportChangeOnly({Use::UiDescription, Use::Script, Use::Sound, Use::SurfaceMaterial})) ReloadSurfaceMaterials();
        else Refresh();
    });
    connect(&project_, &QtProject::EditorProject::WorldEditStringsChanged, this, &WorldModule::Refresh);
    connect(&project_, &QtProject::EditorProject::ObjectDocumentsReplaced, this, &WorldModule::ScheduleObjectDataReload);
    connect(&project_, &QtProject::EditorProject::SourceStateChanged, this, [this] {
        StopTerrainBlockTool(true);
        CancelTerrainStroke(); InvalidateWaterBrushCapture(); QueueWaterBrushCapture();
        InvalidateTerrainBoundsControls();
        InvalidateTerrainResizeControls();
    });
    for (auto* stack : project_.objectUndoStacks_)
        if (stack) connect(stack, &QUndoStack::indexChanged, this, &WorldModule::ScheduleObjectDataReload);
    // 地图设置页改玩家起始位置会联动单位摆放，世界视图同样要刷新。声音不影响画面，但也占一个修订：
    // 不跟着走一步，下一次改摆放就对不上修订，得把所有模型重新读一遍。
    for (auto* stack : {project_.mapDataUndoStack_, project_.mapSettingsUndoStack_, project_.soundUndoStack_})
        if (stack) connect(stack, &QUndoStack::indexChanged, this, &WorldModule::RefreshMapEdits);
    heldStrokesTimer_.setSingleShot(true);
    connect(&heldStrokesTimer_, &QTimer::timeout, this, &WorldModule::DrawHeldStrokes);
    LoadWarVKLightingSetting();
}

WorldModule::~WorldModule() {
    ++generation_;
    // 视口可能比世界页模块活得久（页面归主窗口）：先摘掉引用本模块的光照钩子。
    if (page_ && viewport_) viewport_->SetLightingHook({});
    // 先退出点选：请求方不再等一个已经没有的世界页。
    if (mapPick_) {
        disconnect(mapPick_.data(), nullptr, this, nullptr);
        mapPick_->SetServer(nullptr);
        mapPick_->Cancel(QtProject::WorldPickBroker::End::Left);
    }
    if (mapPickKeys_) qApp->removeEventFilter(mapPickKeys_);
    mapPickShown_ = false;
    // 候选只持有冻结数据；后台继续收尾并自清理，不能由QObject析构删除仍运行的QThread。
    if (terrainPaletteWorker_) terrainPaletteWorker_->setParent(nullptr);
    // QWidget 会先删除子控件，再由 QObject 断开连接。视口清场景会同步发出坐标/
    // 状态信号，此时工具栏或属性 QLabel 可能已释放；先关闭模块级 UI 回调。
    if (page_) {
        page_->removeEventFilter(this);
        QObject::disconnect(page_, nullptr, this, nullptr);
        for (auto* child : page_->findChildren<QObject*>()) {
            child->removeEventFilter(this);
            QObject::disconnect(child, nullptr, this, nullptr);
        }
    }
    // 播放调度器引用 viewport，必须先于 page/viewport 析构，迟到 worker 无 UI 回调。
    delete placementPreview_;
    placementPreview_ = nullptr;
    delete selectionPresenter_; selectionPresenter_ = nullptr;
    delete buildingSplatPresenter_; buildingSplatPresenter_ = nullptr;
    delete premPresenter_; premPresenter_ = nullptr;
    delete cliffLayer_; cliffLayer_ = nullptr;
    delete skyLayer_; skyLayer_ = nullptr;
    delete shoreLayer_; shoreLayer_ = nullptr;
    delete animation_;
    animation_ = nullptr;
    // CPU 解码线程只持有自有字节及结果；QObject 断开回调，绝不借用地图/视口指针。
    delete page_.data();
}

QUndoStack* WorldModule::UndoStack() {
    // 外壳在每次焦点变化时重新取撤销栈：点光面板里撤销的是点光（WarVK 设置在地图设置撤销栈上）。
    // 应用不在前台时取窗口记住的焦点。
    QWidget* focus = QApplication::focusWidget();
    if (!focus && page_) focus = page_->window()->focusWidget();
    if (pointLightPanel_ && pointLightPanel_->isAncestorOf(focus)) return project_.mapSettingsUndoStack_;
    return project_.mapDataUndoStack_;
}

Shell::ModuleInfo WorldModule::Info() const {
    return {"world", tr("世界"), "lucide/map", QKeySequence(Qt::ALT | Qt::Key_9)};
}

// 布局：顶栏工具 · [左侧工具面板 | 视口 | 右侧属性] · 单行状态栏。视口占满中间，
// 文字说明收进属性栏的逐项概况与状态栏，不再在视口下方堆叠段落。
QWidget* WorldModule::Widget() {
    if (page_) return page_;
    QtCommon::DiagnosticTimingScope buildTiming("world-page-build");
    page_ = new QWidget;
    page_->setObjectName(QStringLiteral("worldModule"));
    page_->installEventFilter(this);
    auto* layout = new QVBoxLayout(page_);
    layout->setContentsMargins(0, 0, 0, 0); layout->setSpacing(0);
    viewport_ = new WorldViewport(page_, backend_);
    connect(viewport_, &WorldViewport::PluginFailed, this, &WorldModule::RenderPluginFailed);
    connect(viewport_, &WorldViewport::MinimapCameraChanged, this, &WorldModule::ViewportCameraChanged);
    // world.lighting：每次提交镜头之前按将要提交的镜头重算（阴影地面高度、近裁剪面跟镜头走）。
    viewport_->SetLightingHook([this] { EvaluateWarVKLighting(); });
    BuildToolbar(layout);
    worldDockHost_ = new QMainWindow(page_);
    // QMainWindow 即使传入父控件也默认是顶层窗口；此处必须随世界页一起显示。
    worldDockHost_->setWindowFlags(Qt::Widget);
    worldDockHost_->setObjectName(QStringLiteral("worldDockHost"));
    worldDockHost_->setDockOptions(QMainWindow::AllowTabbedDocks | QMainWindow::AllowNestedDocks);
    worldDockHost_->setTabPosition(Qt::AllDockWidgetAreas, QTabWidget::North);
    worldDockHost_->setCentralWidget(viewport_);
    const auto dock = [this](const char* name, const QString& title, QWidget* widget, Qt::DockWidgetArea area) {
        auto* result = new QDockWidget(title, worldDockHost_); result->setObjectName(QLatin1String(name));
        result->setAllowedAreas(Qt::AllDockWidgetAreas); result->setWidget(widget);
        auto* titleBar = new QWidget(result);
        titleBar->setObjectName(QStringLiteral("worldDockTitleBar"));
        titleBar->setFixedHeight(28);
        auto* barRow = new QHBoxLayout(titleBar);
        barRow->setContentsMargins(12, 0, 6, 0);
        barRow->setSpacing(4);
        auto* label = new UiKit::ElidedLabel(title, titleBar);
        label->setObjectName(QStringLiteral("worldDockTitleLabel"));
        barRow->addWidget(label, 1);
        // 两个按钮共用 worldDockTitleButton 样式，用无障碍名称与 dockAction 属性区分。
        auto* floatBtn = new QToolButton(titleBar);
        floatBtn->setObjectName(QStringLiteral("worldDockTitleButton"));
        floatBtn->setProperty("dockAction", QStringLiteral("float"));
        floatBtn->setAccessibleName(tr("浮动"));
        floatBtn->setIcon(UiKit::SvgIcon(QStringLiteral("lucide/app-window")));
        floatBtn->setIconSize(QSize(13, 13));
        floatBtn->setFixedSize(20, 20);
        floatBtn->setToolTip(tr("浮动或停靠面板"));
        connect(floatBtn, &QToolButton::clicked, result, [result] { result->setFloating(!result->isFloating()); });
        barRow->addWidget(floatBtn);
        auto* closeBtn = new QToolButton(titleBar);
        closeBtn->setObjectName(QStringLiteral("worldDockTitleButton"));
        closeBtn->setProperty("dockAction", QStringLiteral("close"));
        closeBtn->setAccessibleName(tr("关闭"));
        closeBtn->setIcon(UiKit::SvgIcon(QStringLiteral("lucide/x")));
        closeBtn->setIconSize(QSize(13, 13));
        closeBtn->setFixedSize(20, 20);
        closeBtn->setToolTip(tr("隐藏面板"));
        connect(closeBtn, &QToolButton::clicked, result, &QDockWidget::close);
        barRow->addWidget(closeBtn);
        // 自定义标题栏不受 features 约束，按面板当前能力显示按钮。
        const auto syncButtons = [floatBtn, closeBtn](QDockWidget::DockWidgetFeatures features) {
            floatBtn->setVisible(features.testFlag(QDockWidget::DockWidgetFloatable));
            closeBtn->setVisible(features.testFlag(QDockWidget::DockWidgetClosable));
        };
        syncButtons(result->features());
        connect(result, &QDockWidget::featuresChanged, titleBar, syncButtons);
        result->setTitleBarWidget(titleBar);
        worldDockHost_->addDockWidget(area, result); return result;
    };
    // 面板登记到 world.dock，按清单的顺序建。分组是默认停靠的一侧；同一侧的第二个起和第一个叠成标签页，默认显示第一个。
    using Plugins::UiSlot;
    namespace WarVKUi = Plugins::WarVKUi;
    QtPlugins::SlotLayout panels(slotMenus_.Get().Slots(), Plugins::UiSlotName(UiSlot::WorldDock));
    Qt::DockWidgetArea side = Qt::LeftDockWidgetArea;
    QDockWidget* anchor = nullptr; // 当前这一侧的第一个面板
    const auto join = [this, &anchor, &side](QDockWidget* panel) {
        AddDefaultDock(panel, side, true);
        if (!anchor) { anchor = panel; return; }
        worldDockHost_->tabifyDockWidget(anchor, panel); anchor->raise();
    };
    const auto describe = [](const QString& title, const char* name) {
        Plugins::SlotItem item;
        item.title = title.toStdString();
        item.objectName = name;
        return item;
    };
    panels.Group(Plugins::SlotGroup::kPanelLeft);
    panels.AddStep("outliner", describe(tr("场景目录"), "worldToolDock"), [&] {
        toolDock_ = dock("worldToolDock", tr("场景目录"), BuildToolPanel(), side); join(toolDock_);
    });
    panels.AddStep("assets", describe(tr("资源浏览器"), "worldAssetDock"), [&] {
        assetBrowser_ = new WorldAssetBrowser(project_.iconProvider_.get(), backend_, worldDockHost_, backend_ == nullptr);
        assetDock_ = dock("worldAssetDock", tr("资源浏览器"), assetBrowser_, side); join(assetDock_);
    });
    panels.Group(Plugins::SlotGroup::kPanelRight);
    panels.AddStep("inspector", describe(tr("属性"), "worldInspectorDock"), [&] {
        inspectorDock_ = dock("worldInspectorDock", tr("属性"), BuildInspector(), side); join(inspectorDock_);
    });
    // WarVK 的两个面板是它登记的入口（不带或关掉 WarVK 时不建），内容由这里代建；默认和属性同组。
    if (const auto* entry = Plugins::ShownUiContribution(UiSlot::WorldDock, Plugins::kWarVKPluginId, WarVKUi::kMaterialDock)) {
        (void)panels.BindStep(Plugins::kWarVKPluginId, WarVKUi::kMaterialDock, [&, entry] {
            materialPanel_ = new WorldSurfaceMaterialPanel(project_, worldDockHost_);
            materialPanel_->SetResourcePickerFactory(resourcePickerFactory_);
            materialDock_ = dock(entry->item.objectName.c_str(), QString::fromStdString(entry->item.title), materialPanel_, side);
            join(materialDock_);
        });
    }
    if (const auto* entry = Plugins::ShownUiContribution(UiSlot::WorldDock, Plugins::kWarVKPluginId, WarVKUi::kPointLightDock)) {
        (void)panels.BindStep(Plugins::kWarVKPluginId, WarVKUi::kPointLightDock, [&, entry] {
            // 点光：同一张点光表加视口放置；面板关掉时视口不画点光标记。
            pointLightPanel_ = new WorldPointLightPanel(project_, worldDockHost_);
            pointLightDock_ = dock(entry->item.objectName.c_str(), QString::fromStdString(entry->item.title), pointLightPanel_, side);
            join(pointLightDock_);
            connect(pointLightPanel_, &WorldPointLightPanel::OverlayChanged, this, &WorldModule::UpdateOverlay);
            connect(pointLightDock_->toggleViewAction(), &QAction::toggled, this, [this] { UpdateOverlay(); });
            connect(pointLightPanel_, &WorldPointLightPanel::PlacementRequested, this, &WorldModule::StartPointLightPlacing);
            connect(pointLightPanel_, &WorldPointLightPanel::PlacementCancelRequested, this, [this] {
                if (pointLightPlacing_) { StopPointLightPlacing(true); UpdateToolState(); }
            });
        });
    }
    (void)panels.Fill({}, [&side, &anchor](std::string_view group) {
        side = group == Plugins::SlotGroup::kPanelLeft ? Qt::LeftDockWidgetArea : Qt::RightDockWidgetArea;
        anchor = nullptr;
    });
    // 资源浏览器与属性面板标题固定为功能名；场景目录的紧凑标题取决于它是否与其他面板成组。
    // 任一面板浮动、移动或拆出分组都会使停靠布局重排，所以在停靠宿主每次重排后统一同步，
    // 不只跟随场景目录自己的信号（另一面板移出分组时它收不到信号）。
    worldDockHost_->installEventFilter(this);
    UpdateToolHint();
    SizeDefaultDocks();
    assetBrowser_->SetVerticalDock(true);
    connect(assetDock_, &QDockWidget::dockLocationChanged, assetBrowser_, [this](Qt::DockWidgetArea area) {
        assetBrowser_->SetVerticalDock(area == Qt::LeftDockWidgetArea || area == Qt::RightDockWidgetArea);
    });
    layout->addWidget(worldDockHost_, 1);
    BuildStatusBar(layout);
    ConnectEditing();
    UpdateToolbarLayout();
    SetupAnimationControls();
    for (auto& [pending, area] : std::exchange(pendingPluginDocks_, {}))
        if (pending) { worldDockHost_->addDockWidget(area, pending); pending->show(); AddDefaultDock(pending, area, false); }
    if (!retainedViewState_.isEmpty()) RestoreViewState(retainedViewState_);
    buildingPage_ = true;
    Refresh();
    buildingPage_ = false;
    SyncMapPick(); // 页面建好前开始的点选请求
    return page_;
}

// 属性栏“地图”概况：每项一行短句，来源与原因放在悬停说明里。
void WorldModule::ShowTerrainFacts(const WorldTerrainMesh& mesh, std::size_t vertices, std::size_t triangles,
    const Render::TerrainGroundMesh* ground) {
    if (!sceneTerrain_) return;
    if (ground) {
        vertices = ground->vertices.size();
        triangles = (ground->indices.size() + ground->blightIndices.size()) / 3;
    }
    sceneTerrain_->setText(tr("%1 × %2 顶点 · %3 三角形%4").arg(mesh.sourceWidth).arg(mesh.sourceHeight).arg(Count(triangles))
        .arg(mesh.stride > 1 ? tr(" · 每 %1 格取样").arg(mesh.stride) : QString{}));
    sceneTerrain_->setToolTip(tr("显示 %1 顶点").arg(Count(vertices)));
}

void WorldModule::ShowSceneFacts(const WorldTerrainLoaded& loaded, const Render::TerrainGroundMesh* ground,
    const QString& missingGround) {
    if (!sceneGround_) return;
    if (ground) {
        QString text = tr("纹理 %1 格").arg(Count(ground->texturedTiles));
        const auto expandedBlight = ground->blightPolicy == Render::TerrainGroundBlightPolicy::SharedBase ? 0 : ground->blightTexturedTiles;
        const auto layers = ground->overlayTiles.size() - std::min(ground->overlayTiles.size(), expandedBlight);
        if (layers != 0) text += tr(" · 过渡 %1 层").arg(Count(layers));
        if (ground->fallback.totalTiles != 0) text += tr(" · 高度色 %1 格").arg(Count(ground->fallback.totalTiles));
        if (const auto blight = BlightTiles(*ground); blight != 0) text += tr(" · 荒芜 %1 格").arg(Count(blight));
        if (ground->budget.reduced) text += tr(" · 基础贴图预览");
        sceneGround_->setText(text);
        sceneGround_->setProperty("groundBudget", QVariant::fromValue(GroundBudgetJson(*ground)));
        QStringList tip{viewport_->HasTerrainMips() ? tr("原始 mip 链") : tr("仅 mip0")};
        tip << GroundBudgetDetails(*ground);
        if (const auto blight = BlightDetails(*ground); !blight.isEmpty()) tip << blight;
        for (const auto& texture : ground->textures) tip << SourceLine(texture->source.canonicalPath, texture->sourceSha256);
        if (ground->blightTexture) tip << SourceLine(ground->blightTexture->source.canonicalPath, ground->blightTexture->sourceSha256);
        sceneGround_->setToolTip(tip.join(QLatin1Char('\n')));
        QString water = ground->waterFlaggedTiles == 0 ? tr("无") : tr("%1 格").arg(Count(ground->budget.water.displayed));
        if (ground->budget.water.omitted != 0) water += tr(" · 省略 %1 格").arg(Count(ground->budget.water.omitted));
        if (ground->budget.water.noContribution != 0) water += tr(" · 零贡献 %1 格").arg(Count(ground->budget.water.noContribution));
        const auto* animation = viewport_->AnimatesTerrainWater() && !ground->waterQuads.empty() ? loaded.waterAnimation.get() : nullptr;
        if (animation && animation->frameCount > 1) water += tr(" · 动画 %1 帧").arg(animation->frameCount);
        sceneWater_->setText(water);
        QString waterDetails = tr("水面：请求 %1、显示 %2、质量省略 %3、零贡献 %4")
            .arg(Count(ground->budget.water.requested), Count(ground->budget.water.displayed),
                Count(ground->budget.water.omitted), Count(ground->budget.water.noContribution));
        if (const auto reason = GroundOmissionDetails(ground->budget.water); !reason.isEmpty())
            waterDetails += tr("\n原因：%1").arg(reason);
        if (animation) waterDetails += tr("\n按 Water.slk 播放：%1 帧，每秒 %2 帧，一张贴图铺 %3×%3 格")
            .arg(animation->frameCount).arg(animation->framesPerSecond).arg(animation->cells);
        if (loaded.shore) waterDetails += tr("\n岸边浪花：%1 处").arg(Count(loaded.shore->waves.size()));
        if (!ground->waterFrameSourcePath.empty()) waterDetails += QLatin1Char('\n')
            + SourceLine(ground->waterFrameSourcePath, ground->waterFrameSourceSha256);
        sceneWater_->setToolTip(waterDetails);
    } else {
        sceneGround_->setText(tr("高度预览"));
        sceneGround_->setProperty("groundBudget", QVariant{});
        sceneGround_->setToolTip(missingGround.isEmpty() ? loaded.materialNote : missingGround);
        sceneWater_->setText(tr("未显示")); sceneWater_->setToolTip({});
    }
    sceneCliffs_->setText(CliffSummary(ground ? cliffs_.get() : nullptr));
    sceneCliffs_->setToolTip(CliffDetails(ground ? cliffs_.get() : nullptr));
    sceneLighting_->setText(EnvironmentSummary(loaded.environment.get(), loaded.shadowObservation));
    sceneLighting_->setToolTip(WorldShadowDetails(loaded.shadowObservation, loaded.environment.get()));
    sceneNotes_->setVisible(!loaded.materialNote.isEmpty());
    sceneNotes_->setText(ground && ground->budget.reduced ? tr("已保留基础贴图，部分地形细节未显示")
        : tr("部分资源不可用，已按近似方式显示"));
    sceneNotes_->setToolTip(loaded.materialNote);
    terrainProblems_.clear();
    QStringList lines = loaded.materialNote.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    if (!missingGround.isEmpty()) lines.prepend(missingGround);
    for (const auto& line : lines)
        terrainProblems_.push_back({DiagnosticSeverity::Warning, {}, "WORLD_TERRAIN_RESOURCE", tr("地形：%1").arg(line).toStdString(), std::nullopt});
    PublishResourceProblems();
}

// 属性栏“地图”概况回到未读取状态（换图、重新读取时）。
void WorldModule::ResetSceneFacts() {
    terrainProblems_.clear(); loggedProblems_.clear(); modelVariants_.clear();
    groundObjects_ = {}; ++groundObjectsSerial_;
    project_.ReplaceDiagnostics(QStringLiteral("World.Resources"), {});
    for (auto* label : {sceneTerrain_, sceneGround_, sceneWater_, sceneCliffs_, sceneLighting_}) {
        if (!label) continue;
        label->setText(QStringLiteral("—")); label->setToolTip({});
    }
    if (modelStatus_) {
        modelStatus_->setText(tr("尚未读取")); ClearWorldLabelDiagnostics(*modelStatus_);
    }
    if (sceneNotes_) { sceneNotes_->clear(); sceneNotes_->setToolTip({}); sceneNotes_->hide(); }
    if (sceneGround_) sceneGround_->setProperty("groundBudget", QVariant{});
}

// 有地图数据编辑会话时取其当前地形（含未保存的笔刷修改），否则读来源成员。
Result<std::vector<std::byte>> WorldModule::ReadTerrain() const {
    if (project_.mapEdits_ && project_.mapEdits_->Terrain()) return MapData::SerializeMapTerrain(*project_.mapEdits_->Terrain());
    return project_.ReadMapMember("war3map.w3e");
}

void WorldModule::RecordTerrainLoad(const char* stage, std::vector<Diagnostic> diagnostics, bool failed) {
    if (terrainLoadStage_ != QLatin1String(stage)) War3Map::RunLog::Info("世界加载", std::string("地形 ") + stage + "，第 " + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - loadStarted_).count()) + " 毫秒");
    terrainLoadStage_ = QString::fromLatin1(stage);
    terrainLoadDiagnostics_ = std::move(diagnostics);
    terrainLoadFailed_ = failed;
    if (failed && std::exchange(toolWanted_, std::nullopt)) UpdateToolState(); // 读不出来，手里的笔刷也接不上
}

void WorldModule::RecordModelLoad(const char* stage, std::vector<Diagnostic> diagnostics, bool failed) {
    if (modelLoadStage_ != QLatin1String(stage)) War3Map::RunLog::Info("世界加载", std::string("模型 ") + stage + "，第 " + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - loadStarted_).count()) + " 毫秒");
    modelLoadStage_ = QString::fromLatin1(stage);
    modelLoadDiagnostics_ = std::move(diagnostics);
    modelLoadGeneration_ = generation_;
    modelLoadFailed_ = failed;
}

QString WorldModule::MapKey() const {
    const auto& path = project_.sourceArchivePath_.empty() ? project_.projectRoot_ : project_.sourceArchivePath_;
    return path.empty() ? QString{} : QString::fromStdWString(path.lexically_normal().wstring());
}

WorldViewport* WorldModule::ViewportForTools() const {
    return viewport_ && !shownMap_.isEmpty() && shownMap_ == MapKey() && !reloadQueued_
        && !worker_ && !pendingTerrainRender_ ? viewport_ : nullptr;
}

void WorldModule::DeferHiddenRefresh() {
    needsRefresh_ = true;
    if (!backgroundRefresh_) {
        backgroundRefresh_ = new QTimer(this);
        backgroundRefresh_->setSingleShot(true);
        connect(backgroundRefresh_, &QTimer::timeout, this, [this] {
            if (!page_ || !needsRefresh_ || MapKey().isEmpty()) return;
            // 打开地图还没结束：再等一会儿，打开期间不做整体重读。
            if (project_.mapOpening_ > 0) { backgroundRefresh_->start(page_->isVisible() ? 300 : 1500); return; }
            // 打开期间页面一直显示着（例如停靠在旁边）：没有 Show 事件来接手，打开结束后照常读取。
            if (page_->isVisible()) { Refresh(); return; }
            // 页面隐藏时后台读取在低优先级线程里做，渲染器仍等页面显示时才创建。
            backgroundLoad_ = true;
            Refresh();
            backgroundLoad_ = false;
        });
    }
    // 打开地图时会连着来几条通知，静下来再读，只读一次；页面正显示着时打开一结束就读。
    backgroundRefresh_->start(page_ && page_->isVisible() ? 300 : 1500);
}

WorldModule::SceneSource WorldModule::CurrentSceneSource() const {
    return {MapKey(), project_.mapEdits_ ? project_.mapEdits_->SessionIdentity() : 0,
        project_.archiveSession_ ? project_.archiveSession_->SourceSha256() : std::string{},
        project_.directorySnapshot_ ? project_.directorySnapshot_->Snapshot().aggregateSha256 : std::string{}};
}

// 换了地图、来源或编辑会话时整体重读。同一会话里的修改（助手改摆放、区域和镜头、共享字符串、科技设置等）和世界页自己的编辑一样，
// 只更新改动的部分：整体重读会先清掉全部地形、模型和天空，大地图上要好几秒才恢复。
void WorldModule::OnMapDocumentChanged() {
    const auto revision = project_.mapEdits_ ? project_.mapEdits_->Revision() : 0;
    const bool edited = project_.mapEdits_ && project_.mapOpening_ == 0 && sceneSource_ == CurrentSceneSource()
        && revision != announcedRevision_ && (terrain_ || worker_ || needsRefresh_);
    if (!edited) { Refresh(); return; }
    announcedRevision_ = revision;
    if (needsRefresh_) return; // 还等着整体重读
    if (handledRevision_ != revision) RefreshMapEdits(); // 撤销栈的通知可能已经更新过
    // 区域和镜头只画在叠加层上；没有模型的地图不会经过模型更新，这里补画一次。
    if (page_ && viewport_) { UpdateOverlay(); UpdateSelectionText(); UpdateInspector(); }
}

void WorldModule::Refresh() {
    War3Map::RunLog::SlowScope slowScope("世界页：整体重读");
    sceneSource_ = CurrentSceneSource();
    announcedRevision_ = handledRevision_ = project_.mapEdits_ ? project_.mapEdits_->Revision() : 0;
    QtCommon::DiagnosticTimingScope timing("notify-world-refresh");
    InvalidateTerrainBoundsControls();
    InvalidateTerrainResizeControls();
    ++selectionCatalogRevision_;
    objectModelsStale_ = false; // 整体重读按当前物编捕获模型。
    if (premPresenter_) premPresenter_->Clear();
    if (animation_) animation_->Clear();
    if (placementPreview_) placementPreview_->Clear();
    if (selectionPresenter_) selectionPresenter_->Clear();
    if (buildingSplatPresenter_) buildingSplatPresenter_->Clear();
    buildingSplatGeneration_ = Render::NextAnimationSerial();
    if (modelStatus_) modelStatus_->setProperty("buildingSplatPreview", QVariant{});
    instanceRegistry_.reset(); stagedInstanceRegistry_.reset(); instanceRevisionGate_.reset(); loadingRevisionGate_.reset();
    pendingPlacements_.Clear(); placementCompletedScene_.reset(); placementCompletedFrame_.reset();
    const auto generation = ++generation_;
    // 同一张图重读（存完图就会这样）：手里的笔刷留着，地形显示后接着用。
    const bool sameMap = !MapKey().isEmpty() && (shownMap_ == MapKey() || (toolWanted_ && toolWanted_->map == MapKey()));
    const auto tool = CurrentTool();
    if (!sameMap || terrainBlockSelecting_ || terrainBlockPasting_) toolWanted_.reset();
    else if (tool == Tool::Terrain || tool == Tool::Scatter || tool == Tool::Region) toolWanted_ = WantedTool{MapKey(), tool};
    loadStarted_ = std::chrono::steady_clock::now();
    RecordTerrainLoad("awaiting-page");
    RecordModelLoad("awaiting-terrain");
    terrainPathingPending_ = project_.mapEdits_ && !project_.mapEdits_->VerifyTerrainPathingForSave().Succeeded();
    if (terrainPathingWarning_) terrainPathingWarning_->setVisible(terrainPathingPending_);
    ++terrainRenderSerial_;
    pendingTerrainRender_.reset();
    // 关闭视口笔刷会同步发出取消信号；切图时先清本笔，不能重新排队旧地图快照。
    strokeBase_.reset(); strokePoints_.clear(); strokeWaterBrush_.reset(); strokeWaterCapture_.reset();
    waterCommit_.reset(); waterCommitPending_ = false;
    waterCommitToken_.reset(); terrainPaletteCommitToken_.reset();
    StopTerrainBlockTool(true);
    InvalidateWaterBrushCapture();
    resumeBrushAfterRender_ = false; LoseHeldStrokes();
    // 散布的地形、模型表面与缓存、拖到一半的区域都属于旧地图：换图或重读时关掉。
    ReleaseBrushTools();
    // 同一张地图重新读取时保留当前视角；换图时下面的比较不成立，回到默认游戏视角。
    if (viewport_ && viewport_->VertexCount() != 0 && !shownMap_.isEmpty()) {
        pendingCamera_ = viewport_->SaveCamera(); pendingCameraMap_ = shownMap_;
    }
    shownMap_.clear();
    terrain_.reset(); waterSurfaceOffset_.reset(); deepWaterLevel_.reset(); flyers_.reset(); surfaceMaterials_.reset(); skyModelPath_.clear();
    if (skyLayer_) skyLayer_->Clear();
    if (shoreLayer_) shoreLayer_->Clear();
    terrainHeightRules_.reset();
    rawTerrain_.reset();
    // 旧缓存的读取器若仍持有同一地图的租约，新的地形读取凭它免去整图散列（换图或文件被替换时照常校验）。
    auto previousVerified = VerifiedTerrainReader();
    terrainCache_.reset();
    waterFrameVisible_ = false;
    UpdateWaterFrameControl();
    cliffs_.reset();
    cliffsInLayer_ = false; if (cliffLayer_) cliffLayer_->Clear();
    if (pathingSlabs_) pathingSlabs_->Clear();
    scene_.reset(); requests_.clear(); placementIds_.clear(); unresolvedPlacements_.clear();
    emptyModelDiagnosticVersion_.reset(); instanceDiagnosticVersion_.reset();
    pathingHelperCache_.reset(); pathingHelperPresentation_.reset(); pathingHelperRequests_.clear(); stagedPresentations_.clear();
    stagedVariants_.clear();
    if (modelStatus_) {
        modelStatus_->setProperty("pathingHelperCount", QVariant::fromValue(qulonglong{0}));
        modelStatus_->setProperty("pathingHelperUnknownFootprints", QVariant::fromValue(qulonglong{0}));
    }
    if (selectionMapKey_ != MapKey()) ClearSelection();
    regions_.clear(); cameras_.clear();
    // 打开地图期间（页面已建好时）只清掉旧地图的状态：打开结束后 DeferHiddenRefresh 的计时器整体重读一次，
    // 这里每来一条通知都重建辅助数据、资源浏览器、调色板、大纲和属性是白做（资源浏览器每次两三百毫秒）。
    if (page_ && project_.mapOpening_ > 0 && !backgroundLoad_) {
        (void)viewport_->SetOverlayLines({});
        viewport_->ClearMesh(generation);
        DeferHiddenRefresh(); RecordTerrainLoad("deferred-opening"); return;
    }
    QtCommon::DiagnosticTimingScope auxiliaryTiming("world-refresh-auxiliary");
    if (const auto document = CurrentDocument()) CaptureAuxiliary(*document);
    if (viewport_) (void)viewport_->SetOverlayLines({});
    auxiliaryTiming.Finish();
    // 页面刚建好、还没显示：显示时会整体重读一次，资源浏览器、调色板、大纲和属性留到那时只建一遍。
    if (buildingPage_) {
        viewport_->ClearMesh(generation);
        DeferHiddenRefresh(); RecordTerrainLoad("deferred-hidden"); return;
    }
    QtCommon::DiagnosticTimingScope assetTiming("world-refresh-asset-browser");
    RefreshAssetBrowser();
    assetTiming.Finish();
    if (!page_) return;
    viewport_->ClearMesh(generation);
    QtCommon::DiagnosticTimingScope paletteTiming("world-refresh-palette");
    RefreshTerrainPalette();
    paletteTiming.Finish();
    QtCommon::DiagnosticTimingScope outlinerTiming("world-refresh-outliner");
    RefreshOutliner();
    outlinerTiming.Finish();
    QtCommon::DiagnosticTimingScope inspectorTiming("world-refresh-facts-inspector");
    ResetSceneFacts();
    UpdateInspector();
    inspectorTiming.Finish();
    if (!page_->isVisible() && !backgroundLoad_) { DeferHiddenRefresh(); RecordTerrainLoad("deferred-hidden"); return; }
    // 打开地图期间只记下需要重读：后面还有几条通知，打开结束后统一读一次（见 DeferHiddenRefresh）。
    if (project_.mapOpening_ > 0 && !backgroundLoad_) { DeferHiddenRefresh(); RecordTerrainLoad("deferred-opening"); return; }
    if (backgroundLoad_) RecordTerrainLoad("background-preload");
    needsRefresh_ = false;
    if (worker_) {
        reloadQueued_ = true; RecordTerrainLoad("waiting-for-worker");
        terrainStatus_->setText(tr("正在切换地形…")); return;
    }
    reloadQueued_ = false;
    const auto sourceRaw = project_.mapEdits_ ? project_.mapEdits_->Terrain() : nullptr;
    RecordTerrainLoad("reading-source");
    QtCommon::DiagnosticTimingScope readTiming("world-refresh-read-terrain");
    auto bytes = ReadTerrain();
    readTiming.Finish();
    if (!bytes.Succeeded()) {
        RecordTerrainLoad("source-read-failed", bytes.diagnostics, true);
        terrainStatus_->setText(DiagnosticText(bytes.diagnostics)); return;
    }
    RecordTerrainLoad("loading-terrain");
    terrainStatus_->setText(tr("正在读取地形…"));
    sceneGround_->setText(tr("正在读取地表资源…"));
    QtCommon::DiagnosticTimingScope sourcesTiming("world-refresh-terrain-sources");
    auto sources = CaptureWorldTerrainSources(project_);
    sourcesTiming.Finish();
    // 雾与光照环境取当前文档（含未保存的地图设置修改）。
    std::optional<WorldEnvironmentInputs> settings;
    if (const auto document = CurrentDocument(); document && document->Settings())
        settings = CaptureWorldEnvironment(&*document->Settings());
    environmentInputs_ = settings;
    // 保留完整读取结果：失败的存在性仍Unknown，成功空正文仍为Present；不重试或回退game。
    WorldShadowInput shadow;
    shadow.context = ShadowContextFor(project_, sourceRaw.get(), shadowRelationMemo_);
    // 命名清单里有就照旧在这里读（内存快照，很快）；没有时界面线程上的精确捕获要整图重新散列，交给地形工作线程。
    // 来源捕获失败时工作线程直接报错、不用阴影，也不必在这里读。
    if (project_.archiveSession_ && !project_.archiveSession_->HasMember("war3map.shd"))
        shadow.readInWorker = true;
    else shadow.read.emplace(project_.ReadMapMember("war3map.shd"));
    if (War3Map::Plugins::PluginEntriesShown(War3Map::Plugins::kWarVKPluginId)) {
        surfaceMaterials_ = ReadSurfaceMaterials();
        // 天空模型随主模型场景装好后显示；设置读不出时写进运行日志，不显示天空。
        if (const auto warvk = project_.QueryWarVKMapSettings(); warvk.Succeeded() && warvk.value) skyModelPath_ = warvk.value->skyModel;
        else LogWorldLoadWarnings("WarVK 设置", warvk.diagnostics);
        ReloadWarVKLightingInputs();
    }
    auto result = std::make_shared<Result<WorldTerrainLoaded>>();
    auto cache = std::make_shared<std::shared_ptr<WorldTerrainCache>>();
    // 先加载函数表并实际查询（renderer可为null）；不能等首次height mesh提交后才发现新能力。
    const auto representation = viewport_->HasTerrainGridSupport()
        ? Render::TerrainGroundRepresentation::SharedGrid : Render::TerrainGroundRepresentation::Expanded;
    const auto blightPolicy = representation == Render::TerrainGroundRepresentation::SharedGrid || viewport_->HasTerrainBlightSupport()
        ? Render::TerrainGroundBlightPolicy::SharedBase : Render::TerrainGroundBlightPolicy::Legacy;
    const bool unlitGround = WarVKLightingActive() && representation == Render::TerrainGroundRepresentation::SharedGrid;
    auto* worker = QThread::create([bytes = std::move(*bytes.value), sources = std::move(sources), settings, shadow = std::move(shadow), result, cache, blightPolicy, representation, unlitGround,
        previousVerified = std::move(previousVerified)]() mutable {
        War3Map::DiagnosticTrace::Scope terrainTiming("world-terrain-worker");
        *result = LoadWorldTerrain(bytes, sources, settings, shadow, cache.get(), blightPolicy, representation, unlitGround,
            std::move(previousVerified));
    });
    UiKit::TrackThread(worker, tr("读取地形"));
    worker_ = worker;
    connect(worker, &QThread::finished, this, [this, generation, result, cache, sourceRaw] {
        QtCommon::DiagnosticTimingScope installTiming("world-terrain-install");
        worker_ = nullptr;
        if (reloadQueued_) { Refresh(); return; }
        if (generation != generation_ || !page_) return;
        if (!result->Succeeded()) {
            RecordTerrainLoad("terrain-load-failed", result->diagnostics, true);
            terrainStatus_->setText(DiagnosticText(result->diagnostics)); return;
        }
        if (*cache && (*cache)->reader) {
            // worker 完成后到此 queued 回调之间，源路径仍可能被替换。
            const auto current = (*cache)->reader->VerifyCurrentSource();
            if (!current.Succeeded()) {
                RecordTerrainLoad("terrain-source-changed", current.diagnostics, true);
                terrainStatus_->setText(DiagnosticText(current.diagnostics)); return;
            }
        }
        terrainCache_ = std::move(*cache);
        auto& mesh = result->value->mesh;
        const auto vertexCount = mesh.vertices.size(), triangleCount = mesh.indices.size() / 3;
        const auto displayRevision = ++viewportRevision_;
        if (!viewport_->SetMesh(std::move(mesh.vertices), std::move(mesh.indices), displayRevision)) {
            RecordTerrainLoad("mesh-submit-failed", Status::Failure("World", "WORLD_TERRAIN_MESH_SUBMIT",
                "地形网格提交失败；插件原因见同次 backend 诊断。").diagnostics, true);
            terrainStatus_->setText(tr("地形网格提交失败")); return;
        }
        terrain_ = result->value->terrain;
        waterSurfaceOffset_ = result->value->waterSurfaceOffset; deepWaterLevel_ = result->value->deepWaterLevel;
        flyers_ = result->value->flyers;
        terrainHeightRules_ = result->value->heightRules;
        rawTerrain_ = sourceRaw ? sourceRaw : result->value->rawTerrain;
        if (!viewport_->SetPickingTerrain(terrain_, mesh.stride, displayRevision)) {
            RecordTerrainLoad("picking-bind-failed", Status::Failure("World", "WORLD_TERRAIN_PICKING_BIND",
                "地形拾取数据未绑定当前显示修订。").diagnostics, true);
            terrainStatus_->setText(tr("地形已显示，但坐标拾取数据不匹配")); return;
        }
        const auto& ground = result->value->ground;
        const bool textured = ground && viewport_->SetGroundMesh(ground);
        (void)viewport_->SetTerrainWater(textured ? result->value->waterAnimation : nullptr);
        if (shoreLayer_) shoreLayer_->SetShore(textured ? result->value->shore : nullptr);
        groundUnlitForWarVK_ = textured && result->value->unlitGround;
        waterFrameVisible_ = textured && !ground->waterOmitted && !ground->waterTiles.empty();
        UpdateWaterFrameControl();
        if (result->value->environment) (void)viewport_->SetEnvironment(result->value->environment); // 失败时状态行说明
        cliffs_ = textured ? result->value->cliffs : nullptr;
        ShowSceneFacts(*result->value, textured ? ground.get() : nullptr,
            ground && !textured ? WorldDiagnosticText(viewport_->LastGroundFailure().diagnostics) : QString{});
        ShowTerrainFacts(mesh, vertexCount, triangleCount, textured ? ground.get() : nullptr);
        terrainStatus_->setText(tr("地形已就绪%1").arg(mesh.stride > 1 ? tr(" · 大地图按每 %1 格取样显示，不可笔刷").arg(mesh.stride) : QString{}));
        RecordTerrainLoad("prepared", result->diagnostics);
        shownMap_ = MapKey();
        TerrainLoadedForWarVKLighting(result->value->dayNight);
        RefreshTerrainPalette();
        if (!pendingCamera_.isEmpty() && pendingCameraMap_ == shownMap_) (void)viewport_->RestoreCamera(pendingCamera_);
        pendingCamera_ = {}; pendingCameraMap_.clear();
        StartModels(generation);
        PresentSelection(); // typed 属性独立于模型加载；地形就绪后重新启用现有选择。
        if (project_.mapEdits_ && project_.mapEdits_->Terrain() != rawTerrain_)
            RefreshMapEdits();
        QueueWaterBrushCapture();
        StartTerrainRender();
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start(QThread::LowPriority);
}

bool WorldModule::StaticModelSceneReady() const {
    return staticModelsOnly_ && scene_ && !modelWorker_ && modelLoadGeneration_ == generation_
        && modelLoadStage_ == QLatin1String("prepared-static");
}

void WorldModule::StartModels(std::uint64_t generation) {
    if (staticModelsOnly_) { StartStaticModels(generation, tr("探针要求只显示静态姿态；没有准备动画场景。")); return; }
    if (animation_ && viewport_->HasAnimationSupport()) { StartAnimatedModels(generation); return; }
    const auto reason = tr("当前渲染插件不具备世界动画能力；仅显示静态姿态，播放控件不可用。");
    if (animation_) emit animation_->Message(reason);
    StartStaticModels(generation, reason);
}

void WorldModule::ReportModelPreparationFailure(const QString& stage, const std::vector<Diagnostic>& diagnostics) {
    RecordModelLoad("failed", diagnostics, true);
    project_.AddDiagnostics(diagnostics);
    const auto reason = tr("%1：%2").arg(stage, WorldDiagnosticText(diagnostics));
    QStringList details{reason};
    for (const auto& diagnostic : diagnostics)
        details << QString::fromUtf8(diagnostic.code + "：" + diagnostic.message);
    if (modelStatus_) {
        modelStatus_->setText(reason);
        modelStatus_->setToolTip(details.join(QLatin1Char('\n')));
    }
    if (animation_) emit animation_->Message(reason);
}

QJsonObject WorldModule::PlaybackDiagnosticSnapshot() const {
    const auto number = [](auto value) { return QString::number(static_cast<qulonglong>(value)); };
    const auto widgetState = [](const QWidget* widget) {
        QJsonObject result{{"exists", widget != nullptr}};
        if (widget) {
            result.insert("effective_enabled", widget->isEnabled());
            result.insert("effective_disabled", !widget->isEnabled());
            result.insert("locally_disabled", widget->testAttribute(Qt::WA_ForceDisabled));
            result.insert("visible", widget->isVisible());
            result.insert("hidden", widget->isHidden());
            WorldDiagnosticJson::Text(result, "tooltip", widget->toolTip());
        }
        return result;
    };
    QJsonObject player{{"exists", animation_ != nullptr}};
    QJsonObject serviceScene{{"present", false}}, acceptedFrame{{"present", false}};
    if (animation_) {
        player.insert("ready", animation_->Ready());
        player.insert("playing", animation_->Playing());
        player.insert("busy", animation_->Busy());
        player.insert("instances_busy", animation_->InstancesBusy());
        WorldDiagnosticJson::Text(player, "last_diagnostic", animation_->LastDiagnostic());
        if (const auto scene = animation_->Scene()) {
            serviceScene = {{"present", true}, {"scene_version", number(scene->sceneVersion)},
                {"generation", number(scene->generation)}, {"document_revision", number(scene->documentRevision)},
                {"source_identity", QString::fromUtf8(scene->sourceIdentity)},
                {"animated_instances", number(scene->animatedInstances)},
                {"particle_instances", number(scene->particleInstanceCount)},
                {"dynamic_material_alphas", scene->dynamicMaterialAlphas}, {"dynamic_colors", scene->dynamicColors}};
        }
        if (const auto frame = animation_->Frame()) {
            acceptedFrame = {{"present", true}, {"scene_version", number(frame->sceneVersion)},
                {"content_version", number(frame->contentVersion)}, {"document_revision", number(frame->documentRevision)}};
        }
    }
    // 所有 enabled 值来自控件当前有效状态，不能重新推导一份启用公式。
    QJsonObject buttons{{"play", widgetState(animationPlay_)}, {"pause", widgetState(animationPause_)},
        {"step", widgetState(animationStep_)}};
    QJsonObject model{{"exists", modelStatus_ != nullptr}};
    if (modelStatus_) {
        WorldDiagnosticJson::Text(model, "text", modelStatus_->text());
        WorldDiagnosticJson::Text(model, "details", WorldLabelDiagnostics(*modelStatus_));
    }
    if (scene_ && modelLoadStage_ == QLatin1String("prepared-static")) {
        // 静态回退场景的实际用量与未显示原因。状态提示可能被别的诊断覆盖，探针以这里为准。
        // 先列按路径汇总的“未显示 / 超预算”结论，再列其余逐项提示；合计有界。
        QJsonArray warnings;
        for (const bool summary : {true, false})
            for (const auto& warning : scene_->warnings) {
                if (warnings.size() == 32) break;
                if (StaticModelSummaryCode(warning.code) != summary) continue;
                warnings.append(QString::fromUtf8(warning.code + "：" + warning.message).left(1500));
            }
        model.insert("static_scene", QJsonObject{{"vertices", number(scene_->vertices.size())},
            {"indices", number(scene_->indices.size())}, {"meshes", number(scene_->meshes.size())},
            {"layers", number(scene_->layers.size())}, {"models", number(scene_->models.size())},
            {"textures", number(scene_->textures.size())}, {"instances", number(scene_->instances.size())},
            {"requested_instances", number(scene_->requestedInstances)},
            {"skipped_instances", number(scene_->skippedInstances)},
            {"warnings_total", number(scene_->warnings.size())}, {"warnings", warnings}});
    }
    QJsonObject loading{{"terrain_worker", worker_ != nullptr}, {"model_worker", modelWorker_ != nullptr},
        {"terrain_reload_queued", reloadQueued_}, {"needs_refresh", needsRefresh_},
        {"placements_dirty", placementsDirty_}, {"terrain_render_pending", pendingTerrainRender_.has_value()},
        {"generation", number(generation_)}, {"model_generation", number(modelGeneration_)},
        {"terrain_render_serial", number(terrainRenderSerial_)}, {"viewport_revision", number(viewportRevision_)}};
    QJsonObject result{{"schema_version", 1}, {"player", player}, {"service_scene", serviceScene},
        {"accepted_frame", acceptedFrame}, {"buttons", buttons}, {"page", widgetState(page_)},
        {"model_status", model}, {"loading", loading}};
    const auto terrainDiagnostics = WorldDiagnosticJson::Diagnostics(terrainLoadDiagnostics_);
    QJsonObject terrainLoad{{"scope", "source-load"}, {"stage", terrainLoadStage_},
        {"failed", terrainLoadFailed_}, {"generation", number(generation_)},
        {"worker_running", worker_ != nullptr}, {"reload_queued", reloadQueued_}, {"needs_refresh", needsRefresh_},
        {"has_terrain", terrain_ != nullptr}, {"has_raw_terrain", rawTerrain_ != nullptr},
        {"vertex_count", number(viewport_ ? viewport_->VertexCount() : 0)},
        {"completion_proven", false}, {"diagnostics", terrainDiagnostics},
        {"diagnostics_total", number(terrainLoadDiagnostics_.size())},
        {"diagnostics_omitted", number(terrainLoadDiagnostics_.size() - terrainDiagnostics.size())}};
    WorldDiagnosticJson::Text(terrainLoad, "status_text", terrainStatus_ ? terrainStatus_->text() : QString{});
    result.insert("terrain_load", terrainLoad);
    const auto modelDiagnostics = WorldDiagnosticJson::Diagnostics(modelLoadDiagnostics_);
    result.insert("model_load", QJsonObject{{"stage", modelLoadStage_}, {"failed", ModelLoadFailed()},
        {"generation", number(modelLoadGeneration_)}, {"worker_running", modelWorker_ != nullptr},
        {"diagnostics", modelDiagnostics}, {"diagnostics_total", number(modelLoadDiagnostics_.size())},
        {"diagnostics_omitted", number(modelLoadDiagnostics_.size() - modelDiagnostics.size())}});
    if (viewport_) result.insert("backend", viewport_->BackendDiagnosticSnapshot());
    // 属性栏“地图”概况的原文与悬停原因，供探针批量查看地形资源问题。
    QJsonObject terrain;
    const auto fact = [&](const char* key, const QLabel* label) {
        if (label) {
            QJsonObject value;
            WorldDiagnosticJson::Text(value, "text", label->text());
            WorldDiagnosticJson::Text(value, "details", label->toolTip());
            terrain.insert(key, value);
        }
    };
    fact("terrain", sceneTerrain_); fact("ground", sceneGround_); fact("water", sceneWater_);
    fact("cliffs", sceneCliffs_); fact("lighting", sceneLighting_);
    if (sceneGround_) {
        const auto budget = sceneGround_->property("groundBudget").value<QJsonObject>();
        if (!budget.isEmpty()) terrain.insert("ground_budget", budget);
    }
    if (sceneNotes_ && !sceneNotes_->isHidden()) WorldDiagnosticJson::Text(terrain, "notes", sceneNotes_->toolTip());
    result.insert("scene_facts", terrain);
    result.insert("shore_waves", ShoreWaveState());
    return result;
}

void WorldModule::StartStaticModels(std::uint64_t generation, QString animationReason) {
    RecordModelLoad("capturing-static");
    emptyModelDiagnosticVersion_.reset();
    if (!viewport_->HasModelSupport()) {
        ReportModelPreparationFailure(tr("当前渲染插件不支持模型显示"), Status::Failure("World",
            "WORLD_MODEL_BACKEND_UNAVAILABLE", "渲染插件没有模型显示能力。").diagnostics); return;
    }
    if (modelWorker_) {
        RecordModelLoad("waiting-for-model-worker");
        modelGeneration_ = generation; modelStatus_->setText(tr("等待上一批模型读取结束…")); return;
    }
    const auto document = CurrentDocument();
    if (!document) {
        ReportModelPreparationFailure(tr("地图数据不可用，未显示摆放模型"), Status::Failure("World",
            "WORLD_MODEL_DOCUMENT_UNAVAILABLE", "当前地图文档不可用，不能捕获摆放模型。").diagnostics); return;
    }
    CaptureAuxiliary(*document);
    RefreshOutliner();
    RefreshBuildingSplats(false, &*document); // uubs资格独立于后续空模型/解析拒绝。
    auto capture = CaptureWorldPlacements(project_, *document, std::nullopt, PlacementGround());
    placementsDirty_ = false;
    QString unresolved;
    if (capture.unresolved != 0) unresolved = tr(" · %1 个无模型").arg(Count(capture.unresolved));
    QString unresolvedTip = capture.unresolved == 0 ? QString{}
        : tr("%1 个摆放没有可用模型（未定义对象、模型字段为空或随机单位）").arg(Count(capture.unresolved))
            + (capture.unresolvedCodes.isEmpty() ? QString{} : tr("：%1").arg(capture.unresolvedCodes.join(QStringLiteral("、"))));
    const auto cliffs = cliffs_;
    if (capture.requests.empty() && (!cliffs || cliffs->meshes.empty())) {
        modelStatus_->setText(tr("无%1").arg(unresolved));
        modelStatus_->setToolTip(unresolvedTip);
        (void)viewport_->SetModelScene(nullptr);
        scene_.reset(); if (animation_) animation_->Clear();
        requests_ = std::move(capture.requests); placementIds_ = std::move(capture.ids);
        unresolvedPlacements_ = std::move(capture.unresolvedRows);
        SyncScatterScene();
        FinishEmptyModelCapture();
        if (const auto sources = CaptureWorldTerrainSources(project_); sources.Succeeded()) ShowShoreWaves(*sources.value);
        UpdateOverlay();
        return;
    }
    auto sources = CaptureWorldTerrainSources(project_);
    if (!sources.Succeeded()) { ReportModelPreparationFailure(tr("模型资源来源准备失败"), sources.diagnostics); return; }
    const auto counts = tr("装饰物 %1 · 可破坏物 %2 · 单位 %3 · 物品 %4").arg(Count(capture.doodads),
        Count(capture.destructibles), Count(capture.units), Count(capture.items));
    modelStatus_->setText(tr("正在读取…"));
    modelStatus_->setToolTip(counts);
    const auto modelRevision = project_.mapEdits_ ? project_.mapEdits_->Revision() : 0;
    const auto presentationVersion = PlacementPresentationVersion();
    const auto helperIdentity = WorldPathingHelperResourceIdentity(*sources.value, presentationVersion.catalogRevision);
    if (!helperIdentity.Succeeded()) {
        ReportModelPreparationFailure(tr("静态模型的辅助物资源身份准备失败"), helperIdentity.diagnostics); return;
    }
    const auto helperCache = pathingHelperCache_;
    auto preparedHelpers = std::make_shared<std::optional<WorldPathingHelperPrepared>>();
    auto result = std::make_shared<Result<Render::WorldModelScene>>();
    (void)ApplyModelVariantFallbacks(capture, modelVariants_);
    auto placed = std::make_shared<WorldPlacementCapture>(std::move(capture));
    auto variants = std::make_shared<ModelVariantFallbacks>();
    auto groundWork = std::make_shared<WorldGroundWork>(PlacementGroundWork());
    auto* worker = QThread::create([placed, sources = std::move(*sources.value), result, cliffs,
        presentationVersion, helperIdentity = *helperIdentity.value, helperCache, preparedHelpers, variants, groundWork,
        verified = VerifiedTerrainReader()] {
        try {
            auto reader = OpenWorldResourceReader(sources, verified.get());
            if (!reader.Succeeded()) { result->diagnostics = reader.diagnostics; return; }
            auto source = std::shared_ptr<WorldResourceReader>(std::move(*reader.value));
            const auto valid = source->VerifyCurrentSource();
            if (!valid.Succeeded()) { result->diagnostics = valid.diagnostics; return; }
            Services::PlacementPresentationContext context{presentationVersion, helperIdentity, WorldPathingHelperResourceReader(source)};
            auto helpers = PrepareWorldPathingHelpers(placed->requests, placed->presentations, context, source, helperCache);
            if (!helpers.Succeeded()) { result->diagnostics = std::move(helpers.diagnostics); return; }
            *preparedHelpers = std::move(*helpers.value);
            auto& resolver = source->Resolver();
            ResolveModelVariantFallbacks(*placed, resolver, *variants);
            (void)ApplyModelVariantFallbacks(*placed, *variants);
            groundWork->Apply(placed->requests, resolver);
            // 与动画显示一致：缺矩阵组的无控制器模型（常见于地图自带的雾、光效）按静态原位显示，不整种丢掉。
            Render::WorldModelLimits limits; limits.allowRigidStaticPreview = true;
            *result = Render::BuildWorldModelScene(placed->requests, [&resolver](std::string_view path) {
                auto read = resolver.Read(path);
                if (!read.Succeeded()) return Result<std::vector<std::byte>>{std::nullopt, std::move(read.diagnostics)};
                return Result<std::vector<std::byte>>::Success(std::move(read.value->bytes));
            }, limits, cliffs ? std::span<const Render::BakedModelMesh>(cliffs->meshes) : std::span<const Render::BakedModelMesh>{});
            const auto verified = source->VerifyCurrentSource();
            if (!verified.Succeeded()) *result = {std::nullopt, verified.diagnostics};
        } catch (const std::exception&) {
            *result = Result<Render::WorldModelScene>::Failure("World", "WORLD_MODELS_FAILED", "摆放模型读取失败。");
        }
    });
    UiKit::TrackThread(worker, tr("读取摆放模型"), tr("%1 个摆放").arg(placed->requests.size()));
    modelWorker_ = worker;
    RecordModelLoad("preparing-static");
    connect(worker, &QThread::finished, this, [this, generation, result, placed, counts, unresolved, unresolvedTip, cliffs, animationReason,
        modelRevision, preparedHelpers, presentationVersion, variants, groundWork, groundSerial = groundObjectsSerial_] {
        modelWorker_ = nullptr;
        for (const auto& [variant, target] : *variants) modelVariants_.insert_or_assign(variant, target);
        if (!page_) return;
        if (generation != generation_) {
            // 读取期间地形已换代：新地形已就绪时补一次加载。
            if (modelGeneration_ == generation_ && viewport_->VertexCount() != 0) StartModels(generation_);
            return;
        }
        if ((project_.mapEdits_ ? project_.mapEdits_->Revision() : 0) != modelRevision) { StartModels(generation_); return; }
        const auto currentVersion = PlacementPresentationVersion();
        if (currentVersion.document != presentationVersion.document || currentVersion.catalogRevision != presentationVersion.catalogRevision) {
            StartModels(generation_); return;
        }
        if (cliffs_ != cliffs) { StartModels(generation_); return; } // 地形重烘焙已替换旧悬崖网格。
        if (!result->Succeeded()) { ReportModelPreparationFailure(tr("静态模型准备失败"), result->diagnostics); return; }
        if (groundSerial == groundObjectsSerial_) groundObjects_ = std::move(groundWork->objects);
        auto scene = std::make_shared<Render::WorldModelScene>(std::move(*result->value));
        if (*preparedHelpers && (*preparedHelpers)->cache->sourceOwner) {
            const auto verified = (*preparedHelpers)->cache->sourceOwner->VerifyCurrentSource();
            if (!verified.Succeeded()) { ReportModelPreparationFailure(tr("静态模型来源已变化"), verified.diagnostics); return; }
        }
        auto nearby = nearby_.Take(); // 静态场景提交时按它自己的摆放算显隐
        if (!viewport_->SetModelScene(scene)) {
            nearby_.Restore(std::move(nearby), viewport_->CurrentAnimationScene());
            ReportModelPreparationFailure(tr("模型提交失败"), Status::Failure("World", "WORLD_STATIC_MODEL_SUBMIT_FAILED",
                "静态模型没有被渲染插件接受；没有授予当前场景完成资格。").diagnostics); return;
        }
        scene_ = scene; requests_ = std::move(placed->requests); placementIds_ = std::move(placed->ids);
        SyncScatterScene();
        unresolvedPlacements_ = std::move(placed->unresolvedRows);
        RecordModelLoad("prepared-static");
        if (const auto sources = CaptureWorldTerrainSources(project_); sources.Succeeded()) ShowShoreWaves(*sources.value);
        // 用量和未显示原因写进运行日志：作者反馈“某些模型不显示”时可以直接从日志判断是哪一项上限或哪些模型。
        War3Map::RunLog::Info("世界加载", "静态模型：实例 " + std::to_string(scene->instances.size()) + "，未显示 "
            + std::to_string(scene->skippedInstances) + "，模型 " + std::to_string(scene->models.size()) + "，顶点 "
            + std::to_string(scene->vertices.size()) + "，索引 " + std::to_string(scene->indices.size()) + "，网格 "
            + std::to_string(scene->meshes.size()) + "，层 " + std::to_string(scene->layers.size()) + "，贴图 "
            + std::to_string(scene->textures.size()));
        for (const auto& warning : scene->warnings)
            if (StaticModelSummaryCode(warning.code))
                War3Map::RunLog::Info("世界加载", "静态模型 " + warning.code + "：" + warning.message);
        pathingHelperRequests_.assign(requests_.size(), 0);
        pathingHelperPresentation_.reset();
        if (*preparedHelpers) {
            pathingHelperCache_ = (*preparedHelpers)->cache;
            pathingHelperRequests_ = (*preparedHelpers)->helperRequests;
            project_.AddDiagnostics((*preparedHelpers)->diagnostics);
            pathingHelperPresentation_ = std::make_shared<const WorldPathingHelperPrepared>(std::move(**preparedHelpers));
            SyncEditorHelperArt();
        }
        stagedPresentations_ = placed->presentations; stagedVariants_.clear();
        (void)viewport_->RefreshEditorVisibility();
        RefreshBuildingSplats(true);
        ValidateSelection();
        UpdateOverlay(); UpdateSelectionText();
        if (placementsDirty_) RefreshPlacements();
        QString skipped;
        // skippedInstances 含超出显示预算的摆放；两者分开显示，预算跳过的逐个列在模型诊断里。
        const auto budgetSkipped = std::min(scene->budgetSkippedRequests.size(), scene->skippedInstances);
        if (scene->skippedInstances > budgetSkipped)
            skipped += tr(" · %1 个不可用").arg(Count(scene->skippedInstances - budgetSkipped));
        if (budgetSkipped != 0) skipped += tr(" · %1 个超出显示预算未显示").arg(Count(budgetSkipped));
        modelStatus_->setText((animationReason.isEmpty() ? QString{} : tr("动画未启用 · ")) +
            tr("%1 个实例 · %2 种模型").arg(Count(scene->instances.size()), Count(scene->models.size())) + unresolved + skipped);
        QStringList notes{counts, tr("%1 张贴图 · 静态姿态").arg(Count(scene->textures.size()))};
        if (!animationReason.isEmpty()) notes << animationReason;
        if (scene->untexturedLayers != 0) notes << tr("%1 个材质层缺贴图按白色显示").arg(Count(scene->untexturedLayers));
        for (const auto& warning : scene->warnings) notes << QString::fromUtf8(warning.message);
        if (!unresolvedTip.isEmpty()) notes << unresolvedTip;
        modelStatus_->setToolTip(notes.join(QLatin1Char('\n')));
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start(QThread::LowPriority);
}

std::shared_ptr<const MapDocument> WorldModule::CurrentDocument() const {
    if (project_.mapEdits_) return project_.mapEdits_->SharedSnapshot();
    if (project_.mapDocument_) return std::make_shared<const MapDocument>(*project_.mapDocument_);
    return nullptr;
}

void WorldModule::CaptureAuxiliary(const MapDocument& document) {
    regions_ = document.Regions() ? document.Regions()->entries : std::vector<MapData::RegionRecord>{};
    cameras_ = document.Cameras() ? document.Cameras()->entries : std::vector<MapData::CameraRecord>{};
}

void WorldModule::RefreshBuildingSplats(bool rebindParent, const MapDocument* capturedDocument) {
    // 占地格子和建筑贴花在同样的时机重建：模型接收、文档编辑、显隐变化、地形接收。
    RefreshPathingSlabs();
    if (!buildingSplatPresenter_ || !viewport_ || !terrain_ || !page_ || generation_ == 0) return;
    // 只由初次模型接收、正式文档编辑/显隐、地形接收和主roster完成调用。
    // 不在动画Changed、UpdateOverlay或鼠标镜头路径捕获整张表。
    auto ownedDocument = capturedDocument ? std::shared_ptr<const MapDocument>{} : CurrentDocument();
    const auto* document = capturedDocument ? capturedDocument : ownedDocument ? &*ownedDocument : nullptr;
    if (!document || !RefreshSelectionContext() || !worldSelection_.Version()) return;
    const auto version = *worldSelection_.Version();
    auto capture = CaptureWorldBuildingSplats(project_, *document, version);
    if (!capture.Succeeded()) { project_.AddDiagnostics(capture.diagnostics); return; }
    auto sources = CaptureWorldTerrainSources(project_);
    if (!sources.Succeeded()) { project_.AddDiagnostics(sources.diagnostics); return; }
    const auto generation = generation_; const auto mapKey = MapKey(); const auto catalogRevision = selectionCatalogRevision_;
    const auto revision = version.document.revision; const auto sourceSha = version.document.sourceSha256;
    const auto terrain = terrain_;
    Render::AnimationSession session{buildingSplatGeneration_ ? buildingSplatGeneration_ : generation, revision, sources.value->archiveSha};
    buildingSplatPresenter_->SetSource(std::move(*sources.value), session, [this, generation, mapKey, catalogRevision] {
        return page_ && generation_ == generation && MapKey() == mapKey && selectionCatalogRevision_ == catalogRevision;
    });
    std::vector<std::uint8_t> visible; visible.reserve(capture.value->units.size());
    for (const auto& input : capture.value->units) visible.push_back(worldSelection_.Flags(input.owner).visible ? 1 : 0);
    auto registry = instanceRegistry_;
    if (registry && (registry->Binding().mapRevision != revision || registry->Binding().sourceIdentity != sourceSha)) registry.reset();
    Services::WorldInstanceBinding fallback{session.generation, revision,
        project_.mapEdits_ ? project_.mapEdits_->SessionIdentity() : 0, revision, sourceSha};
    std::shared_ptr<const MapDocument> fallbackDocument;
    if (!registry) fallbackDocument = ownedDocument ? std::make_shared<const MapDocument>(std::move(*ownedDocument))
        : std::make_shared<const MapDocument>(*document);
    const auto terrainIdentity = sourceSha + ":shown-terrain:" + std::to_string(generation) + ":" + std::to_string(terrainRenderSerial_);
    buildingSplatPresenter_->Show(std::move(*capture.value), std::move(visible), std::move(fallbackDocument),
        std::move(registry), std::move(fallback), terrain, terrainIdentity, viewport_->DocumentRevision(),
        [this, generation, mapKey, catalogRevision, revision, terrain] {
            if (!page_ || generation_ != generation || MapKey() != mapKey || selectionCatalogRevision_ != catalogRevision
                || terrain_ != terrain || modelWorker_ || (project_.mapEdits_ ? project_.mapEdits_->Revision() : 0) != revision) return false;
            // 主roster有排队前缀时，最新文档贴画不能提前发布到较旧主世界身份上。
            return !animation_ || !animation_->Ready() || !instanceRegistry_ || instanceRegistry_->Binding().mapRevision == revision;
        });
    if (rebindParent) buildingSplatPresenter_->RebindParent();
}

bool WorldModule::KeepModelLoad() {
    if (!modelWorker_ || worker_ || placementsDirty_ || !loadingRevisionGate_ || !project_.mapEdits_ || !project_.archiveSession_
        || !viewport_->HasInstanceRosterSupport()) return false; // 有归档、能只改几个：装好以后补一次修改要用
    const auto revision = project_.mapEdits_->Revision();
    // 同一次修改会通知不止一次：在房间里撤销，写好时说一次，撤销栈自己又说一次。
    if (revision != *loadingRevisionGate_ && !project_.mapEdits_->OnlyMarkersSince(*loadingRevisionGate_)) return false;
    *loadingRevisionGate_ = revision;
    return true;
}

void WorldModule::RefreshPlacements() {
    if (!page_ || !viewport_ || generation_ == 0) return;
    WorldPlacementRefreshTimings refresh;
    const auto snapshotStamp = [this] {
        // 仅用于当前同步调用的owned快照，不跨事务缓存或冒称外部文件长期未改。
        return std::tuple{MapKey(), generation_, selectionCatalogRevision_, project_.mapDocument_.get(),
            project_.mapEdits_.get(), project_.mapEdits_ ? project_.mapEdits_->SessionIdentity() : 0,
            project_.mapEdits_ ? project_.mapEdits_->Revision() : 0, project_.archiveSession_.get(),
            project_.archiveSession_ ? project_.archiveSession_->SourceSha256() : std::string{}};
    };
    auto started = WorldInstanceNowNs();
    const auto capturedStamp = snapshotStamp();
    const auto auxiliaryDocument = CurrentDocument();
    refresh.snapshotNs = WorldInstanceNowNs() - started;
    started = WorldInstanceNowNs();
    if (auxiliaryDocument) CaptureAuxiliary(*auxiliaryDocument);
    refresh.auxiliaryNs = WorldInstanceNowNs() - started;
    // 新文档贴画在正式roster完成前本就不能发布；成功接收后还有一次带新parent的刷新。
    // 完整增量路径跳过这里的重复整表捕获，旧模型和旧贴画共同保留到完成票据。
    // 非增量/缺场景路径仍在本轮刷新，不能因模型不可用连带丢失建筑贴画。
    refresh.splatsDeferredToRoster = animation_ && instanceRegistry_ && stagedInstanceRegistry_
        && instanceRevisionGate_ && project_.mapEdits_ && viewport_->HasInstanceRosterSupport()
        && viewport_->HasAnimationScene() && !modelWorker_ && !worker_ && scene_ && viewport_->VertexCount() != 0;
    if (!refresh.splatsDeferredToRoster) {
        started = WorldInstanceNowNs();
        RefreshBuildingSplats(false, auxiliaryDocument ? &*auxiliaryDocument : nullptr);
        refresh.buildingSplatsNs = WorldInstanceNowNs() - started;
    }
    const auto refreshOutliner = [this, &snapshotStamp, &capturedStamp, &auxiliaryDocument] {
        const auto begin = WorldInstanceNowNs();
        // 当前修订的文档已自有；只有整份同步身份仍匹配才能供typed查询复用。
        // Qt同步通知若换过地图/会话/修订，就回原捕获路径，不能把旧内容标成新修订。
        RefreshOutliner(capturedStamp == snapshotStamp() ? auxiliaryDocument : nullptr);
        return WorldInstanceNowNs() - begin;
    };
    // 完整增量可先排资源worker，让目录查询/重建与它重叠。仍在本次UI调用返回前
    // 刷新typed选择和目录；缺模型、旧后端或重建路径保持原来的同步顺序。
    const bool outlinerAfterQueue = refresh.splatsDeferredToRoster;
    if (!outlinerAfterQueue) refresh.outlinerNs = refreshOutliner();
    if (modelWorker_ || worker_ || viewport_->VertexCount() == 0) {
        if (!KeepModelLoad()) placementsDirty_ = true;
        if (scene_) { UpdateOverlay(); UpdateSelectionText(); } // 还留着先前的画面：区域和镜头是画在地上的线，不用等模型。没有画面的，刷新目录时已经画过
        return;
    }
    if (!scene_) {
        // 异步场景过期时可能尚无可用旧场景；地形完成后仍须消费重试。
        // 明确失败已清 dirty，不在每次刷新时无限重试相同错误。
        if (placementsDirty_) StartModels(generation_);
        return;
    }
    // 已提交的文档编辑可能改变行身份、几何或来源：重建一次新代次，不在 pose tick 重建。
    // 拖动过程中的临时变换仍走 UpdateModelInstances -> 动画服务矩阵更新。
    if (viewport_->HasAnimationScene()) {
        started = WorldInstanceNowNs();
        // 非增量路径的Qt模型通知可能同步重入；只有来源、会话、修订和目录仍相同才复用。
        // 来源身份不完整时保留新捕获路径，Stage内部的receipt/SHA/谱系校验不变。
        refresh.reusedSnapshot = auxiliaryDocument && project_.archiveSession_
            && !project_.archiveSession_->SourceSha256().empty() && capturedStamp == snapshotStamp();
        std::shared_ptr<const MapDocument> recaptured;
        const auto* document = auxiliaryDocument ? &*auxiliaryDocument : nullptr;
        if (!refresh.reusedSnapshot) {
            const auto currentStamp = snapshotStamp();
            recaptured = CurrentDocument();
            if (currentStamp != snapshotStamp()) {
                if (outlinerAfterQueue) (void)refreshOutliner();
                placementsDirty_ = true; return;
            }
            document = recaptured ? &*recaptured : nullptr;
        }
        refresh.stageSnapshotNs = WorldInstanceNowNs() - started;
        const bool staged = document && StagePlacementInstances(*document, refresh);
        if (outlinerAfterQueue) {
            const auto identity = stagedInstanceTiming_;
            const auto outlinerNs = refreshOutliner();
            if (staged) {
                // player只修改UI独占副本；后台读取的是排队时的独立值，完成回调再合并。
                (void)animation_->RecordInstanceOutlinerTiming(identity, outlinerNs);
                if (stagedInstanceTiming_.generation == identity.generation
                    && stagedInstanceTiming_.editSessionIdentity == identity.editSessionIdentity
                    && stagedInstanceTiming_.documentRevision == identity.documentRevision
                    && stagedInstanceTiming_.commandIdentity == identity.commandIdentity) {
                    stagedInstanceTiming_.refresh.outlinerNs += outlinerNs;
                    stagedInstanceTiming_.refresh.outlinerAfterQueue = true;
                }
            }
        }
        if (staged) return;
        if (refresh.splatsDeferredToRoster) RefreshBuildingSplats(false, document);
        StartModels(generation_); return;
    }
    const auto document = CurrentDocument();
    if (!document) return;
    CaptureAuxiliary(*document);
    auto capture = CaptureWorldPlacements(project_, *document, std::nullopt, PlacementGround());
    (void)ApplyModelVariantFallbacks(capture, modelVariants_);
    SyncGroundObjects(capture.requests);
    dragStart_.reset(); dragPosition_.reset(); dragRotation_.reset(); dragGroup_.clear();
    regionDraft_.reset(); cameraDraft_.reset();
    std::vector<std::uint32_t> models;
    models.reserve(scene_->instances.size());
    for (const auto& instance : scene_->instances) models.push_back(instance.model);
    if (!Render::ReplaceModelInstances(*scene_, requests_, capture.requests)) {
        StartModels(generation_); // 用到了还没读过的模型：重新读取
        return;
    }
    requests_ = std::move(capture.requests); placementIds_ = std::move(capture.ids);
    SyncScatterScene();
    const bool sameLayout = models.size() == scene_->instances.size() && std::equal(models.begin(), models.end(),
        scene_->instances.begin(), [](std::uint32_t model, const auto& instance) { return model == instance.model; });
    // 数量与模型次序不变（移动、旋转）只更新实例；否则重交场景（几何不重新读取）。
    if (sameLayout) (void)viewport_->UpdateModelInstances();
    else { (void)viewport_->SetModelScene(nullptr); (void)viewport_->SetModelScene(scene_); }
    ValidateSelection();
    UpdateOverlay(); UpdateSelectionText();
}

void WorldModule::SetResourcePickerFactory(ObjectResourcePickerFactory factory) {
    resourcePickerFactory_ = std::move(factory);
    if (materialPanel_) materialPanel_->SetResourcePickerFactory(resourcePickerFactory_);
}

// 只写运行日志，不改地形加载阶段（阶段供诊断快照读取）。
void WorldModule::LogWorldLoadWarnings(const char* what, const std::vector<Diagnostic>& diagnostics) {
    for (const auto& item : diagnostics) War3Map::RunLog::Info("世界加载", std::string(what) + "：" + item.code + " " + item.message);
}

// 没有材质表是常态，不报错。读当前有效内容（含未保存的材质修改）；读不出或表内的坏行写进运行日志。
std::shared_ptr<const Render::SurfaceMaterialTable> WorldModule::ReadSurfaceMaterials() const {
    auto table = QtProject::ReadSurfaceMaterialTable(project_);
    if (!table.Succeeded() || !table.value) { LogWorldLoadWarnings("表面材质表", table.diagnostics); return nullptr; }
    auto parsed = std::make_shared<Render::SurfaceMaterialTable>(table.value->document.Table());
    LogWorldLoadWarnings("表面材质表", parsed->warnings);
    if (parsed->byRawcode.empty()) return nullptr;
    return parsed;
}

// 材质面板或 Agent 改了材质表：地形不重读，模型场景按新表重新捕获。不能走 RefreshPlacements：
// 动画路径按地图编辑修订判断有无变化，改材质表不动这个修订，会把这次刷新当成没变化吞掉。
void WorldModule::ReloadSurfaceMaterials() {
    if (!War3Map::Plugins::PluginEntriesShown(War3Map::Plugins::kWarVKPluginId)) return;
    surfaceMaterials_ = ReadSurfaceMaterials();
    // 地形还没装好时模型尚未捕获，装好后自然按新表捕获。
    if (terrain_ && page_ && viewport_) StartModels(generation_);
}

// 以前每次物编修改都整体重读（清空并重新读取地形和全部模型），世界页隐藏时也在后台重读一遍。
// 地形与物编无关；模型捕获（StartModels）会按当前物编重新解析模型、建筑贴画、辅助物与目录。
void WorldModule::ScheduleObjectDataReload() {
    if (!objectDataReload_) {
        objectDataReload_ = new QTimer(this);
        objectDataReload_->setSingleShot(true);
        connect(objectDataReload_, &QTimer::timeout, this, &WorldModule::ReloadObjectData);
    }
    // 一次修改会同时发出撤销栈与文档替换通知；Agent 连续修改时也只做最后一次。
    objectDataReload_->start(150);
}

void WorldModule::ReloadObjectData() {
    if (!page_ || !viewport_) return;
    ++selectionCatalogRevision_; // 选择、复制与辅助物缓存按目录修订失效。
    if (!page_->isVisible()) { objectModelsStale_ = true; return; }
    objectModelsStale_ = false;
    RefreshAssetBrowser();
    UpdateInspector();
    // 地形还没装好或整体重读排队时，模型随后会按当前物编捕获。
    if (terrain_ && !needsRefresh_ && !worker_) StartModels(generation_);
}

void WorldModule::RefreshMapEdits() {
    if (!page_ || !viewport_) return;
    const int step = project_.mapDataUndoStack_ ? project_.mapDataUndoStack_->index() : 0;
    const bool undone = step < std::exchange(undoStep_, step); // 作者自己撤销的
    handledRevision_ = project_.mapEdits_ ? project_.mapEdits_->Revision() : 0;
    if (terrainBlockClipboard_ && !TerrainBlockClipboardCurrent()) StopTerrainBlockTool(true);
    InvalidateTerrainBoundsControls();
    InvalidateWaterBrushCapture();
    InvalidateTerrainResizeControls();
    RefreshAssetBrowser();
    // push() 的首次 redo 不改动地图，只同步发出 indexChanged；最终地形已经在 FinishTerrainStroke
    // 排队。此时按钮为防止对旧完成帧下笔而暂时取消勾选，不能把它解释为用户退出笔刷。
    // 本笔发布也已更新保存状态；这里不能在GUI再次扫描整份WPM。
    if (pushingTerrainStrokeUndo_) { RefreshPlacements(); return; }
    terrainPathingPending_ = project_.mapEdits_ && !project_.mapEdits_->VerifyTerrainPathingForSave().Succeeded();
    if (terrainPathingWarning_) terrainPathingWarning_->setVisible(terrainPathingPending_);
    if (RefreshEnvironment()) return;
    const auto source = project_.mapEdits_ ? project_.mapEdits_->Terrain() : nullptr;
    if (source && source != rawTerrain_) {
        strokeBase_.reset(); strokePoints_.clear(); strokeWaterBrush_.reset(); strokeWaterCapture_.reset();
        // 地形被撤销或在别处改了：还没画上去的几笔不再画。不是作者自己撤销的，说一声还有几笔。
        if (!askingStrandedUnits_) { if (undone) DropHeldStrokes(); else LoseHeldStrokes(); }
        resumeBrushAfterRender_ = resumeBrushAfterRender_ || (terrainToggle_ && terrainToggle_->isChecked());
        if (terrainToggle_ && terrainToggle_->isChecked()) terrainToggle_->setChecked(false);
        else if (viewport_->StrokeActive() && !OwnBrush()) viewport_->SetBrushMode(false);
        if (terrainToggle_) terrainToggle_->setEnabled(false);
        if (page_->isVisible()) QueueTerrainRender(source, false);
        else needsRefresh_ = true;
        UpdateBrushHold();
    }
    RefreshPlacements();
    // WPM 草稿和撤销不换 W3E 快照；仍须按会话修订刷新当前通行格标记。
    if (CurrentTool() == Tool::Terrain && CurrentBrushKind() == MapData::TerrainBrushKind::PathingRestriction)
        UpdateOverlay();
    QueueWaterBrushCapture();
}

bool WorldModule::StructuralBrushEnforceWaterLimits() const {
    return terrainBlockPasting_ || NextBrushKind() == MapData::TerrainBrushKind::CornerRamp
        || NextBrushKind() == MapData::TerrainBrushKind::StraightRamp
        || (heldStrokes_.empty() ? terrainEnforceWaterLimits_ && terrainEnforceWaterLimits_->isChecked()
                                 : heldStrokes_.front().choice.waterLimits);
}

bool WorldModule::WaterBrushCaptureCurrent() const {
    return waterCapture_ && terrainEnforceWaterLimits_
        && QtProject::TerrainWaterEditRequestCurrent(project_, *waterCapture_->request,
            StructuralBrushEnforceWaterLimits());
}

void WorldModule::InvalidateWaterBrushCapture() {
    ++waterCaptureSerial_;
    waterCapturePending_ = false;
    waterCapture_.reset(); waterCaptureRequest_.reset();
    if (terrainWaterBrushStatus_) terrainWaterBrushStatus_->setProperty("ready", false);
    if (viewport_ && NeedsStructuralBrushRules() && !OwnBrush()) viewport_->SetBrushMode(false);
}

void WorldModule::QueueWaterBrushCapture() {
    if (!page_ || !NeedsStructuralBrushRules() || strokeBase_ || waterCommit_ || !terrainEnforceWaterLimits_) return;
    const bool enforce = StructuralBrushEnforceWaterLimits();
    if (WaterBrushCaptureCurrent()) { // 没画成的一笔不改地图，规则不用重读；提示不能停在“正在核对”
        terrainWaterBrushStatus_->setText(tr("水面规则已就绪")); return;
    }
    if (waterCaptureRequest_ && QtProject::TerrainWaterEditRequestCurrent(project_, *waterCaptureRequest_, enforce)) return;
    InvalidateWaterBrushCapture();
    auto request = QtProject::CaptureTerrainWaterEditRequest(project_, enforce);
    if (!request.Succeeded()) {
        terrainWaterBrushStatus_->setText(tr("地形规则不可用：%1").arg(DiagnosticText(request.diagnostics)));
        UpdateBrushHold(); return;
    }
    waterCaptureRequest_ = std::make_shared<QtProject::TerrainWaterEditRequest>(std::move(*request.value));
    waterCapturePending_ = true;
    terrainWaterBrushStatus_->setText(tr("正在读取水面规则…"));
    StartTerrainRender();
}

void WorldModule::StartWaterBrushCapture() {
    if (worker_ || !waterCapturePending_ || !waterCaptureRequest_ || !page_) return;
    waterCapturePending_ = false;
    const auto request = waterCaptureRequest_;
    const auto generation = generation_, serial = waterCaptureSerial_;
    auto result = std::make_shared<Result<QtProject::TerrainWaterEditCapture>>();
    auto elapsed = std::make_shared<qint64>(0);
    ++waterCaptureCount_;
    terrainWaterBrushStatus_->setProperty("captureCount", QVariant::fromValue(qulonglong{waterCaptureCount_}));
    terrainWaterBrushStatus_->setProperty("terrainVertices", QVariant::fromValue(qulonglong{request->terrain->vertices.size()}));
    auto* worker = QThread::create([request, result, elapsed] {
        QElapsedTimer timer; timer.start();
        *result = QtProject::LoadTerrainWaterEditResources(request);
        *elapsed = timer.elapsed();
    });
    worker_ = worker;
    connect(worker, &QThread::finished, this, [this, generation, serial, request, result, elapsed] {
        worker_ = nullptr;
        if (reloadQueued_) { Refresh(); return; }
        if (!page_ || generation != generation_) return;
        if (serial == waterCaptureSerial_) {
            terrainWaterBrushStatus_->setProperty("captureMilliseconds", *elapsed);
            if (!QtProject::TerrainWaterEditRequestCurrent(project_, *request, StructuralBrushEnforceWaterLimits())) {
                waterCaptureRequest_.reset();
                terrainWaterBrushStatus_->setText(tr("地图或资源修订已变化，请重新选择水刷"));
            } else if (!result->Succeeded()) {
                waterCaptureRequest_.reset();
                terrainWaterBrushStatus_->setText(tr("水刷不可用：%1").arg(DiagnosticText(result->diagnostics)));
            } else {
                waterCapture_ = std::make_shared<QtProject::TerrainWaterEditCapture>(std::move(*result->value));
                terrainWaterBrushStatus_->setText(tr("水面规则已就绪"));
                terrainWaterBrushStatus_->setProperty("ready", true);
                if (NeedsStructuralBrushRules() && terrainToggle_->isChecked()) viewport_->SetBrushMode(true);
            }
            UpdateBrushHold();
        }
        StartTerrainRender();
        UpdateWaterFrameControl();
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start(QThread::LowPriority);
}

bool WorldModule::RefreshEnvironment() {
    // 地图设置的应用/撤销/重做只经共用撤销栈到达这里；雾变化只重算环境，光照环境变化重新读取。
    if (!environmentInputs_) return false;
    const auto document = CurrentDocument();
    const auto current = document ? CaptureWorldEnvironment(document->Settings() ? &*document->Settings() : nullptr)
                                  : std::nullopt;
    if (!current) return false;
    if (!SameWorldLighting(*current, *environmentInputs_) || !SameWorldWaterColor(*current, *environmentInputs_)) { Refresh(); return true; }
    if (SameWorldFog(*current, *environmentInputs_)) return false;
    // 缓存同时被后台地形构建读取；构建中改为完整重新读取。
    if (worker_ || !terrainCache_ || !terrainCache_->environment) { Refresh(); return true; }
    auto environment = std::make_shared<Render::SceneEnvironment>(*terrainCache_->environment);
    Render::ApplySceneFog(*environment, &current->settings, current->terrainFog);
    std::shared_ptr<const Render::SceneEnvironment> shared = std::move(environment);
    terrainCache_->environment = shared;
    environmentInputs_ = current;
    (void)viewport_->SetEnvironment(shared); // 失败时状态行说明
    return false;
}

void WorldModule::QueueTerrainRender(std::shared_ptr<const MapData::TerrainGridSnapshot> source, bool preview) {
    if (!source || !page_ || !viewport_) return;
    if (!page_->isVisible()) { needsRefresh_ = true; return; }
    TerrainRenderRequest request;
    request.source = std::move(source);
    request.preview = preview;
    request.serial = ++terrainRenderSerial_;
    if (preview) {
        request.brush = strokeBrush_; request.points = strokePoints_;
        request.waterBrush = strokeWaterBrush_; request.waterCapture = strokeWaterCapture_;
    }
    pendingTerrainRender_ = std::move(request); // 拖动期间只保留最新完整前缀，旧完成结果绝不覆盖新笔迹。
    StartTerrainRender();
    UpdateWaterFrameControl();
}

void WorldModule::UpdateWaterFrameControl() {
    if (!waterFrame_) return;
    // 后台构建会按需刷新 cache 中的材质；运行期间只关控件，不读取其可变成员。
    if (worker_ || pendingTerrainRender_) { waterFrame_->setEnabled(false); return; }
    const bool available = terrainCache_ && terrainCache_->water && terrainCache_->waterDefinition
        && terrainCache_->water->texture && waterFrameVisible_ && !viewport_->AnimatesTerrainWater(); // 水面自己在动时不选静止帧
    const QSignalBlocker blocker(waterFrame_);
    const auto count = available ? terrainCache_->waterDefinition->frameCount : 0u;
    waterFrame_->setRange(0, count ? static_cast<int>(count - 1) : 0);
    waterFrame_->setValue(available ? static_cast<int>(terrainCache_->water->frameIndex) : 0);
    waterFrame_->setSuffix(count ? tr(" / %1").arg(count - 1) : QString{});
    waterFrame_->setVisible(available && count > 1); // 只有一帧或没有水面时不占位置
    waterFrame_->setEnabled(available && count > 1 && !worker_ && !pendingTerrainRender_ && !strokeBase_
        && !(terrainToggle_ && terrainToggle_->isChecked()));
    waterFrame_->setToolTip(available
        ? tr("%1\n第 %2 / %3 帧；只改变当前画面，不修改地图或保存内容。")
            .arg(QString::fromUtf8(terrainCache_->water->frameSourcePath))
            .arg(terrainCache_->water->frameIndex).arg(count - 1)
        : tr("地图没有可用的原版水面材质或当前画面未显示水面。"));
}

void WorldModule::QueueWaterFrame(std::uint32_t frame) {
    if (worker_ || pendingTerrainRender_ || !terrainCache_ || !terrainCache_->water
        || !terrainCache_->waterDefinition || !rawTerrain_ || !waterFrameVisible_
        || !terrainCache_->water->texture || viewport_->AnimatesTerrainWater()
        || strokeBase_ || (terrainToggle_ && terrainToggle_->isChecked())) {
        UpdateWaterFrameControl();
        return;
    }
    if (frame == terrainCache_->water->frameIndex) return;
    TerrainRenderRequest request;
    request.source = rawTerrain_;
    request.serial = ++terrainRenderSerial_;
    request.selectedWaterFrame = frame;
    pendingTerrainRender_ = std::move(request);
    terrainStatus_->setText(tr("正在读取水面第 %1 帧…").arg(frame));
    StartTerrainRender();
    UpdateWaterFrameControl();
}

void WorldModule::StartTerrainRender() {
    if (worker_ || !page_ || !viewport_) return;
    if (waterCommitPending_) { StartWaterBrushCommit(); return; }
    if (!pendingTerrainRender_) { StartWaterBrushCapture(); return; }
    auto request = std::move(*pendingTerrainRender_);
    pendingTerrainRender_.reset();
    if (!terrainCache_) terrainCache_ = std::make_shared<WorldTerrainCache>(); // 没有原版材质时仍可更新高度预览。
    auto cache = terrainCache_;
    const auto selectedWaterFrame = request.selectedWaterFrame;
    const bool keepPreviewCliffs = request.preview && !request.waterBrush && (request.brush.kind == MapData::TerrainBrushKind::Texture
        || request.brush.kind == MapData::TerrainBrushKind::Blight || request.brush.kind == MapData::TerrainBrushKind::WaterHeight
        || request.brush.kind == MapData::TerrainBrushKind::RemoveWater);
    const auto keepCliffs = keepPreviewCliffs || selectedWaterFrame ? cliffs_ : nullptr;
    const auto generation = generation_;
    const auto serial = request.serial;
    const bool preview = request.preview;
    const auto source = request.source;
    const auto waterCapture = request.waterCapture;
    const auto shadowContext = ShadowContextFor(project_, source.get(), shadowRelationMemo_);
    const auto representation = viewport_->HasTerrainGridSupport()
        ? Render::TerrainGroundRepresentation::SharedGrid : Render::TerrainGroundRepresentation::Expanded;
    const auto blightPolicy = representation == Render::TerrainGroundRepresentation::SharedGrid || viewport_->HasTerrainBlightSupport()
        ? Render::TerrainGroundBlightPolicy::SharedBase : Render::TerrainGroundBlightPolicy::Legacy;
    auto result = std::make_shared<Result<WorldTerrainLoaded>>();
    // 悬崖在独立层时，新烘焙的悬崖在同一 worker 里准备好层帧，提交地形时一并显示，不重建整张动画场景。
    std::optional<Render::AnimationSession> cliffSession;
    if (cliffsInLayer_ && cliffLayer_ && animation_ && !selectedWaterFrame)
        if (const auto scene = animation_->Scene())
            cliffSession = Render::AnimationSession{scene->generation, scene->documentRevision, scene->sourceIdentity};
    const bool unlitGround = WarVKLightingActive() && representation == Render::TerrainGroundRepresentation::SharedGrid;
    auto* worker = QThread::create([request = std::move(request), cache, keepCliffs, result, cliffSession, blightPolicy, representation, shadowContext, unlitGround] {
        if (request.selectedWaterFrame)
            *result = RebuildWorldTerrain(*request.source, *cache, keepCliffs, request.selectedWaterFrame, blightPolicy, representation, shadowContext, unlitGround);
        else if (request.preview) {
            if (request.waterBrush || request.brush.kind == MapData::TerrainBrushKind::CliffLevel
                || request.brush.kind == MapData::TerrainBrushKind::CornerRamp
                || request.brush.kind == MapData::TerrainBrushKind::StraightRamp) {
                if (!request.waterCapture || !request.waterCapture->resources.WaterBrushRules()) {
                    result->diagnostics = Status::Failure("Terrain.Water", "TERRAIN_WATER_PREVIEW_INPUT",
                        "水刷预览缺少本笔冻结的规则或装饰物来源。").diagnostics; return;
                }
                auto candidate = [&]() {
                    const auto& capture = *request.waterCapture;
                    const auto& rules = *capture.resources.WaterBrushRules();
                    if (request.waterBrush) return MapData::PrepareTerrainWaterStroke(*request.source, rules,
                        *request.waterBrush, request.points, capture.request->doodads, capture.resources.WaterSpecialShapes());
                    const auto& brush = request.brush;
                    if (brush.kind == MapData::TerrainBrushKind::StraightRamp)
                        return MapData::PrepareTerrainStraightRampStroke(*request.source, rules, brush, request.points,
                            capture.request->doodads, capture.resources.WaterSpecialShapes(), {},
                            MapData::TerrainStraightRampAlgorithm::Connected);
                    if (brush.kind == MapData::TerrainBrushKind::CornerRamp)
                        return MapData::PrepareTerrainCornerRampStroke(*request.source, rules, brush, request.points,
                            capture.request->doodads, capture.resources.WaterSpecialShapes());
                    if (!brush.anchor) return Result<MapData::TerrainWaterStrokeCandidate>::Failure("Terrain.Cliff",
                        "TERRAIN_CLIFF_PREVIEW_ANCHOR", "悬崖预览缺少本笔冻结起点。");
                    return MapData::PrepareTerrainCliffStroke(*request.source, rules,
                        {brush.shape, brush.size.value_or(brush.radius + 1), brush.cliffTexture, brush.seed,
                            *brush.anchor, brush.levelDelta}, request.points, capture.request->doodads,
                        capture.resources.WaterSpecialShapes());
                }();
                if (!candidate.Succeeded()) { result->diagnostics = std::move(candidate.diagnostics); return; }
                auto previewContext = shadowContext;
                if (!candidate.value->result.changed.Empty() && previewContext.terrainRelation != WorldShadowTerrainRelation::Unknown)
                    previewContext.terrainRelation = WorldShadowTerrainRelation::TerrainOrPathingEdited;
                *result = RebuildWorldTerrain(candidate.value->terrain, *cache, nullptr, std::nullopt,
                    blightPolicy, representation, previewContext, unlitGround);
            } else {
                auto preview = std::make_shared<MapData::TerrainGridSnapshot>(*request.source);
                auto stroke = MapData::ApplyTerrainStroke(*preview, request.brush, request.points);
                if (!stroke.Succeeded()) { result->diagnostics = std::move(stroke.diagnostics); return; }
                auto previewContext = shadowContext;
                if (!stroke.value->Empty() && previewContext.terrainRelation != WorldShadowTerrainRelation::Unknown)
                    previewContext.terrainRelation = WorldShadowTerrainRelation::TerrainOrPathingEdited;
                *result = RebuildWorldTerrain(*preview, *cache, keepCliffs, std::nullopt, blightPolicy, representation, previewContext, unlitGround);
            }
        } else *result = RebuildWorldTerrain(*request.source, *cache, nullptr, std::nullopt, blightPolicy, representation, shadowContext, unlitGround);
        if (!cliffSession || !result->Succeeded() || !result->value->cliffs || result->value->cliffs == keepCliffs || !cache->reader) return;
        try {
            auto layer = PrepareWorldCliffLayer(result->value->cliffs, [&cache](std::string_view path, std::uint64_t maximum) {
                return cache->reader->ReadAnimationResource(path, maximum);
            }, *cliffSession);
            if (layer.Succeeded()) result->value->cliffLayer = std::move(*layer.value);
            else result->value->cliffLayerDiagnostics = std::move(layer.diagnostics);
        } catch (const std::exception& error) {
            result->value->cliffLayerDiagnostics.push_back({DiagnosticSeverity::Error, "World", "WORLD_CLIFF_LAYER_FAILED", error.what(), std::nullopt});
        }
    });
    worker_ = worker;
    connect(worker, &QThread::finished, this, [this, generation, serial, preview, source, result,
        selectedWaterFrame, cache, waterCapture] {
        worker_ = nullptr;
        if (reloadQueued_) { Refresh(); return; }
        if (generation != generation_ || !page_) return;
        if (serial == terrainRenderSerial_) {
            if (waterCapture && !QtProject::TerrainWaterEditRequestCurrent(project_, *waterCapture->request,
                    StructuralBrushEnforceWaterLimits())) {
                result->value.reset();
                result->diagnostics = Status::Failure("Terrain.Water", "TERRAIN_WATER_PREVIEW_STALE",
                    "水刷预览对应的地图或资源修订已变化，未显示旧结果。").diagnostics;
            }
            if (result->Succeeded() && cache->reader) {
                const auto current = cache->reader->VerifyCurrentSource();
                if (!current.Succeeded()) {
                    result->value.reset();
                    result->diagnostics = current.diagnostics;
                }
            }
            if (!result->Succeeded()) {
                terrainStatus_->setText(selectedWaterFrame
                    ? tr("水面帧未切换：%1").arg(DiagnosticText(result->diagnostics))
                    : tr("地形预览失败：%1").arg(DiagnosticText(result->diagnostics)));
                if (!preview) { resumeBrushAfterRender_ = false; LoseHeldStrokes(); }
            } else if (selectedWaterFrame && !result->value->selectedWater) {
                terrainStatus_->setText(tr("水面帧未切换：渲染结果缺少帧身份"));
            } else if (PresentTerrainRender(*result->value, preview, selectedWaterFrame.has_value(), source)
                && selectedWaterFrame) cache->water = std::move(result->value->selectedWater);
        }
        QueueWarVKGroundRebuild(); // 构建期间预览开关变了时补一次
        UpdateBrushHold();
        StartTerrainRender();
        UpdateWaterFrameControl();
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start(QThread::LowPriority);
}

bool WorldModule::PresentTerrainRender(WorldTerrainLoaded& loaded, bool preview, bool waterFrameOnly,
    std::shared_ptr<const MapData::TerrainGridSnapshot> source) {
    auto& mesh = loaded.mesh;
    const auto ground = viewport_->HasGroundSupport() ? loaded.ground : nullptr;
    const bool layered = cliffsInLayer_ && cliffLayer_ && ground && loaded.cliffLayer;
    if (waterFrameOnly && (!ground || ground->waterTiles.empty())) {
        terrainStatus_->setText(tr("水面帧未切换：当前渲染器没有显示可替换的水面"));
        return false;
    }
    const auto vertexCount = mesh.vertices.size(), triangleCount = mesh.indices.size() / 3;
    if (!viewport_->ReplaceTerrainPresentation(std::move(mesh.vertices), std::move(mesh.indices), loaded.terrain,
            mesh.stride, ground, ++viewportRevision_,
            loaded.cliffs ? std::span<const Render::BakedModelMesh>(loaded.cliffs->meshes) : std::span<const Render::BakedModelMesh>{}, layered)) {
        if (!viewport_->LastGroundFailure().Succeeded()) project_.AddDiagnostics(viewport_->LastGroundFailure().diagnostics);
        terrainStatus_->setText(tr("地形网格更新失败，保留此前视图"));
        if (!preview) { resumeBrushAfterRender_ = false; LoseHeldStrokes(); }
        return false;
    }
    (void)viewport_->SetTerrainWater(ground ? loaded.waterAnimation : nullptr); // 光照方式随地表，须在新地表之后
    terrain_ = loaded.terrain;
    groundUnlitForWarVK_ = ground && loaded.unlitGround;
    waterSurfaceOffset_ = loaded.waterSurfaceOffset; deepWaterLevel_ = loaded.deepWaterLevel;
    flyers_ = loaded.flyers;
    terrainHeightRules_ = loaded.heightRules;
    // 拖动预览与正式提交都把新悬崖层和地面一起显示；地面隐藏的悬崖格不会出现空洞。
    if (layered) cliffLayer_->Show(*loaded.cliffLayer);
    else if (!loaded.cliffLayerDiagnostics.empty()) project_.AddDiagnostics(loaded.cliffLayerDiagnostics);
    if (!preview && !waterFrameOnly) RefreshBuildingSplats();
    if (!preview && !waterFrameOnly && shoreLayer_) shoreLayer_->SetShore(ground ? loaded.shore : nullptr);
    if (!preview && !waterFrameOnly) {
        rawTerrain_ = std::move(source); // 渲染器接收并显示该快照后，才允许下一笔从它拾取。
        cliffs_ = ground ? loaded.cliffs : nullptr;
        if (scene_) {
            const auto baked = cliffs_ ? std::span<const Render::BakedModelMesh>(cliffs_->meshes)
                                       : std::span<const Render::BakedModelMesh>{};
            if (viewport_->HasAnimationScene()) {
                // 悬崖在独立层且新层已显示：单位、装饰物等主场景不变，不重建。
                if (!layered || !cliffLayer_->Showing(cliffs_)) StartModels(generation_);
            } else if (Render::ReplaceBakedMeshes(*scene_, baked)) {
                if (!viewport_->SetModelScene(scene_)) modelStatus_->setText(tr("悬崖模型提交失败"));
            } else StartModels(generation_); // 新贴图未在现有场景中时完整读取一次。
        } else if (cliffs_ && !cliffs_->meshes.empty() && !modelWorker_) StartModels(generation_);
    }
    terrainStatus_->setText(preview ? tr("笔刷预览中，松开后提交") : waterFrameOnly
        ? tr("水面帧已切换（只改变画面，不修改地图）") : tr("地形已更新")
        + (mesh.stride > 1 ? tr(" · 降采样显示不可笔刷") : QString{}));
    ShowSceneFacts(loaded, ground.get(), {});
    ShowTerrainFacts(mesh, vertexCount, triangleCount, ground.get());
    waterFrameVisible_ = ground && !ground->waterOmitted && !ground->waterTiles.empty();
    UpdateStatusIndicators();
    UpdateOverlay();
    RefreshTerrainPalette();
    if (!preview && resumeBrushAfterRender_) {
        const bool current = project_.mapEdits_ && project_.mapEdits_->Terrain() == rawTerrain_;
        resumeBrushAfterRender_ = false;
        if (current && terrainToggle_ && terrainToggle_->isEnabled()) terrainToggle_->setChecked(true);
    }
    if (!preview && !waterFrameOnly && !placementsDirty_ && scene_ && !modelWorker_
        && !(animation_ && animation_->InstancesBusy())) {
        // 单位和物品按地面（或水面）高度显示。通常地形提交后紧跟一次摆放刷新；如果这次没有（摆放数据没变、
        // 或刷新先于新地形完成），而它们脚下的地面或水面确实变了，就补一次，免得留在旧高度。
        if (PlacementsNeedReground(requests_)) {
            if (viewport_->HasAnimationScene()) StartModels(generation_);
            else placementsDirty_ = true;
        }
    }
    if (placementsDirty_) RefreshPlacements();
    if (!preview && !waterFrameOnly) QueueWaterBrushCapture();
    if (!preview && !waterFrameOnly && terrainBlockSelecting_) viewport_->SetTerrainBlockSelection(true);
    return true;
}

bool WorldModule::Reveal(const Shell::NavigationTarget& target) {
    if (target.module != "world") return false;
    if (target.kind == QStringLiteral("placement")) {
        // 物体管理等处的放置引用：文件:序号:创建编号:类型码十六进制。
        const auto parts = target.id.split(QLatin1Char(':'));
        bool indexOk = false, creationOk = false;
        if (parts.size() != 4 || (parts[0] != QStringLiteral("units") && parts[0] != QStringLiteral("doodads"))) return false;
        MapData::PlacementId id;
        id.file = parts[0] == QStringLiteral("units") ? MapData::PlacementFile::Units : MapData::PlacementFile::Doodads;
        id.index = parts[1].toUInt(&indexOk);
        id.creationId = parts[2].toInt(&creationOk);
        const auto rawcode = QByteArray::fromHex(parts[3].toLatin1());
        if (!indexOk || !creationOk || rawcode.isEmpty() || rawcode.toHex() != parts[3].toLatin1()) return false;
        id.rawcode.assign(rawcode.constData(), static_cast<std::size_t>(rawcode.size()));
        (void)Widget();
        return FocusPlacement(id);
    }
    if (!target.kind.isEmpty() && target.kind != "terrain") return false;
    (void)Widget();
    if (const auto at = target.id.split(QLatin1Char(':')); target.kind == "terrain" && at.size() == 2) {
        bool xOk = false, yOk = false; // 地面上的一处：世界坐标 X:Y
        const double x = at[0].toDouble(&xOk), y = at[1].toDouble(&yOk);
        if (xOk && yOk) FlyTo(static_cast<float>(x), static_cast<float>(y), std::nullopt);
    }
    return true;
}

bool WorldModule::FocusPlacement(const MapData::PlacementId& id) {
    const auto document = CurrentDocument(); if (!document) return false;
    const auto found = MapData::FindPlacement(*document, id); if (!found.Succeeded()) return false;
    const std::array<Services::WorldObjectId, 1> selected{id};
    if (!SelectObjects(selected, Services::SelectionMode::Replace)) return false;
    FlyTo(found.value->position[0], found.value->position[1], std::nullopt);
    return true;
}

bool WorldModule::eventFilter(QObject* watched, QEvent* event) {
    if (watched == viewport_ && event->type() == QEvent::KeyPress && waterCommit_
        && static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape) {
        // 核验期间视口不在brushMode；它的普通Esc逻辑不知道这份待提交事务。
        CancelTerrainStroke(); ForgetBrush(); UpdateToolState();
        event->accept(); return true;
    }
    // 笔刷模式下视口不处理删除键；新建区域时用它删掉画错的那一个。
    if (watched == viewport_ && event->type() == QEvent::KeyPress && CurrentTool() == Tool::Region && !regionStroke_)
        if (const auto key = static_cast<QKeyEvent*>(event)->key(); key == Qt::Key_Delete || key == Qt::Key_Backspace) {
            DeleteSelection(); event->accept(); return true;
        }
    // 布局请求由宿主布局先处理（停靠分组已更新），再经过这里同步紧凑标题。
    if (watched == worldDockHost_ && (event->type() == QEvent::LayoutRequest || event->type() == QEvent::Show)) {
        SyncToolDockTitle();
        SyncDockButtons();
    }
    if (watched->objectName() == QStringLiteral("worldToolbar") &&
        (event->type() == QEvent::Resize || event->type() == QEvent::FontChange))
        QTimer::singleShot(0, this, &WorldModule::UpdateToolbarLayout);
    // 离开世界页（最小化等系统隐藏不算）：点选结束，参数保持原值；记下来还没画的笔划放弃，藏着的页面不会再画它们。
    if (watched == page_ && event->type() == QEvent::Hide && !event->spontaneous()) {
        if (MapPicking()) mapPick_->Cancel(QtProject::WorldPickBroker::End::Left, mapPick_->Serial());
        LoseHeldStrokes();
    }
    if (watched == page_ && event->type() == QEvent::Show && needsRefresh_)
        QTimer::singleShot(0, this, [this] { if (page_ && page_->isVisible() && needsRefresh_) Refresh(); });
    else if (watched == page_ && event->type() == QEvent::Show && objectModelsStale_)
        QTimer::singleShot(0, this, [this] { if (page_ && page_->isVisible() && objectModelsStale_) ReloadObjectData(); });
    if (watched == outliner_ && event->type() == QEvent::Show && outlinerDirty_)
        QTimer::singleShot(0, this, [this] {
            // 等 stacked page/dock 完成 Show 后再建目录；多次 Show 只消费最后状态一次。
            if (outliner_ && outliner_->isVisible() && outlinerDirty_) RefreshOutliner();
        });
    else if (watched == outliner_ && event->type() == QEvent::Show && outlinerSelectionStale_)
        QTimer::singleShot(0, this, [this] {
            if (outliner_ && outliner_->isVisible() && outlinerSelectionStale_) SyncOutlinerSelection();
        });
    // 用户开始操作视口时停止正在进行的视角过渡，避免与拖动、缩放争夺相机。
    if (watched == viewport_ && cameraFlight_
        && (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::Wheel)) cameraFlight_->stop();
    return QObject::eventFilter(watched, event);
}

// 视图状态版本 2 起记录所属地图；旧版本（不分地图的整图视角）不再恢复。
constexpr int kViewStateVersion = 2;

void WorldModule::AddPluginDock(QDockWidget* dock, Qt::DockWidgetArea area) {
    if (!dock) return;
    if (!worldDockHost_) { pendingPluginDocks_.emplace_back(dock, area); return; }
    AddDefaultDock(dock, area, false);
    if (worldDockHost_->restoreDockWidget(dock)) return;
    worldDockHost_->addDockWidget(area, dock);
    dock->show();
}

QJsonObject WorldModule::SaveViewState() const {
    if (!viewport_ || shownMap_.isEmpty()) return {};
    auto state = retainedViewState_; // 保留旧 panels 和本模块未知键，不覆盖其他模块设置。
    state["version"] = kViewStateVersion; state["map"] = shownMap_; state["camera"] = viewport_->SaveCamera();
    if (worldDockHost_) state["docks"] = QString::fromLatin1(worldDockHost_->saveState(1).toBase64());
    if (assetBrowser_) state["assetCompact"] = assetBrowser_->Compact();
    return state;
}

void WorldModule::RestoreViewState(const QJsonObject& state) {
    if (state["version"].toInt() != kViewStateVersion) return;
    retainedViewState_ = state;
    bool restored = false;
    if (worldDockHost_ && state["docks"].isString() && state["docks"].toString().size() <= 65536)
        restored = worldDockHost_->restoreState(QByteArray::fromBase64(state["docks"].toString().toLatin1()), 1);
    // 关掉时还飘在外面的面板先放回停靠的位置，仍然关着。
    for (const auto& entry : defaultDocks_)
        if (entry.dock && entry.dock->isHidden() && entry.dock->isFloating()) entry.dock->setFloating(false);
    SyncDockButtons();
    // 只读迁移旧三列宽度；原 panels 键原样保留，新的拖拽位置写入独立 docks 键。
    if (const auto panels = state["panels"].toArray(); !restored && worldDockHost_ && panels.size() == 3
        && panels[0].toInt() > 0 && panels[2].toInt() > 0)
        worldDockHost_->resizeDocks({toolDock_, inspectorDock_}, {panels[0].toInt(), panels[2].toInt()}, Qt::Horizontal);
    if (assetBrowser_ && state["assetCompact"].isBool()) assetBrowser_->SetCompact(state["assetCompact"].toBool());
    const auto camera = state["camera"].toObject();
    const auto map = state["map"].toString();
    if (camera.isEmpty() || map.isEmpty()) return;
    if (viewport_ && viewport_->VertexCount() != 0 && !shownMap_.isEmpty()) {
        if (map == shownMap_) (void)viewport_->RestoreCamera(camera);
        return;
    }
    pendingCamera_ = camera; pendingCameraMap_ = map;
}

} // namespace War3Map::Modules
