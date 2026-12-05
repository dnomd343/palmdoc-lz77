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
