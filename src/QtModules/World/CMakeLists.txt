qt_add_library(War3MapQtModuleWorld STATIC WorldModule.cpp WorldModule.h WorldModuleEditing.cpp WorldViewport.cpp WorldViewport.h WorldViewportCameraFrame.cpp WorldViewportPicking.cpp WorldViewportInternals.h RenderPluginFailure.h
    WorldMinimapPreview.cpp WorldMinimapPreview.h
    WorldMinimapMarkerDialog.cpp WorldMinimapMarkerDialog.h
    WorldTerrainAssets.cpp WorldTerrainAssets.h WorldTerrainBuild.cpp WorldTerrainBuild.h WorldEnvironment.h WorldPlacementModels.cpp
    WorldScatterBrush.cpp WorldScatterBrush.h WorldPlacementModels.h WorldGroundObjects.cpp WorldGroundObjects.h
    WorldNavigation.cpp WorldNavigationBookmark.h
    WorldAuxiliaryEditing.cpp WorldAuxiliaryDialog.cpp WorldAuxiliaryDialog.h WorldRegionTool.cpp WorldEditShapes.h WorldDocks.cpp
    WorldStartLocations.cpp WorldStartLocations.h
    WorldPanels.cpp WorldToolbarLayout.cpp WorldPanelWidgets.cpp WorldPanelWidgets.h WorldTerrainPanel.cpp WorldTerrainBounds.cpp WorldTerrainResize.cpp WorldTerrainBlockTools.cpp WorldTerrainHeightfield.cpp WorldPlacementImport.cpp WorldPathingBrush.cpp WorldInspector.cpp WorldSurfaceMaterialPanel.cpp WorldSurfaceMaterialPanel.h WorldSurfaceMaterialDetails.cpp WorldSurfaceMaterialPanelShared.h
    WorldPointLightPanel.cpp WorldPointLightPanel.h WorldPointLights.cpp WorldWarVKLighting.cpp WorldLightingProvider.cpp WorldLightingProvider.h
    WorldModelPreview.cpp WorldModelPreview.h
    WorldAnimationPlayer.cpp WorldAnimationPlayer.h WorldNearbyModels.cpp WorldNearbyModels.h WorldPlaybackClock.h WorldAnimationInstances.cpp WorldViewportAnimation.cpp WorldModuleAnimation.cpp WorldModuleInstances.cpp
    WorldAnimationDiagnostics.cpp WorldAnimationDiagnostics.h WorldInstanceTiming.h WorldAnimationPrefetch.cpp
    WorldSelectionPresentation.cpp WorldSelectionPresentation.h WorldSelectionPresenter.cpp WorldSelectionPresenter.h
    WorldBuildingSplatPresenter.cpp WorldBuildingSplatPresenter.h
    WorldModelBugPlaceholderPresenter.cpp WorldModelBugPlaceholderPresenter.h
    WorldGeosetLimitMarks.cpp WorldGeosetLimitMarks.h
    WorldCliffLayer.cpp WorldCliffLayer.h
    WorldSkyLayer.cpp WorldSkyLayer.h
    WorldShoreLayer.cpp WorldShoreLayer.h
    WorldPremPresenter.cpp WorldPremPresenter.h
    WorldPathingHelperPresenter.cpp WorldPathingHelperPresenter.h
    WorldEditorHelperArt.cpp WorldEditorHelperArt.h
    WorldPathingSlabLayer.cpp WorldPathingSlabLayer.h
    WorldPlacementPreview.cpp WorldPlacementPreview.h
    WorldPlacementLookPanel.cpp WorldPlacementLookPanel.h
    WorldPlacementPending.cpp WorldPlacementPending.h
    WorldOutlinerModel.cpp WorldOutlinerModel.h WorldSelectionAdapter.cpp WorldMapPick.cpp
    WorldSelectionProperties.cpp WorldSelectionProperties.h
    WorldAssetBrowser.cpp WorldAssetBrowser.h WorldThumbnailCache.cpp WorldThumbnailCache.h
    WorldViewportEditorState.cpp WorldViewportVisibility.cpp
    WorldViewportMeasurement.cpp WorldFrameRecorder.cpp WorldFrameRecorder.h
    WorldScreenshotEncoder.cpp WorldScreenshotEncoder.h
    WorldViewportToolService.cpp WorldViewportToolService.h
    WorldRenderAdapter.cpp WorldRenderAdapter.h)
add_library(War3MapEditor::QtModuleWorld ALIAS War3MapQtModuleWorld)
target_include_directories(War3MapQtModuleWorld PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
# 摆放面板复用物编的物体目录控件与条目（同一选择器，不另写一套）。
# 点光面板复用地图设置 WarVK 页的点光表（同一张表，不另写一套）。
target_link_libraries(War3MapQtModuleWorld PUBLIC War3MapEditor::QtProject War3MapEditor::QtShell War3MapEditor::QtModuleObjects
    War3MapEditor::QtModuleMapSettings War3MapEditor::RenderSupport Qt6::Widgets)
# WorldModule.h 包含 WarVKLightingPreview.h（带 wlc 类型），所以对包含本模块头文件的目标公开。
target_link_libraries(War3MapQtModuleWorld PUBLIC War3MapEditor::WarVKLighting)
target_compile_definitions(War3MapQtModuleWorld PRIVATE NOMINMAX UNICODE _UNICODE WIN32_LEAN_AND_MEAN)
target_compile_options(War3MapQtModuleWorld PRIVATE /W4 /permissive- /utf-8)
