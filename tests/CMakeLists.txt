add_executable(render_graph_tests render_graph_tests.cpp)
set_property(TARGET render_graph_tests PROPERTY FOLDER "Tests")
target_link_libraries(render_graph_tests PRIVATE engine)
if(MSVC)
    target_compile_options(render_graph_tests PRIVATE /utf-8)
endif()
add_test(NAME render_graph COMMAND render_graph_tests)

add_executable(job_system_tests job_system_tests.cpp)
set_property(TARGET job_system_tests PROPERTY FOLDER "Tests")
target_link_libraries(job_system_tests PRIVATE engine)
if(MSVC)
    target_compile_options(job_system_tests PRIVATE /utf-8)
endif()
add_test(NAME job_system COMMAND job_system_tests)
set_tests_properties(job_system PROPERTIES TIMEOUT 30)

add_executable(model_import_tests model_import_tests.cpp)
set_property(TARGET model_import_tests PROPERTY FOLDER "Tests")
target_link_libraries(model_import_tests PRIVATE engine)
if(MSVC)
    target_compile_options(model_import_tests PRIVATE /utf-8)
endif()
add_test(NAME model_import COMMAND model_import_tests "${CMAKE_CURRENT_SOURCE_DIR}/fixtures")

add_executable(material_schema_tests material_schema_tests.cpp)
set_property(TARGET material_schema_tests PROPERTY FOLDER "Tests")
target_link_libraries(material_schema_tests PRIVATE engine)
if(MSVC)
    target_compile_options(material_schema_tests PRIVATE /utf-8)
endif()
add_test(NAME material_schema COMMAND material_schema_tests)

add_executable(scene_lights_tests scene_lights_tests.cpp)
set_property(TARGET scene_lights_tests PROPERTY FOLDER "Tests")
target_link_libraries(scene_lights_tests PRIVATE engine)
if(MSVC)
    target_compile_options(scene_lights_tests PRIVATE /utf-8)
endif()
add_test(NAME scene_lights COMMAND scene_lights_tests)

add_executable(mesh_picking_tests mesh_picking_tests.cpp)
set_property(TARGET mesh_picking_tests PROPERTY FOLDER "Tests")
target_link_libraries(mesh_picking_tests PRIVATE engine)
if(MSVC)
    target_compile_options(mesh_picking_tests PRIVATE /utf-8)
endif()
add_test(NAME mesh_picking COMMAND mesh_picking_tests)

add_executable(workspace_tests workspace_tests.cpp)
set_property(TARGET workspace_tests PROPERTY FOLDER "Tests")
target_link_libraries(workspace_tests PRIVATE editing)
if(MSVC)
    target_compile_options(workspace_tests PRIVATE /utf-8)
endif()
add_test(NAME workspace COMMAND workspace_tests)

add_executable(material_edit_tests material_edit_tests.cpp)
set_property(TARGET material_edit_tests PROPERTY FOLDER "Tests")
target_link_libraries(material_edit_tests PRIVATE editing)
if(MSVC)
    target_compile_options(material_edit_tests PRIVATE /utf-8)
endif()
add_test(NAME material_edit COMMAND material_edit_tests)

