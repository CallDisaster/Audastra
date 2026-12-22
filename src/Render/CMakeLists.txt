# 只使用 Windows SDK 的离线编译器；运行时不链接 d3dcompiler。
cmake_host_system_information(RESULT _windows_sdk_root QUERY WINDOWS_REGISTRY
    "HKLM/SOFTWARE/Microsoft/Windows Kits/Installed Roots" VALUE "KitsRoot10" VIEW BOTH)
file(GLOB _fxc_candidates "${_windows_sdk_root}/bin/*/x64/fxc.exe")
list(SORT _fxc_candidates COMPARE NATURAL ORDER DESCENDING)
find_program(WAR3MAPEDITOR_FXC fxc)
if(NOT WAR3MAPEDITOR_FXC AND _fxc_candidates)
    list(GET _fxc_candidates 0 WAR3MAPEDITOR_FXC)
endif()
if(NOT WAR3MAPEDITOR_FXC)
    message(FATAL_ERROR "D3D11 renderer requires Windows SDK fxc (offline HLSL compiler)")
endif()
foreach(stage IN ITEMS VS PS)
    string(TOLOWER "${stage}" _profile)
    add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/Scene${stage}.h"
        COMMAND "${WAR3MAPEDITOR_FXC}" /nologo /WX /O3 /T "${_profile}_5_0" /E "${stage}Main"
            /Fh "${CMAKE_CURRENT_BINARY_DIR}/Scene${stage}.h" /Vn "kScene${stage}"
            "${CMAKE_CURRENT_SOURCE_DIR}/Shaders/Scene.hlsl"
        DEPENDS Shaders/Scene.hlsl VERBATIM)
endforeach()
foreach(_grid_variant IN ITEMS Grid GridWater GridWaterAnimated)
    add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/Terrain${_grid_variant}VS.h"
        COMMAND "${WAR3MAPEDITOR_FXC}" /nologo /WX /O3 /T vs_5_0 /E "VSTerrain${_grid_variant}"
            /Fh "${CMAKE_CURRENT_BINARY_DIR}/Terrain${_grid_variant}VS.h" /Vn "kTerrain${_grid_variant}VS"
            "${CMAKE_CURRENT_SOURCE_DIR}/Shaders/Scene.hlsl"
        DEPENDS Shaders/Scene.hlsl VERBATIM)
endforeach()
foreach(stage IN ITEMS VS PS)
    string(TOLOWER "${stage}" _profile)
    add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/Terrain${stage}.h"
        COMMAND "${WAR3MAPEDITOR_FXC}" /nologo /WX /O3 /T "${_profile}_5_0" /E "${stage}Terrain"
            /Fh "${CMAKE_CURRENT_BINARY_DIR}/Terrain${stage}.h" /Vn "kTerrain${stage}"
            "${CMAKE_CURRENT_SOURCE_DIR}/Shaders/Scene.hlsl"
        DEPENDS Shaders/Scene.hlsl VERBATIM)
endforeach()
foreach(stage IN ITEMS VS PS)
    string(TOLOWER "${stage}" _profile)
    add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/Model${stage}.h"
        COMMAND "${WAR3MAPEDITOR_FXC}" /nologo /WX /O3 /T "${_profile}_5_0" /E "${stage}Model"
            /Fh "${CMAKE_CURRENT_BINARY_DIR}/Model${stage}.h" /Vn "kModel${stage}"
            "${CMAKE_CURRENT_SOURCE_DIR}/Shaders/Scene.hlsl"
        DEPENDS Shaders/Scene.hlsl VERBATIM)
