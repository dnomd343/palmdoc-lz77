add_executable(palmdoc_bench benchmark.cc)

set_target_properties(palmdoc_bench PROPERTIES
    CXX_EXTENSIONS OFF
    RUNTIME_OUTPUT_DIRECTORY "$<1:${PROJECT_BINARY_DIR}>")
target_link_libraries(palmdoc_bench PRIVATE palmdoc::lz77 benchmark::benchmark)

if(MSVC)
    target_compile_options(palmdoc_bench PRIVATE /W4 /EHs-c- /GR-)
    target_compile_definitions(palmdoc_bench PRIVATE _HAS_EXCEPTIONS=0)
else()
    target_compile_options(palmdoc_bench PRIVATE -Wall -Wextra -Wpedantic -fno-exceptions -fno-rtti)
endif()

if(NOT MSVC)
    target_compile_options(palmdoc_bench PRIVATE -march=native)
endif()

include(CheckIPOSupported)
check_ipo_supported(RESULT PALMDOC_IPO_SUPPORTED OUTPUT PALMDOC_IPO_MESSAGE LANGUAGES CXX)
if(PALMDOC_IPO_SUPPORTED)
    message(STATUS "Benchmark LTO enabled")
    set_property(TARGET palmdoc_bench PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
endif()
