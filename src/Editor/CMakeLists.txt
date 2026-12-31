set(EDITOR_UI_SOURCES
    "${CMAKE_CURRENT_LIST_DIR}/WorkbenchText.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/WorkbenchText.h"
    "${CMAKE_CURRENT_LIST_DIR}/WorkbenchStyle.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/WorkbenchStyle.h"
    "${CMAKE_CURRENT_LIST_DIR}/LightingInspector.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/LightingInspector.h"
    "${CMAKE_CURRENT_LIST_DIR}/MeshInspector.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/MeshInspector.h"
    "${CMAKE_CURRENT_LIST_DIR}/MaterialInspector.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/MaterialInspector.h"
    "${CMAKE_CURRENT_LIST_DIR}/WorkspaceDock.h"
    "${CMAKE_CURRENT_LIST_DIR}/WorkspaceDock.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/InspectorLayout.h"
    "${CMAKE_CURRENT_LIST_DIR}/EditorPanels.h"
    "${CMAKE_CURRENT_LIST_DIR}/EditorDiagnostics.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/EditorInspector.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/EditorSettings.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/EditorViewport.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/EditorUI.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/EditorUI.h"
)

# 通过文件对话框的编译配置接入本地化，保留第三方源码和公开接口。
target_include_directories(ImGuiFileDialog PRIVATE "${CMAKE_CURRENT_LIST_DIR}")
target_compile_definitions(ImGuiFileDialog PRIVATE CUSTOM_IMGUIFILEDIALOG_CONFIG="WorkbenchFileDialog.h")
if(MSVC)
    target_compile_options(ImGuiFileDialog PRIVATE /utf-8)
endif()

# EditorUI 是可选的开发工具层；Engine 核心不依赖 ImGui。
add_library(editor_ui STATIC ${EDITOR_UI_SOURCES})
target_include_directories(editor_ui
    PUBLIC
        "${CMAKE_CURRENT_LIST_DIR}/.."
        "${CMAKE_SOURCE_DIR}/src"
        "${CMAKE_SOURCE_DIR}/src/Engine"
        "${CMAKE_SOURCE_DIR}/src/Engine/RHI"
        "${CMAKE_SOURCE_DIR}/src/Engine/Renderer"
        "${CMAKE_SOURCE_DIR}/src/Engine/Base"
        "${CMAKE_SOURCE_DIR}/src/3rdparty/glm"
        "${CMAKE_SOURCE_DIR}/src/3rdparty/imgui"
        "${CMAKE_SOURCE_DIR}/src/3rdparty/ImGuiFileDialog"
)

target_link_libraries(editor_ui
    PUBLIC
        editing
        imgui
        ImGuiFileDialog
)

if(MSVC)
    target_compile_options(editor_ui PRIVATE /utf-8)
endif()
