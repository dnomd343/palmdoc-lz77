#include <gtest/gtest.h>
#include <palmdoc/palmdoc_lz77.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <initializer_list>
#include <random>
#include <span>
#include <vector>

#include "support/codec_checks.h"
#include "support/guarded_buffer.h"
#include "support/random_bytes.h"

namespace {

using palmdoc::Byte;
using palmdoc::Error;
using palmdoc::Input;
using test_support::CheckDecode;
using test_support::CheckStream;
using test_support::GuardedBuffer;
using test_support::kRandomSeed;

using Decode = palmdoc::Result (*)(Input, palmdoc::Output) noexcept;
constexpr std::array kDecoders {
    static_cast<Decode>(palmdoc::decompress),
    palmdoc::decompress<true>,
    palmdoc::decompress<false>,
};

void CheckInvalid(const Input encoded, const Error expected) {
    for (std::size_t mode = 0; mode < kDecoders.size(); ++mode) {
        SCOPED_TRACE(testing::Message() << "decode mode=" << mode);
        GuardedBuffer storage(encoded.size() * 5);
        ASSERT_EQ(kDecoders[mode](encoded, storage.Output()), expected);
        ASSERT_TRUE(storage.CheckGuards());
    }
}

// Between the decoded size and the guaranteed capacity, either success or OutputTooSmall is valid.
void CheckCapacities(const Input encoded, const Input expected) {
    const auto guaranteed = std::min(encoded.size() * 5, expected.size() + 9);
    for (std::size_t mode = 0; mode < 2; ++mode) {
        for (std::size_t capacity = 0; capacity <= encoded.size() * 5 + 1; ++capacity) {
            SCOPED_TRACE(testing::Message() << "decode mode=" << mode << ", capacity=" << capacity);
            GuardedBuffer storage(capacity);
            const auto result = kDecoders[mode](encoded, storage.Output());
            ASSERT_TRUE(storage.CheckGuards());
            if (capacity < expected.size()) {
                ASSERT_EQ(result, Error::OutputTooSmall);
            } else if (capacity < guaranteed && result == Error::OutputTooSmall) {
                continue;
            } else {
                ASSERT_EQ(result, expected.size());
                ASSERT_TRUE(std::ranges::equal(expected, storage.Output().first(result)));
                ASSERT_TRUE(storage.CheckUnwritten(result));
            }
        }
    }
}

// Build reference tokens independently of the production encoder.
void AppendReference(std::vector<Byte> &encoded, const unsigned distance, const unsigned length) {
    const unsigned code = 0x8000 | (distance << 3) | (length - 3);
    encoded.push_back(static_cast<Byte>(code >> 8));
    encoded.push_back(static_cast<Byte>(code));
}

void CheckReference(const unsigned distance, const unsigned length) {
    SCOPED_TRACE(testing::Message() << "distance=" << distance << ", length=" << length);
    std::vector<Byte> encoded(distance);
    for (unsigned i = 0; i < distance; ++i)
        encoded[i] = static_cast<Byte>(65 + i % 26);
    auto expected = encoded;
    for (unsigned i = 0; i < length; ++i)
        expected.push_back(expected[i]);
    AppendReference(encoded, distance, length);
    ASSERT_NO_FATAL_FAILURE(CheckDecode(encoded, expected));
}

TEST(Decompression, EmptyInput) {
    for (const auto decode : kDecoders) {
        EXPECT_EQ(decode({}, {}), 0);
    }
    ASSERT_NO_FATAL_FAILURE(CheckDecode({}, {}));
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
        ASSERT_NO_FATAL_FAILURE(CheckDecode(encoded, std::span(encoded).subspan(1)));
    }
    for (unsigned length = 1; length <= 8; ++length) {
        constexpr std::array<Byte, 8> payload {128, 0, 1, 8, 9, 127, 192, 255};
        SCOPED_TRACE(testing::Message() << "length=" << length);
        const auto expected = std::span(payload).first(length);
        std::vector encoded {static_cast<Byte>(length)};
        encoded.insert(encoded.end(), expected.begin(), expected.end());
        ASSERT_NO_FATAL_FAILURE(CheckDecode(encoded, expected));
    }
}

