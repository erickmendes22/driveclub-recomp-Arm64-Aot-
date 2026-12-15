// SPDX-License-Identifier: GPL-2.0-or-later
#include "video_core/renderer_vulkan/vk_glass_probe.h"
#include <cassert>
#include <cstdio>

int main(int argc, char**) {
    using Vulkan::GlassDetector;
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