endforeach()
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/TerrainWaterPS.h"
    COMMAND "${WAR3MAPEDITOR_FXC}" /nologo /WX /O3 /T ps_5_0 /E PSTerrainWater
        /Fh "${CMAKE_CURRENT_BINARY_DIR}/TerrainWaterPS.h" /Vn kTerrainWaterPS
        "${CMAKE_CURRENT_SOURCE_DIR}/Shaders/Scene.hlsl"
    DEPENDS Shaders/Scene.hlsl VERBATIM)
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/SkinVS.h"
    COMMAND "${WAR3MAPEDITOR_FXC}" /nologo /WX /O3 /T vs_5_0 /E VSSkinnedModel
        /Fh "${CMAKE_CURRENT_BINARY_DIR}/SkinVS.h" /Vn kSkinVS
        "${CMAKE_CURRENT_SOURCE_DIR}/Shaders/SkinModel.hlsl"
    DEPENDS Shaders/SkinModel.hlsl Shaders/Scene.hlsl VERBATIM)
foreach(stage IN ITEMS VS PS)
    string(TOLOWER "${stage}" _profile)
    add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/Particle${stage}.h"
        COMMAND "${WAR3MAPEDITOR_FXC}" /nologo /WX /O3 /T "${_profile}_5_0" /E "${stage}Particle"
            /Fh "${CMAKE_CURRENT_BINARY_DIR}/Particle${stage}.h" /Vn "kParticle${stage}"
            "${CMAKE_CURRENT_SOURCE_DIR}/Shaders/Particle.hlsl"
        DEPENDS Shaders/Particle.hlsl Shaders/Scene.hlsl VERBATIM)
endforeach()
add_library(war3-render-d3d11 SHARED RenderPlugin.cpp Backend/D3D11/D3D11Scene.cpp
    Backend/D3D11/D3D11ModelLayers.cpp
    Backend/D3D11/D3D11Models.cpp Backend/D3D11/D3D11Skin.cpp Backend/D3D11/D3D11Particles.cpp Backend/D3D11/D3D11EditorVisibility.cpp
    "${CMAKE_CURRENT_BINARY_DIR}/ParticleVS.h" "${CMAKE_CURRENT_BINARY_DIR}/ParticlePS.h"
    "${CMAKE_CURRENT_BINARY_DIR}/SkinVS.h"
    "${CMAKE_CURRENT_BINARY_DIR}/ModelVS.h" "${CMAKE_CURRENT_BINARY_DIR}/ModelPS.h"
    "${CMAKE_CURRENT_BINARY_DIR}/SceneVS.h" "${CMAKE_CURRENT_BINARY_DIR}/ScenePS.h"
    "${CMAKE_CURRENT_BINARY_DIR}/TerrainVS.h" "${CMAKE_CURRENT_BINARY_DIR}/TerrainPS.h")
target_sources(war3-render-d3d11 PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}/TerrainGridVS.h" "${CMAKE_CURRENT_BINARY_DIR}/TerrainGridWaterVS.h"
    "${CMAKE_CURRENT_BINARY_DIR}/TerrainGridWaterAnimatedVS.h" "${CMAKE_CURRENT_BINARY_DIR}/TerrainWaterPS.h")
