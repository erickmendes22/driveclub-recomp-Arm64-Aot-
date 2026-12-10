// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <algorithm>
#include <cstdint>

namespace Vulkan {

// Sum the union of timestamp intervals in submission order. A later command
// buffer can start its first pipeline stage before the preceding one retires.
class GpuTimestampCoverage {
public:
    explicit constexpr GpuTimestampCoverage(unsigned valid_bits)
        : mask{valid_bits >= 64 ? UINT64_MAX : (std::uint64_t{1} << valid_bits) - 1} {}

    constexpr void Add(std::uint64_t start, std::uint64_t end) {
        const auto span = (end - start) & mask;
        if (span > mask / 2) {
            return;
        }
        const auto overlap = (last_end - start) & mask;
        if (!has_end || overlap > mask / 2) {
            covered += span;
        } else {
            covered += span - std::min(overlap, span);
            if (span <= overlap) {
                return;
            }
        }
        has_end = true;
        last_end = end;
    }

    [[nodiscard]] constexpr std::uint64_t Ticks() const {
        return covered;
    }

private:
    std::uint64_t mask;
    std::uint64_t covered{};
    std::uint64_t last_end{};
    bool has_end{};
};

} // namespace Vulkan
