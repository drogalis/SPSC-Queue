# ==============================================================
# Tests
# ==============================================================

cmake_minimum_required(VERSION 3.20)
project(SPSCQueueTests LANGUAGES CXX)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

cmake_path(GET CMAKE_CURRENT_SOURCE_DIR PARENT_PATH SPSC_QUEUE_ROOT_DIR)

if(NOT TARGET SPSC-Queue::SPSC-Queue)
    add_subdirectory("${SPSC_QUEUE_ROOT_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/SPSC-Queue")
endif()

find_package(Threads REQUIRED)

add_executable(${PROJECT_NAME} spsc-queue-test.cpp)
target_link_libraries(${PROJECT_NAME} PRIVATE SPSC-Queue::SPSC-Queue Threads::Threads)

include("${SPSC_QUEUE_ROOT_DIR}/cmake/CompilerWarnings.cmake")
include("${SPSC_QUEUE_ROOT_DIR}/cmake/Sanitizers.cmake")

spsc_queue_set_warnings(${PROJECT_NAME})
spsc_queue_enable_sanitizers(${PROJECT_NAME})

if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    enable_testing()
endif()

add_test(NAME ${PROJECT_NAME} COMMAND ${PROJECT_NAME})

add_executable(SPSCQueueThreadsTests spsc-queue-threads-test.cpp)
target_link_libraries(SPSCQueueThreadsTests PRIVATE SPSC-Queue::SPSC-Queue Threads::Threads)
spsc_queue_set_warnings(SPSCQueueThreadsTests)
spsc_queue_enable_sanitizers(SPSCQueueThreadsTests)
add_test(NAME SPSCQueueThreadsTests COMMAND SPSCQueueThreadsTests)
set_tests_properties(SPSCQueueThreadsTests PROPERTIES TIMEOUT 10)
