# xrprof — inline self-profiling library for OpenXR layers.
#
# This CMake is for the LIBRARY'S OWN dev + test build only. The layer DLLs do
# NOT use CMake: they consume xrprof by adding src/xrprof.cpp + include/ to their
# existing vcxproj (or linking the static lib). No build dependency is imposed on
# the layers -- see README.md.

cmake_minimum_required(VERSION 3.15)
project(xrprof CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# The library proper uses Win32 (QueryPerformanceCounter + QueryThreadCycleTime),
# so it only builds on Windows. Guarded so `cmake .. && cmake --build .` still
# builds + runs the pure tests on macOS/Linux CI.
if(WIN32)
    add_library(xrprof STATIC
        src/xrprof.cpp
        src/gpu_d3d11.cpp
        src/gpu_d3d12.cpp)
    target_include_directories(xrprof
        PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    # d3d11/d3d12 resolved when a consumer links this static lib; propagate them.
    target_link_libraries(xrprof PUBLIC d3d11 d3d12)
endif()

# Pure-logic tests: SpscRing + CSV formatting. No Win32/D3D -> build & run
# anywhere. They include the detail headers directly (no link to xrprof needed).
enable_testing()
add_executable(xrprof_tests tests/test_xrprof.cpp)
target_include_directories(xrprof_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
add_test(NAME xrprof_tests COMMAND xrprof_tests)
