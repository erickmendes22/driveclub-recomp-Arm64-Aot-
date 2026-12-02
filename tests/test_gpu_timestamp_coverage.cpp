// SPDX-License-Identifier: GPL-2.0-or-later
#include <cassert>
#include <cstdio>

#include "video_core/renderer_vulkan/gpu_timestamp_coverage.h"

int main() {
    Vulkan::GpuTimestampCoverage consecutive{64};
    consecutive.Add(10, 30);
    consecutive.Add(15, 25);
    consecutive.Add(24, 40);
    consecutive.Add(70, 80);
    assert(consecutive.Ticks() == 40);

    Vulkan::GpuTimestampCoverage wrapping{8};
    wrapping.Add(248, 4);
    wrapping.Add(0, 8);
    wrapping.Add(16, 20);
    assert(wrapping.Ticks() == 20);
    wrapping.Add(30, 21);
    assert(wrapping.Ticks() == 20);

    std::puts("PASS: GPU spans exclude gaps and overlapping intervals, including timestamp rollover");
}
