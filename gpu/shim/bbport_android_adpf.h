// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#ifdef __ANDROID__
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>
#include <sys/types.h>
#include <unistd.h>

namespace BbAdpf {
enum Worker { Pm4, DrawRecorder, VulkanRecorder, WorkerCount };
inline std::array<std::atomic<pid_t>, WorkerCount> threads;
inline std::atomic<bool> foreground{true};
inline std::atomic<int64_t> begin_ns{};
inline std::atomic<uint64_t> begin_wait_ns{};

inline bool Enabled() {
    static const bool enabled = [] {
        const char* option = std::getenv("BB_ANDROID_ADPF");
        return option && option[0] == '1';
    }();
    return enabled;
}

inline int64_t NowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

inline void SetForeground(bool active) {
    foreground.store(active, std::memory_order_release);
    if (!active) begin_ns.store(0, std::memory_order_release);
}

inline void RegisterWorker(Worker worker) {
    threads[worker].store(gettid(), std::memory_order_release);
}

// Called by the PM4 producer before the first draw/dispatch in a display frame.
inline bool NeedsWorkStart() {
    return Enabled() && foreground.load(std::memory_order_relaxed) &&
           !begin_ns.load(std::memory_order_relaxed);
}

inline void BeginFrame(uint64_t gpu_wait_ns) {
    begin_wait_ns.store(gpu_wait_ns, std::memory_order_relaxed);
    begin_ns.store(NowNs(), std::memory_order_release);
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

inline const Api& HintApi() {
    static const Api api;
    return api;
}

inline bool Supported() {
    const auto& api = HintApi();
    return api.Supported() && api.get() != nullptr;
}

inline void ReportFrame(uint64_t gpu_wait_ns) {
    if (!Enabled()) return;
    const auto& api = HintApi();
    struct State {
        HintSession* session{};
        unsigned reports{};
        bool attempted{};
    };
    static thread_local State state;
    if (!foreground.load(std::memory_order_acquire)) {
        if (state.session) api.close(state.session);
        state = {};
        begin_ns.store(0, std::memory_order_release);
        return;
    }
    auto first = begin_ns.load(std::memory_order_acquire);
    if (!first) return;
    const auto first_wait = begin_wait_ns.load(std::memory_order_relaxed);
    if (!begin_ns.compare_exchange_strong(first, 0, std::memory_order_acq_rel)) return;
    const int64_t render_span = NowNs() - first;
    const uint64_t gpu_wait = gpu_wait_ns >= first_wait ? gpu_wait_ns - first_wait : 0;
    // Once the frame has been submitted, the real producer-to-submit interval
    // includes runnable time and hand-offs. Exclude explicit GPU waits.
    if (render_span <= 0 || render_span >= 100000000 || gpu_wait >= uint64_t(render_span)) return;
    const int64_t duration = render_span - static_cast<int64_t>(gpu_wait);
    if (!state.session) {
        if (state.attempted) return;
        std::array<pid_t, WorkerCount> tids{};
        size_t count = 0;
        for (size_t i = 0; i < threads.size(); ++i) {
            const auto tid = threads[i].load(std::memory_order_acquire);
            if (tid) tids[count++] = tid;
        }
        if (!threads[Pm4].load(std::memory_order_acquire)) return;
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

    if (int error = api.report(state.session, duration); error != 0) {
        std::printf("PERF_ADPF status=report_error code=%d\n", error);
        api.close(state.session);
        state.session = nullptr;
    } else if (++state.reports % 300 == 0) {
        std::printf("PERF_ADPF reports=%u work_ns=%lld gpu_wait_ns=%llu\n", state.reports,
                    static_cast<long long>(duration), static_cast<unsigned long long>(gpu_wait));
    }
}
} // namespace BbAdpf
#endif
