#include <gtest/gtest.h>
#include <palmdoc/palmdoc_lz77.h>

#include <array>
#include <cstddef>
#include <vector>

#include "support/compression_fixture.h"

namespace {

using palmdoc::Byte;
using Encoding = test_support::CompressionFixture;

TEST_F(Encoding, SingleByteEncoding) {
    for (unsigned value = 0; value < 256; ++value) {
        SCOPED_TRACE(value);
        const Byte byte = static_cast<Byte>(value);
        const std::array input {byte};
        const bool literal = value == 0 || (value >= 9 && value <= 127);
        const std::array<Byte, 2> raw_token {1, byte};
        const auto expected = literal ? palmdoc::Input(input) : palmdoc::Input(raw_token);
        ASSERT_NO_FATAL_FAILURE(CheckEncoding(input, expected));
    }
}

TEST_F(Encoding, SpacePairBoundaries) {
    for (unsigned value = 0; value < 256; ++value) {
        SCOPED_TRACE(value);
        const std::array<Byte, 2> input {32, static_cast<Byte>(value)};
        if (value >= 64 && value <= 127) {
            const std::array expected {static_cast<Byte>(value + 128)};
            ASSERT_NO_FATAL_FAILURE(CheckEncoding(input, expected));
        } else {
            ASSERT_NO_FATAL_FAILURE(CheckCompress(input, Optimality::Optimal));
        }
    }
}

TEST_F(Encoding, ExactRawGroup) {
    constexpr std::array<Byte, 8> input {128, 129, 130, 131, 132, 133, 134, 135};
    constexpr std::array<Byte, 9> expected {8, 128, 129, 130, 131, 132, 133, 134, 135};
    ASSERT_NO_FATAL_FAILURE(CheckEncoding(input, expected));
}

TEST_F(Encoding, ShortRawTail) {
    constexpr std::array<Byte, 10> input {'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H', 128, 129};
    constexpr std::array<Byte, 11> expected {'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H', 2, 128, 129};
    ASSERT_NO_FATAL_FAILURE(CheckEncoding(input, expected));
}

TEST_F(Encoding, MaximumOverlappingReference) {
    const std::vector<Byte> input(11, 'A');
    constexpr std::array<Byte, 3> expected {'A', 0x80, 0x0f};
    ASSERT_NO_FATAL_FAILURE(CheckEncoding(input, expected));
}

TEST_F(Encoding, RawRunsAndOverlaps) {
    for (std::size_t length = 1; length <= 65; ++length) {
        SCOPED_TRACE(length);
        for (const Byte value : std::array<Byte, 4> {0, 1, 65, 255}) {
            SCOPED_TRACE(value);
            ASSERT_NO_FATAL_FAILURE(CheckCompress(std::vector(length, value), Optimality::Optimal));
        }
        std::vector<Byte> input(length);
        for (std::size_t i = 0; i < length; ++i)
            input[i] = static_cast<Byte>(128 + i);
        ASSERT_NO_FATAL_FAILURE(CheckCompress(input, Optimality::Optimal));
        for (std::size_t period = 2; period <= 10; ++period) {
            SCOPED_TRACE(period);
            for (std::size_t i = 0; i < length; ++i)
                input[i] = static_cast<Byte>(128 + i % period);
            ASSERT_NO_FATAL_FAILURE(CheckCompress(input, Optimality::Optimal));
        }
    }
}

} // namespace
