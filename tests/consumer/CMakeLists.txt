cmake_minimum_required(VERSION 3.20)
project(SPSCQueueConsumer LANGUAGES CXX)

option(SPSC_QUEUE_USE_SUBDIRECTORY
    "Consume SPSC-Queue via add_subdirectory instead of find_package" OFF)

if(SPSC_QUEUE_USE_SUBDIRECTORY)
    set(SPSC_QUEUE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../.."
        CACHE PATH "Path to SPSC-Queue source directory")
    add_subdirectory("${SPSC_QUEUE_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/SPSC-Queue")
else()
    find_package(SPSC-Queue CONFIG REQUIRED)
endif()

add_executable(spsc-queue-consumer main.cpp)
target_link_libraries(spsc-queue-consumer PRIVATE SPSC-Queue::SPSC-Queue)