TEST(Decompression, ReferenceBoundaries) {
    constexpr unsigned distances[] = {
        1,  2,  3,  4,   5,   6,   7,   8,   9,   10,  11,  15,  16,   17,   31,   32,   33,
        63, 64, 65, 127, 128, 129, 255, 256, 257, 511, 512, 513, 1023, 1024, 1025, 2046, 2047,
    };
    for (const unsigned distance : distances) {
        for (unsigned length = 3; length <= 10; ++length)
            ASSERT_NO_FATAL_FAILURE(CheckReference(distance, length));
    }
}

TEST(Decompression, GeneratedTokenSequences) {
    std::mt19937 rng(kRandomSeed);
    for (unsigned sample = 0; sample < 32; ++sample) {
        SCOPED_TRACE(sample);
        std::vector<Byte> encoded {'A'};
        auto expected = encoded;
        for (unsigned token = 0; token < 512; ++token) {
            switch (rng() % 4) {
                case 0: {
                    const auto value = rng() % 120;
                    const auto byte = static_cast<Byte>(value == 0 ? 0 : value + 8);
                    encoded.push_back(byte);
                    expected.push_back(byte);
                    break;
                }
                case 1: {
                    const auto length = 1 + rng() % 8;
                    encoded.push_back(static_cast<Byte>(length));
                    for (unsigned i = 0; i < length; ++i) {
                        const auto byte = static_cast<Byte>(rng());
                        encoded.push_back(byte);
                        expected.push_back(byte);
                    }
                    break;
                }
                case 2: {
                    const auto byte = static_cast<Byte>(64 + rng() % 64);
                    encoded.push_back(static_cast<Byte>(byte + 128));
                    expected.push_back(' ');
                    expected.push_back(byte);
                    break;
                }
                default: {
                    const auto max_distance = std::min<std::size_t>(2047, expected.size());
                    const auto distance = 1 + static_cast<unsigned>(rng() % max_distance);
                    const auto length = 3 + static_cast<unsigned>(rng() % 8);
                    AppendReference(encoded, distance, length);
                    for (unsigned i = 0; i < length; ++i)
                        expected.push_back(expected[expected.size() - distance]);
                    break;
                }
            }
        }
        // Include raw bytes and references the compressor may encode differently.
        ASSERT_NO_FATAL_FAILURE(CheckStream(encoded, expected));
        ASSERT_NO_FATAL_FAILURE(CheckDecode(encoded, expected));
    }
}

TEST(Decompression, MixedTokenCapacity) {
    // Literal, raw group, space pair, and two overlapping references.
    constexpr std::array<Byte, 11> encoded {'A', 4, 0, 1, 128, 255, 193, 0x80, 0x11, 0x80, 0x08};
    constexpr std::array<Byte, 14> expected {'A', 0, 1, 128, 255, ' ', 'A', ' ', 'A', ' ', 'A', 'A', 'A', 'A'};
    ASSERT_NO_FATAL_FAILURE(CheckCapacities(encoded, expected));
    ASSERT_NO_FATAL_FAILURE(CheckDecode(encoded, expected));
    ASSERT_NO_FATAL_FAILURE(CheckDecode(encoded, expected, 1));
}

TEST(Decompression, TokenCapacityBoundaries) {
    for (const unsigned prefix : {0, 1, 9, 10, 11}) { // around the ten-byte reservation
        for (unsigned token = 0; token < 256; ++token) {
            if (token >= 128 && token < 192) continue;
            std::vector<Byte> encoded(prefix, 'A');
            auto expected = encoded;
            encoded.push_back(static_cast<Byte>(token));
            if (token >= 1 && token <= 8) {
                encoded.insert(encoded.end(), token, 255);
                expected.insert(expected.end(), token, 255);
            } else if (token >= 192) {
                expected.push_back(' ');
                expected.push_back(static_cast<Byte>(token ^ 128));
            } else {
                expected.push_back(static_cast<Byte>(token));
            }
            SCOPED_TRACE(testing::Message() << "prefix=" << prefix << ", token=" << token);
            ASSERT_NO_FATAL_FAILURE(CheckCapacities(encoded, expected));
        }
    }
    for (unsigned distance = 1; distance <= 11; ++distance) {
        for (unsigned length = 3; length <= 10; ++length) {
            std::vector<Byte> encoded(distance, 'A');
            AppendReference(encoded, distance, length);
            SCOPED_TRACE(testing::Message() << "distance=" << distance << ", length=" << length);
            ASSERT_NO_FATAL_FAILURE(CheckCapacities(encoded, std::vector<Byte>(distance + length, 'A')));
        }
    }
}

