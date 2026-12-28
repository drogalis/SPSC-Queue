include_guard(GLOBAL)

set(SPSC_QUEUE_SANITIZE "" CACHE STRING
    "Comma-separated list of sanitizers for tests (e.g. address,undefined or thread)")

function(spsc_queue_enable_sanitizers target_name)
  if(NOT SPSC_QUEUE_SANITIZE)
    return()
  endif()

  if(NOT MSVC AND (CMAKE_CXX_COMPILER_ID STREQUAL "GNU" OR CMAKE_CXX_COMPILER_ID MATCHES ".*Clang"))
    string(REPLACE ";" "," _sanitizers "${SPSC_QUEUE_SANITIZE}")
    target_compile_options(
      ${target_name}
      PRIVATE -fsanitize=${_sanitizers} -fno-omit-frame-pointer -fno-sanitize-recover=all)
    target_link_options(${target_name} PRIVATE -fsanitize=${_sanitizers})
  else()
    message(AUTHOR_WARNING "Sanitizers not configured for CXX compiler: '${CMAKE_CXX_COMPILER_ID}'")
  endif()
endfunction()
