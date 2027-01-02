cmake_minimum_required(VERSION 3.30)
project(AHOInstalledConsumer LANGUAGES CXX)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
option(CHECK_GPU "Build and run the GPU copy and Typed drawing checks" OFF)

find_package(AHO CONFIG REQUIRED)
add_executable(aho-consumer main.cpp)
target_link_libraries(aho-consumer PRIVATE AHO::AHOLi)

include(CTest)
add_test(NAME AHO.InstalledConsumer COMMAND aho-consumer)

if(CHECK_STATIC_LAYOUT)
    find_package(VSL CONFIG REQUIRED COMPONENTS StaticLayout)
    add_executable(layout-consumer layout.cpp)
    target_link_libraries(layout-consumer PRIVATE VSL::StaticLayout)
    add_test(NAME VSL.InstalledLayout COMMAND layout-consumer)
endif()

if(CHECK_GPU)
    add_executable(gpu-copy-consumer gpu_copy.cpp)
    target_link_libraries(gpu-copy-consumer PRIVATE AHO::AHOLi)
    if(CHECK_STATIC_LAYOUT)
        target_link_libraries(gpu-copy-consumer PRIVATE VSL::StaticLayout)
        target_compile_definitions(gpu-copy-consumer PRIVATE AHO_CONSUMER_STATIC_LAYOUT)
    endif()
    add_test(NAME VSL.InstalledBufferCopy COMMAND gpu-copy-consumer)

    # check_installed_package.py --gpu がコピーしたサンプルを、同じ CMake のままインストール済みのターゲットでビルドする。
    add_subdirectory(typed)
    add_test(NAME AHO.InstalledTypedExample COMMAND aho-typed-example --verify "${CMAKE_CURRENT_BINARY_DIR}/typed-captures")
    set_tests_properties(VSL.InstalledBufferCopy AHO.InstalledTypedExample PROPERTIES
        LABELS gpu RESOURCE_LOCK aho_graphics TIMEOUT 90
        # validation layer が有効なときに出る違反ログで失敗させる。
        FAIL_REGULAR_EXPRESSION "VUID-;Validation Error")
endif()
