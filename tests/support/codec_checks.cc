#include "codec_checks.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <limits>
#include <vector>

#include "guarded_buffer.h"

namespace test_support {

using palmdoc::Byte;
using palmdoc::Input;
using palmdoc::Error;

static_assert(sizeof(palmdoc::Result) == 8);
static_assert(!palmdoc::is_error(0));
static_assert(!palmdoc::is_error(palmdoc::kErrorMin - 1));
static_assert(palmdoc::is_error(palmdoc::kErrorMin));
static_assert(palmdoc::is_error(palmdoc::Error::OutputTooSmall));
static_assert(palmdoc::is_error(palmdoc::Error::InvalidInput));

static_assert(noexcept(palmdoc::decompress(Input{}, palmdoc::Output{})));

// Independent cost oracle: enumerate every legal distance and token length.
std::size_t MinSize(const Input data) {
    std::vector<std::size_t> costs(data.size() + 1);
    for (std::size_t i = data.size(); i-- > 0;) {
        auto best = std::numeric_limits<std::size_t>::max();
        const auto c = data[i];
        if (c == 0 || (c >= 9 && c < 128)) best = 1 + costs[i + 1];
        if (c == 32 && i + 1 < data.size() && data[i + 1] >= 64 && data[i + 1] < 128)
            best = std::min(best, 1 + costs[i + 2]);
        for (unsigned length = 1; length <= 8 && i + length <= data.size(); ++length)
            best = std::min(best, 1 + length + costs[i + length]);
        for (std::size_t distance = 1; distance <= i && distance <= 2047; ++distance) {
            for (unsigned length = 1; length <= 10 && i + length <= data.size(); ++length) {
                if (data[i + length - 1] != data[i + length - 1 - distance]) break;
                if (length >= 3) best = std::min(best, 2 + costs[i + length]);
            }
        }
        costs[i] = best;
    }
    return costs[0];
}

// Interpret the format one byte at a time, using only the verified prefix as history.
void CheckStream(const Input encoded, const Input expected) {
    std::size_t written = 0;
    const auto check_byte = [&](const Byte byte) {
        ASSERT_LT(written, expected.size()) << "encoded stream yields too many bytes";
        ASSERT_EQ(byte, expected[written]) << "decoded byte at offset " << written;
        ++written;
    };

    for (std::size_t i = 0; i < encoded.size();) {
        SCOPED_TRACE(testing::Message() << "token offset=" << i);
        if (const unsigned token = encoded[i++]; token >= 1 && token <= 8) {
            ASSERT_LE(token, encoded.size() - i) << "truncated raw group";
            for (unsigned n = 0; n < token; ++n)
                ASSERT_NO_FATAL_FAILURE(check_byte(encoded[i++]));
        } else if (token < 128) {
            ASSERT_NO_FATAL_FAILURE(check_byte(static_cast<Byte>(token)));
        } else if (token >= 192) {
            ASSERT_NO_FATAL_FAILURE(check_byte(' '));
            ASSERT_NO_FATAL_FAILURE(check_byte(static_cast<Byte>(token ^ 128)));
        } else {
            ASSERT_LT(i, encoded.size()) << "truncated reference";
            const unsigned reference = ((token & 63) << 8) | encoded[i++];
            const unsigned distance = reference >> 3;
            const unsigned length = (reference & 7) + 3;
            ASSERT_NE(distance, 0u);
            ASSERT_LE(distance, written) << "reference exceeds decoded history";
            for (unsigned n = 0; n < length; ++n)
                ASSERT_NO_FATAL_FAILURE(check_byte(expected[written - distance]));
        }
    }
    ASSERT_EQ(written, expected.size());
}

void CheckDecode(const Input encoded, const Input expected, const std::size_t extra_capacity) {
    const auto capacity = 5 * encoded.size() + extra_capacity;
    GuardedBuffer storage(capacity);
    const auto output = storage.Output();
    const auto size = palmdoc::decompress(encoded, output);
    ASSERT_FALSE(palmdoc::is_error(size));
    ASSERT_LE(size, output.size());
    ASSERT_EQ(size, expected.size());
    ASSERT_TRUE(std::ranges::equal(expected, output.first(size))) << "decoded bytes differ";
    ASSERT_TRUE(storage.CheckGuards());
    if (extra_capacity > 0) ASSERT_TRUE(storage.CheckUnwritten(size));
}

} // namespace test_support
