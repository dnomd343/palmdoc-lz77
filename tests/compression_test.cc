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
#include "support/compression_fixture.h"
#include "support/guarded_buffer.h"
#include "support/random_bytes.h"

namespace {

using palmdoc::Byte;
using palmdoc::Error;
using palmdoc::Input;
using palmdoc::Level;
using test_support::CheckDecode;
using test_support::CheckStream;
using test_support::GuardedBuffer;
using test_support::kLevels;
using test_support::kRandomSeed;
using test_support::RandomBytes;

using Compression = test_support::CompressionFixture;

template <unsigned HashBits, unsigned MaxChainVisits, bool ProbeRawInterior>
void CheckGreedyParameters(const Input input) {
    SCOPED_TRACE(testing::Message() << "hash bits=" << HashBits << ", chain visits=" << MaxChainVisits
                                    << ", probe raw interior=" << ProbeRawInterior);
    palmdoc::impl::GreedyCompressor<HashBits, MaxChainVisits, ProbeRawInterior> context;
    static_assert(sizeof(context) == (1u << HashBits) * 4 + 8192);
    std::vector<Byte> output(input.size() * 2);
    const auto size = context.compress(input, output);
    ASSERT_FALSE(palmdoc::is_error(size));
    ASSERT_LE(size, output.size());
    const auto encoded = std::span(output).first(size);
    ASSERT_NO_FATAL_FAILURE(CheckStream(encoded, input));
    ASSERT_NO_FATAL_FAILURE(CheckDecode(encoded, input));
}

template <typename Context>
void CheckOutputModes(const char *name, const unsigned bound_divisor) {
    SCOPED_TRACE(name);
    Context context;
    EXPECT_EQ(context.template compress<false>({}, {}), 0);
    EXPECT_EQ(context.template compress<true>({}, {}), 0);
    EXPECT_EQ(context.compress({}, {}), 0);

    std::mt19937 rng(kRandomSeed);
    for (const unsigned size : {1, 2, 3, 7, 8, 9, 17, 2047, 2048, 4097}) {
        for (const unsigned alphabet : {1, 16, 256}) {
            SCOPED_TRACE(testing::Message() << "length=" << size << ", alphabet=" << alphabet);
            const auto input = RandomBytes(rng, size, alphabet);
            const auto bound = size + size / bound_divisor + (size % bound_divisor != 0);
            ASSERT_EQ(Context::compress_bound(size), bound);
            std::vector<Byte> checked(bound);
            const auto length = context.template compress<true>(input, checked);
            ASSERT_FALSE(palmdoc::is_error(length));
            ASSERT_LE(length, bound);
            const auto checked_stream = std::span(checked).first(length);

            GuardedBuffer automatic(bound);
            ASSERT_EQ(context.compress(input, automatic.Output()), length);
            ASSERT_TRUE(std::ranges::equal(automatic.Output().first(length), checked_stream));
            ASSERT_TRUE(automatic.CheckUnwritten(length));

            GuardedBuffer exact(length);
            ASSERT_EQ(context.compress(input, exact.Output()), length);
            ASSERT_TRUE(std::ranges::equal(exact.Output(), checked_stream));
            ASSERT_TRUE(exact.CheckGuards());

            GuardedBuffer unchecked(bound);
            ASSERT_EQ(context.template compress<false>(input, unchecked.Output()), length);
            const auto unchecked_stream = unchecked.Output().first(length);
            ASSERT_TRUE(std::ranges::equal(unchecked_stream, checked_stream));
            ASSERT_TRUE(unchecked.CheckUnwritten(length));
            ASSERT_NO_FATAL_FAILURE(CheckDecode(unchecked_stream, input));

            ASSERT_GT(length, 0u);
            GuardedBuffer short_output(length - 1);
            EXPECT_EQ(context.compress(input, short_output.Output()), Error::OutputTooSmall);
            EXPECT_TRUE(short_output.CheckGuards());
            GuardedBuffer short_checked(length - 1);
            EXPECT_EQ(context.template compress<true>(input, short_checked.Output()), Error::OutputTooSmall);
            EXPECT_TRUE(short_checked.CheckGuards());

            // Retry on the same context immediately after failure.
            GuardedBuffer retry(length);
            ASSERT_EQ(context.template compress<true>(input, retry.Output()), length);
            ASSERT_TRUE(std::ranges::equal(retry.Output(), checked_stream));
            ASSERT_TRUE(retry.CheckGuards());
        }
    }
}

TEST_F(Compression, EmptyInput) {
    ASSERT_NO_FATAL_FAILURE(CheckCompress({}));
    EXPECT_EQ(fast.compress({}, {}), 0u);
    EXPECT_EQ(balanced.compress({}, {}), 0u);
    EXPECT_EQ(best.compress({}, {}), 0u);
}

TEST_F(Compression, InputSizeBoundaries) {
    std::mt19937 rng(kRandomSeed);
    for (const unsigned size : {2046, 2047, 2048, 2049, 4095, 4096, 4097, 58252, 58253, 65535, 65536, 65537}) {
        for (const unsigned alphabet : {1, 4, 256}) {
            SCOPED_TRACE(testing::Message() << "length=" << size << ", alphabet=" << alphabet);
            const auto input = RandomBytes(rng, size, alphabet);
            ASSERT_NO_FATAL_FAILURE(CheckCompress(input));
        }
    }
}

TEST_F(Compression, InputAlignment) {
    constexpr std::array<Byte, 11> pattern {0, 1, 8, 9, 32, 64, 65, 127, 128, 192, 255};
    std::array<Byte, 65> input {};
    for (std::size_t i = 0; i < input.size(); ++i)
        input[i] = pattern[i % pattern.size()];
    for (std::size_t offset = 0; offset < 16; ++offset) {
        SCOPED_TRACE(offset);
        std::vector<Byte> storage(offset + input.size());
        const auto aligned_input = std::span(storage).subspan(offset);
        std::ranges::copy(input, aligned_input.begin());
        ASSERT_NO_FATAL_FAILURE(CheckCompress(aligned_input, Optimality::Optimal));
    }
}

TEST_F(Compression, ConfigurableGreedyParameters) {
    std::mt19937 rng(kRandomSeed);
    const auto input = RandomBytes(rng, 4097, 16);
    ASSERT_NO_FATAL_FAILURE((CheckGreedyParameters<0, 5, false>(input)));
    ASSERT_NO_FATAL_FAILURE((CheckGreedyParameters<0, 16, true>(input)));
    ASSERT_NO_FATAL_FAILURE((CheckGreedyParameters<10, 5, false>(input)));
    ASSERT_NO_FATAL_FAILURE((CheckGreedyParameters<10, 16, true>(input)));
    ASSERT_NO_FATAL_FAILURE((CheckGreedyParameters<14, 5, false>(input)));
    ASSERT_NO_FATAL_FAILURE((CheckGreedyParameters<14, 16, true>(input)));
    ASSERT_NO_FATAL_FAILURE((CheckGreedyParameters<10, 0, false>(input)));
    ASSERT_NO_FATAL_FAILURE((CheckGreedyParameters<10, 2, true>(input)));
    ASSERT_NO_FATAL_FAILURE((CheckGreedyParameters<13, 32, false>(input)));
}

TEST_F(Compression, ContextReuse) {
    std::mt19937 rng(kRandomSeed);
    const std::array inputs {
        RandomBytes(rng, 8193, 4),
        std::vector<Byte> {},
        RandomBytes(rng, 17, 256),
        RandomBytes(rng, 4097, 16),
    };
    for (const auto level : kLevels) {
        SCOPED_TRACE(testing::Message() << "level=" << static_cast<unsigned>(level));
        for (const auto &input : inputs) {
            SCOPED_TRACE(input.size());
            palmdoc::FastCompressor fresh_fast;
            palmdoc::BalancedCompressor fresh_balanced;
            palmdoc::BestCompressor fresh_best;
            std::vector<Byte> baseline(input.size() * 2);
            palmdoc::Result expected;
            switch (level) {
                case Level::Fast:
                    expected = fresh_fast.compress(input, baseline);
                    break;
                case Level::Balanced:
                    expected = fresh_balanced.compress(input, baseline);
                    break;
                default:
                    expected = fresh_best.compress(input, baseline);
                    break;
            }
            ASSERT_FALSE(palmdoc::is_error(expected));
            ASSERT_LE(expected, baseline.size());

            GuardedBuffer storage(baseline.size());
            const auto actual = Compress(input, storage.Output(), level);
            ASSERT_EQ(actual, expected);
            const auto stream = storage.Output().first(actual);
            ASSERT_TRUE(std::ranges::equal(stream, std::span(baseline).first(expected)));
            ASSERT_TRUE(storage.CheckUnwritten(actual));
            ASSERT_NO_FATAL_FAILURE(CheckStream(stream, input));
        }
    }
}

TEST_F(Compression, OutputModes) {
    ASSERT_NO_FATAL_FAILURE(CheckOutputModes<palmdoc::FastCompressor>("Fast", 2));
    ASSERT_NO_FATAL_FAILURE(CheckOutputModes<palmdoc::BalancedCompressor>("Balanced", 2));
    ASSERT_NO_FATAL_FAILURE(CheckOutputModes<palmdoc::BestCompressor>("Best", 8));
}

TEST_F(Compression, OutputCapacity) {
    std::mt19937 rng(kRandomSeed);
    const std::vector<std::vector<Byte>> inputs {
        {'a'},
        {128},
        {' ', 'a'},
        {'a', 'a', 'a', 'a'},
        {128, 129, 130, 128, 129, 130, 128, 129},
        {0, 128, 129, 130, 'a', 'a', 'a', 'a'},
        RandomBytes(rng, 65, 256),
        RandomBytes(rng, 4097, 256),
        std::vector<Byte>(4097, 128),
    };
    for (const auto &input : inputs) {
        for (const auto level : kLevels) {
            SCOPED_TRACE(testing::Message()
                         << "input bytes=" << input.size() << ", level=" << static_cast<unsigned>(level));
            std::vector<Byte> baseline(input.size() * 2);
            const auto expected = Compress(input, baseline, level);
            ASSERT_FALSE(palmdoc::is_error(expected));
            ASSERT_LE(expected, baseline.size());
            ASSERT_GT(expected, 0u);
            const auto encoded_size = static_cast<std::size_t>(expected);
            baseline.resize(encoded_size);

            std::vector<std::size_t> capacities;
            if (input.size() <= 65) {
                for (std::size_t capacity = 0; capacity <= input.size() * 2; ++capacity)
                    capacities.push_back(capacity);
            } else {
                // clang-format off
                capacities = {
                    0, 1,
                    encoded_size - 1, encoded_size, encoded_size + 1,
                    input.size(), input.size() * 2 - 1, input.size() * 2,
                }; // clang-format on
                std::ranges::sort(capacities);
            }

            for (const auto capacity : capacities) {
                SCOPED_TRACE(capacity);
                GuardedBuffer storage(capacity);
                const auto result = Compress(input, storage.Output(), level);
                ASSERT_TRUE(storage.CheckGuards());
                if (capacity < expected) {
                    ASSERT_EQ(result, Error::OutputTooSmall);
                } else {
                    ASSERT_FALSE(palmdoc::is_error(result));
                    ASSERT_EQ(result, expected);
                    ASSERT_TRUE(std::ranges::equal(storage.Output().first(result), baseline));
                    ASSERT_TRUE(storage.CheckUnwritten(result));
                    ASSERT_NO_FATAL_FAILURE(CheckDecode(storage.Output().first(result), input));
                }
            }
        }
    }
}

TEST_F(Compression, SpacePairWithoutOutputSpace) {
    constexpr std::array<Byte, 3> input {'A', ' ', 'B'};
    for (const auto level : {Level::Fast, Level::Balanced}) {
        SCOPED_TRACE(static_cast<unsigned>(level));
        GuardedBuffer short_output(1);
        ASSERT_EQ(Compress(input, short_output.Output(), level), Error::OutputTooSmall);
        ASSERT_EQ(short_output.Output().front(), 'A');
        ASSERT_TRUE(short_output.CheckGuards());
    }
}

} // namespace
