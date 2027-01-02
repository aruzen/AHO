find_program(AHO_TYPED_GLSLC NAMES glslc HINTS "$ENV{VULKAN_SDK}/bin" REQUIRED)
set(typed_shaders)
foreach(shader scene.vert scene.frag)
    set(output "${CMAKE_CURRENT_BINARY_DIR}/shaders/${shader}.spv")
    add_custom_command(OUTPUT "${output}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/shaders"
        COMMAND "${AHO_TYPED_GLSLC}" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${shader}" -o "${output}"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${shader}" VERBATIM)
    list(APPEND typed_shaders "${output}")
endforeach()
add_custom_target(aho-typed-example-shaders DEPENDS ${typed_shaders})
add_executable(aho-typed-example main.cpp scene.cpp scene.hpp)
add_dependencies(aho-typed-example aho-typed-example-shaders)
target_compile_definitions(aho-typed-example PRIVATE AHO_TYPED_SHADER_DIR="${CMAKE_CURRENT_BINARY_DIR}/shaders")
# 開発ツリーでもインストール済み package でも、公開ターゲットから include と依存を得る。
target_link_libraries(aho-typed-example PRIVATE AHO::AHOLi)
if(TARGET VSL::StaticLayout)
    target_link_libraries(aho-typed-example PRIVATE VSL::StaticLayout)
    target_compile_definitions(aho-typed-example PRIVATE AHO_TYPED_STATIC_LAYOUT)
endif()
set_target_properties(aho-typed-example PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
if(COMMAND aho_copy_windows_runtime)
    aho_copy_windows_runtime()
endif()
