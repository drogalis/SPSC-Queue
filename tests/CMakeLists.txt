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

myproject_set_project_warnings(${PROJECT_NAME} TRUE "X" "" "" "X")
myproject_enable_sanitizers(${PROJECT_NAME} TRUE TRUE TRUE FALSE FALSE)

# we cannot analyse results without gcov
# find_program(GCOV_PATH gcov)
# if(NOT GCOV_PATH)
#   message(FATAL_ERROR "Code coverage analysis requires gcov!")
# endif()