if(BUILD_VIEWER)
    foreach(test_name IN ITEMS material_inspector mesh_viewport)
        set(test_target ${test_name}_tests)
        add_executable(${test_target} ${test_target}.cpp)
        set_property(TARGET ${test_target} PROPERTY FOLDER "Tests")
        target_link_libraries(${test_target} PRIVATE editor_ui engine_opengl)
        if(MSVC)
            target_compile_options(${test_target} PRIVATE /utf-8)
        endif()
        add_test(NAME ${test_name} COMMAND ${test_target})
        add_custom_command(TARGET ${test_target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_SOURCE_DIR}/src/3rdparty/assimp/lib/dll/assimp-vc142-mt.dll"
                $<TARGET_FILE_DIR:${test_target}>)
    endforeach()
    target_link_libraries(mesh_viewport_tests PRIVATE viewer_ui_gl)
    target_sources(mesh_viewport_tests PRIVATE ../src/Example/FlyCameraController.cpp)
    set_tests_properties(mesh_viewport PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    if(MSVC)
        target_link_libraries(mesh_viewport_tests PRIVATE legacy_stdio_definitions)
    endif()
endif()

find_package(glfw REQUIRED)
add_executable(material_pipeline_tests material_pipeline_tests.cpp
    ../src/Example/ViewerScene.cpp ../src/Example/FlyCameraController.cpp)
set_property(TARGET material_pipeline_tests PROPERTY FOLDER "Tests")
target_include_directories(material_pipeline_tests PRIVATE ${glfw_INCLUDE_DIRS})
target_link_libraries(material_pipeline_tests PRIVATE editing engine_opengl ${glfw_LIBRARIES})
if(MSVC)
    target_link_libraries(material_pipeline_tests PRIVATE legacy_stdio_definitions)
    target_compile_options(material_pipeline_tests PRIVATE /utf-8)
endif()
foreach(test_target IN ITEMS scene_lights_tests mesh_picking_tests render_graph_tests material_pipeline_tests model_import_tests material_schema_tests material_edit_tests)
    add_custom_command(TARGET ${test_target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/src/3rdparty/assimp/lib/dll/assimp-vc142-mt.dll"
            $<TARGET_FILE_DIR:${test_target}>)
endforeach()
add_test(NAME material_pipeline COMMAND material_pipeline_tests)
set_tests_properties(material_pipeline PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

add_executable(compute_pipeline_tests compute_pipeline_tests.cpp)
set_property(TARGET compute_pipeline_tests PROPERTY FOLDER "Tests")
target_include_directories(compute_pipeline_tests PRIVATE ${glfw_INCLUDE_DIRS})
target_link_libraries(compute_pipeline_tests PRIVATE editing engine_opengl ${glfw_LIBRARIES})
if(MSVC)
    target_link_libraries(compute_pipeline_tests PRIVATE legacy_stdio_definitions)
    target_compile_options(compute_pipeline_tests PRIVATE /utf-8)
endif()
add_test(NAME compute_ssbo_gl COMMAND compute_pipeline_tests)
set_tests_properties(compute_ssbo_gl PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" SKIP_RETURN_CODE 77)
add_test(NAME cluster_light_list_gl COMMAND compute_pipeline_tests --verify-cluster-list)
set_tests_properties(cluster_light_list_gl PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60 SKIP_RETURN_CODE 77)
add_test(NAME forward_plus_gl COMMAND compute_pipeline_tests --verify-forward-plus)
add_test(NAME forward_plus_gl42 COMMAND compute_pipeline_tests --verify-forward-plus-raster)
set_tests_properties(forward_plus_gl forward_plus_gl42 PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60 SKIP_RETURN_CODE 77)
add_test(NAME ibl_cache_gl COMMAND compute_pipeline_tests --verify-ibl-cache)
set_tests_properties(ibl_cache_gl PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60 SKIP_RETURN_CODE 77)
add_test(NAME opaque_color_gl COMMAND compute_pipeline_tests --verify-opaque-color)
set_tests_properties(opaque_color_gl PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60 SKIP_RETURN_CODE 77)
add_test(NAME screen_space_ao_gl COMMAND compute_pipeline_tests --verify-ssao)
set_tests_properties(screen_space_ao_gl PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60 SKIP_RETURN_CODE 77)
add_test(NAME screen_space_gtao_gl COMMAND compute_pipeline_tests --verify-gtao)
set_tests_properties(screen_space_gtao_gl PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60 SKIP_RETURN_CODE 77)
add_test(NAME depth_hierarchy_gl COMMAND compute_pipeline_tests --verify-hi-z)
add_test(NAME depth_hierarchy_gl42 COMMAND compute_pipeline_tests --verify-hi-z-raster)
set_tests_properties(depth_hierarchy_gl depth_hierarchy_gl42 PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60 SKIP_RETURN_CODE 77)
add_test(NAME screen_space_reflection_gl COMMAND compute_pipeline_tests --verify-ssr-trace)
add_test(NAME screen_space_reflection_gl42 COMMAND compute_pipeline_tests --verify-ssr-trace-raster)
set_tests_properties(screen_space_reflection_gl screen_space_reflection_gl42 PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60 SKIP_RETURN_CODE 77)
add_test(NAME scene_transmission_gl COMMAND compute_pipeline_tests --verify-transmission)
set_tests_properties(scene_transmission_gl PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60 SKIP_RETURN_CODE 77)
add_test(NAME analytic_fog_gl42 COMMAND compute_pipeline_tests --verify-analytic-fog)
set_tests_properties(analytic_fog_gl42 PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60 SKIP_RETURN_CODE 77)
add_test(NAME froxel_local_lighting_gl COMMAND compute_pipeline_tests --verify-local-light-fog)
set_tests_properties(froxel_local_lighting_gl PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60 SKIP_RETURN_CODE 77)
add_test(NAME transparent_fog_gl COMMAND compute_pipeline_tests --verify-transparent-fog)
set_tests_properties(transparent_fog_gl PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60 SKIP_RETURN_CODE 77)
add_test(NAME froxel_temporal_gl COMMAND compute_pipeline_tests --verify-froxel-history)
set_tests_properties(froxel_temporal_gl PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60 SKIP_RETURN_CODE 77)
add_test(NAME froxel_directional_gl COMMAND compute_pipeline_tests --verify-directional-fog)
set_tests_properties(froxel_directional_gl PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60 SKIP_RETURN_CODE 77)
add_test(NAME froxel_fog_gl COMMAND compute_pipeline_tests --verify-froxel-fog)
add_test(NAME froxel_fog_gl42 COMMAND compute_pipeline_tests --verify-froxel-fog-raster)
set_tests_properties(froxel_fog_gl froxel_fog_gl42 PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60 SKIP_RETURN_CODE 77)
add_test(NAME weighted_transparency_gl COMMAND compute_pipeline_tests --verify-weighted-transparency)
add_test(NAME weighted_transparency_gl43 COMMAND compute_pipeline_tests --verify-weighted-transparency-gl43)
add_test(NAME weighted_transparency_gl_half COMMAND compute_pipeline_tests --verify-weighted-transparency-half)
set_tests_properties(weighted_transparency_gl weighted_transparency_gl43 weighted_transparency_gl_half
    PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60 SKIP_RETURN_CODE 77)
add_test(NAME compute_sampled_textures_gl COMMAND compute_pipeline_tests --verify-compute-sampled)
set_tests_properties(compute_sampled_textures_gl PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60 SKIP_RETURN_CODE 77)
add_test(NAME compute_storage_image_gl COMMAND compute_pipeline_tests --verify-storage-image)
set_tests_properties(compute_storage_image_gl PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" SKIP_RETURN_CODE 77)
add_test(NAME compute_storage_volume_gl COMMAND compute_pipeline_tests --verify-storage-volume)
set_tests_properties(compute_storage_volume_gl PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60 SKIP_RETURN_CODE 77)
add_test(NAME shader_includes_gl COMMAND compute_pipeline_tests --verify-shader-includes)
set_tests_properties(shader_includes_gl PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60 SKIP_RETURN_CODE 77)
add_test(NAME shader_layout_gl COMMAND compute_pipeline_tests --verify-shader-layout)
set_tests_properties(shader_layout_gl PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60 SKIP_RETURN_CODE 77)
add_test(NAME external_upscaler_error_fallback COMMAND compute_pipeline_tests --verify-upscaler-errors)
set_tests_properties(external_upscaler_error_fallback PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60 SKIP_RETURN_CODE 77)
add_test(NAME volume_profile_gl42 COMMAND compute_pipeline_tests --verify-volume-profiles)
set_tests_properties(volume_profile_gl42 PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60 SKIP_RETURN_CODE 77)
add_test(NAME depth_of_field_lens_gl42 COMMAND compute_pipeline_tests --verify-optics)
set_tests_properties(depth_of_field_lens_gl42 PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60 SKIP_RETURN_CODE 77)
add_test(NAME scene_grade_gl42 COMMAND compute_pipeline_tests --verify-scene-grade-atlas)
add_test(NAME scene_grade_gl43 COMMAND compute_pipeline_tests --verify-scene-grade)
set_tests_properties(scene_grade_gl42 scene_grade_gl43 PROPERTIES
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60 SKIP_RETURN_CODE 77)
add_test(NAME filmic_gl42 COMMAND compute_pipeline_tests --verify-filmic)
set_tests_properties(filmic_gl42 PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60 SKIP_RETURN_CODE 77)
add_test(NAME auto_exposure_gl COMMAND compute_pipeline_tests --verify-auto-exposure)
add_test(NAME auto_exposure_gl42 COMMAND compute_pipeline_tests --verify-auto-exposure-raster)
set_tests_properties(auto_exposure_gl auto_exposure_gl42 PROPERTIES
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 100 SKIP_RETURN_CODE 77)
add_test(NAME luminance_meter_gl COMMAND compute_pipeline_tests --verify-luminance)
add_test(NAME luminance_meter_raster_gl42 COMMAND compute_pipeline_tests --verify-luminance-raster)
set_tests_properties(luminance_meter_gl luminance_meter_raster_gl42 PROPERTIES
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60 SKIP_RETURN_CODE 77)

if(BUILD_VULKAN)
    add_executable(backend_render_parity backend_render_parity.cpp
        ../src/Example/ViewerScene.cpp ../src/Example/ViewerSession.cpp ../src/Example/ViewerOrrery.cpp ../src/Example/ViewerProjects.cpp
        ../src/Example/ViewerIsland.cpp ../src/Example/OutdoorFoliage.cpp
        ../src/Example/FlyCameraController.cpp)
    set_property(TARGET backend_render_parity PROPERTY FOLDER "Tests")
    target_compile_definitions(backend_render_parity PRIVATE AA_BUILD_CONFIG="$<CONFIG>")
    target_include_directories(backend_render_parity PRIVATE ${glfw_INCLUDE_DIRS})
    target_link_libraries(backend_render_parity PRIVATE editing engine_opengl engine_vulkan ${glfw_LIBRARIES})
    if(MSVC)
        target_link_libraries(backend_render_parity PRIVATE legacy_stdio_definitions)
        target_compile_options(backend_render_parity PRIVATE /utf-8)
    endif()
    add_custom_command(TARGET backend_render_parity POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/src/3rdparty/assimp/lib/dll/assimp-vc142-mt.dll"
            "${VULKAN_SHADERC_DLL}" "${VULKAN_SPIRV_CROSS_DLL}"
            $<TARGET_FILE_DIR:backend_render_parity>)
    # 精确匹配旧测试名时，CTest 也会加入其余回归阶段。各阶段共用设备及日志路径。
    add_test(NAME backend_render_parity COMMAND backend_render_parity --parity-scene)
    set(parity_sections)
    foreach(section IN ITEMS deformation projection temporal wire_native wire_upscale submission)
        set(parity_section "backend_render_parity_${section}")
        add_test(NAME ${parity_section} COMMAND backend_render_parity --parity-${section})
        list(APPEND parity_sections ${parity_section})
    endforeach()
    set_tests_properties(${parity_sections} PROPERTIES FIXTURES_SETUP backend_parity_sections)
    set_tests_properties(backend_render_parity PROPERTIES FIXTURES_REQUIRED backend_parity_sections)
    set_tests_properties(backend_render_parity ${parity_sections} PROPERTIES
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60 RUN_SERIAL TRUE)
    add_test(NAME model_character_parity COMMAND backend_render_parity --verify-character-tick)
    set_tests_properties(model_character_parity PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60)
    set(viewer_character_project "${CMAKE_CURRENT_BINARY_DIR}/viewer-character.renderproj")
    add_test(NAME viewer_character_project_save COMMAND backend_render_parity
        --save-viewer-character "${viewer_character_project}")
    add_test(NAME viewer_character_project_reopen COMMAND backend_render_parity
        --open-viewer-character "${viewer_character_project}")
    set_tests_properties(viewer_character_project_save PROPERTIES FIXTURES_SETUP saved_viewer_character)
    set_tests_properties(viewer_character_project_reopen PROPERTIES FIXTURES_REQUIRED saved_viewer_character)
    set_tests_properties(viewer_character_project_save viewer_character_project_reopen PROPERTIES
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60 RUN_SERIAL TRUE)
    add_test(NAME viewer_project_switch COMMAND backend_render_parity
        --verify-viewer-project-switch "${CMAKE_CURRENT_BINARY_DIR}/viewer-project-switch")
    set_tests_properties(viewer_project_switch PROPERTIES
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60 RUN_SERIAL TRUE)
    add_test(NAME viewer_scene_offscreen COMMAND backend_render_parity
        --capture-viewer-gallery "${CMAKE_CURRENT_BINARY_DIR}/viewer-scene-offscreen")
    set_tests_properties(viewer_scene_offscreen PROPERTIES
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60 RUN_SERIAL TRUE)
    add_test(NAME directional_shadow_parity COMMAND backend_render_parity --verify-directional-shadow)
    set_tests_properties(directional_shadow_parity PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60)
    add_test(NAME directional_cascade_parity COMMAND backend_render_parity --verify-directional-cascades)
    set_tests_properties(directional_cascade_parity PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60)
    add_test(NAME directional_shadow_quality COMMAND backend_render_parity --verify-directional-shadow-quality)
    set_tests_properties(directional_shadow_quality PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60)
    add_test(NAME spot_shadow_parity COMMAND backend_render_parity --verify-spot-shadows)
    set_tests_properties(spot_shadow_parity PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60)
    add_test(NAME point_shadow_parity COMMAND backend_render_parity --verify-point-shadows)
    set_tests_properties(point_shadow_parity PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60)
    add_test(NAME local_light_units_parity COMMAND backend_render_parity --verify-local-light-units)
    set_tests_properties(local_light_units_parity PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60)
    add_test(NAME local_shadow_cache_parity COMMAND backend_render_parity --verify-local-shadow-cache)
    set_tests_properties(local_shadow_cache_parity PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60)
    add_test(NAME compute_ssbo_vulkan COMMAND backend_render_parity --verify-compute-ssbo)
    set_tests_properties(compute_ssbo_vulkan PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60 SKIP_RETURN_CODE 77)
    add_test(NAME cluster_light_list_vulkan COMMAND backend_render_parity --verify-cluster-list)
    set_tests_properties(cluster_light_list_vulkan PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60 SKIP_RETURN_CODE 77)
    add_test(NAME forward_plus_vulkan COMMAND backend_render_parity --verify-forward-plus)
    set_tests_properties(forward_plus_vulkan PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60 SKIP_RETURN_CODE 77)
    add_test(NAME ibl_cache_vulkan COMMAND backend_render_parity --verify-ibl-cache)
    set_tests_properties(ibl_cache_vulkan PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60 SKIP_RETURN_CODE 77)
    add_test(NAME pbr_grid_parity COMMAND backend_render_parity --verify-pbr-grid)
    set_tests_properties(pbr_grid_parity PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60)
    add_test(NAME opaque_color_vulkan COMMAND backend_render_parity --verify-opaque-color)
    set_tests_properties(opaque_color_vulkan PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60)
    add_test(NAME screen_space_ao_vulkan COMMAND backend_render_parity --verify-ssao)
    set_tests_properties(screen_space_ao_vulkan PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60)
    add_test(NAME screen_space_gtao_vulkan COMMAND backend_render_parity --verify-gtao)
    set_tests_properties(screen_space_gtao_vulkan PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60)
    add_test(NAME depth_hierarchy_vulkan COMMAND backend_render_parity --verify-hi-z)
    set_tests_properties(depth_hierarchy_vulkan PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60)
    add_test(NAME screen_space_reflection_vulkan COMMAND backend_render_parity --verify-ssr-trace)
    set_tests_properties(screen_space_reflection_vulkan PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60)
    add_test(NAME scene_transmission_vulkan COMMAND backend_render_parity --verify-transmission)
    set_tests_properties(scene_transmission_vulkan PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60)
    add_test(NAME analytic_fog_vulkan COMMAND backend_render_parity --verify-analytic-fog)
    set_tests_properties(analytic_fog_vulkan PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60)
    add_test(NAME froxel_local_lighting_vulkan COMMAND backend_render_parity --verify-local-light-fog)
    set_tests_properties(froxel_local_lighting_vulkan PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60 SKIP_RETURN_CODE 77)
    add_test(NAME transparent_fog_vulkan COMMAND backend_render_parity --verify-transparent-fog)
    set_tests_properties(transparent_fog_vulkan PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        TIMEOUT 90 SKIP_RETURN_CODE 77)
    add_test(NAME froxel_temporal_vulkan COMMAND backend_render_parity --verify-froxel-history)
    set_tests_properties(froxel_temporal_vulkan PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        TIMEOUT 90 SKIP_RETURN_CODE 77)
    add_test(NAME froxel_directional_vulkan COMMAND backend_render_parity --verify-directional-fog)
    set_tests_properties(froxel_directional_vulkan PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60 SKIP_RETURN_CODE 77)
    add_test(NAME froxel_fog_vulkan COMMAND backend_render_parity --verify-froxel-fog)
    set_tests_properties(froxel_fog_vulkan PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60)
    add_test(NAME weighted_transparency_vulkan COMMAND backend_render_parity --verify-weighted-transparency)
    set_tests_properties(weighted_transparency_vulkan PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60)
    add_test(NAME compute_sampled_textures_vulkan COMMAND backend_render_parity --verify-compute-sampled)
    set_tests_properties(compute_sampled_textures_vulkan PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60 SKIP_RETURN_CODE 77)
    add_test(NAME compute_storage_image_vulkan COMMAND backend_render_parity --verify-storage-image)
    set_tests_properties(compute_storage_image_vulkan PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60 SKIP_RETURN_CODE 77)
    add_test(NAME compute_storage_volume_vulkan COMMAND backend_render_parity --verify-storage-volume)
    set_tests_properties(compute_storage_volume_vulkan PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60 SKIP_RETURN_CODE 77)
    add_test(NAME shader_includes_vulkan COMMAND backend_render_parity --verify-shader-includes)
    set_tests_properties(shader_includes_vulkan PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60)
    add_test(NAME shader_layout_vulkan COMMAND backend_render_parity --verify-shader-layout)
    set_tests_properties(shader_layout_vulkan PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60)
    add_test(NAME graphics_pipeline_cache_vulkan COMMAND backend_render_parity --verify-pipeline-cache)
    set_tests_properties(graphics_pipeline_cache_vulkan PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60)
    add_test(NAME volume_profile_vulkan COMMAND backend_render_parity --verify-volume-profiles)
    set_tests_properties(volume_profile_vulkan PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60)
    add_test(NAME depth_of_field_lens_vulkan COMMAND backend_render_parity --verify-optics)
    set_tests_properties(depth_of_field_lens_vulkan PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60)
    add_test(NAME scene_grade_vulkan COMMAND backend_render_parity --verify-scene-grade)
    set_tests_properties(scene_grade_vulkan PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60)
    add_test(NAME display_color_parity COMMAND backend_render_parity --verify-display-color)
    set_tests_properties(display_color_parity PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60)
    add_test(NAME registered_display_effects COMMAND backend_render_parity
        --verify-display-effects "${CMAKE_CURRENT_BINARY_DIR}/registered-display-effects")
    set_tests_properties(registered_display_effects PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60 RUN_SERIAL TRUE)
    add_test(NAME auto_exposure_vulkan COMMAND backend_render_parity --verify-auto-exposure)
    set_tests_properties(auto_exposure_vulkan PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        TIMEOUT 100 SKIP_RETURN_CODE 77)
    add_test(NAME luminance_meter_vulkan COMMAND backend_render_parity --verify-luminance)
    set_tests_properties(luminance_meter_vulkan PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60 SKIP_RETURN_CODE 77)
    add_test(NAME shutter_blur_parity COMMAND backend_render_parity --verify-shutter)
    set_tests_properties(shutter_blur_parity PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60)
    add_test(NAME fxaa_quality_parity COMMAND backend_render_parity --verify-fxaa)
    set_tests_properties(fxaa_quality_parity PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60)
    add_test(NAME smaa_parity COMMAND backend_render_parity --verify-smaa)
    set_tests_properties(smaa_parity PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60)
    add_test(NAME spatial_aa_reference COMMAND backend_render_parity --verify-spatial-aa)
    set_tests_properties(spatial_aa_reference PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60)
    add_test(NAME aa_combinations COMMAND backend_render_parity --verify-aa-combinations)
    set_tests_properties(aa_combinations PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60)
    add_test(NAME render_scale_parity COMMAND backend_render_parity --verify-render-scale)
    set_tests_properties(render_scale_parity PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60)
    add_test(NAME taau_parity COMMAND backend_render_parity --verify-taau)
    set_tests_properties(taau_parity PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60)
    add_test(NAME external_upscaler_fallback COMMAND backend_render_parity --verify-upscaler-fallback)
    set_tests_properties(external_upscaler_fallback PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60)
    if(RENDER_ENGINE_FSR_SDK_ROOT)
        add_test(NAME fsr_vulkan COMMAND backend_render_parity --verify-fsr)
        set_tests_properties(fsr_vulkan PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 90 SKIP_RETURN_CODE 77)
    endif()
    if(RENDER_ENGINE_XESS_SDK_ROOT)
        add_test(NAME xess_vulkan COMMAND backend_render_parity --verify-xess)
        set_tests_properties(xess_vulkan PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 90 SKIP_RETURN_CODE 77)
    endif()
    if(RENDER_ENGINE_DLSS_SDK_ROOT)
        add_test(NAME dlss_vulkan COMMAND backend_render_parity --verify-dlss)
        set_tests_properties(dlss_vulkan PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 90 SKIP_RETURN_CODE 77)
    endif()
    add_test(NAME frame_gpu_timing COMMAND backend_render_parity --verify-gpu-timing)
    set_tests_properties(frame_gpu_timing PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60)
    add_test(NAME dynamic_resolution COMMAND backend_render_parity --verify-dynamic-resolution)
    set_tests_properties(dynamic_resolution PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60)
    if(BUILD_VIEWER)
        add_test(NAME vulkan_viewer_smoke COMMAND example --backend=vulkan --vulkan-smoke)
        add_test(NAME vulkan_viewer_scaled_smoke COMMAND example --backend=vulkan --vulkan-smoke --render-scale=0.67)
        add_test(NAME vulkan_viewer_taau_smoke COMMAND example --backend=vulkan --vulkan-smoke --render-scale=0.67 --taau)
        add_test(NAME vulkan_viewer_xess_smoke COMMAND example --backend=vulkan --vulkan-smoke --render-scale=0.67 --upscaler=xess)
        set_tests_properties(vulkan_viewer_smoke vulkan_viewer_scaled_smoke vulkan_viewer_taau_smoke vulkan_viewer_xess_smoke
            PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60)
        if(RENDER_ENGINE_FSR_SDK_ROOT)
            add_test(NAME vulkan_viewer_fsr_smoke COMMAND example --backend=vulkan --vulkan-smoke --render-scale=0.67 --upscaler=fsr)
            set_tests_properties(vulkan_viewer_fsr_smoke PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 90)
        endif()
        if(RENDER_ENGINE_DLSS_SDK_ROOT)
            add_test(NAME vulkan_viewer_dlss_smoke COMMAND example --backend=vulkan --vulkan-smoke --render-scale=0.67 --upscaler=dlss)
            set_tests_properties(vulkan_viewer_dlss_smoke PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 90)
        endif()
    endif()
endif()

if(BUILD_VIEWER)
    add_test(NAME model_viewer_gl COMMAND example --model-smoke)
    add_test(NAME model_close_gl COMMAND example --model-close-smoke)
    add_test(NAME viewer_clock_gl COMMAND example --session-clock-smoke)
    add_test(NAME viewer_window_recovery_gl COMMAND example --window-recovery-smoke)
    # 从正式模板渲染一帧，捕获子模块资源缺失或工程来源指纹失配。
    add_test(NAME windtide_template_gl COMMAND example --scene=windtide --no-ui --tick=120
        "--scene-snapshot=${CMAKE_CURRENT_BINARY_DIR}/windtide.ppm")
    add_test(NAME windtide_pbr_template_gl COMMAND example --scene=windtide-pbr --no-ui --tick=120
        "--scene-snapshot=${CMAKE_CURRENT_BINARY_DIR}/windtide-pbr.ppm")
    add_test(NAME showroom_template_gl COMMAND example --scene=showroom --no-ui --tick=12
        "--scene-snapshot=${CMAKE_CURRENT_BINARY_DIR}/showroom.ppm")
    set_tests_properties(model_viewer_gl model_close_gl viewer_clock_gl viewer_window_recovery_gl
        windtide_template_gl windtide_pbr_template_gl showroom_template_gl PROPERTIES
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60 RUN_SERIAL TRUE)
    if(BUILD_VULKAN)
        set(viewer_workbench_project "${CMAKE_CURRENT_BINARY_DIR}/viewer-workbench.renderproj")
        set(viewer_workbench_output "${CMAKE_CURRENT_BINARY_DIR}/viewer-workbench-replay")
        add_test(NAME viewer_project_ui_setup COMMAND backend_render_parity
            --save-viewer-workbench-fixture "${viewer_workbench_project}")
        add_test(NAME viewer_project_ui_gl COMMAND example
            "--project=${viewer_workbench_project}" "--project-ui-replay=${viewer_workbench_output}")
        add_test(NAME viewer_project_ui_vk COMMAND example --backend=vulkan --vk-validation
            "--project=${viewer_workbench_project}" "--project-ui-replay=${viewer_workbench_output}")
        foreach(backend IN ITEMS gl vk)
            set(viewport_args "")
            if(backend STREQUAL "vk")
                set(viewport_args --backend=vulkan --vk-validation)
            endif()
            add_test(NAME viewer_viewport_taau_${backend} COMMAND example ${viewport_args} --taau --render-scale=0.67
                "--project=${viewer_workbench_project}" "--project-ui-replay=${viewer_workbench_output}-taau")
        endforeach()
        set_tests_properties(viewer_project_ui_setup PROPERTIES FIXTURES_SETUP shared_viewer_project)
        set_tests_properties(viewer_project_ui_gl viewer_project_ui_vk viewer_viewport_taau_gl viewer_viewport_taau_vk PROPERTIES FIXTURES_REQUIRED shared_viewer_project)
        set_tests_properties(viewer_project_ui_setup viewer_project_ui_gl viewer_project_ui_vk viewer_viewport_taau_gl viewer_viewport_taau_vk PROPERTIES
            WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1" TIMEOUT 60 RUN_SERIAL TRUE)
        add_test(NAME model_viewer_vk COMMAND example --backend=vulkan --vk-validation --model-smoke)
        add_test(NAME model_close_vk COMMAND example --backend=vulkan --vk-validation --model-close-smoke)
        add_test(NAME viewer_clock_vk COMMAND example --backend=vulkan --vk-validation --session-clock-smoke)
        add_test(NAME vulkan_workbench_ui COMMAND example --backend=vulkan --vulkan-ui-smoke)
        add_test(NAME vulkan_workbench_ui_color COMMAND example --backend=vulkan --vulkan-ui-color-smoke)
        add_test(NAME vulkan_workbench_ui_srgb COMMAND example --backend=vulkan --vulkan-ui-srgb-smoke)
        add_test(NAME viewer_window_recovery_vk COMMAND example --backend=vulkan --window-recovery-smoke)
        add_test(NAME model_close_workbench_vk COMMAND example --backend=vulkan --vk-validation --model-close-workbench-smoke)
        set_tests_properties(model_viewer_vk model_close_vk viewer_clock_vk
            vulkan_workbench_ui vulkan_workbench_ui_color vulkan_workbench_ui_srgb
            viewer_window_recovery_vk model_close_workbench_vk PROPERTIES
            WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60 RUN_SERIAL TRUE)
        set_tests_properties(vulkan_workbench_ui vulkan_workbench_ui_color vulkan_workbench_ui_srgb
            viewer_window_recovery_vk model_close_workbench_vk
            PROPERTIES ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1")
        set_tests_properties(vulkan_workbench_ui_color vulkan_workbench_ui_srgb PROPERTIES SKIP_RETURN_CODE 77)
    endif()
endif()
