// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#ifdef __ANDROID__
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <dlfcn.h>
#include <pthread.h>
#include <sys/types.h>
#include <unistd.h>

namespace BbAdpf {
enum Worker { Pm4, DrawRecorder, VulkanRecorder, WorkerCount };
struct Thread {
    std::atomic<pid_t> tid{};
    std::atomic<clockid_t> clock{};
};
inline std::array<Thread, WorkerCount> threads;
inline std::atomic<bool> foreground{true};

inline void SetForeground(bool active) {
    foreground.store(active, std::memory_order_release);
}

inline void RegisterWorker(Worker worker) {
    clockid_t clock;
    if (pthread_getcpuclockid(pthread_self(), &clock) == 0) {
        threads[worker].clock.store(clock, std::memory_order_relaxed);
        threads[worker].tid.store(gettid(), std::memory_order_release);
    }
}

// The native API is resolved at runtime so Android 11 and unsupported devices
// use the regular scheduler policy. Only the frame producer owns the session.
struct Manager;
struct HintSession;
struct Api {
    using GetManager = Manager* (*)();
    using CreateSession = HintSession* (*)(Manager*, const pid_t*, size_t, int64_t);
    using Report = int (*)(HintSession*, int64_t);
    using Close = void (*)(HintSession*);
    void* library = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
    GetManager get = Symbol<GetManager>("APerformanceHint_getManager");
    CreateSession create = Symbol<CreateSession>("APerformanceHint_createSession");
    Report report = Symbol<Report>("APerformanceHint_reportActualWorkDuration");
    Close close = Symbol<Close>("APerformanceHint_closeSession");

    template<class Fn> Fn Symbol(const char* name) const {
        return library ? reinterpret_cast<Fn>(dlsym(library, name)) : nullptr;
    }
    bool Supported() const { return get && create && report && close; }
};

inline void ReportFrame() {
    static const bool requested = [] {
        const char* option = std::getenv("BB_ANDROID_ADPF");
        return option && option[0] == '1';
    }();
    if (!requested) return;

    static const Api api;
    struct State {
        HintSession* session{};
        std::array<int64_t, WorkerCount> previous{};
        std::array<pid_t, WorkerCount> tids{};
        unsigned reports{};
        bool attempted{}, baseline{};
    };
    static thread_local State state;
    if (!foreground.load(std::memory_order_acquire)) {
        if (state.session) api.close(state.session);
        state = {};
        return;
    }
    // These workers form a pipeline. Report its slowest actively running
    // stage across a guest frame, excluding time blocked on the Vulkan queue.
    if (!state.session) {
        if (state.attempted) return;
        std::array<pid_t, WorkerCount> tids{};
        size_t count = 0;
        for (size_t i = 0; i < threads.size(); ++i) {
            state.tids[i] = threads[i].tid.load(std::memory_order_acquire);
            if (state.tids[i]) tids[count++] = state.tids[i];
        }
        if (!state.tids[Pm4]) return;
        int fps = 60;
        if (const char* option = std::getenv("BB_ANDROID_ADPF_FPS"))
            fps = std::clamp(std::atoi(option), 30, 60);
        const int64_t target = 1000000000 / fps;
        state.attempted = true;
        if (api.Supported()) {
            if (auto* manager = api.get()) state.session = api.create(manager, tids.data(), count, target);
        }
        std::printf("PERF_ADPF status=%s threads=%zu target_ns=%lld\n",
                    state.session ? "active" : "unsupported", count, static_cast<long long>(target));
        if (!state.session) return;
    }

    int64_t duration = 0;
    for (size_t i = 0; i < threads.size(); ++i) {
        if (!state.tids[i]) continue;
        timespec sample{};
        if (clock_gettime(threads[i].clock.load(std::memory_order_relaxed), &sample) != 0) continue;
        const int64_t now = int64_t(sample.tv_sec) * 1000000000 + sample.tv_nsec;
        if (state.previous[i] > 0) duration = std::max(duration, now - state.previous[i]);
        state.previous[i] = now;
    }
    if (state.baseline && duration > 0 && duration < 100000000) {
        if (int error = api.report(state.session, duration); error != 0) {
            std::printf("PERF_ADPF status=report_error code=%d\n", error);
            api.close(state.session);
            state.session = nullptr;
        } else if (++state.reports % 300 == 0) {
            std::printf("PERF_ADPF reports=%u cpu_stage_ns=%lld\n", state.reports,
                        static_cast<long long>(duration));
        }
    }
    state.baseline = true;
}
} // namespace BbAdpf
#endif
