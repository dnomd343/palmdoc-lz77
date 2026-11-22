#pragma once

#include <palmdoc/palmdoc_lz77.h>

#include <cstddef>

namespace test_support {

// Independent format oracle, enumerating every legal token and history distance.
std::size_t MinSize(palmdoc::Input data);

// Wrap assertion helpers in ASSERT_NO_FATAL_FAILURE to propagate fatal failures.
void CheckStream(palmdoc::Input encoded, palmdoc::Input expected);

// With extra capacity, also check that bytes after the decoded output are untouched.
void CheckDecode(palmdoc::Input encoded, palmdoc::Input expected, std::size_t extra_capacity = 0);

} // namespace test_support
