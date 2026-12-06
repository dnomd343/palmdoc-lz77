cmake_minimum_required(VERSION 3.16)
project(palmdoc_lz77 LANGUAGES CXX)

add_library(palmdoc_lz77_c STATIC bindings.cc)
target_compile_features(palmdoc_lz77_c PRIVATE cxx_std_20)
target_include_directories(palmdoc_lz77_c PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
set_target_properties(palmdoc_lz77_c PROPERTIES
    DEFINE_SYMBOL PALMDOC_SHARED_LIB
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON)

install(TARGETS palmdoc_lz77_c ARCHIVE DESTINATION lib)
