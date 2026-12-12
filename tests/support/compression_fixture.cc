#include "compression_fixture.h"

#include <algorithm>
#include <utility>

#include "codec_checks.h"
#include "guarded_buffer.h"

namespace test_support {

using palmdoc::Input;
using palmdoc::Level;

static_assert(noexcept(std::declval<palmdoc::FastCompressor &>().compress(kEmptyInput, kEmptyOutput)));
static_assert(noexcept(std::declval<palmdoc::BalancedCompressor &>().compress(kEmptyInput, kEmptyOutput)));
static_assert(noexcept(std::declval<palmdoc::BestCompressor &>().compress(kEmptyInput, kEmptyOutput)));

void CompressionFixture::CheckEncoding(const Input input, const Input expected) {
    for (const auto level : kLevels) {
        SCOPED_TRACE(testing::Message() << "level=" << static_cast<unsigned>(level));
        GuardedBuffer buffer(input.size() * 2);
        const auto output = buffer.Output();
        const auto size = Compress(input, output, level);
        ASSERT_FALSE(palmdoc::is_error(size));
        ASSERT_LE(size, output.size());
        ASSERT_EQ(size, expected.size());
        ASSERT_TRUE(std::ranges::equal(output.first(size), expected));
        ASSERT_TRUE(buffer.CheckUnwritten(size));
    }
}

void CompressionFixture::CheckCompress(const Input input, const Optimality optimality) {
    const auto minimum = optimality == Optimality::None ? 0 : MinSize(input);
    for (const auto level : kLevels) {
        SCOPED_TRACE(testing::Message() << "level=" << static_cast<unsigned>(level)
                                        << ", input bytes=" << input.size());
        const auto capacity = input.size() * 2;
        GuardedBuffer buffer(capacity);
        const auto output = buffer.Output();
        const auto size = Compress(input, output, level);
        ASSERT_FALSE(palmdoc::is_error(size));
        ASSERT_LE(size, output.size());
        const Input encoded = output.first(size);
        ASSERT_TRUE(buffer.CheckUnwritten(size));
        ASSERT_NO_FATAL_FAILURE(CheckStream(encoded, input));
        ASSERT_NO_FATAL_FAILURE(CheckDecode(encoded, input));

        if (level == Level::Best && optimality == Optimality::Optimal) ASSERT_EQ(size, minimum) << "not minimum size";
    }
}

palmdoc::Result CompressionFixture::Compress(const Input input, const palmdoc::Output output, const Level level) {
    if (level == Level::Fast) return fast.compress(input, output);
    if (level == Level::Balanced) return balanced.compress(input, output);
    return best.compress(input, output);
}

} // namespace test_support
