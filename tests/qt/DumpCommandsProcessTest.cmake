if(NOT DEFINED EDITOR OR NOT DEFINED QT_BIN_DIR OR NOT DEFINED WORK_ROOT)
    message(FATAL_ERROR "命令清单导出测试缺少必要参数。")
endif()

file(REMOVE_RECURSE "${WORK_ROOT}")
file(MAKE_DIRECTORY "${WORK_ROOT}")

function(run_editor result_variable)
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env
            "QT_QPA_PLATFORM=offscreen"
            "QT_PLUGIN_PATH=${QT_BIN_DIR}/../plugins"
            "PATH=${QT_BIN_DIR};$ENV{PATH}"
            "${EDITOR}" ${ARGN}
        RESULT_VARIABLE exit_code
        OUTPUT_VARIABLE process_stdout
        ERROR_VARIABLE process_stderr
        TIMEOUT 60)
    set(${result_variable} "${exit_code}" PARENT_SCOPE)
    set(last_stdout "${process_stdout}" PARENT_SCOPE)
    set(last_stderr "${process_stderr}" PARENT_SCOPE)
endfunction()

# 两次导出必须逐字节相同：清单按登记顺序，可用性取启动时状态。
foreach(pass IN ITEMS first second)
    run_editor(exit_code --dump-commands "${WORK_ROOT}/${pass}.json")
    if(NOT "${exit_code}" STREQUAL "0" OR NOT EXISTS "${WORK_ROOT}/${pass}.json")
        message(FATAL_ERROR "导出命令清单失败：退出码 ${exit_code}\nstdout:\n${last_stdout}\nstderr:\n${last_stderr}")
    endif()
endforeach()
file(SHA256 "${WORK_ROOT}/first.json" first_hash)
file(SHA256 "${WORK_ROOT}/second.json" second_hash)
if(NOT first_hash STREQUAL second_hash)
    message(FATAL_ERROR "两次导出的命令清单不同。")
endif()

file(READ "${WORK_ROOT}/first.json" content)
string(JSON count GET "${content}" count)
string(JSON length LENGTH "${content}" commands)
if(count LESS 10 OR NOT count EQUAL length)
    message(FATAL_ERROR "命令数量异常：count=${count} length=${length}")
endif()
set(ids)
math(EXPR last "${length} - 1")
foreach(index RANGE ${last})
    string(JSON id GET "${content}" commands ${index} id)
    string(JSON source GET "${content}" commands ${index} source)
    string(JSON title GET "${content}" commands ${index} title)
    if(id STREQUAL "" OR title STREQUAL "" OR NOT source STREQUAL "core")
        message(FATAL_ERROR "命令 ${index} 缺少 id/标题或来源不是 core：${id} ${source}")
    endif()
    list(APPEND ids "${id}")
endforeach()
foreach(required IN ITEMS file.open.map file.save.map search.global edit.undo triggers.find-replace)
    if(NOT required IN_LIST ids)
        message(FATAL_ERROR "命令清单缺少 ${required}")
    endif()
endforeach()
list(REMOVE_DUPLICATES ids)
list(LENGTH ids unique_count)
if(NOT unique_count EQUAL length)
    message(FATAL_ERROR "命令清单里有重复 id。")
endif()

# 参数错误直接拒绝，不写文件。
run_editor(exit_code --dump-commands)
if(NOT "${exit_code}" STREQUAL "1")
    message(FATAL_ERROR "缺少导出路径应以 1 退出，实际 ${exit_code}")
endif()
run_editor(exit_code --dump-commands "${WORK_ROOT}/with-map.json" --open-map "${WORK_ROOT}/missing.w3x")
if(NOT "${exit_code}" STREQUAL "1" OR EXISTS "${WORK_ROOT}/with-map.json")
    message(FATAL_ERROR "导出命令清单不能同时打开地图：退出码 ${exit_code}")
endif()
file(REMOVE_RECURSE "${WORK_ROOT}")
