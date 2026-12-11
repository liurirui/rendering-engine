add_executable(render_graph_tests render_graph_tests.cpp)
set_property(TARGET render_graph_tests PROPERTY FOLDER "Tests")
target_link_libraries(render_graph_tests PRIVATE engine)
if(MSVC)
    target_compile_options(render_graph_tests PRIVATE /utf-8)
endif()
add_test(NAME render_graph COMMAND render_graph_tests)

find_package(glfw REQUIRED)
add_executable(material_pipeline_tests material_pipeline_tests.cpp
    ../src/Example/ViewerScene.cpp ../src/Example/FlyCameraController.cpp)
set_property(TARGET material_pipeline_tests PROPERTY FOLDER "Tests")
target_include_directories(material_pipeline_tests PRIVATE ${glfw_INCLUDE_DIRS})
target_link_libraries(material_pipeline_tests PRIVATE engine_opengl ${glfw_LIBRARIES})
if(MSVC)
    target_link_libraries(material_pipeline_tests PRIVATE legacy_stdio_definitions)
    target_compile_options(material_pipeline_tests PRIVATE /utf-8)
endif()
foreach(test_target IN ITEMS render_graph_tests material_pipeline_tests)
    add_custom_command(TARGET ${test_target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/src/3rdparty/assimp/lib/dll/assimp-vc142-mt.dll"
            $<TARGET_FILE_DIR:${test_target}>)
endforeach()
add_test(NAME material_pipeline COMMAND material_pipeline_tests)
set_tests_properties(material_pipeline PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

if(BUILD_VULKAN)
    add_executable(backend_render_parity backend_render_parity.cpp ../src/Example/ViewerScene.cpp)
    set_property(TARGET backend_render_parity PROPERTY FOLDER "Tests")
    target_compile_definitions(backend_render_parity PRIVATE AA_BUILD_CONFIG="$<CONFIG>")
    target_include_directories(backend_render_parity PRIVATE ${glfw_INCLUDE_DIRS})
    target_link_libraries(backend_render_parity PRIVATE engine_opengl engine_vulkan ${glfw_LIBRARIES})
    if(MSVC)
        target_link_libraries(backend_render_parity PRIVATE legacy_stdio_definitions)
        target_compile_options(backend_render_parity PRIVATE /utf-8)
    endif()
    add_custom_command(TARGET backend_render_parity POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/src/3rdparty/assimp/lib/dll/assimp-vc142-mt.dll"
            "${VULKAN_SHADERC_DLL}" "${VULKAN_SPIRV_CROSS_DLL}"
            $<TARGET_FILE_DIR:backend_render_parity>)
    add_test(NAME backend_render_parity COMMAND backend_render_parity)
    set_tests_properties(backend_render_parity PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60)
    add_test(NAME shutter_blur_parity COMMAND backend_render_parity --verify-shutter)
    set_tests_properties(shutter_blur_parity PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60)
    add_test(NAME fxaa_quality_parity COMMAND backend_render_parity --verify-fxaa)
    set_tests_properties(fxaa_quality_parity PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60)
    if(BUILD_VIEWER)
        add_test(NAME vulkan_viewer_smoke COMMAND example --backend=vulkan --vulkan-smoke)
        set_tests_properties(vulkan_viewer_smoke PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 60)
    endif()
endif()
