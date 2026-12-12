#pragma once

#include <gtest/gtest.h>
#include <palmdoc/palmdoc_lz77.h>

#include <array>

namespace test_support {

inline constexpr std::array kLevels {palmdoc::Level::Fast, palmdoc::Level::Balanced, palmdoc::Level::Best};

class Compressor {
    palmdoc::FastCompressor fast_;
    palmdoc::BalancedCompressor balanced_;
    palmdoc::BestCompressor best_;

public:
    palmdoc::Result compress(palmdoc::Input data, palmdoc::Output output, palmdoc::Level level) noexcept {
        if (level == palmdoc::Level::Fast) return fast_.compress(data, output);
        if (level == palmdoc::Level::Balanced) return balanced_.compress(data, output);
        return best_.compress(data, output);
    }
};

class CompressionFixture : public testing::Test {
protected:
    Compressor ctx;
    enum class Optimality { None, Optimal };
    void CheckEncoding(palmdoc::Input input, palmdoc::Input expected);
    void CheckCompress(palmdoc::Input input, Optimality optimality = Optimality::None);
};

} // namespace test_support
