# WarVK 的 world.lighting 提供者（平台设计 §11.3）：warvk-lighting.dll，装进 plugins/warvk/bin/。
# 计算用编辑器的光照预览代码（Render::WarVKPreview*，静态链接进来），不依赖 Qt。
add_library(warvk-lighting SHARED WarVKLightingProvider.cpp)
target_link_libraries(warvk-lighting PRIVATE War3MapEditor::RenderSupport War3MapEditor::WarVKLighting audastra-json)
target_compile_definitions(warvk-lighting PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(warvk-lighting PRIVATE /W4 /permissive- /utf-8)
set_target_properties(warvk-lighting PROPERTIES OUTPUT_NAME "warvk-lighting")
