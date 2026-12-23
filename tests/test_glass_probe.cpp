// SPDX-License-Identifier: GPL-2.0-or-later
#include "video_core/renderer_vulkan/vk_glass_probe.h"
#include <cassert>
#include <cstdio>

int main(int argc, char**) {
    using Vulkan::GlassDetector;
    Vulkan::GlassLink link{};
    link.destination = 220;
    link.Connect(221, 100, 45);
    assert(!link.Matches(100,45));
    link.destination = 220;
    link.Connect(220, 100, 45);
    assert(link.Matches(100,45));
    assert(!link.Matches(101,45) && !link.Matches(100,46));
    link.Connect(220, 100, 46);
    assert(!link.Matches(100,46));
    Vulkan::GlassDraws baseline;
    baseline.Add(203, 0x25498ec1, 12, 3, 75);
    auto changed = baseline;
    changed.Add(203, 0x25498ec1, 6, 4, 76);
    assert(changed.Get(0x25498ec1).count == 2);
    assert(changed.Get(0x25498ec1).indices == 18);
    assert(changed.Get(0x25498ec1) != baseline.Get(0x25498ec1));
    changed.Add(44, 2, 3, 0, 0);
    assert(!changed.Get(0x25498ec1).count && changed.count == 1);
    for (unsigned j = 3; j <= 34; ++j) changed.Add(44, j, 3, 0, 0);
    assert(changed.count == 32 && changed.overflow == 1);
    for (int mode = 0; mode < 5; ++mode) {
        GlassDetector d;
        assert(!d.Observe({1,67,195,99,0}));
        assert(!d.Observe({2,13,mode == 1 ? 90 : 194,mode == 2 ? 40 : 100,0}));
        assert(d.Observe({mode == 3 ? 4 : 3,67,195,99,mode == 4}) == (mode == 0));
    }
    GlassDetector d;
    d.Observe({1,67,195,99,0});
    for (int i = 2; i < 9; ++i) assert(!d.Observe({i,12,194,99,0}));
    assert(!d.Observe({9,67,195,99,0}));
    if (argc < 2) return 0;
    GlassDetector replay;
    int i = 0, g, r, t;
    while (std::scanf("%d%d%d",&g,&r,&t) == 3) {
        if (replay.Observe({++i,g,r,t,0}))
            std::printf("%d-%d\n", replay.low.index - 1,i - 2);
    }
}
