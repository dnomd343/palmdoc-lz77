#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace test_support {

class GuardedBuffer {
public:
    explicit GuardedBuffer(const std::size_t capacity) : storage_(capacity + 2 * kGuardSize, kGuard) {}

    std::span<std::uint8_t> Output() {
        return std::span{storage_}.subspan(kGuardSize, Capacity());
    }

    [[nodiscard]] bool CheckGuards() const {
        return CheckUnwritten(Capacity());
    }

    [[nodiscard]] bool CheckUnwritten(const std::size_t offset = 0) const {
        const auto bytes = std::span{storage_};
        return offset <= Capacity() && std::ranges::all_of(bytes.first(kGuardSize), IsGuard) &&
               std::ranges::all_of(bytes.subspan(kGuardSize + offset), IsGuard);
    }

private:
    static constexpr std::uint8_t kGuard = 0xa5;
    // An odd prefix also exercises output addresses without word alignment.
    static constexpr std::size_t kGuardSize = 17;

    static bool IsGuard(std::uint8_t byte) {
        return byte == kGuard;
    }

    [[nodiscard]] std::size_t Capacity() const {
        return storage_.size() - 2 * kGuardSize;
    }

    std::vector<std::uint8_t> storage_;
};

} // namespace test_support
