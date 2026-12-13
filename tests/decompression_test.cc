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

struct Decoder {
    const char *name;
    Decode decode;
};

constexpr Decoder kAutomatic {"automatic", palmdoc::decompress};
constexpr Decoder kChecked {"checked", palmdoc::decompress<true>};
constexpr Decoder kUnchecked {"unchecked", palmdoc::decompress<false>};
constexpr std::array kDecoders {kAutomatic, kChecked, kUnchecked};
constexpr std::array kCapacityCheckingDecoders {kAutomatic, kChecked};

void CheckInvalid(const Input encoded, const Error expected) {
    for (const auto &[name, decode] : kDecoders) {
        SCOPED_TRACE(name);
        GuardedBuffer storage(encoded.size() * 5);
        ASSERT_EQ(decode(encoded, storage.Output()), expected);
        ASSERT_TRUE(storage.CheckGuards());
    }
}

void CheckDecoded(const GuardedBuffer &storage, const palmdoc::Result result, const Input expected) {
    ASSERT_EQ(result, expected.size());
    ASSERT_TRUE(std::ranges::equal(expected, storage.Output().first(expected.size())));
    ASSERT_TRUE(storage.CheckUnwritten(expected.size()));
}

// Between the decoded size and the guaranteed capacity, either success or OutputTooSmall is valid.
void CheckCapacities(const Input encoded, const Input expected) {
    const auto bound = encoded.size() * 5;
    const auto guaranteed = std::min(bound, expected.size() + 9);
    for (const auto &[name, decode] : kCapacityCheckingDecoders) {
        for (std::size_t capacity = 0; capacity <= bound + 1; ++capacity) {
            SCOPED_TRACE(testing::Message() << "decoder=" << name << ", capacity=" << capacity);
            GuardedBuffer storage(capacity);
            const auto result = decode(encoded, storage.Output());
            ASSERT_TRUE(storage.CheckGuards());
            if (capacity < expected.size()) {
                ASSERT_EQ(result, Error::OutputTooSmall);
            } else if (capacity >= guaranteed || result != Error::OutputTooSmall) {
                ASSERT_NO_FATAL_FAILURE(CheckDecoded(storage, result, expected));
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
    for (const auto &[name, decode] : kDecoders) {
        SCOPED_TRACE(name);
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
        AppendReference(encoded, 1, 10);
    }
    ASSERT_EQ(encoded.size(), 1000);

    const std::vector<Byte> expected(3000, 'A');
    GuardedBuffer automatic(3500);
    GuardedBuffer checked(expected.size() + 9);
    GuardedBuffer unchecked(expected.size());
    ASSERT_NO_FATAL_FAILURE(CheckDecoded(automatic, kAutomatic.decode(encoded, automatic.Output()), expected));
    ASSERT_NO_FATAL_FAILURE(CheckDecoded(checked, kChecked.decode(encoded, checked.Output()), expected));
    ASSERT_NO_FATAL_FAILURE(CheckDecoded(unchecked, kUnchecked.decode(encoded, unchecked.Output()), expected));

    for (const auto &[name, decode] : kCapacityCheckingDecoders) {
        SCOPED_TRACE(name);
        GuardedBuffer short_output(expected.size() - 1);
        EXPECT_EQ(decode(encoded, short_output.Output()), Error::OutputTooSmall);
        EXPECT_TRUE(short_output.CheckGuards());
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

TEST(Decompression, RejectsInvalidDistance) {
    constexpr struct {
        unsigned distance;
        unsigned history;
    } cases[] {
        {0, 0}, {0, 1}, {1, 0}, {2, 1}, {10, 9}, {256, 255}, {2047, 2046},
    };

    for (const auto &[distance, history] : cases) {
        std::vector<Byte> encoded(history, 'A');
        for (unsigned length = 3; length <= 10; ++length) {
            SCOPED_TRACE(testing::Message()
                         << "distance=" << distance << ", history=" << history << ", length=" << length);
            encoded.resize(history);
            AppendReference(encoded, distance, length);
            ASSERT_NO_FATAL_FAILURE(CheckInvalid(encoded, Error::InvalidDistance));
        }
    }
}

TEST(Decompression, MalformedInputWithShortOutput) {
    constexpr std::array<Byte, 2> truncated_literal {'A', 1};
    constexpr std::array<Byte, 2> truncated_reference {'A', 0x80};
    constexpr std::array<Byte, 3> invalid_distance {'A', 0x80, 0x10};

    const struct {
        Input encoded;
        Error error;
    } cases[] {
        {truncated_literal, Error::TruncatedLiteralRun},
        {truncated_reference, Error::TruncatedReference},
        {invalid_distance, Error::InvalidDistance},
    };

    // Either error may be reported first.
    for (const auto &[encoded, error] : cases) {
        for (const auto &[name, decode] : kCapacityCheckingDecoders) {
            for (std::size_t capacity = 0; capacity < encoded.size() * 5; ++capacity) {
                SCOPED_TRACE(testing::Message() << "decoder=" << name << ", capacity=" << capacity
                                                << ", malformed error=" << static_cast<palmdoc::Result>(error));
                GuardedBuffer storage(capacity);
                const auto result = decode(encoded, storage.Output());
                ASSERT_TRUE(result == Error::OutputTooSmall || result == error);
                ASSERT_TRUE(storage.CheckGuards());
            }
        }
        ASSERT_NO_FATAL_FAILURE(CheckInvalid(encoded, error));
    }
}

} // namespace
