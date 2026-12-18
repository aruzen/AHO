cmake_minimum_required(VERSION 3.30)
project(AHOInstalledConsumer LANGUAGES CXX)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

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
