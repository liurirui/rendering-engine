cmake_minimum_required(VERSION 3.8...3.10)

#第四位为0为正式包
project(RenderEngine VERSION 1.0.0.0)

set_property(GLOBAL PROPERTY USE_FOLDERS ON)
set_property(GLOBAL PROPERTY PREDEFINED_TARGETS_FOLDER "Build Tools")

set (ENGINE_LIB_PATH "${PROJECT_SOURCE_DIR}/src")
set (THIRDPARTY_PATH "${PROJECT_SOURCE_DIR}/src/3rdparty")

set (CMAKE_MODULE_PATH ${CMAKE_MODULE_PATH} "${PROJECT_SOURCE_DIR}")
set (CMAKE_PREFIX_PATH ${CMAKE_PREFIX_PATH} "${PROJECT_SOURCE_DIR}")

set (CMAKE_MODULE_PATH ${CMAKE_MODULE_PATH} "${ENGINE_LIB_PATH}")
set (CMAKE_PREFIX_PATH ${CMAKE_PREFIX_PATH} "${ENGINE_LIB_PATH}")

set (CMAKE_MODULE_PATH ${CMAKE_MODULE_PATH} "${THIRDPARTY_PATH}")
set (CMAKE_PREFIX_PATH ${CMAKE_PREFIX_PATH} "${THIRDPARTY_PATH}")


include ("${PROJECT_SOURCE_DIR}/FilterFolder.cmake")

add_subdirectory("${THIRDPARTY_PATH}/glad")
add_subdirectory("${THIRDPARTY_PATH}/stb_image")
add_subdirectory("${PROJECT_SOURCE_DIR}/src/Engine")
set_property(TARGET glad stb_image PROPERTY FOLDER "Third Party")
set_property(TARGET engine engine_opengl PROPERTY FOLDER "Engine")

add_subdirectory(src/Application)

option(BUILD_VULKAN "Build the Vulkan rendering backend" OFF)
if(BUILD_VULKAN)
    add_subdirectory(src/Engine/RHI/Vulkan)
    set_property(TARGET engine_vulkan PROPERTY FOLDER "Engine")
endif()

option(BUILD_VIEWER "Build the model viewer and editor" ON)
option(BUILD_TESTING "Build and register regression tests" ON)
if(BUILD_VIEWER OR BUILD_TESTING)
    # 窗口宿主与测试使用同一个 GLFW 目标，运行库随当前构建配置选择。
    if(NOT EXISTS "${THIRDPARTY_PATH}/glfw/CMakeLists.txt")
        message(FATAL_ERROR "GLFW sources missing. Run git submodule update --init src/3rdparty/glfw")
    endif()
    set(GLFW_BUILD_DOCS OFF CACHE BOOL "Build GLFW documentation")
    set(GLFW_INSTALL OFF CACHE BOOL "Install GLFW")
    set(GLFW_LIBRARY_TYPE STATIC CACHE STRING "Build GLFW into the viewer and tests")
    add_subdirectory("${THIRDPARTY_PATH}/glfw" EXCLUDE_FROM_ALL)
    set_property(TARGET glfw PROPERTY FOLDER "Third Party")
endif()

if(BUILD_VIEWER)
    add_subdirectory("${THIRDPARTY_PATH}/imgui")
    add_subdirectory("${THIRDPARTY_PATH}/ImGuiFileDialog")
    add_subdirectory("${PROJECT_SOURCE_DIR}/src/Editor")
    add_subdirectory("${PROJECT_SOURCE_DIR}/src/Example")
    set_property(TARGET imgui ImGuiFileDialog PROPERTY FOLDER "Third Party")
    set_property(TARGET editor_ui example PROPERTY FOLDER "Viewer")
    set_property(DIRECTORY PROPERTY VS_STARTUP_PROJECT example)
endif()

if(BUILD_TESTING)
    target_compile_definitions(stb_image PRIVATE ENGINE_STB_ALLOCATION_TESTING)
    enable_testing()
    add_subdirectory(tests)
endif()
