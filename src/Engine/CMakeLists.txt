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

list(APPEND Renderer_SOURCES
    "${CURRENT_DIR}/Renderer/Lighting/ClusteredLights.cpp"
    "${CURRENT_DIR}/Renderer/Lighting/ClusteredLights.h"
    "${CURRENT_DIR}/Renderer/Lighting/LocalLights.cpp"
    "${CURRENT_DIR}/Renderer/Lighting/LocalLights.h"
    "${CURRENT_DIR}/Renderer/Shadow/DirectionalShadow.cpp"
    "${CURRENT_DIR}/Renderer/Shadow/DirectionalShadow.h"
    "${CURRENT_DIR}/Renderer/Shadow/LocalShadow.cpp"
    "${CURRENT_DIR}/Renderer/Shadow/LocalShadow.h"
    "${CURRENT_DIR}/Renderer/Shadow/ShadowTileCache.cpp"
    "${CURRENT_DIR}/Renderer/Shadow/ShadowTileCache.h"
    "${CURRENT_DIR}/Renderer/PostProcess/DepthOfField.h"
    "${CURRENT_DIR}/Renderer/PostProcess/DepthOfField.cpp"
    "${CURRENT_DIR}/Renderer/Display/SceneGrade.h"
    "${CURRENT_DIR}/Renderer/Display/SceneGrade.cpp"
    "${CURRENT_DIR}/Renderer/Display/DisplayRenderer.cpp"
    "${CURRENT_DIR}/Renderer/Display/DisplayRenderer.h"
    "${CURRENT_DIR}/Renderer/Display/LuminanceMeter.cpp"
    "${CURRENT_DIR}/Renderer/Display/ViewExposure.cpp"
    "${CURRENT_DIR}/Renderer/Display/LuminanceMeter.h"
    "${CURRENT_DIR}/Renderer/Volume/VolumeProfile.h"
    "${CURRENT_DIR}/Renderer/Volume/VolumeProfile.cpp"
    "${CURRENT_DIR}/Renderer/Volume/AnalyticFog.cpp"
    "${CURRENT_DIR}/Renderer/Volume/AnalyticFog.h"
    "${CURRENT_DIR}/Renderer/Volume/TransparentFog.cpp"
    "${CURRENT_DIR}/Renderer/Volume/TransparentFog.h"
    "${CURRENT_DIR}/Renderer/Volume/FroxelFog.cpp"
    "${CURRENT_DIR}/Renderer/Volume/FroxelFog.h"
    "${CURRENT_DIR}/Renderer/Volume/FroxelTemporalHistory.cpp"
    "${CURRENT_DIR}/Renderer/Volume/FroxelTemporalHistory.h"
    "${CURRENT_DIR}/Renderer/Volume/FroxelDirectionalLighting.cpp"
    "${CURRENT_DIR}/Renderer/Volume/FroxelDirectionalLighting.h"
    "${CURRENT_DIR}/Renderer/Volume/FroxelLocalMedia.cpp"
    "${CURRENT_DIR}/Renderer/Volume/FroxelLocalMedia.h"
    "${CURRENT_DIR}/Renderer/Surface/Precipitation.cpp"
    "${CURRENT_DIR}/Renderer/Surface/Precipitation.h"
    "${CURRENT_DIR}/Renderer/Surface/SceneSurfacePass.cpp"
    "${CURRENT_DIR}/Renderer/Surface/SceneTextureHierarchy.cpp"
    "${CURRENT_DIR}/Renderer/Surface/SceneTextureHierarchy.h"
    "${CURRENT_DIR}/Renderer/Surface/SceneTransmission.cpp"
    "${CURRENT_DIR}/Renderer/Surface/SceneTransmission.h"
    "${CURRENT_DIR}/Renderer/Surface/ScreenSpaceAo.cpp"
    "${CURRENT_DIR}/Renderer/Surface/ScreenSpaceAo.h"
    "${CURRENT_DIR}/Renderer/Surface/ScreenSpaceReflection.cpp"
    "${CURRENT_DIR}/Renderer/Surface/ScreenSpaceReflection.h"
    "${CURRENT_DIR}/Renderer/Surface/ToonOutline.cpp"
    "${CURRENT_DIR}/Renderer/Surface/ToonOutline.h"
    "${CURRENT_DIR}/Renderer/Surface/WeightedTransparency.cpp"
    "${CURRENT_DIR}/Renderer/Surface/WeightedTransparency.h"
    "${CURRENT_DIR}/Renderer/Temporal/SceneHistory.cpp"
    "${CURRENT_DIR}/Renderer/Temporal/Upscaler.h"
    "${CURRENT_DIR}/Renderer/Surface/SceneNormalRoughnessPass.h"
    "${CURRENT_DIR}/Renderer/Surface/SceneVelocityPass.h"
)
FilterFolder("${Renderer_SOURCES}")

file(GLOB RHI_SOURCES CONFIGURE_DEPENDS
        "${CURRENT_DIR}/RHI/*.cpp"
        "${CURRENT_DIR}/RHI/*.h"
)
FilterFolder("${RHI_SOURCES}")

