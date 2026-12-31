# 工程层（Qt 适配）：当前打开的地图工程、文档与会话、修订与恢复、本机游戏资源图标。
# 不含界面控件；界面模块通过它读写数据。
qt_add_library(War3MapQtProject STATIC
    EditorProject.cpp
    ProjectLuaFolder.cpp ProjectLuaFolder.h
    ProjectObjectCatalog.cpp ProjectObjectCatalog.h ObjectProblems.cpp
    RecentMapsStore.cpp RecentMapsStore.h
    Commands/MapDataCommands.cpp
    Commands/MapDataCommands.h
    Commands/AssetCommands.cpp
    Commands/AssetCommands.h
    PreparedAssetState.cpp PreparedAssetState.h
    Commands/TriggerArgumentCommands.cpp
    Commands/TriggerArgumentCommands.h
    Commands/TriggerStringCommands.cpp
    Commands/TriggerStringCommands.h
    Commands/TriggerCodeCommands.cpp
    Commands/TriggerCodeCommands.h
    Commands/TriggerCommands.cpp
    Commands/TriggerCommands.h
    Commands/TriggerDirectoryCommands.cpp
    Commands/TriggerDirectoryCommands.h
    ProjectSnapshots.cpp
    ProjectDocumentHistory.cpp ProjectDocumentHistory.h
    ProjectRevisions.cpp
    ProjectSourceWatch.cpp MapFileWatch.cpp MapFileWatch.h
    ProjectSourceChecks.cpp
    ProjectSave.cpp
    ProjectSaveJob.cpp ProjectSaveJob.h
    RecoveryBackupCleanup.cpp RecoveryBackupCleanup.h RecoveryPoints.cpp RecoveryPoints.h TemporaryLeftovers.cpp TemporaryLeftovers.h
    LegacyMapBackupCheck.cpp LegacyMapBackupCheck.h
    ProjectOpen.cpp
    ProjectOpen.h
    ProjectFileIO.cpp
    ProjectFileIO.h
    ImportQueue.cpp
    MapRuntimeSettings.cpp
    ProjectOwnedMembers.cpp
    ProjectWarVKSettings.cpp
    ProjectPluginMapSettings.cpp
    ProjectSurfaceMaterials.cpp ProjectSurfaceMaterials.h
    AssetEdits.cpp
    ProjectPluginData.cpp
    ProjectAssetMentions.cpp
    AssetOwnedPayload.cpp AssetOwnedPayload.h
    AssetUsageSearch.cpp AssetUsageSearch.h
    PendingImportPayload.cpp PendingImportPayload.h
    ProjectDiagnostics.cpp
    TriggerWorkspace.cpp
    TriggerMapObjectReferences.cpp
    WorldPickBroker.cpp WorldPickBroker.h
    ProjectStrings.cpp
    ProjectLuaCatalog.cpp ProjectLuaModules.h
    ObjectAppearance.cpp
    ObjectNames.cpp
    ObjectContextProvider.cpp ObjectContextProvider.h
    ObjectPlanCommit.cpp ObjectPlanCommit.h
    ProjectPlacementImport.cpp ProjectPlacementImport.h
    MapCopySave.cpp
    MapSaveRun.cpp
    MapSavePreferences.cpp
    MapScriptRebuild.cpp
    ProjectCodeChecking.cpp
    LuaMapTargetProject.cpp
    ProjectMapData.cpp
    ProjectAuxiliaryEdits.cpp ProjectAuxiliaryEdits.h
    ProjectMapCustomSettings.cpp ProjectMapCustomSettings.h
    ProjectTriggerCodeIdentity.cpp ProjectTriggerCodeIdentity.h
    ProjectRemovalCodeAudit.cpp ProjectRemovalCodeAudit.h
    TerrainWaterEditPreparation.cpp TerrainWaterEditPreparation.h
    TerrainResizeEditPreparation.cpp TerrainResizeEditPreparation.h
    TerrainTextureSlotEditPreparation.cpp TerrainTextureSlotEditPreparation.h
    ProjectChanges.cpp
    ProjectQuerySources.cpp
    ProjectSummary.cpp
    ProjectMinimapPreview.cpp ProjectMinimapPreview.h
    ProjectMinimapMarkers.cpp
    UiLibraryState.cpp
    UiLibraryWatch.cpp
    BundledUiLibrary.cpp BundledUiLibrary.h
    ProjectReferences.cpp
    ProjectDeletionAssessment.cpp
    DeletionReportText.cpp
    DeletionReportText.h
    ProjectValidation.cpp
    ObjectNames.h
    EditorProject.h
    Icons/IconProvider.cpp
    Icons/IconProvider.h)
add_library(War3MapEditor::QtProject ALIAS War3MapQtProject)

target_include_directories(War3MapQtProject PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/Commands")
target_link_libraries(War3MapQtProject
    PUBLIC
        War3MapEditor::Core
        War3MapEditor::ObjectData
        War3MapEditor::Trigger
        War3MapEditor::ScriptBuild
        War3MapEditor::UiLibrary
        War3MapEditor::Services
        War3MapEditor::HLua
        Qt6::Core
        Qt6::Gui)
# 编辑器自带的触发器函数库包（AudastraUI），作者确认后装进数据根；包内容由 cmake/AudastraUiLibraryBundle.cmake 生成。
qt_add_resources(War3MapQtProject "audastra_ui_library"
    PREFIX "/audastra/ui-library"
    BASE "${AUDASTRA_UI_LIBRARY_BUNDLE_DIR}"
    FILES ${AUDASTRA_UI_LIBRARY_BUNDLE_FILES})
target_compile_definitions(War3MapQtProject PRIVATE NOMINMAX UNICODE _UNICODE WIN32_LEAN_AND_MEAN)
target_compile_options(War3MapQtProject PRIVATE /W4 /permissive- /utf-8)
