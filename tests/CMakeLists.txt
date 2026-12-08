find_package(glfw REQUIRED)
add_executable(material_pipeline_tests material_pipeline_tests.cpp ../src/Example/ViewerScene.cpp)
target_include_directories(material_pipeline_tests PRIVATE ${glfw_INCLUDE_DIRS})
target_link_libraries(material_pipeline_tests PRIVATE engine ${glfw_LIBRARIES})
if(MSVC)
    target_link_libraries(material_pipeline_tests PRIVATE legacy_stdio_definitions)
    target_compile_options(material_pipeline_tests PRIVATE /utf-8)
endif()
add_custom_command(TARGET material_pipeline_tests POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_SOURCE_DIR}/src/3rdparty/assimp/lib/dll/assimp-vc142-mt.dll"
        $<TARGET_FILE_DIR:material_pipeline_tests>)
add_test(NAME material_pipeline COMMAND material_pipeline_tests)
set_tests_properties(material_pipeline PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
