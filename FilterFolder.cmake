# 按源码目录生成 IDE 中的文件分组。
function(FilterFolder srcs)
foreach(FILE ${srcs}) 
    # 取源文件所在目录。
    get_filename_component(PARENT_DIR "${FILE}" DIRECTORY)

    # 分组名使用相对于当前源码目录的路径。
    string(REPLACE "${CMAKE_CURRENT_SOURCE_DIR}" "" GROUP "${PARENT_DIR}")

    # Visual Studio 的分组路径使用反斜杠。
    string(REPLACE "/" "\\" GROUP "${GROUP}")

    if ("${FILE}" MATCHES ".*\\.cpp")
       set(GROUP "${GROUP}")
    elseif("${FILE}" MATCHES ".*\\.c")
       set(GROUP "${GROUP}")
    elseif("${FILE}" MATCHES ".*\\.cxx")
       set(GROUP "${GROUP}")
    elseif("${FILE}" MATCHES ".*\\.h")
       set(GROUP "${GROUP}")
    elseif("${FILE}" MATCHES ".*\\.mm")
       set(GROUP "${GROUP}")
    endif()

    source_group("${GROUP}" FILES "${FILE}")
endforeach()
endfunction(FilterFolder)