// SPDX-FileCopyrightText: Copyright 2026 Driveclub Android contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
#include <cstddef>
namespace VideoCore::ImageAliasPolicy {
// The same guest base and byte count may represent a completely different
// tiled texture. A cached Vulkan image is valid only with the same layout.
template <typename A, typename B>
constexpr bool SameBackingLayout(const A& a, const B& b) {
    return a.pitch == b.pitch && a.tile_mode == b.tile_mode &&
           a.array_mode == b.array_mode && a.num_bits == b.num_bits &&
           a.num_samples == b.num_samples &&
           a.micro_tiled_mips == b.micro_tiled_mips &&
           a.bank_swizzle == b.bank_swizzle && a.alt_tile == b.alt_tile;
}
// Full identity above is for *exact* Vulkan cache hits only. A guest image
// whose descriptor spans a subresource of the same PS4 allocation can have
// different micro_tiled_mips (derived from mip count), alt_tile or bank_swizzle.
// Rejecting those views in ResolveOverlap caused a new 165-MiB cubemap backing
// for every overlapping view on Android, until the process was SIGKILLed.
// The existing ResolveOverlap handles view dimensions, mips, formats, layers
// and expansion after this core storage-layout gate.
template <typename A, typename B>
constexpr bool CompatibleOverlapLayout(const A& a, const B& b) {
    // PS4 BC textures describe pitch in texels, while a view that reinterprets
    // their storage as 128-bit words describes it in 4x4 blocks. Rejecting
    // 2048-pitch BC vs 512-pitch raw aliases discards the real GPU contents
    // and can produce wrong textures even though the backing is identical.
    // ResolveOverlap has already compared the 2-D block dimensions.
    // Do not relax sample count, bit width, tiling or array organization.
    const auto physical_pitch_a = a.pitch >> (a.props.is_block ? 2 : 0);
    const auto physical_pitch_b = b.pitch >> (b.props.is_block ? 2 : 0);
    return physical_pitch_a == physical_pitch_b &&
           a.tile_mode == b.tile_mode && a.array_mode == b.array_mode &&
           a.num_bits == b.num_bits && a.num_samples == b.num_samples;
}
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
