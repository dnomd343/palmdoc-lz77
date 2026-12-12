if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang" OR MSVC)
    message(FATAL_ERROR "Fuzzing requires Clang with the libFuzzer, ASan and UBSan runtimes")
endif()

add_executable(palmdoc_fuzz codec.cc)
target_link_libraries(palmdoc_fuzz PRIVATE palmdoc::lz77)
target_compile_options(palmdoc_fuzz PRIVATE -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all)
target_link_options(palmdoc_fuzz PRIVATE -fsanitize=fuzzer,address,undefined)
set_target_properties(palmdoc_fuzz PROPERTIES RUNTIME_OUTPUT_DIRECTORY "$<1:${PROJECT_BINARY_DIR}>")
