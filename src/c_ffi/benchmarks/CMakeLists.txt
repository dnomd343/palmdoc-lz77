add_executable(palmdoc_c_bench benchmark.cc ../bindings.cc)
target_include_directories(palmdoc_c_bench PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../include")
target_link_libraries(palmdoc_c_bench PRIVATE benchmark::benchmark palmdoc::lz77)
set_target_properties(palmdoc_c_bench PROPERTIES
    CXX_EXTENSIONS OFF RUNTIME_OUTPUT_DIRECTORY "$<1:${PROJECT_BINARY_DIR}>")

if(MSVC)
    target_compile_options(palmdoc_c_bench PRIVATE /W4 /EHs-c- /GR-)
    target_compile_definitions(palmdoc_c_bench PRIVATE _HAS_EXCEPTIONS=0)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(palmdoc_c_bench PRIVATE -Wall -Wextra -Wpedantic
        -fno-exceptions -fno-rtti -march=native)
else()
    message(FATAL_ERROR "PalmDOC benchmarks require Clang, GCC or MSVC")
endif()

include(CheckIPOSupported)
check_ipo_supported(RESULT PALMDOC_C_IPO_SUPPORTED LANGUAGES CXX)
if(PALMDOC_C_IPO_SUPPORTED)
    set_property(TARGET palmdoc_c_bench benchmark PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
endif()
