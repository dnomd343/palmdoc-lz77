#include <gtest/gtest.h>
#include <palmdoc/palmdoc_lz77.h>

#include <array>
#include <cstddef>
#include <random>
#include <string_view>
#include <vector>

#include "support/compression_fixture.h"
#include "support/random_bytes.h"

namespace {

using palmdoc::Byte;
using test_support::kRandomSeed;
using test_support::RandomBytes;
using OptimalCompression = test_support::CompressionFixture;

TEST_F(OptimalCompression, MixedTokens) {
    constexpr std::array<Byte, 15> input {
        'a', 'a', ' ', 'c', ' ', ' ', ' ', 'c', ' ', ' ', 'c', ' ', ' ', 'c', 'a',
    };
    ASSERT_NO_FATAL_FAILURE(CheckCompress(input, Optimality::Optimal));
}

TEST_F(OptimalCompression, CompetingMatches) {
    // The nearer match stops at 'x', while the older match covers all ten bytes.
    constexpr std::string_view text = "ABC0123456|ABC0x|ABC0123456";
    const std::vector<Byte> input(text.begin(), text.end());
    ASSERT_NO_FATAL_FAILURE(CheckCompress(input, Optimality::Optimal));
}

TEST_F(OptimalCompression, ExhaustiveBinaryInputs) {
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

TEST_F(OptimalCompression, ExhaustiveMixedInputs) {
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

TEST_F(OptimalCompression, RandomInputs) {
    std::mt19937 rng(kRandomSeed);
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

TEST_F(OptimalCompression, CostWindow) {
    std::mt19937 rng(kRandomSeed);
    for (unsigned size = 1; size <= 48; ++size) {
        for (const unsigned alphabet : {1, 4, 256}) {
            SCOPED_TRACE(testing::Message() << "length=" << size << ", alphabet=" << alphabet);
            const auto input = RandomBytes(rng, size, alphabet);
            ASSERT_NO_FATAL_FAILURE(CheckCompress(input, Optimality::Optimal));
        }
    }
}

TEST_F(OptimalCompression, LongSuffixCosts) {
    std::mt19937 rng(kRandomSeed);
    auto input = RandomBytes(rng, 58253, 128);
    for (auto &byte : input)
        byte |= 0x80;

    // Mostly raw bytes drive the SSE4.1 suffix costs past the rebasing threshold.
    ASSERT_NO_FATAL_FAILURE(CheckCompress(input, Optimality::Optimal));
}

} // namespace
