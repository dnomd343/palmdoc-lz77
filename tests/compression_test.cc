#include <algorithm>
#include <array>
#include <random>
#include <span>
#include <vector>

#include "support/codec_checks.h"
#include "support/compression_fixture.h"
#include "support/guarded_buffer.h"
#include "support/random_bytes.h"

namespace {

using palmdoc::Byte;
using palmdoc::Index;
using palmdoc::Input;
using palmdoc::Level;
using palmdoc::Error;
using test_support::CheckDecode;
using Compression = test_support::CompressionFixture;
using test_support::GuardedBuffer;
using test_support::kIndexes;
using test_support::kLevels;
using test_support::RandomBytes;

constexpr std::array<Byte, 15> kMixedInput {
    'a', 'a', ' ', 'c', ' ', ' ', ' ', 'c', ' ', ' ', 'c', ' ', ' ', 'c', 'a',
};

TEST_F(Compression, DefaultOptions) {
    std::array<Byte, 2 * kMixedInput.size()> expected {};
    std::array<Byte, 2 * kMixedInput.size()> member {};
    std::array<Byte, 2 * kMixedInput.size()> wrapper {};
    const auto explicit_result = ctx.compress(kMixedInput, expected, Level::Best, Index::Chain);
    const auto member_result = ctx.compress(kMixedInput, member);
    const auto wrapper_result = palmdoc::compress(ctx, kMixedInput, wrapper);
    ASSERT_FALSE(palmdoc::is_error(explicit_result));
    ASSERT_FALSE(palmdoc::is_error(member_result));
    ASSERT_FALSE(palmdoc::is_error(wrapper_result));
    ASSERT_LE(explicit_result, expected.size());
    ASSERT_LE(member_result, member.size());
    ASSERT_LE(wrapper_result, wrapper.size());
    ASSERT_EQ(member_result, explicit_result);
    ASSERT_EQ(wrapper_result, explicit_result);
    const auto output = std::span{expected}.first(explicit_result);
    EXPECT_TRUE(std::ranges::equal(std::span{member}.first(member_result), output));
    EXPECT_TRUE(std::ranges::equal(std::span{wrapper}.first(wrapper_result), output));

    const auto too_small = palmdoc::compress(ctx, kMixedInput, {});
    EXPECT_EQ(too_small, Error::OutputTooSmall);
    EXPECT_TRUE(palmdoc::is_error(too_small));
}

TEST_F(Compression, InputSizeBoundaries) {
    std::mt19937 rng(34326);
    for (const unsigned size : {2046, 2047, 2048, 2049, 4095, 4096, 4097, 65535, 65536, 65537}) {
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
        const auto aligned_input = std::span{storage}.subspan(offset);
        std::ranges::copy(input, aligned_input.begin());
        ASSERT_NO_FATAL_FAILURE(CheckCompress(aligned_input, Optimality::Optimal));
    }
}

TEST_F(Compression, ContextReuseAcrossModes) {
    std::mt19937 rng(34326);
    const auto large = RandomBytes(rng, 8193, 4);
    const auto input = RandomBytes(rng, 4097, 16);
    std::vector<Byte> output(2 * large.size());
    std::vector<Byte> baseline(2 * input.size());
    for (const auto index : kIndexes) {
        for (const auto level : kLevels) {
            SCOPED_TRACE(testing::Message()
                         << "index=" << static_cast<unsigned>(index) << ", level=" << static_cast<unsigned>(level));
            palmdoc::Compressor fresh;
            const auto size = fresh.compress(input, baseline, level, index);
            ASSERT_FALSE(palmdoc::is_error(size));
            ASSERT_LE(size, baseline.size());
            for (const auto history_index : kIndexes) {
                for (const auto history_level : kLevels) {
                    SCOPED_TRACE(testing::Message() << "history index=" << static_cast<unsigned>(history_index)
                                                    << ", history level=" << static_cast<unsigned>(history_level));
                    ASSERT_FALSE(palmdoc::is_error(ctx.compress(large, output, history_level, history_index)));
                    const auto empty = ctx.compress({}, {}, history_level, history_index);
                    ASSERT_FALSE(palmdoc::is_error(empty));
                    ASSERT_EQ(empty, 0u);
                    ASSERT_FALSE(palmdoc::is_error(ctx.compress(kMixedInput, output, history_level, history_index)));
                    const auto actual = ctx.compress(input, output, level, index);
                    ASSERT_FALSE(palmdoc::is_error(actual));
                    ASSERT_LE(actual, output.size());
                    ASSERT_EQ(actual, size);
                    ASSERT_TRUE(
                        std::ranges::equal(std::span{output}.first(actual), std::span{baseline}.first(size)));
                    ASSERT_NO_FATAL_FAILURE(CheckDecode(std::span{output}.first(actual), input));
                }
            }
        }
    }
}

TEST_F(Compression, EmptyInput) {
    ASSERT_NO_FATAL_FAILURE(CheckCompress({}));
    const auto member = ctx.compress({}, {});
    ASSERT_FALSE(palmdoc::is_error(member));
    ASSERT_EQ(member, 0u);
    const auto compressed = palmdoc::compress(ctx, {}, {});
    ASSERT_FALSE(palmdoc::is_error(compressed));
    ASSERT_EQ(compressed, 0);
}

TEST_F(Compression, OutputCapacity) {
    std::mt19937 rng(34326);
    const std::vector<std::vector<Byte>> inputs {
        {'a'}, {128}, {' ', 'a'}, {'a', 'a', 'a', 'a'},
        {128, 129, 130, 128, 129, 130, 128, 129},
        {0, 128, 129, 130, 'a', 'a', 'a', 'a'},
        RandomBytes(rng, 65, 256), RandomBytes(rng, 4097, 256),
        std::vector<Byte>(4097, 128),
    };
    for (const auto &input : inputs) {
        for (const auto index : kIndexes) {
            for (const auto level : kLevels) {
                SCOPED_TRACE(testing::Message()
                             << "input bytes=" << input.size() << ", index=" << static_cast<unsigned>(index)
                             << ", level=" << static_cast<unsigned>(level));
                std::vector<Byte> baseline(2 * input.size());
                const auto expected = ctx.compress(input, baseline, level, index);
                ASSERT_FALSE(palmdoc::is_error(expected));
                const auto encoded_size = static_cast<std::size_t>(expected);
                baseline.resize(encoded_size);

                std::vector<std::size_t> capacities;
                if (input.size() <= 65) {
                    for (std::size_t capacity = 0; capacity <= 2 * input.size(); ++capacity)
                        capacities.push_back(capacity);
                } else {
                    capacities = {0, 1, encoded_size - 1, encoded_size, encoded_size + 1,
                                  input.size(), 2 * input.size() - 1, 2 * input.size()};
                    std::ranges::sort(capacities);
                }
                for (const auto capacity : capacities) {
                    SCOPED_TRACE(capacity);
                    GuardedBuffer storage(capacity);
                    const auto result = ctx.compress(input, storage.Output(), level, index);
                    ASSERT_TRUE(storage.CheckGuards());
                    if (capacity < expected) {
                        ASSERT_EQ(result, Error::OutputTooSmall);
                    } else {
                        // A successful call after a short-buffer failure also verifies reuse.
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
}

} // namespace
