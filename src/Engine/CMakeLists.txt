get_filename_component(CURRENT_DIR ${CMAKE_CURRENT_LIST_FILE} PATH)


include_directories("${CURRENT_DIR}/.." "${CURRENT_DIR}/RHI/.." "${CURRENT_DIR}/RHI/OpenGL/.." "${CURRENT_DIR}/Renderer/.." "${CURRENT_DIR}/Renderer/RenderGraph/.." "${CURRENT_DIR}/Base/..")


file(GLOB Base_SOURCES
        "${CURRENT_DIR}/Base/*.cpp"
        "${CURRENT_DIR}/Base/*.h"
        )
FilterFolder("${Base_SOURCES}")

file(GLOB Renderer_SOURCES
        "${CURRENT_DIR}/Renderer/*.cpp"
        "${CURRENT_DIR}/Renderer/*.h"
        "${CURRENT_DIR}/Renderer/RenderGraph/*.cpp"
        "${CURRENT_DIR}/Renderer/RenderGraph/*.h"
        "${CURRENT_DIR}/Renderer/RenderGraph/*.inl"
        )

FilterFolder("${Renderer_SOURCES}")

file(GLOB RHI_SOURCES
        "${CURRENT_DIR}/RHI/*.cpp"
        "${CURRENT_DIR}/RHI/*.h"
)
FilterFolder("${RHI_SOURCES}")

set(Scene_SOURCES
    "${CURRENT_DIR}/Scene/Scene.cpp"
    "${CURRENT_DIR}/Scene/Scene.h"
    "${CURRENT_DIR}/Scene/SceneNode.cpp"
    "${CURRENT_DIR}/Scene/SceneNode.h"
    "${CURRENT_DIR}/Scene/Transform.h"
)
FilterFolder("${Scene_SOURCES}")
list(APPEND SOURCES ${Renderer_SOURCES} ${Base_SOURCES} ${RHI_SOURCES} ${Scene_SOURCES})

# 生成链接库
add_library(engine ${SOURCES})

# 源码和注释统一保存为 UTF-8；显式指定后，MSVC 不再按系统 CP936 误解析中文。
if(MSVC)
    target_compile_options(engine PRIVATE /utf-8)
endif()

find_package(glad)
include_directories("${glad_INCLUDE_DIRS}")

find_package(stb_image)
include_directories("${stb_image_INCLUDE_DIRS}")

find_package(glm)
include_directories("${glm_INCLUDE_DIRS}")

find_package(assimp)
include_directories("${assimp_INCLUDE_DIRS}")

target_include_directories(engine PUBLIC
    "${CURRENT_DIR}/.."
    "${CURRENT_DIR}"
    ${stb_image_INCLUDE_DIRS}
    ${glm_INCLUDE_DIRS}
    ${assimp_INCLUDE_DIRS}
)

# Engine 的公开依赖必须随静态库传递给最终可执行程序；否则链接器无法
# 解析 AssetManager/Model/IBLSystem 使用的 stb_image 与 Assimp 符号。
target_link_libraries(engine
    PUBLIC
        ${stb_image_LIBRARIES}
        ${assimp_LIBRARIES}
)

file(GLOB OPENGL_SOURCES "${CURRENT_DIR}/RHI/OpenGL/*.cpp" "${CURRENT_DIR}/RHI/OpenGL/*.h")
add_library(engine_opengl STATIC ${OPENGL_SOURCES})
target_link_libraries(engine_opengl PUBLIC engine glad)
target_include_directories(engine_opengl PUBLIC ${glad_INCLUDE_DIRS})
if(MSVC)
    target_compile_options(engine_opengl PRIVATE /utf-8)
endif()
