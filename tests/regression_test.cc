#include <gtest/gtest.h>
#include <palmdoc/palmdoc_lz77.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <initializer_list>
#include <random>
#include <string_view>
#include <utility>
#include <vector>

#include "support/compression_fixture.h"
#include "support/random_bytes.h"

namespace {

using palmdoc::Byte;
using test_support::kRandomSeed;
using test_support::RandomBytes;

using Regression = test_support::CompressionFixture;

TEST_F(Regression, FullByteAlphabet) {
    std::array<Byte, 256> input {};
    for (unsigned i = 0; i < input.size(); ++i)
        input[i] = static_cast<Byte>(i);
    ASSERT_NO_FATAL_FAILURE(CheckCompress(input, Optimality::Optimal));
}

TEST_F(Regression, FixedAndSeededInputs) {
    const std::array<std::vector<Byte>, 3> short_inputs {{
        {0xf8},
        {0x38, 0x11, 0xba, 0x98, 0x4e, 0xfe, 0xf5, 0x48},
        {0xe7, 0x52, 0x63, 0xc7, 0x50, 0x9c, 0x4c, 0xc8, 0xc1},
    }};
    for (const auto &input : short_inputs) {
        ASSERT_NO_FATAL_FAILURE(CheckCompress(input, Optimality::Optimal));
    }
    std::mt19937 rng(kRandomSeed);
    for (const unsigned size : {1, 8, 9, 65537}) {
        SCOPED_TRACE(testing::Message() << "length=" << size);
        const auto input = RandomBytes(rng, size);
        ASSERT_NO_FATAL_FAILURE(CheckCompress(input, size <= 9 ? Optimality::Optimal : Optimality::None));
    }
}

TEST_F(Regression, HistoricalRandomCorpus) {
    // Keep the sample lengths and alphabet sizes from the historical corpus.
    constexpr std::array samples {
        std::pair {4189u, 2u},
        std::pair {2761u, 16u},
        std::pair {2296u, 128u},
        std::pair {2037u, 256u},
    };

    std::mt19937 rng(kRandomSeed);
    for (const auto &[size, alphabet] : samples) {
        SCOPED_TRACE(testing::Message() << "length=" << size << ", alphabet=" << alphabet);
        const auto input = RandomBytes(rng, size, alphabet);
        ASSERT_NO_FATAL_FAILURE(CheckCompress(input));
    }
}

TEST_F(Regression, LongRepeatedPatterns) {
    for (const unsigned size : {4095, 4097}) {
        SCOPED_TRACE(testing::Message() << "length=" << size);
        const std::vector<Byte> input(size, 'a');
        ASSERT_NO_FATAL_FAILURE(CheckCompress(input));
    }
    constexpr std::string_view pattern = "abcdefghij ";
    std::vector<Byte> input(65537);
    for (std::size_t i = 0; i < input.size(); ++i)
        input[i] = pattern[i % pattern.size()];
    ASSERT_NO_FATAL_FAILURE(CheckCompress(input));
}

TEST_F(Regression, ReferenceWindowBoundaries) {
    constexpr std::string_view marker = "0123456789";
    constexpr std::string_view tail = "endendendendendendendendendend";

    std::mt19937 rng(kRandomSeed);
    // Preserve the historical RNG sequence for 2047 and 2048 before adding new samples.
    for (const unsigned distance : {2047, 2048, 2046}) {
        SCOPED_TRACE(testing::Message() << "distance=" << distance);
        auto input = RandomBytes(rng, distance);
        std::ranges::copy(marker, input.begin());
        input.insert(input.end(), marker.begin(), marker.end());
        ASSERT_NO_FATAL_FAILURE(CheckCompress(input, Optimality::Optimal));
        input.insert(input.end(), tail.begin(), tail.end());
        ASSERT_NO_FATAL_FAILURE(CheckCompress(input, Optimality::Optimal));
    }
}

TEST_F(Regression, LongCandidateChains) {
    // Repeated ABC prefixes with varying fourth bytes create competing match candidates.
    // The large case also exercises ring reuse beyond the range of a 16-bit position.
    for (const std::size_t size : {300u, 65537u, 4097u, 65u}) {
        std::vector<Byte> input(size, 'z');
        for (std::size_t offset = 0; offset + 4 < size; offset += 64) {
            input[offset] = 'A';
            input[offset + 1] = 'B';
            input[offset + 2] = 'C';
            input[offset + 3] = static_cast<Byte>(128 + (offset / 64) % 128);
        }
        SCOPED_TRACE(size);
        ASSERT_NO_FATAL_FAILURE(CheckCompress(input, size <= 300 ? Optimality::Optimal : Optimality::None));
    }
}

TEST_F(Regression, LatePrefixIndexSwitch) {
    std::vector<Byte> input(2304, 'z'); // delay dense chains past the first window
    for (unsigned i = 0; i < 512; ++i) {
        input.insert(input.end(), {'A', 'B', 'C', static_cast<Byte>(128 + i % 128)});
    }
    ASSERT_NO_FATAL_FAILURE(CheckCompress(input, Optimality::Optimal));
}

} // namespace
