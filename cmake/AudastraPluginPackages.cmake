# 官方插件包（P3 设计稿 §9）：WarVK 不再是构建开关，而是程序目录下 plugins/warvk/ 的插件包。
# 编辑器、war3-map-mcp、war3-map-cli 启动时扫描它（Plugins::RegisterInstalledPluginPackages）；包不在就等于不带 WarVK。
# 开发构建里每个程序旁各组装一份；便携包由 tools/dev/package-portable.ps1 -PluginPackages warvk 放进 <包>/plugins/。
set(AUDASTRA_PLUGIN_PACKAGE_SOURCE_DIR "${PROJECT_SOURCE_DIR}/plugins")

# 生成 warvk 的 plugin.json：版本和 editor 范围写本编辑器版本；有 Vulkan 后端目标时声明 renderBackends。
function(_audastra_configure_warvk_manifest output)
    set(WARVK_PACKAGE_VERSION "${PROJECT_VERSION}")
    if(AUDASTRA_VULKAN_RENDER_BACKEND)
        set(WARVK_PACKAGE_RENDER_BACKENDS "\n    \"renderBackends\": [{\"id\": \"vulkan\", \"dll\": \"bin/war3-render-vulkan.dll\", \"abi\": \"War3RenderV2\"}],")
    else()
        set(WARVK_PACKAGE_RENDER_BACKENDS "")
    endif()
    configure_file("${AUDASTRA_PLUGIN_PACKAGE_SOURCE_DIR}/warvk/plugin.json.in" "${output}" @ONLY NEWLINE_STYLE LF)
endfunction()

# 在 target 的输出目录旁组装 plugins/warvk/（构建后步骤）。
function(audastra_add_warvk_plugin_package target)
    set(manifest "${CMAKE_BINARY_DIR}/plugin-packages/warvk/plugin.json")
    _audastra_configure_warvk_manifest("${manifest}")
    set(output_dir "$<TARGET_FILE_DIR:${target}>")
    set(package_dir "${output_dir}/plugins/warvk")
    set(commands
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${package_dir}/skills/warvk"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${manifest}" "${package_dir}/plugin.json"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${AUDASTRA_PLUGIN_PACKAGE_SOURCE_DIR}/warvk/skills/warvk/SKILL.md"
            "${package_dir}/skills/warvk/SKILL.md"
        # 旧构建放在程序旁的 Vulkan 后端已不再加载，删掉，免得误以为还在用它。
        COMMAND "${CMAKE_COMMAND}" -E rm -f "${output_dir}/war3-render-vulkan.dll")
    if(AUDASTRA_VULKAN_RENDER_BACKEND)
        add_dependencies(${target} war3-render-vulkan)
        list(APPEND commands
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${package_dir}/bin"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:war3-render-vulkan>" "${package_dir}/bin")
    else()
        list(APPEND commands COMMAND "${CMAKE_COMMAND}" -E rm -f "${package_dir}/bin/war3-render-vulkan.dll")
    endif()
    add_custom_command(TARGET ${target} POST_BUILD ${commands} VERBATIM)
endfunction()
