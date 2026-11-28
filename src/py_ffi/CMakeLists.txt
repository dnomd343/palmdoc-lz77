if(DEFINED SKBUILD_PROJECT_VERSION AND NOT "${SKBUILD_PROJECT_VERSION}" VERSION_EQUAL "${palmdoc_lz77_VERSION}")
    message(FATAL_ERROR "PalmDOC version mismatch: `${palmdoc_lz77_VERSION}` vs `${SKBUILD_PROJECT_VERSION}`")
endif()

nanobind_add_module(palmdoc_lz77_py NOMINSIZE LTO bindings.cc)
target_link_libraries(palmdoc_lz77_py PRIVATE palmdoc::lz77)
set_target_properties(palmdoc_lz77_py PROPERTIES
    CXX_EXTENSIONS OFF
    OUTPUT_NAME _core)

install(TARGETS palmdoc_lz77_py
    LIBRARY DESTINATION palmdoc_lz77
    RUNTIME DESTINATION palmdoc_lz77)
