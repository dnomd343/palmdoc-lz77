#pragma once

#include <gtest/gtest.h>
#include <palmdoc/palmdoc_lz77.h>

#include <array>

namespace test_support {

inline constexpr std::array kLevels {palmdoc::Level::Fast, palmdoc::Level::Balanced, palmdoc::Level::Best};

class CompressionFixture : public testing::Test {
protected:
    palmdoc::FastCompressor fast;
    palmdoc::BalancedCompressor balanced;
    palmdoc::BestCompressor best;

    enum class Optimality { None, Optimal };
    void CheckEncoding(palmdoc::Input input, palmdoc::Input expected);
    void CheckCompress(palmdoc::Input input, Optimality optimality = Optimality::None);

    [[nodiscard]] palmdoc::Result Compress(palmdoc::Input input, palmdoc::Output output, palmdoc::Level level);
};

} // namespace test_support
