cmake_minimum_required(VERSION 3.5...3.10)

project(ImGuiFileDialog)

add_library(ImGuiFileDialog STATIC
    ImGuiFileDialog.cpp
    ImGuiFileDialog.h
    ImGuiFileDialogConfig.h
)

target_include_directories(ImGuiFileDialog PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(ImGuiFileDialog PUBLIC ${CMAKE_SOURCE_DIR}/src/3rdparty/imgui)
target_link_libraries(ImGuiFileDialog PUBLIC imgui)

if(UNIX)
    target_compile_options(ImGuiFileDialog PUBLIC -Wno-unknown-pragmas)
endif()
