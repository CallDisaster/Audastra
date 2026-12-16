# 受限 Lua 的公共部分（分配器、钩子、安全库）：模板宿主和插件宿主共用。Lua 运行库是 ScriptBuild 里核验过的
# audastra-lua53-sandbox（按 C++ 编译），头文件随 PUBLIC 链接传给宿主。

# 插件状态的 string 库：从核验过的 Lua 5.3.6 lstrlib.c 在构建目录生成一份，只多两行计步调用
# （模式匹配每一步、明文查找之前），C 里的匹配也算进插件预算。源码不进仓库；上游文件变了就停在这里。
set(aud_lstrlib "${AUD_LUA53_SOURCE_DIR}/lstrlib.c")
file(READ "${PROJECT_SOURCE_DIR}/third_party/lua53/RUNTIME_SOURCE_MANIFEST.json" aud_runtime_manifest)
string(JSON aud_runtime_count LENGTH "${aud_runtime_manifest}" files)
math(EXPR aud_runtime_last "${aud_runtime_count} - 1")
set(aud_lstrlib_expected "")
foreach(index RANGE ${aud_runtime_last})
    string(JSON aud_path GET "${aud_runtime_manifest}" files ${index} path)
    if(aud_path STREQUAL "lstrlib.c")
        string(JSON aud_lstrlib_expected GET "${aud_runtime_manifest}" files ${index} sha256)
    endif()
endforeach()
file(SHA256 "${aud_lstrlib}" aud_lstrlib_actual)
if(NOT aud_lstrlib_expected OR NOT aud_lstrlib_actual STREQUAL aud_lstrlib_expected)
    message(FATAL_ERROR "Lua 5.3.6 lstrlib.c is missing from the runtime manifest or its SHA256 does not match.")
endif()
file(READ "${aud_lstrlib}" aud_lstrlib_text)
set(aud_match_old "  init: /* using goto's to optimize tail recursion */\n  if (p != ms->p_end) {")
set(aud_match_new "  init: /* using goto's to optimize tail recursion */\n  audastra_match_step(ms->L);\n  if (p != ms->p_end) {")
set(aud_plain_old "    /* do a plain search */\n    const char *s2 = lmemfind(")
# %b 的配对扫描在 matchbalance 自己的循环里走到串尾，不经过 match 的 init；每走一个字符也计一步。
set(aud_balance_old "    while (++s < ms->src_end) {\n      if (*s == e) {")
set(aud_balance_new "    while (++s < ms->src_end) {\n      audastra_match_step(ms->L);\n      if (*s == e) {")
set(aud_plain_new "    /* do a plain search */\n    audastra_plain_find_step(L, ls - (size_t)init + 1, lp);\n    const char *s2 = lmemfind(")
foreach(aud_old IN ITEMS aud_match_old aud_plain_old aud_balance_old)
    string(FIND "${aud_lstrlib_text}" "${${aud_old}}" aud_at)
    if(aud_at EQUAL -1)
        message(FATAL_ERROR "Lua lstrlib.c no longer contains the expected text for the budgeted string library.")
    endif()
endforeach()
string(REPLACE "${aud_match_old}" "${aud_match_new}" aud_lstrlib_text "${aud_lstrlib_text}")
string(REPLACE "${aud_plain_old}" "${aud_plain_new}" aud_lstrlib_text "${aud_lstrlib_text}")
string(REPLACE "${aud_balance_old}" "${aud_balance_new}" aud_lstrlib_text "${aud_lstrlib_text}")
set(aud_budgeted_lstrlib "${CMAKE_CURRENT_BINARY_DIR}/generated/lstrlib_budgeted.c")
file(CONFIGURE OUTPUT "${aud_budgeted_lstrlib}" CONTENT
"/* Generated from the verified Lua 5.3.6 lstrlib.c by src/LuaSandbox/CMakeLists.txt; do not edit. */
#include <stddef.h>
#define luaopen_string audastra_luaopen_string_budgeted
struct lua_State;
void audastra_match_step(struct lua_State* L);
void audastra_plain_find_step(struct lua_State* L, size_t subject, size_t pattern);
@aud_lstrlib_text@" @ONLY)
set_source_files_properties("${aud_budgeted_lstrlib}" PROPERTIES LANGUAGE CXX GENERATED TRUE)
add_library(audastra-lua53-budgeted-strlib STATIC "${aud_budgeted_lstrlib}")
target_link_libraries(audastra-lua53-budgeted-strlib PUBLIC audastra-lua53-sandbox)
target_compile_definitions(audastra-lua53-budgeted-strlib PRIVATE _CRT_SECURE_NO_WARNINGS)

add_library(War3MapLuaSandbox STATIC LuaSandbox.cpp)
add_library(War3MapEditor::LuaSandbox ALIAS War3MapLuaSandbox)
target_include_directories(War3MapLuaSandbox PUBLIC "${PROJECT_SOURCE_DIR}/include")
target_link_libraries(War3MapLuaSandbox PUBLIC audastra-lua53-sandbox PRIVATE audastra-lua53-budgeted-strlib)
target_compile_definitions(War3MapLuaSandbox PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(War3MapLuaSandbox PRIVATE /W4 /permissive- /utf-8)
