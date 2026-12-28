# 应用命令不依赖窗口或图形后端，测试和宿主共用。
add_library(editing STATIC EditHistory.h MaterialEditing.h MaterialEditing.cpp MaterialTextures.h MaterialTextures.cpp
    Workspace.h Workspace.cpp WorkbenchInput.h WorkbenchInput.cpp WorkbenchSelection.h WorkbenchSelection.cpp
    MeshEditing.h MeshEditing.cpp
    ProjectLighting.h ProjectLighting.cpp ProjectTransforms.h ProjectTransforms.cpp
    ProjectNodes.h ProjectNodes.cpp ProjectHierarchy.cpp ProjectObjects.cpp ProjectAnimation.h ProjectAnimation.cpp
    ProjectParticles.h ProjectParticles.cpp ParticleSimulation.cpp ParticleRandom.h Weather.h Weather.cpp
    ProjectCameras.h ProjectCameras.cpp ProjectEffects.h ProjectEffects.cpp ProjectRootOrder.h ProjectText.h ProjectMeshes.h ProjectMeshes.cpp
    ProjectMaterials.h ProjectMaterials.cpp ProjectDocument.h ProjectDocument.cpp)
target_link_libraries(editing PUBLIC engine)
set_property(TARGET editing PROPERTY FOLDER "Application")
if(MSVC)
    target_compile_options(editing PRIVATE /utf-8)
endif()
