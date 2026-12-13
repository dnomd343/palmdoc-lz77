add_executable(palmdoc_test
    support/compression_fixture.cc
    support/codec_checks.cc
    compression_test.cc
    encoding_test.cc
    optimality_test.cc
    regression_test.cc
    decompression_test.cc)

set_target_properties(palmdoc_test PROPERTIES
    CXX_EXTENSIONS OFF
    RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")
target_link_libraries(palmdoc_test PRIVATE palmdoc::lz77 GTest::gtest_main)
target_compile_definitions(palmdoc_test PRIVATE GTEST_HAS_EXCEPTIONS=0)

if(MSVC)
    target_compile_options(palmdoc_test PRIVATE /W4 /EHs-c- /GR-)
    target_compile_definitions(palmdoc_test PRIVATE _HAS_EXCEPTIONS=0)
else()
    target_compile_options(palmdoc_test PRIVATE -Wall -Wextra -Wpedantic -fno-exceptions -fno-rtti)
endif()

if(NOT MSVC)
    target_compile_options(palmdoc_test PRIVATE -g -fsanitize=address,undefined
        -fno-sanitize-recover=all -fno-omit-frame-pointer)
    target_link_options(palmdoc_test PRIVATE -fsanitize=address,undefined)
endif()

include(GoogleTest)
gtest_discover_tests(palmdoc_test DISCOVERY_TIMEOUT 3 PROPERTIES LABELS core)
