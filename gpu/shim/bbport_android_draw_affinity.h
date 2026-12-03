// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <sched.h>
#include <unistd.h>

namespace BbThreads {

using CpuScores = std::array<unsigned long, CPU_SETSIZE>;

inline bool SelectFastRecordingCores(const cpu_set_t& allowed, const CpuScores& scores,
                                     cpu_set_t& fast) {
    CPU_ZERO(&fast);
    if (CPU_COUNT(&allowed) < 6) {
        return false;
    }
    unsigned long best = 0;
    for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
        if (CPU_ISSET(cpu, &allowed)) {
            if (scores[cpu] == 0) {
                return false;
            }
            best = std::max(best, scores[cpu]);
        }
    }
    for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
        if (CPU_ISSET(cpu, &allowed) && scores[cpu] == best) {
            CPU_SET(cpu, &fast);
        }
    }
    return CPU_COUNT(&fast) == 2;
}

#ifdef __ANDROID__
inline bool AndroidRecordingAffinityEnabled() {
    const char* aot = std::getenv("BB_AOT");
    const char* setting = std::getenv("BB_ANDROID_RECORD_AFFINITY");
    return aot && aot[0] && !(setting && setting[0] == '0');
}

inline void ApplyAndroidRecordingAffinity(const char* worker) {
    if (!AndroidRecordingAffinityEnabled()) {
        return;
    }
    struct Topology {
        cpu_set_t allowed{};
        cpu_set_t fast{};
        const char* source{};
    };
    static const auto topology = [] {
        Topology result;
        if (sched_getaffinity(getpid(), sizeof(result.allowed), &result.allowed) != 0) {
            return result;
        }
        for (const char* field : {"cpu_capacity", "cpufreq/cpuinfo_max_freq"}) {
            CpuScores scores{};
            for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
                if (!CPU_ISSET(cpu, &result.allowed)) {
                    continue;
                }
                char path[128];
                std::snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/%s", cpu, field);
                if (auto* file = std::fopen(path, "r")) {
                    if (std::fscanf(file, "%lu", &scores[cpu]) != 1) {
                        scores[cpu] = 0;
                    }
                    std::fclose(file);
                }
            }
            if (SelectFastRecordingCores(result.allowed, scores, result.fast)) {
                result.source = field;
                break;
            }
        }
        return result;
    }();

    // Leave guest threads and Android's pre-existing thread-specific masks alone.
    cpu_set_t current{};
    if (!topology.source || sched_getaffinity(0, sizeof(current), &current) != 0 ||
        !CPU_EQUAL(&current, &topology.allowed)) {
        std::printf("GPU_RECORD_AFFINITY worker=%s status=unchanged\n", worker);
        return;
    }
    if (sched_setaffinity(0, sizeof(topology.fast), &topology.fast) != 0) {
        std::printf("GPU_RECORD_AFFINITY worker=%s status=denied\n", worker);
        return;
    }
    if (sched_getaffinity(0, sizeof(current), &current) != 0 ||
        !CPU_EQUAL(&current, &topology.fast)) {
        (void)sched_setaffinity(0, sizeof(topology.allowed), &topology.allowed);
        std::printf("GPU_RECORD_AFFINITY worker=%s status=mask-mismatch\n", worker);
        return;
    }
    std::printf("GPU_RECORD_AFFINITY worker=%s status=fast-pair source=%s cpu=%d\n",
                worker, topology.source, sched_getcpu());
}
#endif

} // namespace BbThreads
