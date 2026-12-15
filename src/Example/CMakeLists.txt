get_filename_component(CURRENT_DIR ${CMAKE_CURRENT_LIST_FILE} PATH)


include_directories("${CURRENT_DIR}/..")

find_package(glfw REQUIRED)
set(viewer_imgui_backends "${CMAKE_SOURCE_DIR}/src/3rdparty/imgui/backends")

add_library(viewer_ui_window STATIC
    GlfwImGuiContext.cpp GlfwImGuiContext.h
    "${viewer_imgui_backends}/imgui_impl_glfw.cpp")
target_include_directories(viewer_ui_window PUBLIC
    "${CURRENT_DIR}/.." "${viewer_imgui_backends}" ${glfw_INCLUDE_DIRS})
target_link_libraries(viewer_ui_window PUBLIC imgui ${glfw_LIBRARIES})

add_library(viewer_ui_gl STATIC
    OpenGLWorkbenchUi.cpp OpenGLWorkbenchUi.h
    "${viewer_imgui_backends}/imgui_impl_opengl3.cpp")
# 仓内 ImGui 的 OpenGL3 后端使用其自带的加载器。
target_link_libraries(viewer_ui_gl PUBLIC viewer_ui_window)
set_property(TARGET viewer_ui_window viewer_ui_gl PROPERTY FOLDER "Viewer")
if(MSVC)
    target_compile_options(viewer_ui_window PRIVATE /utf-8)
    target_compile_options(viewer_ui_gl PRIVATE /utf-8)
endif()

set(Main_SOURCES
        "${CURRENT_DIR}/ViewerStyle.cpp"
        "${CURRENT_DIR}/ViewerStyle.h"
        "${CURRENT_DIR}/main.cpp"
        "${CURRENT_DIR}/OpenGLGraphViewer.cpp"
        "${CURRENT_DIR}/OpenGLGraphViewer.h"
        "${CURRENT_DIR}/FlyCameraController.cpp"
        "${CURRENT_DIR}/FlyCameraController.h"
        "${CURRENT_DIR}/ViewerScene.cpp"
        "${CURRENT_DIR}/OutdoorFoliage.cpp"
        "${CURRENT_DIR}/OutdoorFoliage.h"
        "${CURRENT_DIR}/IslandModel.cpp"
        "${CURRENT_DIR}/IslandModel.h"
        "${CURRENT_DIR}/IslandArchitecture.cpp"
        "${CURRENT_DIR}/IslandBasilica.cpp"
        "${CURRENT_DIR}/ViewerIsland.cpp"
        "${CURRENT_DIR}/ViewerOrrery.cpp"
        "${CURRENT_DIR}/ViewerScene.h"
        "${CURRENT_DIR}/ViewerSession.cpp"
        "${CURRENT_DIR}/ViewerSession.h"
        "${CURRENT_DIR}/ViewerProjects.cpp"
        "${CURRENT_DIR}/ViewerProjectReplay.cpp"
        "${CURRENT_DIR}/ViewerLightingReplay.cpp"
        "${CURRENT_DIR}/ViewerDocumentReplay.cpp"
        "${CURRENT_DIR}/ViewerDockReplay.cpp"
        "${CURRENT_DIR}/ViewerDpiReplay.cpp"
        "${CURRENT_DIR}/ViewerClockSmoke.h"
        "${CURRENT_DIR}/ViewerWindowInput.h"
        "${CURRENT_DIR}/ViewerCameraInput.h"
        "${CURRENT_DIR}/ViewerWindowInput.cpp"
        "${CURRENT_DIR}/ViewerWindowPresentation.cpp"
        "${CURRENT_DIR}/ViewerWindowRecovery.cpp"
        "${CURRENT_DIR}/ViewerWindowRecovery.h"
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
target_link_libraries(example PRIVATE engine_opengl editor_ui viewer_ui_gl shell32)
set(example_runtime_dlls "${CMAKE_SOURCE_DIR}/src/3rdparty/assimp/lib/dll/assimp-vc142-mt.dll")
if(BUILD_VULKAN)
    add_library(viewer_ui_vk STATIC VulkanWorkbenchUi.cpp VulkanWorkbenchUi.h
        "${viewer_imgui_backends}/imgui_impl_vulkan.cpp")
    target_link_libraries(viewer_ui_vk PUBLIC viewer_ui_window PRIVATE engine_vulkan)
    target_compile_definitions(viewer_ui_vk PRIVATE IMGUI_IMPL_VULKAN_NO_PROTOTYPES)
    set_property(TARGET viewer_ui_vk PROPERTY FOLDER "Viewer")
    if(MSVC)
        target_compile_options(viewer_ui_vk PRIVATE /utf-8)
    endif()
    target_sources(example PRIVATE VulkanViewer.cpp VulkanWorkbenchSmoke.cpp VulkanWorkbenchSmoke.h)
    target_compile_definitions(example PRIVATE RENDER_ENGINE_VULKAN=1)
    target_link_libraries(example PRIVATE engine_vulkan viewer_ui_vk)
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
