get_filename_component(CURRENT_DIR ${CMAKE_CURRENT_LIST_FILE} PATH)


include_directories("${CURRENT_DIR}/..")


set(Main_SOURCES
        "${CURRENT_DIR}/main.cpp"
        "${CURRENT_DIR}/FlyCameraController.cpp"
        "${CURRENT_DIR}/FlyCameraController.h"
        "${CURRENT_DIR}/ViewerScene.cpp"
        "${CURRENT_DIR}/ViewerScene.h"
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
if(BUILD_VULKAN)
    find_package(glfw REQUIRED)
    target_sources(example PRIVATE VulkanViewer.cpp)
    target_include_directories(example PRIVATE ${glfw_INCLUDE_DIRS})
    target_compile_definitions(example PRIVATE RENDER_ENGINE_VULKAN=1)
    target_link_libraries(example PRIVATE engine_vulkan ${glfw_LIBRARIES})
    if(WIN32)
        add_custom_command(TARGET example POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${VULKAN_SHADERC_DLL}" "${VULKAN_SPIRV_CROSS_DLL}" $<TARGET_FILE_DIR:example>
            VERBATIM)
    endif()
endif()

set(ASSIMP_RUNTIME_DLL "${CMAKE_SOURCE_DIR}/src/3rdparty/assimp/lib/dll/assimp-vc142-mt.dll")

add_custom_target(copy_example_runtime_dlls ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:example>
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${ASSIMP_RUNTIME_DLL}"
        $<TARGET_FILE_DIR:example>
    COMMENT "Copying runtime DLLs for example"
    VERBATIM)

add_custom_command(TARGET example POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${ASSIMP_RUNTIME_DLL}"
        $<TARGET_FILE_DIR:example>
    VERBATIM)
