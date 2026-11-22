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
using palmdoc::Status;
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
    ASSERT_EQ(explicit_result.status, Status::Ok);
    ASSERT_TRUE(static_cast<bool>(explicit_result));
    ASSERT_TRUE(static_cast<bool>(member_result));
    ASSERT_TRUE(static_cast<bool>(wrapper_result));
    ASSERT_LE(explicit_result.size, expected.size());
    ASSERT_LE(member_result.size, member.size());
    ASSERT_LE(wrapper_result.size, wrapper.size());
    ASSERT_EQ(member_result.size, explicit_result.size);
    ASSERT_EQ(wrapper_result.size, explicit_result.size);
    const auto output = std::span{expected}.first(explicit_result.size);
    EXPECT_TRUE(std::ranges::equal(std::span{member}.first(member_result.size), output));
    EXPECT_TRUE(std::ranges::equal(std::span{wrapper}.first(wrapper_result.size), output));

    const auto too_small = palmdoc::compress(ctx, kMixedInput, {});
    EXPECT_EQ(too_small.status, Status::OutputTooSmall);
    EXPECT_FALSE(static_cast<bool>(too_small));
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
            const auto [status, size] = fresh.compress(input, baseline, level, index);
            ASSERT_EQ(status, Status::Ok);
            ASSERT_LE(size, baseline.size());
            for (const auto history_index : kIndexes) {
                for (const auto history_level : kLevels) {
                    SCOPED_TRACE(testing::Message() << "history index=" << static_cast<unsigned>(history_index)
                                                    << ", history level=" << static_cast<unsigned>(history_level));
                    ASSERT_EQ(ctx.compress(large, output, history_level, history_index).status, Status::Ok);
                    const auto empty = ctx.compress({}, {}, history_level, history_index);
                    ASSERT_EQ(empty.status, Status::Ok);
                    ASSERT_EQ(empty.size, 0u);
                    ASSERT_EQ(ctx.compress(kMixedInput, output, history_level, history_index).status, Status::Ok);
                    const auto actual = ctx.compress(input, output, level, index);
                    ASSERT_EQ(actual.status, Status::Ok);
                    ASSERT_LE(actual.size, output.size());
                    ASSERT_EQ(actual.size, size);
                    ASSERT_TRUE(
                        std::ranges::equal(std::span{output}.first(actual.size), std::span{baseline}.first(size)));
                    ASSERT_NO_FATAL_FAILURE(CheckDecode(std::span{output}.first(actual.size), input));
                }
            }
        }
    }
}

TEST_F(Compression, EmptyInput) {
    ASSERT_NO_FATAL_FAILURE(CheckCompress({}));
    const auto member = ctx.compress({}, {});
    ASSERT_EQ(member.status, Status::Ok);
    ASSERT_EQ(member.size, 0u);
    const auto compressed = palmdoc::compress(ctx, {}, {});
    ASSERT_EQ(compressed.status, Status::Ok);
    ASSERT_EQ(compressed.size, 0);
}

TEST_F(Compression, OutputCapacity) {
    constexpr std::array<Byte, 8> mixed {0, 128, 129, 130, 'a', 'a', 'a', 'a'};
    for (const std::vector<Byte> large(4097, 128); const Input input : {Input{large}, Input{mixed}}) {
        const auto required = 2 * input.size();
        for (const auto index : kIndexes) {
            for (const auto level : kLevels) {
                SCOPED_TRACE(testing::Message()
                             << "input bytes=" << input.size() << ", index=" << static_cast<unsigned>(index)
                             << ", level=" << static_cast<unsigned>(level));
                GuardedBuffer storage(required);
                const auto output = storage.Output();
                const auto first_capacity = input.size() == large.size() ? required - 1 : 0;
                for (std::size_t capacity = first_capacity; capacity < required; ++capacity) {
                    SCOPED_TRACE(capacity);
                    const auto result = ctx.compress(input, output.first(capacity), level, index);
                    ASSERT_EQ(result.status, Status::OutputTooSmall);
                    ASSERT_EQ(result.size, 0);
                    ASSERT_TRUE(storage.CheckUnwritten());
                }
                const auto result = ctx.compress(input, output, level, index);
                ASSERT_EQ(result.status, Status::Ok);
                ASSERT_LE(result.size, required);
                ASSERT_TRUE(storage.CheckGuards());
                ASSERT_NO_FATAL_FAILURE(CheckDecode(output.first(result.size), input));

                GuardedBuffer extra(required + 1);
                const auto larger = ctx.compress(input, extra.Output(), level, index);
                ASSERT_EQ(larger.status, Status::Ok);
                ASSERT_LE(larger.size, extra.Output().size());
                ASSERT_TRUE(extra.CheckUnwritten(larger.size));
                ASSERT_NO_FATAL_FAILURE(CheckDecode(extra.Output().first(larger.size), input));
            }
        }
    }
}

} // namespace
