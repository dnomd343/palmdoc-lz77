cmake_minimum_required(VERSION 3.16)
project(palmdoc_lz77 VERSION 0.1.0 LANGUAGES CXX)

option(PALMDOC_ENABLE_TESTING "Build correctness tests" OFF)
option(PALMDOC_ENABLE_FUZZING "Build the libFuzzer targets" OFF)
option(PALMDOC_ENABLE_BENCHMARK "Build performance benchmarks" OFF)

option(PALMDOC_C_FFI "Build the C wrapper library" OFF)
option(PALMDOC_PYTHON_FFI "Build the Python FFI" OFF)

add_library(palmdoc_lz77 INTERFACE)
add_library(palmdoc::lz77 ALIAS palmdoc_lz77)
target_compile_features(palmdoc_lz77 INTERFACE cxx_std_20)
target_include_directories(palmdoc_lz77 INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/include")

if(IS_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/third_party")
    include(third_party/ThirdParty.cmake)
endif()

if(PALMDOC_ENABLE_TESTING)
    enable_testing()
    add_subdirectory(tests)
endif()

if(PALMDOC_ENABLE_FUZZING)
    add_subdirectory(tests/fuzz)
endif()

if(PALMDOC_ENABLE_BENCHMARK)
    add_subdirectory(benchmarks)
endif()

if(DEFINED CARGO_PKG_VERSION AND NOT "${CARGO_PKG_VERSION}" STREQUAL "${PROJECT_VERSION}")
    message(FATAL_ERROR "PalmDOC version mismatch: `${PROJECT_VERSION}` vs `${CARGO_PKG_VERSION}`")
endif()

if(PALMDOC_C_FFI)
    add_subdirectory(src/c_ffi)
endif()

if(PALMDOC_PYTHON_FFI)
    add_subdirectory(src/py_ffi)
endif()
