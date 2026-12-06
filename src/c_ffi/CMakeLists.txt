add_library(palmdoc_lz77_c STATIC bindings.cc)
add_library(palmdoc::lz77_c ALIAS palmdoc_lz77_c)
target_link_libraries(palmdoc_lz77_c PRIVATE palmdoc::lz77)
target_include_directories(palmdoc_lz77_c PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
set_target_properties(palmdoc_lz77_c PROPERTIES
    DEFINE_SYMBOL PALMDOC_SHARED_LIB
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON)

if(MSVC)
    target_compile_options(palmdoc_lz77_c PRIVATE /GR- /EHs-c-)
    target_compile_definitions(palmdoc_lz77_c PRIVATE _HAS_EXCEPTIONS=0)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(palmdoc_lz77_c PRIVATE
        -fno-rtti -fno-exceptions
        -fno-unwind-tables -fno-asynchronous-unwind-tables)
else()
    message(FATAL_ERROR "PalmDOC C wrapper requires Clang, GCC or MSVC")
endif()

install(TARGETS palmdoc_lz77_c ARCHIVE DESTINATION lib)

if(PALMDOC_ENABLE_TESTING)
    add_executable(palmdoc_c_test tests/contract.c bindings.cc)
    target_compile_features(palmdoc_c_test PRIVATE c_std_99)
    set_target_properties(palmdoc_c_test PROPERTIES C_EXTENSIONS OFF CXX_EXTENSIONS OFF)
    target_include_directories(palmdoc_c_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_link_libraries(palmdoc_c_test PRIVATE palmdoc::lz77 unity::framework)

    if(MSVC)
        target_compile_options(palmdoc_c_test PRIVATE /W4)
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(palmdoc_c_test PRIVATE -Wall -Wextra -Wpedantic
            -g -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
        target_link_options(palmdoc_c_test PRIVATE -fsanitize=address,undefined)
    endif()

    add_test(NAME palmdoc_lz77_c.contract COMMAND palmdoc_c_test)
    set_tests_properties(palmdoc_lz77_c.contract PROPERTIES LABELS c_ffi)
endif()

if(PALMDOC_ENABLE_BENCHMARK)
    add_subdirectory(benchmarks)
endif()