TEST(Decompression, BelowWorstCaseCapacity) {
    std::vector<Byte> encoded(500, 'A');
    for (unsigned i = 0; i < 250; ++i) {
        encoded.push_back(0x80);
        encoded.push_back(0x0f);
    }
    ASSERT_EQ(encoded.size(), 1000);

    GuardedBuffer storage(3500);
    EXPECT_EQ(palmdoc::decompress(encoded, storage.Output()), 3000);
    EXPECT_TRUE(std::ranges::all_of(storage.Output().first(3000), [](Byte c) { return c == 'A'; }));
    EXPECT_TRUE(storage.CheckUnwritten(3000));

    GuardedBuffer tight(3009);
    ASSERT_EQ(palmdoc::decompress<true>(encoded, tight.Output()), 3000);
    EXPECT_TRUE(std::ranges::all_of(tight.Output().first(3000), [](Byte c) { return c == 'A'; }));
    EXPECT_TRUE(tight.CheckUnwritten(3000));

    GuardedBuffer short_output(2999);
    EXPECT_EQ(palmdoc::decompress<true>(encoded, short_output.Output()), Error::OutputTooSmall);
    EXPECT_TRUE(short_output.CheckGuards());

    GuardedBuffer unchecked(3000);
    ASSERT_EQ(palmdoc::decompress<false>(encoded, unchecked.Output()), 3000);
    EXPECT_TRUE(std::ranges::all_of(unchecked.Output(), [](Byte c) { return c == 'A'; }));
    EXPECT_TRUE(unchecked.CheckGuards());
}

TEST(Decompression, RejectsZeroDistance) {
    for (unsigned length = 0; length < 8; ++length) {
        const std::array<Byte, 3> encoded {'A', 0x80, static_cast<Byte>(length)};
        ASSERT_NO_FATAL_FAILURE(CheckInvalid(encoded, Error::InvalidDistance));
        ASSERT_NO_FATAL_FAILURE(CheckInvalid(std::span(encoded).subspan(1), Error::InvalidDistance));
    }
}

TEST(Decompression, RejectsTruncatedTokens) {
    for (unsigned length = 1; length <= 8; ++length) {
        for (unsigned available = 0; available < length; ++available) {
            std::vector<Byte> encoded {'A', 0xc2, static_cast<Byte>(length)};
            encoded.insert(encoded.end(), available, 128);
            SCOPED_TRACE(testing::Message() << "raw length=" << length << ", available=" << available);
            ASSERT_NO_FATAL_FAILURE(CheckInvalid(encoded, Error::TruncatedLiteralRun));
            ASSERT_NO_FATAL_FAILURE(CheckInvalid(std::span(encoded).subspan(2), Error::TruncatedLiteralRun));
        }
    }
    for (unsigned lead = 128; lead <= 191; ++lead) {
        const std::array<Byte, 3> encoded {'A', 0xc2, static_cast<Byte>(lead)};
        ASSERT_NO_FATAL_FAILURE(CheckInvalid(encoded, Error::TruncatedReference));
        ASSERT_NO_FATAL_FAILURE(CheckInvalid(std::span(encoded).subspan(2), Error::TruncatedReference));
    }
}

TEST(Decompression, RejectsMissingHistory) {
    for (const unsigned distance : {1, 2, 10, 256, 2047}) {
        std::vector<Byte> encoded(distance - 1, 65);
        for (unsigned length = 3; length <= 10; ++length) {
            SCOPED_TRACE(testing::Message() << "distance=" << distance << ", length=" << length);
            encoded.resize(distance - 1);
            AppendReference(encoded, distance, length);
            ASSERT_NO_FATAL_FAILURE(CheckInvalid(encoded, Error::InvalidDistance));
        }
    }
}

TEST(Decompression, MalformedInputWithShortOutput) {
    constexpr std::array<Byte, 2> encoded {'A', 0x80};
    // Either error may be reported first.
    for (std::size_t mode = 0; mode < 2; ++mode) {
        for (std::size_t capacity = 0; capacity < encoded.size() * 5; ++capacity) {
            GuardedBuffer storage(capacity);
            const auto result = kDecoders[mode](encoded, storage.Output());
            ASSERT_TRUE(result == Error::OutputTooSmall || result == Error::TruncatedReference);
            ASSERT_TRUE(storage.CheckGuards());
        }
    }
    ASSERT_NO_FATAL_FAILURE(CheckInvalid(encoded, Error::TruncatedReference));
}

} // namespace
