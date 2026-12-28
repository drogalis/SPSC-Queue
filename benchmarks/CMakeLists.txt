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

# Mark optional third-party benchmark headers as SYSTEM so project warning
# flags do not trigger on third-party code.
foreach(_header IN ITEMS
    "rigtorp/SPSCQueue.h"
    "boost/lockfree/spsc_queue.hpp"
    "folly/ProducerConsumerQueue.h"
    "readerwriterqueue/readerwriterqueue.h")
    string(MAKE_C_IDENTIFIER "${_header}" _var)
    find_path(SPSC_QUEUE_BENCH_${_var}_INCLUDE_DIR "${_header}")
    mark_as_advanced(SPSC_QUEUE_BENCH_${_var}_INCLUDE_DIR)
    if(SPSC_QUEUE_BENCH_${_var}_INCLUDE_DIR)
        target_include_directories(${PROJECT_NAME} SYSTEM PRIVATE
            "${SPSC_QUEUE_BENCH_${_var}_INCLUDE_DIR}")
    endif()
endforeach()

include("${SPSC_QUEUE_ROOT_DIR}/cmake/CompilerWarnings.cmake")
spsc_queue_set_warnings(${PROJECT_NAME})
