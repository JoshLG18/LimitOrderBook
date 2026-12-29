cmake_minimum_required(VERSION 3.15)
project(LimitOrderBook)

set(CMAKE_CXX_STANDARD 20)

# vcpkg toolchain provides this
find_package(Catch2 CONFIG)  # optional: only needed for the tests target

# Main executable
include_directories(${CMAKE_SOURCE_DIR}/include)
add_executable(main src/main.cpp)

# Test executable
if(Catch2_FOUND)
    add_executable(tests tests/tests.cpp)
    target_link_libraries(tests PRIVATE Catch2::Catch2WithMain)
    target_include_directories(tests PRIVATE ${CMAKE_SOURCE_DIR})
endif()

# Benchmark (separate target; configure with -DCMAKE_BUILD_TYPE=Release)
add_executable(benchmark bench/benchmark.cpp)
target_include_directories(benchmark PRIVATE ${CMAKE_SOURCE_DIR}/include)
