cmake_minimum_required(VERSION 3.16)
project(high_performance_memory_manager LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(hpmm STATIC
    src/allocator.cpp
)

target_include_directories(hpmm PUBLIC include)

target_compile_definitions(hpmm PRIVATE $<$<CONFIG:Debug>:HPMM_DEBUG=1>)

add_executable(hpmm_bench bench/bench.cpp)

target_link_libraries(hpmm_bench PRIVATE hpmm)
