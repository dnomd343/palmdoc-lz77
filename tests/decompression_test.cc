#include <gtest/gtest.h>

#include <array>
#include <span>
#include <vector>

#include "support/codec_checks.h"
#include "support/guarded_buffer.h"

namespace {

using palmdoc::Byte;
using palmdoc::Input;
using palmdoc::Error;
using test_support::CheckDecode;
using test_support::GuardedBuffer;

void CheckInvalid(const Input encoded) {
    const auto capacity = 5 * encoded.size();
    GuardedBuffer storage(capacity);
    const auto size = palmdoc::decompress(encoded, storage.Output());
    ASSERT_EQ(size, Error::MalformedInput);
    ASSERT_TRUE(storage.CheckGuards());
}

void CheckReference(const unsigned distance, const unsigned length) {
    SCOPED_TRACE(testing::Message() << "distance=" << distance << ", length=" << length);
    std::vector<Byte> encoded(distance);
    for (unsigned i = 0; i < distance; ++i)
        encoded[i] = static_cast<Byte>(65 + i % 26);
    auto expected = encoded;
    for (unsigned i = 0; i < length; ++i)
        expected.push_back(expected[i]);
    const unsigned code = 0x8000 | (distance << 3) | (length - 3);
    encoded.push_back(static_cast<Byte>(code >> 8));
    encoded.push_back(static_cast<Byte>(code));
    ASSERT_NO_FATAL_FAILURE(CheckDecode(encoded, expected));
}

TEST(Decompression, EmptyInput) {
    const auto size = palmdoc::decompress({}, {});
    ASSERT_FALSE(palmdoc::is_error(size));
    ASSERT_EQ(size, 0);
}

TEST(Decompression, RejectsZeroDistance) {
    for (unsigned length = 0; length < 8; ++length) {
        const std::array<Byte, 3> encoded {'A', 0x80, static_cast<Byte>(length)};
        ASSERT_NO_FATAL_FAILURE(CheckInvalid(encoded));
        ASSERT_NO_FATAL_FAILURE(CheckInvalid(std::span{encoded}.subspan(1)));
    }
}

TEST(Decompression, LiteralTokens) {
    std::vector<Byte> literals {0};
    for (unsigned value = 9; value < 128; ++value)
        literals.push_back(static_cast<Byte>(value));
    ASSERT_NO_FATAL_FAILURE(CheckDecode(literals, literals));
}

TEST(Decompression, SpacePairs) {
    for (unsigned value = 192; value <= 255; ++value) {
        SCOPED_TRACE(testing::Message() << "token=" << value);
        const std::array encoded {static_cast<Byte>(value)};
        const std::array<Byte, 2> expected {32, static_cast<Byte>(value ^ 128)};
        ASSERT_NO_FATAL_FAILURE(CheckDecode(encoded, expected));
    }
}

TEST(Decompression, RawGroups) {
    for (unsigned value = 0; value < 256; ++value) {
        SCOPED_TRACE(value);
        const std::array<Byte, 2> encoded {1, static_cast<Byte>(value)};
        ASSERT_NO_FATAL_FAILURE(CheckDecode(encoded, std::span{encoded}.subspan(1)));
    }
    for (unsigned length = 1; length <= 8; ++length) {
        constexpr std::array<Byte, 8> payload {128, 0, 1, 8, 9, 127, 192, 255};
        SCOPED_TRACE(testing::Message() << "length=" << length);
        const auto expected = std::span{payload}.first(length);
        std::vector<Byte> encoded {static_cast<Byte>(length)};
        encoded.insert(encoded.end(), expected.begin(), expected.end());
        ASSERT_NO_FATAL_FAILURE(CheckDecode(encoded, expected));
    }
}

TEST(Decompression, MixedTokenCapacity) {
    // Literal, raw group, space pair, then overlapping references (2, 4) and (1, 3).
    constexpr std::array<Byte, 11> encoded {'A', 4, 0, 1, 128, 255, 193, 0x80, 0x11, 0x80, 0x08};
    constexpr std::array<Byte, 14> expected {'A', 0, 1, 128, 255, ' ', 'A', ' ', 'A', ' ', 'A', 'A', 'A', 'A'};
    for (std::size_t capacity = 0; capacity <= 5 * encoded.size(); ++capacity) {
        SCOPED_TRACE(capacity);
        GuardedBuffer storage(capacity);
        const auto output = storage.Output();
        const auto size = palmdoc::decompress(encoded, output);
        ASSERT_TRUE(storage.CheckGuards());
        if (capacity < expected.size() || size == Error::OutputTooSmall) {
            ASSERT_LT(capacity, expected.size() + 9);
            ASSERT_EQ(size, Error::OutputTooSmall);
        } else {
            ASSERT_EQ(size, expected.size());
            ASSERT_TRUE(std::ranges::equal(output.first(size), expected));
        }
    }
    ASSERT_NO_FATAL_FAILURE(CheckDecode(encoded, expected));
    ASSERT_NO_FATAL_FAILURE(CheckDecode(encoded, expected, 1));
}

TEST(Decompression, CapacityBeforeValidation) {
    constexpr std::array<Byte, 2> encoded {'A', 0x80};
    constexpr auto capacity = 5 * encoded.size();
    GuardedBuffer storage(capacity);
    const auto output = storage.Output();
    const auto too_small = palmdoc::decompress(encoded, output.first(capacity - 1));
    EXPECT_EQ(too_small, Error::OutputTooSmall);
    EXPECT_TRUE(palmdoc::is_error(too_small));

    ASSERT_TRUE(storage.CheckUnwritten());

    const auto invalid = palmdoc::decompress(encoded, output);
    EXPECT_EQ(invalid, Error::MalformedInput);
    EXPECT_TRUE(palmdoc::is_error(invalid));

    ASSERT_TRUE(storage.CheckGuards());
}

TEST(Decompression, ReferenceBoundaries) {
    for (const unsigned distance : {
        1,  2,  3,  4,   5,   6,   7,   8,   9,   10,  11,  15,  16,   17,   31,   32,   33,
        63, 64, 65, 127, 128, 129, 255, 256, 257, 511, 512, 513, 1023, 1024, 1025, 2046, 2047})
        for (unsigned length = 3; length <= 10; ++length)
            ASSERT_NO_FATAL_FAILURE(CheckReference(distance, length));
}

TEST(Decompression, RejectsTruncatedTokens) {
    for (unsigned length = 1; length <= 8; ++length) {
        for (unsigned available = 0; available < length; ++available) {
            // Reject malformed tokens after a valid prefix.
            std::vector<Byte> encoded {'A', 0xc2, static_cast<Byte>(length)};
            encoded.insert(encoded.end(), available, 128);
            SCOPED_TRACE(testing::Message() << "raw length=" << length << ", available=" << available);
            ASSERT_NO_FATAL_FAILURE(CheckInvalid(encoded));
            ASSERT_NO_FATAL_FAILURE(CheckInvalid(std::span{encoded}.subspan(2)));
        }
    }
    for (unsigned lead = 128; lead <= 191; ++lead) {
        const std::array<Byte, 3> encoded {'A', 0xc2, static_cast<Byte>(lead)};
        ASSERT_NO_FATAL_FAILURE(CheckInvalid(encoded));
        ASSERT_NO_FATAL_FAILURE(CheckInvalid(std::span{encoded}.subspan(2)));
    }
}

TEST(Decompression, RejectsMissingHistory) {
    for (const unsigned distance : {1, 2, 10, 256, 2047}) {
        std::vector<Byte> encoded(distance - 1, 65);
        for (unsigned length = 0; length < 8; ++length) {
            SCOPED_TRACE(testing::Message() << "distance=" << distance << ", length=" << length + 3);
            const unsigned code = 0x8000 | (distance << 3) | length;
            encoded.resize(distance - 1);
            encoded.push_back(static_cast<Byte>(code >> 8));
            encoded.push_back(static_cast<Byte>(code));
            ASSERT_NO_FATAL_FAILURE(CheckInvalid(encoded));
        }
    }
}

} // namespace
