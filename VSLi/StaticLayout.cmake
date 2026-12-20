# 製品と同じ設定で寸法を埋め込み、ビルド時に読み出す。型やフラグの変更は通常の再コンパイルで追従する。
add_library(vsl-layout-probe OBJECT VSL/src/utils/layout_probe.cpp)
target_include_directories(vsl-layout-probe PRIVATE "$<TARGET_PROPERTY:VSL,INCLUDE_DIRECTORIES>")
target_compile_definitions(vsl-layout-probe PRIVATE "$<TARGET_PROPERTY:VSL,COMPILE_DEFINITIONS>")
target_compile_options(vsl-layout-probe PRIVATE "$<TARGET_PROPERTY:VSL,COMPILE_OPTIONS>")
set_target_properties(vsl-layout-probe PROPERTIES INTERPROCEDURAL_OPTIMIZATION OFF UNITY_BUILD OFF)

set(layout_dir "${CMAKE_CURRENT_BINARY_DIR}/layout/$<CONFIG>")
set(layout_header "${layout_dir}/VSL/utils/static_layout.hpp")
add_custom_command(OUTPUT "${layout_header}"
    COMMAND "${CMAKE_COMMAND}" "-DOBJECT=$<TARGET_OBJECTS:vsl-layout-probe>" "-DHEADER=${layout_header}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/ReadLayout.cmake"
    DEPENDS vsl-layout-probe $<TARGET_OBJECTS:vsl-layout-probe> ReadLayout.cmake StaticLayout.hpp.in
    VERBATIM)
add_custom_target(vsl-layout-header DEPENDS "${layout_header}")

set(layout_sources VSL/src/utils/static_layout.cpp VSL/src/lifetime/static_buffers.cpp)
target_sources(VSL PRIVATE ${layout_sources})
set_source_files_properties(${layout_sources} PROPERTIES INCLUDE_DIRECTORIES "${layout_dir}")
add_dependencies(VSL vsl-layout-header)

add_library(VSLStaticLayout INTERFACE)
add_library(VSL::StaticLayout ALIAS VSLStaticLayout)
set_target_properties(VSLStaticLayout PROPERTIES EXPORT_NAME StaticLayout)
target_link_libraries(VSLStaticLayout INTERFACE VSL)
target_include_directories(VSLStaticLayout INTERFACE
    "$<BUILD_INTERFACE:${layout_dir}>"
    "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/vsl-layout>")
add_dependencies(VSLStaticLayout vsl-layout-header)
install(TARGETS VSLStaticLayout EXPORT VSLTargets)
install(FILES "${layout_header}" "${VSL_HOME}/include/VSL/utils/typed_static_buffers.hpp"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/vsl-layout/VSL/utils")
