cmake_minimum_required(VERSION 3.20)
project(palmdoc_lz77 VERSION 0.1.0 LANGUAGES CXX)

option(PALMDOC_ENABLE_TESTING "Build the GoogleTest correctness tests" ON)
option(PALMDOC_ENABLE_BENCHMARK "Build the Google Benchmark executable" OFF)

option(PALMDOC_PYTHON_FFI "Build the Python FFI" OFF)

add_library(palmdoc_lz77 INTERFACE)
add_library(palmdoc::lz77 ALIAS palmdoc_lz77)
target_compile_features(palmdoc_lz77 INTERFACE cxx_std_20)
target_include_directories(palmdoc_lz77 INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/include")

function(palmdoc_configure_target target)
    target_link_libraries(${target} PRIVATE palmdoc::lz77)
    set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF)

    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /EHs-c- /GR-)
        target_compile_definitions(${target} PRIVATE _HAS_EXCEPTIONS=0)
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -fno-exceptions -fno-rtti)
    else()
        message(FATAL_ERROR "PalmDOC tests and benchmarks require Clang, GCC or MSVC")
    endif()
endfunction()

include(third_party/ThirdParty.cmake)

if(PALMDOC_ENABLE_TESTING)
    enable_testing()
    add_subdirectory(tests)
endif()

if(PALMDOC_ENABLE_BENCHMARK)
    add_subdirectory(benchmarks)
endif()

if(PALMDOC_PYTHON_FFI)
    add_subdirectory(src/py_ffi)
endif()
