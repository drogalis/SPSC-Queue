cmake_minimum_required(VERSION 3.20)
project(SPSC-Queue LANGUAGES CXX)

include(GNUInstallDirs)

add_library(${PROJECT_NAME} INTERFACE)
add_library(${PROJECT_NAME}::${PROJECT_NAME} ALIAS ${PROJECT_NAME})

target_compile_features(${PROJECT_NAME} INTERFACE cxx_std_20)

target_include_directories(${PROJECT_NAME} INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)

# ------------------------------
# Install library
export(
    TARGETS ${PROJECT_NAME}
    NAMESPACE ${PROJECT_NAME}::
    FILE "${PROJECT_NAME}Config.cmake"
)

if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    option(SPSC_QUEUE_BUILD_TESTS "Build SPSC-Queue tests" OFF)
    option(SPSC_QUEUE_BUILD_BENCHMARKS "Build SPSC-Queue benchmarks" OFF)
    option(SPSC_QUEUE_BUILD_EXAMPLES "Build SPSC-Queue examples" OFF)

    if(SPSC_QUEUE_BUILD_TESTS)
        enable_testing()
        add_subdirectory(tests)
    endif()

    if(SPSC_QUEUE_BUILD_BENCHMARKS)
        add_subdirectory(benchmarks)
    endif()

    if(SPSC_QUEUE_BUILD_EXAMPLES)
        add_subdirectory(examples)
    endif()

    install(
        DIRECTORY "include/"
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    )

    install(
        TARGETS ${PROJECT_NAME}
        EXPORT "${PROJECT_NAME}Config"
        INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    )

    install(
        EXPORT "${PROJECT_NAME}Config"
        NAMESPACE ${PROJECT_NAME}::
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/${PROJECT_NAME}"
    )
endif()
