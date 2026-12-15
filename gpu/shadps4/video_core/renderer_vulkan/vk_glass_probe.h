// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdlib>

namespace Vulkan {
// Fixed chase-camera regions. A candidate is a short local dropout, not
// evidence that any particular shader caused it.
struct GlassDetector {
    struct Sample { int index, glass, roof, road, trial; };
    Sample previous{}, before{}, low{};
    bool pending = false;

    bool Observe(Sample s) {
        const bool continuous = previous.index && previous.index + 1 == s.index &&
                                previous.trial == s.trial;
        const auto stable = [&](Sample ref) {
            return std::abs(ref.roof - s.roof) < 24 && std::abs(ref.road - s.road) < 32;
        };
        if (!continuous || s.index - low.index > 5 || !stable(before)) pending = false;
        const bool recovered = pending && s.glass >= before.glass - 12;
        if (recovered) pending = false;
        if (continuous && !pending && stable(previous) && s.glass <= 25 &&
            previous.glass >= 40 && previous.glass - s.glass >= 30) {
            before = previous;
            low = s;
            pending = true;
        }
        previous = s;
        return recovered;
    }
};
} // namespace Vulkan