target_include_directories(war3-render-d3d11 PRIVATE "${PROJECT_SOURCE_DIR}/include" "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_definitions(war3-render-d3d11 PRIVATE WAR3_RENDER_PLUGIN_BUILD NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(war3-render-d3d11 PRIVATE /W4 /permissive- /utf-8)
target_link_libraries(war3-render-d3d11 PRIVATE d3d11 dxgi War3RenderCore::SkinInput)

# CPU 材质目录、解码和空间查询共用 Core；不依赖 Qt 或 GPU 插件。
# 列出本机显卡供“选择显卡”设置使用（只查询 DXGI，不建设备）；设置页与视口共用。
add_library(War3MapRenderAdapters STATIC RenderAdapters.cpp)
add_library(War3MapEditor::RenderAdapters ALIAS War3MapRenderAdapters)
target_link_libraries(War3MapRenderAdapters PUBLIC War3MapEditor::Core dxgi)
target_compile_definitions(War3MapRenderAdapters PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(War3MapRenderAdapters PRIVATE /W4 /permissive- /utf-8)

# WarVK 光照核心（同一作者，按 WarVK 仓库 LICENSE-AUDASTRA.md 使用）：太阳周期与世界光照、级联阴影、接收端 UBO。
# 算术须与 WarVK 逐字一致，只用值安全的浮点设置（/fp:precise，不把乘加收缩成 FMA）。
add_library(War3MapWarVKLighting STATIC WarVKLighting/wlc_sun.cpp WarVKLighting/wlc_csm.cpp WarVKLighting/wlc_receiver.cpp
    WarVKLighting/wlc_caster.cpp WarVKLighting/wlc_point.cpp)
add_library(War3MapEditor::WarVKLighting ALIAS War3MapWarVKLighting)
target_include_directories(War3MapWarVKLighting PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/WarVKLighting")
target_compile_features(War3MapWarVKLighting PUBLIC cxx_std_17)
target_compile_options(War3MapWarVKLighting PRIVATE /W4 /permissive- /utf-8 /fp:precise)

add_library(War3MapRenderSupport STATIC
    TerrainShadowCaster.cpp
    ModelGameLimits.cpp
    MdxDeclaredExtents.cpp
    Tools/FrameMeasurement.cpp
    Animation/AnimationAssets.cpp
    Animation/AnimationAssetSnapshot.cpp
    Animation/AnimationTexturePrefetch.cpp
    Animation/AnimationInstanceDelta.cpp
    Animation/AnimationState.cpp
    Animation/AnimationVisibility.cpp
    Animation/AnimationFrame.cpp
    Animation/AnimationWorkers.cpp
    Animation/AnimationPreviewBudget.cpp
    Animation/PremPreview.cpp
    Animation/AnimationPrem.cpp
    Animation/AnimationParticles.cpp
    Animation/AnimationParticleAssets.cpp
    Animation/AnimationRenderer.cpp
    Animation/ModelSceneLayerRenderer.cpp
    Animation/AnimationCapturePlan.cpp
    Animation/AnimationParticleCoverage.cpp
    Animation/AnimationCaptureWindows.cpp
    Animation/AnimationSourceGuard.cpp
    Assets/TerrainMaterials.cpp
    Assets/TerrainTextureAtlas.cpp
    Assets/TerrainWaterAnimation.cpp
    Scene/TerrainPicking.cpp
    Scene/TerrainInspection.cpp
    Scene/TerrainPreviewMesh.cpp
    Scene/TerrainMaterialPreview.cpp
    Scene/TerrainCliffPreview.cpp
    Scene/TerrainWaterPreview.cpp
    Scene/TerrainGroundMesh.cpp
    Scene/TerrainMinimapCandidate.cpp
    Scene/TerrainMinimapPostprocess.cpp
    Scene/ClassicMinimapCandidate.cpp
    Scene/ClassicMinimapPathing.cpp
    Scene/ClassicMinimapTerrainRules.cpp
    Scene/ClassicMinimapObjectAssets.cpp
    Scene/ClassicMinimapObjectLayer.cpp
    Scene/ClassicMinimapObjectLayerCapture.cpp
    Scene/TerrainMinimapRepresentativeColor.cpp
    Scene/TerrainMinimapAssets.cpp
    Scene/ViewRay.cpp
    Scene/WorldModelScene.cpp
    Scene/SurfaceMaterialTable.cpp
    Scene/SurfaceMaterialImage.cpp
    Scene/OwnedStaticModels.cpp
    Scene/BuildingSplatPreview.cpp
    Scene/BuildingSplatProjection.cpp
    Scene/TerrainCliffs.cpp
    Scene/DayNightLighting.cpp
    Scene/SceneEnvironment.cpp
    Scene/WarVKLightingPreview.cpp
    Scene/ModelPicking.cpp
    Scene/ModelPickingPrecise.cpp
    Scene/ModelSurfaceIndex.cpp
    Scene/ModelStandPose.cpp
    Scene/WalkableSurfaces.cpp
    Scene/EditorOverlay.cpp)
add_library(War3MapEditor::RenderSupport ALIAS War3MapRenderSupport)
target_link_libraries(War3MapRenderSupport PUBLIC War3MapEditor::Core War3MapEditor::ObjectData War3RenderCore::CPU)
# WarVK 光照核心只是本库 Scene/WarVKLightingPreview.cpp 的实现细节，不随本库传给 CLI、MCP 和预览工具；
# 要用 WarVKLightingPreview.h（它带着 wlc 类型）的目标自己显式链接。
target_link_libraries(War3MapRenderSupport PUBLIC War3MapEditor::RenderAdapters PRIVATE War3MapEditor::WarVKLighting)
target_compile_definitions(War3MapRenderSupport PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(War3MapRenderSupport PRIVATE /W4 /permissive- /utf-8)

# UI、CLI 和 MCP 共用的粒子 CPU 库；插件只编译独立输入检查器。
add_subdirectory(Particles)
target_link_libraries(War3MapRenderSupport PUBLIC forge-particle-preview)
target_sources(war3-render-d3d11 PRIVATE Particles/ParticleInput.cpp)

# 同源故障注入只存在于验证 DLL；不增加生产插件 ABI，也不部署此目标。
get_target_property(_render_test_sources war3-render-d3d11 SOURCES)
add_library(war3-render-d3d11-test SHARED ${_render_test_sources})
target_include_directories(war3-render-d3d11-test PRIVATE "${PROJECT_SOURCE_DIR}/include" "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_definitions(war3-render-d3d11-test PRIVATE WAR3_RENDER_PLUGIN_BUILD WAR3_RENDER_TEST_FAULTS NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(war3-render-d3d11-test PRIVATE /W4 /permissive- /utf-8)
target_link_libraries(war3-render-d3d11-test PRIVATE d3d11 dxgi War3RenderCore::SkinInput)

# 无窗口模型预览：复用同一 CPU 场景与 D3D11 完成帧回执，供人工和 Agent 审查。
add_executable(war3-model-preview Tools/ModelPreviewFrame.cpp)
target_link_libraries(war3-model-preview PRIVATE War3MapEditor::RenderSupport)
target_compile_definitions(war3-model-preview PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
target_compile_options(war3-model-preview PRIVATE /W4 /permissive- /utf-8)
add_dependencies(war3-model-preview war3-render-d3d11)
add_custom_command(TARGET war3-model-preview POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:war3-render-d3d11>" "$<TARGET_FILE_DIR:war3-model-preview>"
    VERBATIM)

# 后台地形预览：绑定源图/W3E 修订及显式相机，发布实际完成帧。
add_executable(war3-terrain-preview Tools/TerrainPreviewFrame.cpp)
target_link_libraries(war3-terrain-preview PRIVATE War3MapEditor::RenderSupport)
target_compile_definitions(war3-terrain-preview PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
target_compile_options(war3-terrain-preview PRIVATE /W4 /permissive- /utf-8)
add_dependencies(war3-terrain-preview war3-render-d3d11)
add_custom_command(TARGET war3-terrain-preview POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:war3-render-d3d11>" "$<TARGET_FILE_DIR:war3-terrain-preview>"
    VERBATIM)

# 只读真实模型兼容性扫描器；不进入 CTest，不接世界动画。
add_subdirectory(Tools/MdxScan)

# 同进程多实例/多帧动画验收；不触碰旧 ModelPreviewFrame 的命令约定。
add_executable(war3-model-animation "${PROJECT_SOURCE_DIR}/src/Cli/ModelAnimationCommand.cpp")
target_link_libraries(war3-model-animation PRIVATE War3MapEditor::RenderSupport)
target_compile_definitions(war3-model-animation PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
target_compile_options(war3-model-animation PRIVATE /W4 /WX /permissive- /utf-8)
add_dependencies(war3-model-animation war3-render-d3d11)
add_custom_command(TARGET war3-model-animation POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:war3-render-d3d11>" "$<TARGET_FILE_DIR:war3-model-animation>" VERBATIM)

# Vulkan 后端插件（地形、模型、蒙皮、粒子、附加层与离屏捕获）。
# 与 war3-render-d3d11 同一份 RenderPlugin.cpp，按 WAR3_RENDER_BACKEND_VULKAN 连 VulkanScene。
# 运行时从系统目录加载 vulkan-1.dll，DLL 不静态依赖 Vulkan；SDK 只提供头文件和 dxc。
# V0 权宜：与后端无关的 Mesh/Environment 等辅助函数仍定义在 D3D11 源文件里，这里一起编入，V2 再拆到中立文件。
if(AUDASTRA_VULKAN_RENDER_BACKEND)
    set(_spv_flags -spirv -fspv-target-env=vulkan1.3 -fvk-use-dx-layout
        -fvk-b-shift 0 0 -fvk-t-shift 16 0 -fvk-s-shift 32 0 -fvk-u-shift 48 0 -O3 -WX)
    set(_spv_headers)
    foreach(_spv_entry IN ITEMS VSMain PSMain VSTerrain VSTerrainGrid VSTerrainGridWater PSTerrain
            VSModel PSModel VSSkinnedModel VSParticle PSParticle VSTerrainGridUnlit VSTerrainUnlit
            VSTerrainGridWaterAnimated PSTerrainWater)
        set(_spv_source Shaders/Scene.hlsl)
        if(_spv_entry STREQUAL "VSSkinnedModel")
            set(_spv_source Shaders/SkinModel.hlsl)
        elseif(_spv_entry MATCHES "Particle$")
            set(_spv_source Shaders/Particle.hlsl)
        endif()
        set(_spv_profile ps_6_0)
        set(_spv_stage_flags)
        if(_spv_entry MATCHES "^VS")
            set(_spv_profile vs_6_0)
            # 顶点阶段翻转 Y：帧缓冲坐标与 D3D11 一致，三角形朝向和屏幕导数都不变。
            set(_spv_stage_flags -fvk-invert-y)
        endif()
        set(_spv_header "${CMAKE_CURRENT_BINARY_DIR}/Spv${_spv_entry}.h")
        add_custom_command(OUTPUT "${_spv_header}"
            COMMAND "${WAR3MAPEDITOR_DXC_EXECUTABLE}" ${_spv_flags} ${_spv_stage_flags} -T ${_spv_profile} -E ${_spv_entry}
                -Fh "${_spv_header}" -Vn "kSpv${_spv_entry}" "${CMAKE_CURRENT_SOURCE_DIR}/${_spv_source}"
            DEPENDS Shaders/Scene.hlsl ${_spv_source} VERBATIM)
        list(APPEND _spv_headers "${_spv_header}")
    endforeach()
    # 太阳阴影投射物：画进负高度视口的阴影图（第 0 行是 NDC y = +1，接收端按此取样），不翻转 Y。
    foreach(_spv_entry IN ITEMS VSShadowTerrainGrid VSShadowModel VSShadowSkinnedModel)
        set(_spv_header "${CMAKE_CURRENT_BINARY_DIR}/Spv${_spv_entry}.h")
        add_custom_command(OUTPUT "${_spv_header}"
            COMMAND "${WAR3MAPEDITOR_DXC_EXECUTABLE}" ${_spv_flags} -T vs_6_0 -E ${_spv_entry}
                -Fh "${_spv_header}" -Vn "kSpv${_spv_entry}" "${CMAKE_CURRENT_SOURCE_DIR}/Shaders/ShadowCaster.hlsl"
            DEPENDS Shaders/ShadowCaster.hlsl Shaders/SkinModel.hlsl Shaders/Scene.hlsl
                WarVKLighting/shaders/wlc_shadow_caster_interface.h VERBATIM)
        list(APPEND _spv_headers "${_spv_header}")
    endforeach()
    # WarVK 光照核心的 GLSL（接收端只有太阳 / 太阳加点光、全屏三角形、Alpha 投射物、点光立方图投射物）：
    # 与 WarVK 同用 glslangValidator --target-env vulkan1.3。生成的 SPIR-V 与 WarVK 逐字节比对时用的是 glslang 16.0.0；
    # 换了版本只提醒（照常编译），换版本后要重新逐字节比对。
    execute_process(COMMAND "${WAR3MAPEDITOR_GLSLANG_EXECUTABLE}" --version
        OUTPUT_VARIABLE _wlc_glslang_version ERROR_QUIET RESULT_VARIABLE _wlc_glslang_result)
    if(NOT _wlc_glslang_result EQUAL 0 OR NOT _wlc_glslang_version MATCHES "Glslang Version: [0-9]+:16\\.0\\.0")
        string(REGEX MATCH "Glslang Version: [^\n]*" _wlc_glslang_line "${_wlc_glslang_version}")
        message(WARNING "WarVK 光照着色器按 glslang 16.0.0 与 WarVK 逐字节比对过，这里是“${_wlc_glslang_line}”："
            "照常编译，但换版本后须重新比对 SPIR-V")
    endif()
    file(GLOB _wlc_shader_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/WarVKLighting/shaders/*")
    foreach(_wlc_shader IN ITEMS wlc_sun_receiver.frag wlc_receiver.frag wlc_fullscreen.vert wlc_shadow_caster.frag
            wlc_shadow_caster_point.frag)
        string(REPLACE "." "_" _wlc_name "${_wlc_shader}")
        set(_spv_header "${CMAKE_CURRENT_BINARY_DIR}/Spv_${_wlc_name}.h")
        add_custom_command(OUTPUT "${_spv_header}"
            COMMAND "${WAR3MAPEDITOR_GLSLANG_EXECUTABLE}" --target-env vulkan1.3 --vn "kSpv_${_wlc_name}"
                -o "${_spv_header}" "${CMAKE_CURRENT_SOURCE_DIR}/WarVKLighting/shaders/${_wlc_shader}"
            DEPENDS ${_wlc_shader_sources} VERBATIM)
        list(APPEND _spv_headers "${_spv_header}")
    endforeach()
    get_target_property(_vulkan_plugin_sources war3-render-d3d11 SOURCES)
    add_library(war3-render-vulkan SHARED ${_vulkan_plugin_sources}
        Backend/Vulkan/VulkanFunctions.cpp Backend/Vulkan/VulkanSharedInstance.cpp Backend/Vulkan/VulkanScene.cpp
        Backend/Vulkan/VulkanModels.cpp Backend/Vulkan/VulkanSkin.cpp Backend/Vulkan/VulkanParticles.cpp
        Backend/Vulkan/VulkanModelLayers.cpp Backend/Vulkan/VulkanSwapchain.cpp
        Backend/Vulkan/VulkanTerrain.cpp Backend/Vulkan/VulkanDraw.cpp Backend/Vulkan/VulkanSunShadows.cpp
        Backend/Vulkan/VulkanModelShadows.cpp Backend/Vulkan/VulkanPointLights.cpp ${_spv_headers})
    target_include_directories(war3-render-vulkan PRIVATE "${PROJECT_SOURCE_DIR}/include" "${CMAKE_CURRENT_BINARY_DIR}"
        ${Vulkan_INCLUDE_DIRS})
    target_compile_definitions(war3-render-vulkan PRIVATE WAR3_RENDER_PLUGIN_BUILD WAR3_RENDER_BACKEND_VULKAN
        NOMINMAX WIN32_LEAN_AND_MEAN)
    target_compile_options(war3-render-vulkan PRIVATE /W4 /permissive- /utf-8)
    target_link_libraries(war3-render-vulkan PRIVATE d3d11 dxgi War3RenderCore::SkinInput War3MapEditor::WarVKLighting)
elseif(Vulkan_FOUND)
    message(STATUS "Vulkan render plugin skipped: needs dxc and glslangValidator in the Vulkan SDK Bin")
endif()
