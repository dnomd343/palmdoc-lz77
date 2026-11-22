#include <array>
#include <random>
#include <string_view>
#include <vector>

#include "support/compression_fixture.h"
#include "support/random_bytes.h"

namespace {

using palmdoc::Byte;
using test_support::RandomBytes;
using Encoding = test_support::CompressionFixture;

TEST_F(Encoding, ExactTokenBytes) {
    struct Sample {
        const char *name;
        std::vector<Byte> input;
        std::vector<Byte> encoded;
    };

    const std::array samples {
        Sample {"raw group", {128, 129, 130, 131, 132, 133, 134, 135}, {8, 128, 129, 130, 131, 132, 133, 134, 135}},
        Sample {"maximum overlapping reference", std::vector<Byte>(11, 'A'), {'A', 0x80, 0x0f}},
    };
    for (const auto &[name, input, encoded] : samples) {
        SCOPED_TRACE(name);
        ASSERT_NO_FATAL_FAILURE(CheckEncoding(input, encoded));
    }
}

TEST_F(Encoding, SingleByteEncoding) {
    for (unsigned value = 0; value < 256; ++value) {
        SCOPED_TRACE(value);
        const Byte byte = static_cast<Byte>(value);
        const std::array input {byte};
        const bool literal = value == 0 || (value >= 9 && value <= 127);
        const std::vector<Byte> expected = literal ? std::vector{byte} : std::vector{1, byte};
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

TEST_F(Encoding, ExhaustiveMixedInputs) {
    constexpr std::array<Byte, 4> alphabet {1, 32, 65, 128};
    std::size_t count = 1;
    for (std::size_t length = 0; length <= 6; ++length, count *= alphabet.size()) {
        for (std::size_t number = 0; number < count; ++number) {
            SCOPED_TRACE(testing::Message() << "length=" << length << ", number=" << number);
            std::vector<Byte> input(length);
            auto digits = number;
            for (auto &byte : input) {
                byte = alphabet[digits % alphabet.size()];
                digits /= alphabet.size();
            }
            ASSERT_NO_FATAL_FAILURE(CheckCompress(input, Optimality::Optimal));
        }
    }
}

TEST_F(Encoding, RawRunsAndOverlaps) {
    for (std::size_t length = 1; length <= 65; ++length) {
        SCOPED_TRACE(length);
        for (const Byte value : {Byte{0}, Byte{1}, Byte{65}, Byte{255}}) {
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

TEST_F(Encoding, MixedTokenOptimality) {
    constexpr std::array<Byte, 15> input {
        'a', 'a', ' ', 'c', ' ', ' ', ' ', 'c', ' ', ' ', 'c', ' ', ' ', 'c', 'a',
    };
    ASSERT_NO_FATAL_FAILURE(CheckCompress(input, Optimality::Optimal));
}

TEST_F(Encoding, CompetingMatchOptimality) {
    // The nearer ABC0 match ends at 'x'. The older match covers all ten bytes.
    constexpr std::string_view text = "ABC0123456|ABC0x|ABC0123456";
    const std::vector<Byte> input(text.begin(), text.end());
    ASSERT_NO_FATAL_FAILURE(CheckCompress(input, Optimality::Optimal));
}

TEST_F(Encoding, BinaryInputOptimality) {
    for (unsigned n = 1; n < 10; ++n) {
        for (unsigned bits = 0; bits < (1u << n); ++bits) {
            SCOPED_TRACE(testing::Message() << "length=" << n << ", bits=" << bits);
            std::vector<Byte> input(n);
            for (unsigned i = 0; i < n; ++i)
                input[i] = (bits & (1u << i)) ? 128 : 65;
            ASSERT_NO_FATAL_FAILURE(CheckCompress(input, Optimality::Optimal));
        }
    }
}

TEST_F(Encoding, RandomInputOptimality) {
    std::mt19937 rng(34326);
    for (unsigned iteration = 0; iteration < 400; ++iteration) {
        SCOPED_TRACE(testing::Message() << "iteration=" << iteration);
        const auto size = rng() % 100;
        auto input = RandomBytes(rng, size, iteration % 3 == 0 ? 4 : 256);
        if (iteration % 3 == 1) {
            for (std::size_t pos = 1; pos < input.size(); ++pos) {
                if (const auto choice = rng(); choice % 3 == 0) {
                    input[pos] = input[(choice / 3) % pos];
                }
            }
        }
        ASSERT_NO_FATAL_FAILURE(CheckCompress(input, Optimality::Optimal));
    }
}

TEST_F(Encoding, CostWindowOptimality) {
    std::mt19937 rng(34326);
    for (unsigned size = 1; size <= 48; ++size) {
        for (const unsigned alphabet : {1, 4, 256}) {
            SCOPED_TRACE(testing::Message() << "length=" << size << ", alphabet=" << alphabet);
            const auto input = RandomBytes(rng, size, alphabet);
            ASSERT_NO_FATAL_FAILURE(CheckCompress(input, Optimality::Optimal));
        }
    }
}

} // namespace
