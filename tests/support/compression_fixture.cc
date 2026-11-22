#include "compression_fixture.h"

#include <algorithm>
#include <utility>

#include "codec_checks.h"
#include "guarded_buffer.h"

namespace test_support {

using palmdoc::Input;
using palmdoc::Level;
using palmdoc::Status;

static_assert(noexcept(palmdoc::compress(std::declval<palmdoc::Compressor &>(), Input{}, palmdoc::Output{})));

void CompressionFixture::CheckCompress(const Input input, const Optimality optimality) {
    const auto minimum = optimality == Optimality::None ? 0 : MinSize(input);
    for (const auto index : kIndexes) {
        for (const auto level : kLevels) {
            SCOPED_TRACE(testing::Message() << "index=" << static_cast<unsigned>(index) << ", level="
                                            << static_cast<unsigned>(level) << ", input bytes=" << input.size());
            const auto capacity = 2 * input.size();
            GuardedBuffer buffer(capacity);
            const auto output = buffer.Output();
            const auto [status, size] = palmdoc::compress(ctx, input, output, level, index);
            ASSERT_EQ(status, Status::Ok);
            ASSERT_LE(size, output.size());
            const Input encoded = output.first(size);
            ASSERT_TRUE(buffer.CheckGuards());
            ASSERT_NO_FATAL_FAILURE(CheckStream(encoded, input));
            ASSERT_NO_FATAL_FAILURE(CheckDecode(encoded, input));

            if (level == Level::Best && optimality == Optimality::Optimal)
                ASSERT_EQ(size, minimum) << "not minimum size";
        }
    }
}

// Exact byte checks are reserved for inputs with a deliberately specified encoding.
void CompressionFixture::CheckEncoding(const Input input, const Input expected) {
    for (const auto index : kIndexes) {
        for (const auto level : kLevels) {
            SCOPED_TRACE(testing::Message()
                         << "index=" << static_cast<unsigned>(index) << ", level=" << static_cast<unsigned>(level));
            GuardedBuffer buffer(2 * input.size());
            const auto output = buffer.Output();
            const auto [status, size] = ctx.compress(input, output, level, index);
            ASSERT_EQ(status, Status::Ok);
            ASSERT_LE(size, output.size());
            ASSERT_EQ(size, expected.size());
            ASSERT_TRUE(std::ranges::equal(output.first(size), expected));
            ASSERT_TRUE(buffer.CheckGuards());
        }
    }
}

} // namespace test_support
