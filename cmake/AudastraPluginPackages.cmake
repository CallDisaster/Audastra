# 官方插件包（P3 设计稿 §9）：WarVK 不再是构建开关，而是程序目录下 plugins/warvk/ 的插件包。
# 编辑器、war3-map-mcp、war3-map-cli 启动时扫描它（Plugins::RegisterInstalledPluginPackages）；包不在就等于不带 WarVK。
# 开发构建里在每个程序的输出目录旁各组装一份；便携包由 tools/dev/package-portable.ps1 -PluginPackages warvk 放进 <包>/plugins/。
set(AUDASTRA_PLUGIN_PACKAGE_SOURCE_DIR "${PROJECT_SOURCE_DIR}/plugins")

# 生成 warvk 的 plugin.json：版本和 editor 范围写本编辑器版本；有 Vulkan 后端时声明 renderBackends。
function(_audastra_configure_warvk_manifest output)
    set(WARVK_PACKAGE_VERSION "${PROJECT_VERSION}")
    if(AUDASTRA_VULKAN_RENDER_BACKEND)
        set(WARVK_PACKAGE_RENDER_BACKENDS "\n    \"renderBackends\": [{\"id\": \"vulkan\", \"dll\": \"bin/war3-render-vulkan.dll\", \"abi\": \"War3RenderV2\"}],")
    else()
        set(WARVK_PACKAGE_RENDER_BACKENDS "")
    endif()
    configure_file("${AUDASTRA_PLUGIN_PACKAGE_SOURCE_DIR}/warvk/plugin.json.in" "${output}" @ONLY NEWLINE_STYLE LF)
endfunction()

# audastra_add_warvk_plugin_package(<程序目标>...)：一个目标 audastra-warvk-package 依次在各程序的输出目录旁组装
# plugins/warvk/（几个程序同目录时也不会并行写同一份文件），各程序依赖它，单独编某个程序时包也会组装。
# 目录用 TARGET_FILE_DIR（CMP0112：不隐含对程序的依赖，所以没有环）。
function(audastra_add_warvk_plugin_package)
    set(manifest "${CMAKE_BINARY_DIR}/plugin-packages/warvk/plugin.json")
    # 原生 Agent 工具的描述（R4 第 3 项）：名单写死，和 plugin.json.in 的 nativeTools 一致，增删工具两处一起改。
    set(warvk_tools)
    foreach(tool IN ITEMS map_test_prepare_warvk_link map_warvk_get map_warvk_set map_warvk_far_doodad_set
            world_surface_material_list world_surface_material_get world_surface_material_set world_surface_material_remove
            world_surface_material_validate world_surface_material_detail_list world_surface_material_detail_set
            world_surface_material_detail_remove)
        list(APPEND warvk_tools "${AUDASTRA_PLUGIN_PACKAGE_SOURCE_DIR}/warvk/tools/${tool}.json")
    endforeach()
    # 包里的 Lua（R5：地图设置 → 命令和受管初始化段）。名单写死，增删文件这里一起改。
    set(warvk_lua_main "${AUDASTRA_PLUGIN_PACKAGE_SOURCE_DIR}/warvk/lua/main.lua")
    set(warvk_lua_modules "${AUDASTRA_PLUGIN_PACKAGE_SOURCE_DIR}/warvk/lua/warvk/commands.lua"
        "${AUDASTRA_PLUGIN_PACKAGE_SOURCE_DIR}/warvk/lua/warvk/section.lua")
    _audastra_configure_warvk_manifest("${manifest}")
    set(programs)
    set(commands)
    foreach(program IN LISTS ARGN)
        if(NOT TARGET ${program})
            continue()
        endif()
        list(APPEND programs ${program})
        set(output_dir "$<TARGET_FILE_DIR:${program}>")
        set(package_dir "${output_dir}/plugins/warvk")
        list(APPEND commands
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${package_dir}/skills/warvk"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${manifest}" "${package_dir}/plugin.json"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${AUDASTRA_PLUGIN_PACKAGE_SOURCE_DIR}/warvk/skills/warvk/SKILL.md"
                "${package_dir}/skills/warvk/SKILL.md"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${AUDASTRA_PLUGIN_PACKAGE_SOURCE_DIR}/warvk/map-settings.json"
                "${package_dir}/map-settings.json"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${package_dir}/tools"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${warvk_tools} "${package_dir}/tools"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${package_dir}/lua/warvk"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${warvk_lua_main}" "${package_dir}/lua"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${warvk_lua_modules} "${package_dir}/lua/warvk"
            # world.lighting 提供者（清单 lightingProviders）。
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${package_dir}/bin"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:warvk-lighting>" "${package_dir}/bin"
            # 旧构建放在程序旁的 Vulkan 后端已不再加载，删掉，免得误以为还在用它。
            COMMAND "${CMAKE_COMMAND}" -E rm -f "${output_dir}/war3-render-vulkan.dll")
        if(AUDASTRA_VULKAN_RENDER_BACKEND)
            list(APPEND commands
                COMMAND "${CMAKE_COMMAND}" -E make_directory "${package_dir}/bin"
                COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:war3-render-vulkan>" "${package_dir}/bin")
        else()
            list(APPEND commands COMMAND "${CMAKE_COMMAND}" -E rm -f "${package_dir}/bin/war3-render-vulkan.dll")
        endif()
    endforeach()
    if(NOT programs)
        return()
    endif()
    add_custom_target(audastra-warvk-package ALL ${commands}
        DEPENDS "${manifest}" "${AUDASTRA_PLUGIN_PACKAGE_SOURCE_DIR}/warvk/skills/warvk/SKILL.md"
            "${AUDASTRA_PLUGIN_PACKAGE_SOURCE_DIR}/warvk/map-settings.json" ${warvk_tools} "${warvk_lua_main}" ${warvk_lua_modules}
        COMMENT "Assembling plugins/warvk next to ${programs}" VERBATIM)
    add_dependencies(audastra-warvk-package warvk-lighting)
    if(AUDASTRA_VULKAN_RENDER_BACKEND)
        add_dependencies(audastra-warvk-package war3-render-vulkan)
    endif()
    foreach(program IN LISTS programs)
        add_dependencies(${program} audastra-warvk-package)
    endforeach()
endfunction()
