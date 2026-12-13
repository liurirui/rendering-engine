get_filename_component(CURRENT_DIR ${CMAKE_CURRENT_LIST_FILE} PATH)


include_directories("${CURRENT_DIR}/..")


set(Main_SOURCES
        "${CURRENT_DIR}/main.cpp"
        "${CURRENT_DIR}/FlyCameraController.cpp"
        "${CURRENT_DIR}/FlyCameraController.h"
        "${CURRENT_DIR}/ViewerScene.cpp"
        "${CURRENT_DIR}/ViewerScene.h"
        "${CURRENT_DIR}/ViewerSession.cpp"
        "${CURRENT_DIR}/ViewerSession.h"
        "${CURRENT_DIR}/ViewerClockSmoke.h"
        "${CURRENT_DIR}/ViewerWindowInput.h"
        "${CURRENT_DIR}/ViewerModelImport.h"
        )

FilterFolder("${Main_SOURCES}")
list(APPEND SOURCES ${Main_SOURCES})

# 生成链接库
#add_library(engine ${SOURCES})
#add_executable(example ${SOURCES})
add_executable(example WIN32 ${SOURCES})

# Example 同样包含中文注释和字符串，统一要求 MSVC 使用 UTF-8 解析源码。
if(MSVC)
    target_compile_options(example PRIVATE /utf-8)
endif()

target_include_directories(example PRIVATE "${CURRENT_DIR}/..")
target_link_libraries(example PRIVATE engine_opengl editor_ui)
set(example_runtime_dlls "${CMAKE_SOURCE_DIR}/src/3rdparty/assimp/lib/dll/assimp-vc142-mt.dll")
if(BUILD_VULKAN)
    find_package(glfw REQUIRED)
    target_sources(example PRIVATE VulkanViewer.cpp)
    target_include_directories(example PRIVATE ${glfw_INCLUDE_DIRS})
    target_compile_definitions(example PRIVATE RENDER_ENGINE_VULKAN=1)
    target_link_libraries(example PRIVATE engine_vulkan ${glfw_LIBRARIES})
    if(WIN32)
        list(APPEND example_runtime_dlls "${VULKAN_SHADERC_DLL}" "${VULKAN_SPIRV_CROSS_DLL}")
    endif()
endif()

# 每次构建 example 都检查运行时 DLL，即使本次跳过链接也要检查。
set(example_runtime_copy_rule "${CMAKE_CURRENT_BINARY_DIR}/copy_example_runtime_dlls")
add_custom_command(OUTPUT "${example_runtime_copy_rule}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:example>"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${example_runtime_dlls} "$<TARGET_FILE_DIR:example>"
    DEPENDS ${example_runtime_dlls}
    COMMENT "Copying runtime DLLs for example"
    VERBATIM)
set_source_files_properties("${example_runtime_copy_rule}" PROPERTIES SYMBOLIC TRUE)
target_sources(example PRIVATE "${example_runtime_copy_rule}")
