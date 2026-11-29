// SPDX-License-Identifier: GPL-2.0-or-later
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include "video_core/texture_cache/image_alias_policy.h"
using VideoCore::ImageAliasPolicy::Overlaps;
using VideoCore::ImageAliasPolicy::UniqueExactSizeIndex;
using VideoCore::ImageAliasPolicy::SameBackingLayout;
struct Layout {
    std::uint32_t pitch, num_bits, num_samples, micro_tiled_mips;
    std::uint8_t bank_swizzle, tile_mode, array_mode;
    bool alt_tile;
};
constexpr Layout reference{1280, 32, 1, 0, 3, 2, 2, false};
static_assert(SameBackingLayout(reference, reference));
static_assert(!SameBackingLayout(reference, Layout{1281, 32, 1, 0, 3, 2, 2, false}));
static_assert(!SameBackingLayout(reference, Layout{1280, 32, 1, 0, 3, 1, 2, false}));
static_assert(!SameBackingLayout(reference, Layout{1280, 32, 1, 0, 3, 2, 1, false}));
static_assert(!SameBackingLayout(reference, Layout{1280, 64, 1, 0, 3, 2, 2, false}));
static_assert(!SameBackingLayout(reference, Layout{1280, 32, 4, 0, 3, 2, 2, false}));
static_assert(!SameBackingLayout(reference, Layout{1280, 32, 1, 1, 3, 2, 2, false}));
static_assert(!SameBackingLayout(reference, Layout{1280, 32, 1, 0, 4, 2, 2, false}));
static_assert(!SameBackingLayout(reference, Layout{1280, 32, 1, 0, 3, 2, 2, true}));
static_assert(Overlaps(0x1000, 0x1000, 0x1800, 0x100));
static_assert(Overlaps(0x1800, 0x100, 0x1000, 0x1000));
static_assert(!Overlaps(0x1000, 0x1000, 0x2000, 0x100));
static_assert(!Overlaps(0x1000, 0, 0x1000, 1));
static_assert(!Overlaps(0x1000, 1, 0x1000, 0));
static_assert(Overlaps(UINT64_MAX-4, 5, UINT64_MAX, 1));
static_assert(!Overlaps(UINT64_MAX-4, 4, UINT64_MAX, 1));
int main() {
    const auto bytes = [](std::uint64_t n) { return n; };
    const std::array<std::uint64_t, 1> singleton{0x180000};
    assert(UniqueExactSizeIndex(singleton, 0x180000, bytes) == 0);
    assert(UniqueExactSizeIndex(singleton, 0x40000, bytes) == -1);
    const std::array<std::uint64_t, 4> reused{0x40000, 0x180000, 0x3c0000, 0x80000};
    assert(UniqueExactSizeIndex(reused, 0x3c0000, bytes) == 2);
    assert(UniqueExactSizeIndex(reused, 0x10000, bytes) == -1);
    assert(UniqueExactSizeIndex(reused, 0, bytes) == -1);
    const std::array<std::uint64_t, 3> ambiguous{0x3c0000, 0x180000, 0x3c0000};
    assert(UniqueExactSizeIndex(ambiguous, 0x3c0000, bytes) == -2);
    const std::array<std::uint64_t, 0> empty{};
    assert(UniqueExactSizeIndex(empty, 0x3c0000, bytes) == -1);
    std::puts("PASS: exact image aliases, partial GPU writes and Vulkan backing-layout identity");
}
