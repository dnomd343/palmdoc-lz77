#pragma once

#include <cstddef>
#include <cstdint>
#include <random>
#include <vector>

namespace test_support {

inline std::vector<std::uint8_t> RandomBytes(std::mt19937 &rng, const std::size_t size, const unsigned alphabet = 256) {
    std::vector<std::uint8_t> input(size);
    for (auto &byte : input)
        byte = static_cast<std::uint8_t>(rng() % alphabet);
    return input;
}

} // namespace test_support
