#include <gtest/gtest.h>
#include <palmdoc/palmdoc_lz77.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <random>
#include <span>
#include <vector>

#include "support/codec_checks.h"
#include "support/compression_fixture.h"
#include "support/guarded_buffer.h"
#include "support/random_bytes.h"

namespace {

using palmdoc::BalancedCompressor;
using palmdoc::BestCompressor;
using palmdoc::Byte;
using palmdoc::Error;
using palmdoc::FastCompressor;
using palmdoc::Input;
using palmdoc::Level;
using test_support::CheckDecode;
using test_support::CheckStream;
using test_support::GuardedBuffer;
using test_support::kLevels;
using test_support::kRandomSeed;
using test_support::RandomBytes;

using Compression = test_support::CompressionFixture;

constexpr auto kGreedyMaxInput = PTRDIFF_MAX == INT32_MAX ? 1431655764ULL : UINT32_MAX;
static_assert(FastCompressor::max_input_size() == kGreedyMaxInput);
static_assert(BalancedCompressor::max_input_size() == kGreedyMaxInput);
static_assert(BestCompressor::max_input_size() == 1073741815);
static_assert(FastCompressor::compress_bound(kGreedyMaxInput) <= PTRDIFF_MAX);
static_assert(BestCompressor::compress_bound(BestCompressor::max_input_size()) == 1207959542);

template <typename Context>
void CheckEmptyInput(Context &context) {
    EXPECT_EQ(context.template compress<false>({}, {}), 0);
    EXPECT_EQ(context.template compress<true>({}, {}), 0);
    EXPECT_EQ(context.compress({}, {}), 0);
}

template <typename Encode>
void CheckEncoded(const Encode &encode, const std::size_t capacity, const Input expected) {
    GuardedBuffer storage(capacity);
    ASSERT_EQ(encode(storage.Output()), expected.size());
    ASSERT_TRUE(std::ranges::equal(storage.Output().first(expected.size()), expected));
    ASSERT_TRUE(storage.CheckUnwritten(expected.size()));
}

template <unsigned HashBits, unsigned MaxChainVisits, bool ProbeRawInterior>
void CheckGreedyParameters(const Input input) {
    SCOPED_TRACE(testing::Message() << "hash bits=" << HashBits << ", max chain visits=" << MaxChainVisits
                                    << ", probe raw interior=" << ProbeRawInterior);
    palmdoc::impl::GreedyCompressor<HashBits, MaxChainVisits, ProbeRawInterior> context;
    static_assert(sizeof(context) == (1u << HashBits) * 4 + 8192);
    std::vector<Byte> output(input.size() * 2);
    const auto size = context.compress(input, output);
    ASSERT_FALSE(palmdoc::is_error(size));
    ASSERT_LE(size, output.size());
    const auto encoded = Input(output).first(size);
    ASSERT_NO_FATAL_FAILURE(CheckStream(encoded, input));
    ASSERT_NO_FATAL_FAILURE(CheckDecode(encoded, input));
}

template <typename Context>
void CheckOutputModes(const char *name, const unsigned bound_divisor) {
    SCOPED_TRACE(name);
    Context context;

    std::mt19937 rng(kRandomSeed);
    for (const unsigned size : {1, 2, 3, 7, 8, 9, 17, 2047, 2048, 4097}) {
        for (const unsigned alphabet : {1, 16, 256}) {
            SCOPED_TRACE(testing::Message() << "length=" << size << ", alphabet=" << alphabet);
            const auto input = RandomBytes(rng, size, alphabet);
            const auto bound = size + size / bound_divisor + (size % bound_divisor != 0);
            ASSERT_EQ(Context::compress_bound(size), bound);
            GuardedBuffer checked(bound);
            const auto length = context.template compress<true>(input, checked.Output());
            ASSERT_FALSE(palmdoc::is_error(length));
            ASSERT_LE(length, bound);
            ASSERT_GT(length, 0u);
            ASSERT_TRUE(checked.CheckUnwritten(length));
            const Input checked_stream = checked.Output().first(length);

            const auto automatic = [&](const palmdoc::Output output) { return context.compress(input, output); };
            const auto unchecked = [&](const palmdoc::Output output) {
                return context.template compress<false>(input, output);
            };
            ASSERT_NO_FATAL_FAILURE(CheckEncoded(automatic, bound, checked_stream));
            ASSERT_NO_FATAL_FAILURE(CheckEncoded(automatic, length, checked_stream));
            ASSERT_NO_FATAL_FAILURE(CheckEncoded(unchecked, bound, checked_stream));
            ASSERT_NO_FATAL_FAILURE(CheckDecode(checked_stream, input));

            GuardedBuffer short_output(length - 1);
            EXPECT_EQ(context.compress(input, short_output.Output()), Error::OutputTooSmall);
            EXPECT_TRUE(short_output.CheckGuards());
            GuardedBuffer short_checked(length - 1);
            EXPECT_EQ(context.template compress<true>(input, short_checked.Output()), Error::OutputTooSmall);
            EXPECT_TRUE(short_checked.CheckGuards());

            const auto retry = [&](const palmdoc::Output output) {
                return context.template compress<true>(input, output);
            };
            ASSERT_NO_FATAL_FAILURE(CheckEncoded(retry, length, checked_stream));
        }
    }
}

TEST_F(Compression, EmptyInput) {
    ASSERT_NO_FATAL_FAILURE(CheckCompress({}));
    CheckEmptyInput(fast);
    CheckEmptyInput(balanced);
    CheckEmptyInput(best);
}

TEST_F(Compression, InputSizeBoundaries) {
    std::mt19937 rng(kRandomSeed);
    constexpr std::array sizes {
        2046u,  2047u,  2048u,  2049u, // history window
        4095u,  4096u,  4097u,         // common record size
        58252u, 58253u,                // 16-bit SIMD cost bound
        65535u, 65536u, 65537u,        // 16-bit input position boundary
    };
    for (const auto size : sizes) {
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
    const auto check = [&inputs]<typename Context>(Context &context, const char *name) {
        SCOPED_TRACE(name);
        for (const auto &input : inputs) {
            SCOPED_TRACE(input.size());
            Context fresh;
            GuardedBuffer baseline(Context::compress_bound(input.size()));
            const auto expected = fresh.compress(input, baseline.Output());
            ASSERT_FALSE(palmdoc::is_error(expected));
            ASSERT_TRUE(baseline.CheckUnwritten(expected));
            const Input stream = baseline.Output().first(expected);
            const auto encode = [&](const palmdoc::Output output) { return context.compress(input, output); };
            ASSERT_NO_FATAL_FAILURE(CheckEncoded(encode, baseline.Output().size(), stream));
            ASSERT_NO_FATAL_FAILURE(CheckStream(stream, input));
        }
    };
    ASSERT_NO_FATAL_FAILURE(check(fast, "Fast"));
    ASSERT_NO_FATAL_FAILURE(check(balanced, "Balanced"));
    ASSERT_NO_FATAL_FAILURE(check(best, "Best"));
}

TEST_F(Compression, OutputModes) {
    ASSERT_NO_FATAL_FAILURE(CheckOutputModes<FastCompressor>("Fast", 2));
    ASSERT_NO_FATAL_FAILURE(CheckOutputModes<BalancedCompressor>("Balanced", 2));
    ASSERT_NO_FATAL_FAILURE(CheckOutputModes<BestCompressor>("Best", 8));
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
            ASSERT_NO_FATAL_FAILURE(CheckDecode(baseline, input));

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
                    ASSERT_EQ(result, expected);
                    ASSERT_TRUE(std::ranges::equal(storage.Output().first(result), baseline));
                    ASSERT_TRUE(storage.CheckUnwritten(result));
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
