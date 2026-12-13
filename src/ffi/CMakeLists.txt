add_library(palmdoc_lz77_ffi STATIC bindings.cc)
add_library(palmdoc::lz77_ffi ALIAS palmdoc_lz77_ffi)
target_link_libraries(palmdoc_lz77_ffi PRIVATE palmdoc::lz77)
target_include_directories(palmdoc_lz77_ffi PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
set_target_properties(palmdoc_lz77_ffi PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON)

if(MSVC)
    target_compile_options(palmdoc_lz77_ffi PRIVATE /GR- /EHs-c-)
    target_compile_definitions(palmdoc_lz77_ffi PRIVATE _HAS_EXCEPTIONS=0)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(palmdoc_lz77_ffi PRIVATE
        -fno-rtti -fno-exceptions
        -fno-unwind-tables -fno-asynchronous-unwind-tables)
endif()

install(TARGETS palmdoc_lz77_ffi ARCHIVE DESTINATION lib)
