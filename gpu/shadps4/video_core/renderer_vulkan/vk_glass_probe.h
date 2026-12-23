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

struct GlassLink {
    unsigned long long destination{}, display{}, frame{};
    void Connect(unsigned long long input, unsigned long long address, unsigned long long current) {
        display = input && input == destination ? address : 0;
        frame = current;
        destination = 0;
    }
    bool Matches(unsigned long long address, unsigned long long current) const {
        return display && display == address && frame == current;
    }
};

struct GlassDraws {
    struct Entry {
        unsigned long long shader{}, resources{}, state{};
        unsigned count{}, indices{}, flags{};
        bool operator==(const Entry&) const = default;
    };
    Entry entries[32]{};
    unsigned count{}, overflow{};
    unsigned long long target{};
    void Add(unsigned long long uid, unsigned long long shader, unsigned indices, unsigned flags,
             unsigned long long resources) {
        if (target != uid) {
            *this = {};
            target = uid;
        }
        unsigned i = 0;
        while (i < count && entries[i].shader != shader) ++i;
        if (i == 32) { ++overflow; return; }
        if (i == count) ++count;
        auto& e = entries[i];
        e.shader = shader;
        ++e.count;
        e.indices += indices;
        e.flags = flags;
        e.state = (e.state * 1099511628211ull ^ flags) * 1099511628211ull ^ indices;
        e.resources = e.resources * 1099511628211ull ^ resources;
    }
    const Entry& Get(unsigned long long shader) const {
        static constexpr Entry empty{};
        for (unsigned i = 0; i < count; ++i)
            if (entries[i].shader == shader) return entries[i];
        return empty;
    }
};
} // namespace Vulkan
