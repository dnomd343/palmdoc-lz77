add_executable(palmdoc_bench benchmark.cc)

set_target_properties(palmdoc_bench PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}>")
target_link_libraries(palmdoc_bench PRIVATE benchmark::benchmark)
palmdoc_configure_target(palmdoc_bench)

if(NOT MSVC)
    target_compile_options(palmdoc_bench PRIVATE -march=native)
endif()

include(CheckIPOSupported)
check_ipo_supported(RESULT PALMDOC_IPO_SUPPORTED OUTPUT PALMDOC_IPO_MESSAGE LANGUAGES CXX)
if(PALMDOC_IPO_SUPPORTED)
    set_property(TARGET palmdoc_bench PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
else()
    message(STATUS "Benchmark LTO unavailable: ${PALMDOC_IPO_MESSAGE}")
endif()
