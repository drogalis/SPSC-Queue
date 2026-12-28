# ==============================================================
# Benchmarks
# ==============================================================

cmake_minimum_required(VERSION 3.20)
project(SPSC-Queue-Benchmark LANGUAGES CXX)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# The results of a build without optimisation mean nothing
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()

cmake_path(GET CMAKE_CURRENT_SOURCE_DIR PARENT_PATH SPSC_QUEUE_ROOT_DIR)

if(NOT TARGET SPSC-Queue::SPSC-Queue)
    add_subdirectory("${SPSC_QUEUE_ROOT_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/SPSC-Queue")
endif()

find_package(Threads REQUIRED)

add_executable(${PROJECT_NAME} spsc-queue-benchmark.cpp)
target_link_libraries(${PROJECT_NAME} PRIVATE SPSC-Queue::SPSC-Queue Threads::Threads)

include("${SPSC_QUEUE_ROOT_DIR}/cmake/CompilerWarnings.cmake")
spsc_queue_set_warnings(${PROJECT_NAME})
