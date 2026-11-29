// SPDX-FileCopyrightText: Copyright 2026 Driveclub Android contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
#include <cstddef>
namespace VideoCore::ImageAliasPolicy {
constexpr bool Overlaps(std::uint64_t first, std::uint64_t first_size,
                        std::uint64_t second, std::uint64_t second_size) {
    if (!first_size || !second_size) return false;
    return first <= second ? second-first < first_size : first-second < second_size;
}
template <typename Candidates, typename GetGuestSize>
constexpr int UniqueExactSizeIndex(const Candidates& images, std::uint64_t requested_size,
                                   GetGuestSize get_size) {
    if (!requested_size) return -1;
    int chosen = -1;
    for (std::size_t i = 0; i < images.size(); ++i) {
        if (get_size(images[i]) != requested_size) continue;
        if (chosen != -1) return -2;
        chosen = static_cast<int>(i);
    }
    return chosen;
}
} // namespace VideoCore::ImageAliasPolicy
