cmake_minimum_required(VERSION 3.15)
project(LimitOrderBook LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()

# The matching engine is header-only; everything links against this interface target
add_library(orderbook INTERFACE)
target_include_directories(orderbook INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
if(MSVC)
    target_compile_options(orderbook INTERFACE /W4)
else()
    target_compile_options(orderbook INTERFACE -Wall -Wextra -Wpedantic)
endif()

# Interactive CLI (no third-party dependencies)
add_executable(main src/main.cpp)
target_link_libraries(main PRIVATE orderbook)

# Throughput benchmark
add_executable(benchmark bench/benchmark.cpp)
target_link_libraries(benchmark PRIVATE orderbook)

# Unit tests (Catch2 is only needed here)
option(BUILD_TESTS "Build the unit tests (requires Catch2)" ON)
if(BUILD_TESTS)
    find_package(Catch2 3 CONFIG REQUIRED)
    include(CTest)
    include(Catch)
    add_executable(tests tests/tests.cpp tests/types_tests.cpp tests/orderbook_additions_tests.cpp tests/balance_tests.cpp tests/account_tests.cpp tests/exchange_tests.cpp tests/submit_tests.cpp tests/cancel_tests.cpp tests/apply_tests.cpp tests/depth_tests.cpp tests/random_tests.cpp)
    target_link_libraries(tests PRIVATE orderbook Catch2::Catch2WithMain)
    catch_discover_tests(tests)
endif()
