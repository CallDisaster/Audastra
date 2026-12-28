# 服务层：跨模块的只读查询（工程级引用索引等）。只依赖 Core / 格式库，不依赖 Qt。
add_library(War3MapServices STATIC
    LuaFolder.cpp
    LuaFolderLink.cpp
    LuaFolderSave.cpp
    LuaObjectSnapshot.cpp
    LuaObjectTest.cpp
    MinimapPreview.cpp
    CurrentMinimapPreview.cpp
    TriggerCodeIdentityEditing.cpp
    TriggerCodeIdentityJson.cpp
    MapEditCodeIdentity.cpp
    ArchiveExpand.cpp
    ArchiveMemberEdit.cpp
    ImportListSave.cpp
    CampaignService.cpp
    CampaignSourceCapture.cpp
    ObjectCatalogSources.cpp
    CommandRegistry.cpp
    ToolTitles.cpp
    ProjectSearch.cpp
    RecycleBin.cpp
    SkinObjectSync.cpp
    TriggerReplace.cpp
    NameResolution.cpp
    TriggerStringEditing.cpp
    ProjectChanges.cpp
    WorldSelection.cpp
    WorldInstanceRegistry.cpp
    BuildingSplatService.cpp
    WorldModelBugPlaceholderService.cpp
    PlacementPresentationService.cpp
    PlacementCreation.cpp
    PlacementImport.cpp
    PlacementImportBounds.cpp
    DoodadScatter.cpp
    ObjectCommandSources.cpp
    ProjectReferenceIndex.cpp
    TriggerUsageWalker.h
    ResourcePathMatch.cpp
    ResourceUsages.cpp
    AuxiliaryEditing.cpp
    AuxiliaryScriptSymbols.cpp
    MapCustomSettingsEditing.cpp
    MapCustomSettingsReferences.cpp
    MapCustomSettingsJson.cpp
    MapCustomSettingsSources.cpp
    MapCustomSettingsQuery.cpp
    AuxiliaryTransaction.cpp
    ObjectDeletionAssessment.cpp
    ComputedObjectIds.cpp
    ObjectCommands.cpp
    ObjectFieldText.cpp
    ObjectResourceQuery.cpp
    ObjectResourceCatalog.cpp
    ObjectResourceFiles.cpp
    ObjectResourceInfo.cpp
    ObjectResourceDirectory.cpp
    ObjectTransactionSnapshot.cpp
    ObjectTransactionSaveGuards.cpp
    MapSaveService.cpp
    ScriptBuildEvidence.cpp
    SaveParticipantRegistry.cpp
    PluginSaveValidators.cpp
    MapRuntimePackage.cpp
    MapRuntimeCompatibility.cpp
    MapRuntimePreparation.cpp
    MapRuntimeSave.cpp
    MapSaveScriptPreservation.cpp
    ScriptSectionCacheSave.cpp
    LuaTestReloadController.cpp
    MapCreateService.cpp
    ScriptSavePreparation.cpp
    CodeCheck.cpp
    CodeCheckProject.cpp
    CodeCheckProjectLua.cpp
    LuaRuntimeCatalog.cpp
    MapScriptTargetSelection.cpp
    LuaMapTargetConfiguration.cpp
    LuaMapSaveTarget.cpp
    MapEditSaveService.cpp
    MapEditSaveValidation.cpp
    TerrainTextureSlotCommand.cpp
    TerrainTextureSlotEditService.cpp
    MapDataQuery.cpp
    ImportInventoryQuery.cpp
    MapObjectReferenceCapture.cpp
    MapObjectReferenceSources.cpp
    MapObjectPick.cpp
    ScriptMigrationPreflight.cpp
    LuaTestEval.cpp
    MapTestScenario.cpp
    TestTriggerCopy.cpp
    LuaTriggerCandidate.cpp
    LuaSourceQueries.cpp
    LuaCandidateProfile.cpp
    TerrainBlightSaveService.cpp
    TerrainMinimapSave.cpp
    TerrainMinimapMarkers.cpp
    MinimapMarkerEdits.cpp
    TerrainMinimapMarkersSave.cpp
    TerrainShadowCasterResources.cpp
    TerrainShadowReceiverResources.cpp
    TerrainShadowBake.cpp
    TerrainMinimapSaveAutomatic.cpp
    TerrainMinimapSaveFallback.cpp
    TerrainPathingRestrictionCandidate.cpp
    TerrainPathingSave.cpp
    TerrainRealtimePathing.cpp
    TerrainRealtimeWorker.cpp
    TerrainRealtimeInternal.h
    TerrainHistoryRestore.cpp
    TerrainHistorySave.cpp
    TerrainReplayInternal.h
    TerrainPathingFinalInputs.cpp
    TerrainEditService.cpp
    TerrainBoundsEditService.cpp
    TerrainResizeEditService.cpp
    TerrainResizeResources.cpp
    TerrainSessionResources.cpp
    SurfaceMaterialTableDocument.cpp
    SurfaceMaterialValidation.cpp)
add_library(War3MapEditor::Services ALIAS War3MapServices)
target_link_libraries(War3MapServices PUBLIC War3MapEditor::Core War3MapEditor::ObjectData War3MapTrigger War3MapEditor::UiLibrary War3MapEditor::ScriptBuild War3MapEditor::Plugins)
target_link_libraries(War3MapServices PRIVATE audastra-json)
target_link_libraries(War3MapServices PUBLIC War3MapEditor::RenderSupport)
target_link_libraries(War3MapServices PUBLIC War3MapEditor::Lua)
target_link_libraries(War3MapServices PUBLIC War3MapEditor::RuntimeLuaApi)
target_compile_definitions(War3MapServices PRIVATE NOMINMAX UNICODE _UNICODE WIN32_LEAN_AND_MEAN)
file(SHA256 "${AUDASTRA_UI_LIBRARY_BUNDLE_DIR}/AudastraUI/jass/AudastraUI.j" AUDASTRA_BUNDLED_RUNTIME_CLIENT_SHA256)
configure_file(MapRuntimeBuildIdentity.h.in "${CMAKE_CURRENT_BINARY_DIR}/MapRuntimeBuildIdentity.h" @ONLY)
target_include_directories(War3MapServices PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
if(MSVC)
    target_compile_options(War3MapServices PRIVATE /W4 /permissive- /utf-8)
endif()

# 地图体积分析：只读取已拥有的会话元数据，不引入 Qt、保存或资源正文读取。
add_library(War3MapMapSizeAnalysis STATIC MapSizeAnalysis.cpp)
add_library(War3MapEditor::MapSizeAnalysis ALIAS War3MapMapSizeAnalysis)
target_link_libraries(War3MapMapSizeAnalysis PUBLIC War3MapEditor::Core War3MapEditor::ObjectData)
target_compile_definitions(War3MapMapSizeAnalysis PRIVATE NOMINMAX UNICODE _UNICODE WIN32_LEAN_AND_MEAN)
if(MSVC)
    target_compile_options(War3MapMapSizeAnalysis PRIVATE /W4 /permissive- /utf-8)
endif()
