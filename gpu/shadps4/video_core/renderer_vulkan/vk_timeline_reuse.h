// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <atomic>
#include <cstddef>
#include <optional>
#include <span>

namespace Vulkan {

template <typename Tick, typename Refresh>
std::optional<std::size_t> FindRetiredResource(std::span<const Tick> ticks, std::size_t hint,
                                               Tick completed, Tick recording, Refresh&& refresh) {
    const auto find = [&](Tick observed) -> std::optional<std::size_t> {
        for (std::size_t i = hint; i < ticks.size(); ++i) {
            if (ticks[i] <= observed) {
                return i;
            }
        }
        for (std::size_t i = 0; i < hint; ++i) {
            if (ticks[i] <= observed) {
                return i;
            }
        }
        return std::nullopt;
    };
    if (const auto found = find(completed)) {
        return found;
    }
    // Only a value belonging to an earlier command buffer could have finished.
    for (const Tick tick : ticks) {
        if (tick < recording) {
            return find(refresh());
        }
    }
    return std::nullopt;
}

template <typename Tick>
void PublishCompletedTick(std::atomic<Tick>& known, Tick completed) {
    Tick previous = known.load(std::memory_order_relaxed);
    while (previous < completed &&
           !known.compare_exchange_weak(previous, completed, std::memory_order_release,
                                        std::memory_order_relaxed)) {
    }
}

} // namespace Vulkan