set(Scene_SOURCES
    "${CURRENT_DIR}/Scene/Mesh.h"
    "${CURRENT_DIR}/Scene/MeshPose.cpp"
    "${CURRENT_DIR}/Scene/MeshPose.h"
    "${CURRENT_DIR}/Scene/ModelPlayback.cpp"
    "${CURRENT_DIR}/Scene/ModelPlayback.h"
    "${CURRENT_DIR}/Scene/ModelPose.cpp"
    "${CURRENT_DIR}/Scene/ModelPose.h"
    "${CURRENT_DIR}/Scene/Scene.cpp"
    "${CURRENT_DIR}/Scene/Scene.h"
    "${CURRENT_DIR}/Scene/SceneNode.cpp"
    "${CURRENT_DIR}/Scene/SceneNode.h"
    "${CURRENT_DIR}/Scene/SceneRendering.cpp"
    "${CURRENT_DIR}/Scene/SceneRendering.h"
    "${CURRENT_DIR}/Scene/Transform.h"
)
FilterFolder("${Scene_SOURCES}")
set(Assets_SOURCES
    "${CURRENT_DIR}/Assets/AssetIdentity.cpp"
    "${CURRENT_DIR}/Assets/AssetIdentity.h"
    "${CURRENT_DIR}/Assets/AssetManager.cpp"
    "${CURRENT_DIR}/Assets/AssetManager.h"
    "${CURRENT_DIR}/Assets/AssetTypes.h"
    "${CURRENT_DIR}/Assets/IBLCache.cpp"
    "${CURRENT_DIR}/Assets/IBLCache.h"
    "${CURRENT_DIR}/Assets/Material.h"
    "${CURRENT_DIR}/Assets/MaterialSchema.h"
    "${CURRENT_DIR}/Assets/MaterialSchema.cpp"
    "${CURRENT_DIR}/Assets/MeshAsset.cpp"
    "${CURRENT_DIR}/Assets/MeshBasis.cpp"
    "${CURRENT_DIR}/Assets/MeshBasis.h"
    "${CURRENT_DIR}/Assets/MeshBVH.cpp"
    "${CURRENT_DIR}/Assets/MeshBVH.h"
    "${CURRENT_DIR}/Assets/MeshRange.h"
    "${CURRENT_DIR}/Assets/MeshResource.cpp"
    "${CURRENT_DIR}/Assets/MeshResource.h"
    "${CURRENT_DIR}/Assets/ImageDecode.cpp"
    "${CURRENT_DIR}/Assets/ImageDecode.h"
    "${CURRENT_DIR}/Assets/Gltf/GltfAccessor.cpp"
    "${CURRENT_DIR}/Assets/Gltf/GltfAccessor.h"
    "${CURRENT_DIR}/Assets/Gltf/GltfAnimation.cpp"
    "${CURRENT_DIR}/Assets/Gltf/GltfGeometry.cpp"
    "${CURRENT_DIR}/Assets/Gltf/GltfInput.cpp"
    "${CURRENT_DIR}/Assets/Gltf/GltfInput.h"
    "${CURRENT_DIR}/Assets/Gltf/GltfJson.cpp"
    "${CURRENT_DIR}/Assets/Gltf/GltfJson.h"
    "${CURRENT_DIR}/Assets/Gltf/GltfMaterial.cpp"
    "${CURRENT_DIR}/Assets/ModelAnimation.h"
    "${CURRENT_DIR}/Assets/ModelDeformation.cpp"
    "${CURRENT_DIR}/Assets/ModelDeformation.h"
    "${CURRENT_DIR}/Assets/ModelImporter.cpp"
    "${CURRENT_DIR}/Assets/TextureSource.h"
    "${CURRENT_DIR}/Assets/TextureRequest.cpp"
    "${CURRENT_DIR}/Assets/ModelLoadQueue.cpp"
    "${CURRENT_DIR}/Assets/ModelLoadQueue.h"
    "${CURRENT_DIR}/Assets/ModelUpload.h"
    "${CURRENT_DIR}/Assets/ModelImporter.h"
    "${CURRENT_DIR}/Assets/ShaderIncludes.cpp"
    "${CURRENT_DIR}/Assets/ShaderIncludes.h"
    "${CURRENT_DIR}/Assets/ShaderLibrary.cpp"
    "${CURRENT_DIR}/Assets/ShaderLibrary.h"
)
FilterFolder("${Assets_SOURCES}")
list(APPEND SOURCES ${Renderer_SOURCES} ${Base_SOURCES} ${RHI_SOURCES} ${Scene_SOURCES} ${Assets_SOURCES})

# 生成链接库
add_library(engine ${SOURCES})
target_compile_features(engine PUBLIC cxx_std_17)

# 源码和注释统一保存为 UTF-8；显式指定后，MSVC 不再按系统 CP936 误解析中文。
if(MSVC)
    target_compile_options(engine PRIVATE /utf-8)
endif()

find_package(glad)
include_directories("${glad_INCLUDE_DIRS}")

find_package(stb_image)

find_package(glm)

find_package(assimp)
# 随库 Assimp 为动态库。让目录栈等含 STL 的虚函数由 DLL 提供，避免在 Debug 中混用两种容器布局。
target_compile_definitions(engine PRIVATE ASSIMP_DLL)

target_include_directories(engine
    PUBLIC
        "${CURRENT_DIR}/.."
        "${CURRENT_DIR}"
        ${glm_INCLUDE_DIRS}
    PRIVATE
        ${stb_image_INCLUDE_DIRS}
        ${assimp_INCLUDE_DIRS}
)

# Engine 的公开依赖必须随静态库传递给最终可执行程序；否则链接器无法
# 解析 AssetManager 和 ModelImporter 使用的 stb_image 与 Assimp 符号。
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
