// SPDX-License-Identifier: GPL-2.0-or-later
#include <cassert>
#include <cstdint>
#include <cstdio>
#include "video_core/renderer_vulkan/vk_buffer_copy_policy.h"
using Vulkan::BufferCopyPolicy::ByteSpan;
// No partial BC row/slice is zero bytes: the old floor division lost hazards.
static_assert(ByteSpan(1, 1, 1, 1, 0, 0, 4, 4, 16) == 16);  // BC7 1x1
static_assert(ByteSpan(2, 2, 1, 1, 0, 0, 4, 4, 16) == 16);
static_assert(ByteSpan(3, 3, 1, 1, 0, 0, 4, 4, 8) == 8);   // BC1 3x3
static_assert(ByteSpan(5, 4, 1, 1, 0, 0, 4, 4, 8) == 16);  // two blocks
static_assert(ByteSpan(1, 1, 1, 4, 0, 0, 4, 4, 16) == 64); // BC7 four layers
static_assert(ByteSpan(2, 2, 1, 2, 0, 0, 4, 4, 16) == 32);
static_assert(ByteSpan(5, 5, 1, 2, 8, 8, 4, 4, 8) == 64);
static_assert(ByteSpan(1280, 720, 1, 1, 0, 0, 1, 1, 4) == 3686400);
static_assert(ByteSpan(1280, 720, 1, 2, 1280, 768, 1, 1, 4) == 7618560);
static_assert(ByteSpan(0, 720, 1, 1, 0, 0, 1, 1, 4) == 0);
static_assert(ByteSpan(16, 16, 1, 1, 8, 0, 4, 4, 8) == 0);
int main() {
    assert(ByteSpan(1, 1, 1, 128, 0, 0, 4, 4, 16) == 2048);
    std::puts("PASS: complete Vulkan buffer-copy hazard spans for compressed tiny mips and layer arrays");
}
