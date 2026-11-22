#pragma once

#include <gtest/gtest.h>
#include <palmdoc/palmdoc_lz77.h>

#include <array>

namespace test_support {

inline constexpr std::array kIndexes {palmdoc::Index::Chain, palmdoc::Index::Grouped};
inline constexpr std::array kLevels {palmdoc::Level::Fast, palmdoc::Level::Balanced, palmdoc::Level::Best};

class CompressionFixture : public testing::Test {
protected:
    palmdoc::Compressor ctx;
    enum class Optimality { None, Optimal };
    void CheckEncoding(palmdoc::Input input, palmdoc::Input expected);
    void CheckCompress(palmdoc::Input input, Optimality optimality = Optimality::None);
};

} // namespace test_support
