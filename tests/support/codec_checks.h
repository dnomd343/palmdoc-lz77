#pragma once

#include <palmdoc/palmdoc_lz77.h>

#include <cstddef>

namespace test_support {

inline constexpr palmdoc::Input kEmptyInput {};
inline constexpr palmdoc::Output kEmptyOutput {};

// Minimum encoded size, computed independently by enumerating legal tokens and history distances.
[[nodiscard]] std::size_t MinSize(palmdoc::Input data);

// Call both assertion helpers below via ASSERT_NO_FATAL_FAILURE to stop the caller on failure.
// Independently interpret the encoded tokens and compare them with the expected bytes.
void CheckStream(palmdoc::Input encoded, palmdoc::Input expected);

// Check all output modes and ensure bytes after the decoded output are untouched.
void CheckDecode(palmdoc::Input encoded, palmdoc::Input expected, std::size_t extra_capacity = 0);

} // namespace test_support
