add_executable(palmdoc_test
    support/compression_fixture.cc
    support/codec_checks.cc
    compression_test.cc
    encoding_test.cc
    regression_test.cc
    decompression_test.cc)

set_target_properties(palmdoc_test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")
palmdoc_configure_target(palmdoc_test)
target_link_libraries(palmdoc_test PRIVATE GTest::gtest_main)
target_compile_definitions(palmdoc_test PRIVATE GTEST_HAS_EXCEPTIONS=0)

if(NOT MSVC)
    target_compile_options(palmdoc_test PRIVATE -g -fsanitize=address,undefined
        -fno-sanitize-recover=all -fno-omit-frame-pointer)
    target_link_options(palmdoc_test PRIVATE -fsanitize=address,undefined)
endif()

include(GoogleTest)
gtest_discover_tests(palmdoc_test DISCOVERY_MODE PRE_TEST DISCOVERY_TIMEOUT 30)
