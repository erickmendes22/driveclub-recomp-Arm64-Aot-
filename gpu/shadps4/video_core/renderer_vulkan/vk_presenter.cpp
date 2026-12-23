#include "bbport_android_adpf.h"
#include "../../../shim/bbport_diagnostics.h"
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#endif
#include "bbport_android_perf.h"
#include "bbport_frame_info.h"
#include "bbport_launch_ready.h"
#include "bbport_performance.h"
#include "bbport_frametrace.h"
#include "common/debug.h"
#include "common/elf_info.h"
#include "common/io_file.h"
#include "common/path_util.h"
#include "common/singleton.h"
#include "common/thread.h"
#include "core/debug_state.h"
#include "core/emulator_settings.h"
#include "sdl_window.h"
#include "video_core/buffer_cache/buffer.h"
#include "shader_recompiler/ir/passes/srt.h"
#include "video_core/renderdoc.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "video_core/renderer_vulkan/vk_anti_lag.h"
#include "video_core/renderer_vulkan/vk_android_graphics_capture.h"
#include "video_core/renderer_vulkan/vk_frame_generation.h"
#include "video_core/renderer_vulkan/vk_graphics_forensics.h"
#include "video_core/renderer_vulkan/vk_graphics_compat.h"
#include "bbport_overlay.h"
#include "bbport_neural_settings.h"
#include "bbport_settings.h"
#include "video_core/renderer_vulkan/vk_temporal_upscaler.h"
#include "video_core/renderer_vulkan/vk_presenter.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"
#include "video_core/renderer_vulkan/vk_reflex.h"
#include "video_core/texture_cache/image.h"

#include <algorithm>
#include <miniz.h>
#include <array>
#include <atomic>
#include <thread>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <cmath>
#include <csetjmp>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <memory>
#include <span>
#include <sstream>
#include <system_error>
#include <thread>
#include <vector>
#include <vk_mem_alloc.h>
#ifdef __ANDROID__
#include <android/thermal.h>
#include <dirent.h>
#include <ranges>
#include <unordered_map>
#endif
#ifdef MemoryBarrier
#undef MemoryBarrier // bbport: winnt.h macro (through fmt), clashes with vk::MemoryBarrier
#endif

extern "C" void runtime_file_miss_stats(uint64_t* slow, uint64_t* fast, uint64_t* slow_us);

#ifdef __ANDROID__
namespace {
std::atomic_bool android_fill_screen{false};
}

extern "C" void bbgpu_android_fill_screen(bool enabled) {
    android_fill_screen.store(enabled, std::memory_order_relaxed);
}
#endif

namespace Vulkan {

namespace {
// When the last image (generated or the game's) went to the display.
std::chrono::steady_clock::time_point g_last_shown{};

#ifdef __ANDROID__
using FrameClock = std::chrono::steady_clock;

double CpuClockMs() {
    const auto clock = BbStats::gpu_thread_clock.load(std::memory_order_relaxed);
    timespec time{};
    if (clock == -1 || clock_gettime(static_cast<clockid_t>(clock), &time) != 0) {
        return -1.0;
    }
    return double(time.tv_sec) * 1000.0 + double(time.tv_nsec) / 1e6;
}

struct ThreadCpu {
    std::string name;
    unsigned long long running_ns{};
    unsigned long long runnable_ns{};
};
using ThreadSnapshot = std::unordered_map<std::string, ThreadCpu>;

void AppendDeviceSample(fmt::memory_buffer& log) {
    static constexpr char cpu_root[] = "/sys/devices/system/cpu/cpufreq";
    static const auto policies = [] {
        std::vector<std::string> result;
        if (DIR* directory = opendir(cpu_root)) {
            while (const auto* entry = readdir(directory)) {
                if (std::string_view name{entry->d_name}; name.starts_with("policy")) {
                    result.emplace_back(name);
                }
            }
            closedir(directory);
        }
        std::ranges::sort(result);
        return result;
    }();
    auto out = std::back_inserter(log);
    fmt::format_to(out, "\nPERF_DEVICE cpu_current_khz");
    bool cpu_available = false;
    for (const auto& name : policies) {
        u64 khz{};
        if (std::ifstream(std::string{cpu_root} + "/" + name + "/scaling_cur_freq") >> khz) {
            fmt::format_to(out, " {}={}", name, khz);
            cpu_available = true;
        }
    }
    if (!cpu_available) {
        fmt::format_to(out, "=unavailable");
    }
    u64 gpu_hz{};
    if (!(std::ifstream("/sys/class/kgsl/kgsl-3d0/devfreq/cur_freq") >> gpu_hz)) {
        std::ifstream("/sys/class/kgsl/kgsl-3d0/gpuclk") >> gpu_hz;
    }
    if (gpu_hz) {
        fmt::format_to(out, " gpu_current_hz={}", gpu_hz);
    } else {
        fmt::format_to(out, " gpu_current_hz=unavailable");
    }
    static const std::unique_ptr<AThermalManager, decltype(&AThermal_releaseManager)> thermal{
        AThermal_acquireManager(), &AThermal_releaseManager};
    fmt::format_to(out, " thermal_status={}",
                   thermal ? int(AThermal_getCurrentThermalStatus(thermal.get())) : -1);
}

ThreadSnapshot ReadThreadCpu() {
    ThreadSnapshot result;
    DIR* tasks = opendir("/proc/self/task");
    if (!tasks) {
        return result;
    }
    while (const auto* entry = readdir(tasks)) {
        if (entry->d_name[0] < '0' || entry->d_name[0] > '9') {
            continue;
        }
        const std::string directory = std::string("/proc/self/task/") + entry->d_name;
        ThreadCpu time;
        if (FILE* stats = std::fopen((directory + "/schedstat").c_str(), "r")) {
            const int fields =
                std::fscanf(stats, "%llu %llu", &time.running_ns, &time.runnable_ns);
            std::fclose(stats);
            if (fields != 2) {
                continue;
            }
        } else {
            continue;
        }
        char name[32]{};
        if (FILE* comm = std::fopen((directory + "/comm").c_str(), "r")) {
            const bool read = std::fgets(name, sizeof(name), comm) != nullptr;
            std::fclose(comm);
            if (!read) {
                continue;
            }
        } else {
            continue;
        }
        time.name = name;
        if (!time.name.empty() && time.name.back() == '\n') {
            time.name.pop_back();
        }
        for (char& character : time.name) {
            if (!std::isalnum(static_cast<unsigned char>(character)) &&
                character != ':' && character != '_' && character != '-') {
                character = '_';
            }
        }
        result.emplace(entry->d_name, std::move(time));
    }
    closedir(tasks);
    return result;
}

class CriticalPathBudget {
public:
    CriticalPathBudget() {
        Reset();
    }

    void Reset() {
        ReadCounters(phase_previous, BbAndroidPerf::phases);
        ReadCounters(wait_previous, BbAndroidPerf::timeline_waits);
        ReadCounters(pipe_previous, BbAndroidPerf::pipe_waits);
        ReadCounters(pm4_previous, BbAndroidPerf::pm4_drains);
        label_previous = Read(BbAndroidPerf::pm4_label_producer_waits);
        label_yields = BbAndroidPerf::label_producer_yields.load(std::memory_order_relaxed);
        compute_fence_skips = BbAndroidPerf::compute_fence_waits_avoided.load(std::memory_order_relaxed);
        ReadCounters(memory_previous, BbAndroidPerf::memory_waits);
        direct_reads = ReadVolume(BbAndroidPerf::sync_readback_direct);
        staged_reads = ReadVolume(BbAndroidPerf::sync_readback_staging);
        prefetch = ReadVolume(BbAndroidPerf::prefetched_readback);
        prefetch_hits = BbAndroidPerf::prefetched_readback_hits.load(std::memory_order_relaxed);
        prefetch_waits = BbAndroidPerf::prefetched_readback_waits.load(std::memory_order_relaxed);
        deferred_compute = BbAndroidPerf::deferred_compute.load(std::memory_order_relaxed);
        range_scopes = BbAndroidPerf::range_order_scopes.load(std::memory_order_relaxed);
        pm4_stores = BbAndroidPerf::pm4_write_faults_avoided.load(std::memory_order_relaxed);
        spill_bytes = BbAndroidPerf::stream_spill_bytes.load(std::memory_order_relaxed);
        spills = BbAndroidPerf::stream_spills.load(std::memory_order_relaxed);
        threads = ReadThreadCpu();
    }

    void Report(u32 frames) {
        constexpr std::array phase_labels{
            "graphics_lookup", "compute_lookup", "draw_packet", "targets", "resources",
            "rendering", "draw_pipe_drain", "draw_pipe_park", "recorder_join", "guest_upload_wait",
            "stencil_transfer_cpu", "depth_transfer_cpu", "shader_metadata", "shader_specialization",
        };
        constexpr std::array wait_labels{
            "other", "guest_buffer_read", "guest_fault_read", "ahead", "finish",
            "submitted", "image_download", "gds_store", "present_source", "stream_recycle",
        };
        constexpr std::array pipe_labels{
            "const_ram", "commands", "compute", "submit", "draw", "rasterizer",
            "pm4", "memory_order", "ring_space",
        };
        fmt::memory_buffer log;
        auto out = std::back_inserter(log);
        fmt::format_to(out, "PERF_PHASE frames={} sampled_wall_ms/frame", frames);
        AppendCounters(log, phase_previous, BbAndroidPerf::phases, phase_labels, frames);
        fmt::format_to(out, "\nPERF_TIMELINE frames={} wait_wall_ms/frame", frames);
        AppendCounters(log, wait_previous, BbAndroidPerf::timeline_waits, wait_labels, frames);
        fmt::format_to(out, "\nPERF_PIPE frames={} wait_wall_ms/frame", frames);
        AppendCounters(log, pipe_previous, BbAndroidPerf::pipe_waits, pipe_labels, frames);
        const u64 current_spills = BbAndroidPerf::stream_spills.load(std::memory_order_relaxed);
        const u64 current_bytes = BbAndroidPerf::stream_spill_bytes.load(std::memory_order_relaxed);
        fmt::format_to(out, " stream_spills={} stream_spill_bytes={}",
                       current_spills - spills, current_bytes - spill_bytes);
        spills = current_spills;
        spill_bytes = current_bytes;
        ReportPm4(log, frames);

        constexpr std::array memory_labels{"graphics", "compute", "constant_dump"};
        fmt::format_to(out, "\nPERF_MEMORY_ORDER frames={} wait_wall_ms/frame", frames);
        AppendCounters(log, memory_previous, BbAndroidPerf::memory_waits, memory_labels, frames);
        const u64 deferred = BbAndroidPerf::deferred_compute.load(std::memory_order_relaxed);
        const u64 scopes = BbAndroidPerf::range_order_scopes.load(std::memory_order_relaxed);
        fmt::format_to(out, " deferred_compute_jobs={} range_order_scopes={}",
                       deferred - deferred_compute, scopes - range_scopes);
        deferred_compute = deferred;
        range_scopes = scopes;
        const auto direct = ReadVolume(BbAndroidPerf::sync_readback_direct);
        const auto staged = ReadVolume(BbAndroidPerf::sync_readback_staging);
        const auto copied = ReadVolume(BbAndroidPerf::prefetched_readback);
        const u64 hits = BbAndroidPerf::prefetched_readback_hits.load(std::memory_order_relaxed);
        const u64 waits = BbAndroidPerf::prefetched_readback_waits.load(std::memory_order_relaxed);
        const u64 stores = BbAndroidPerf::pm4_write_faults_avoided.load(std::memory_order_relaxed);
        fmt::format_to(out, "\nPERF_READBACK frames={} direct_jobs={} direct_bytes={} "
                            "staged_jobs={} staged_bytes={} pm4_write_faults_avoided={} "
                            "prefetch_jobs={} prefetch_bytes={} prefetch_hits={} prefetch_owner_waits={}",
                       frames, direct.jobs - direct_reads.jobs, direct.bytes - direct_reads.bytes,
                       staged.jobs - staged_reads.jobs, staged.bytes - staged_reads.bytes,
                       stores - pm4_stores, copied.jobs - prefetch.jobs, copied.bytes - prefetch.bytes,
                       hits - prefetch_hits, waits - prefetch_waits);
        direct_reads = direct;
        staged_reads = staged;
        pm4_stores = stores;
        prefetch = copied;
        prefetch_hits = hits;
        prefetch_waits = waits;

        auto current = ReadThreadCpu();
        std::vector<ThreadCpu> deltas;
        bool runnable_available = false;
        for (const auto& [tid, now] : current) {
            if (const auto previous = threads.find(tid);
                previous != threads.end() && previous->second.name == now.name &&
                now.running_ns >= previous->second.running_ns &&
                now.runnable_ns >= previous->second.runnable_ns) {
                const u64 running = now.running_ns - previous->second.running_ns;
                const u64 runnable = now.runnable_ns - previous->second.runnable_ns;
                if (running || runnable) {
                    deltas.push_back({now.name, running, runnable});
                    runnable_available |= runnable != 0;
                }
            }
        }
        threads = std::move(current);
        std::ranges::sort(deltas, std::greater{}, [](const auto& task) {
            return task.running_ns + task.runnable_ns;
        });
        fmt::format_to(out, "\nPERF_THREADS frames={} runnable_available={} cpu_ms/frame+runnable_ms/frame",
                       frames, runnable_available);
        for (const auto& task : deltas | std::views::take(10)) {
            fmt::format_to(out, " {}={:.2f}+{:.2f}", task.name,
                           PerFrame(task.running_ns, frames), PerFrame(task.runnable_ns, frames));
        }
        AppendDeviceSample(log);
        fmt::format_to(out, "\n");
        std::fwrite(log.data(), 1, log.size(), stdout);
    }

private:
    struct Volume {
        u64 jobs{};
        u64 bytes{};
    };

    static Volume ReadVolume(const BbAndroidPerf::ReadbackVolume& volume) {
        return {volume.jobs.load(std::memory_order_relaxed),
                volume.bytes.load(std::memory_order_relaxed)};
    }

    struct Value {
        u64 ns{};
        u64 samples{};
    };

    static Value Read(const BbAndroidPerf::Counter& counter) {
        const u64 samples = counter.samples.load(std::memory_order_acquire);
        return {counter.ns.load(std::memory_order_relaxed), samples};
    }

    static double PerFrame(u64 ns, u32 frames) {
        return double(ns) / (frames * 1e6);
    }

    void ReportPm4(fmt::memory_buffer& log, u32 frames) {
        struct OpcodeWait {
            u32 opcode;
            Value delta;
        };
        std::vector<OpcodeWait> waits;
        for (u32 i = 0; i < pm4_previous.size(); ++i) {
            const auto now = Read(BbAndroidPerf::pm4_drains[i]);
            if (now.samples != pm4_previous[i].samples) {
                waits.push_back({i, {now.ns - pm4_previous[i].ns,
                                     now.samples - pm4_previous[i].samples}});
            }
            pm4_previous[i] = now;
        }
        std::ranges::sort(waits, [](const auto& a, const auto& b) { return a.delta.ns > b.delta.ns; });
        const u64 skipped = BbAndroidPerf::compute_fence_waits_avoided.load(std::memory_order_relaxed);
        auto out = std::back_inserter(log);
        const auto label = Read(BbAndroidPerf::pm4_label_producer_waits);
        const u64 yields = BbAndroidPerf::label_producer_yields.load(std::memory_order_relaxed);
        fmt::format_to(out, "\nPERF_PM4_DRAIN frames={} compute_pending_fence_hits={} "
                            "producer_yields={} wait_wall_ms/frame label_producer={:.3f}/{}",
                       frames, skipped - compute_fence_skips, yields - label_yields,
                       PerFrame(label.ns - label_previous.ns, frames),
                       label.samples - label_previous.samples);
        label_previous = label;
        label_yields = yields;
        compute_fence_skips = skipped;
        for (const auto& op : waits | std::views::take(8)) {
            fmt::format_to(out, " op_{:02x}={:.3f}/{}", op.opcode, PerFrame(op.delta.ns, frames),
                           op.delta.samples);
        }
    }

    template<size_t Size>
    static void ReadCounters(std::array<Value, Size>& previous,
                             const std::array<BbAndroidPerf::Counter, Size>& counters) {
        for (size_t i = 0; i < Size; ++i) {
            previous[i] = Read(counters[i]);
        }
    }

    template<size_t Size>
    static void AppendCounters(fmt::memory_buffer& log, std::array<Value, Size>& previous,
                               const std::array<BbAndroidPerf::Counter, Size>& counters,
                               const std::array<const char*, Size>& labels, u32 frames) {
        for (size_t i = 0; i < Size; ++i) {
            const auto now = Read(counters[i]);
            const u64 samples = now.samples - previous[i].samples;
            fmt::format_to(std::back_inserter(log), " {}={:.3f}/{}", labels[i],
                           PerFrame(now.ns - previous[i].ns, frames), samples);
            previous[i] = now;
        }
    }

    std::array<Value, BbAndroidPerf::PhaseCount> phase_previous{};
    std::array<Value, BbAndroidPerf::timeline_waits.size()> wait_previous{};
    std::array<Value, BbAndroidPerf::PipeReasonCount> pipe_previous{};
    std::array<Value, BbAndroidPerf::pm4_drains.size()> pm4_previous{};
    Value label_previous{};
    u64 label_yields{};
    std::array<Value, BbAndroidPerf::memory_waits.size()> memory_previous{};
    Volume direct_reads{}, staged_reads{}, prefetch{};
    u64 prefetch_hits{}, prefetch_waits{}, deferred_compute{}, range_scopes{};
    u64 pm4_stores{}, compute_fence_skips{};
    u64 spill_bytes{};
    u64 spills{};
    ThreadSnapshot threads;
};

void ReportDrawBudget(Scheduler& scheduler, u32 batch_limit,
                      vk::Extent2D input, vk::Extent2D composed,
                      double prepare_ms, double lease_ms, double ahead_ms) {
    const auto now = FrameClock::now();
    const auto timing = scheduler.ReadQueueTiming();
    const auto driver = scheduler.GetWorkSemaphore()->ReadDriverStats();
    const auto submit_tick = scheduler.CurrentTick();
    const u64 idle_ns = BbStats::gpu_idle_ns.load(std::memory_order_relaxed);
    const u64 draw_calls = BbStats::draws.load(std::memory_order_relaxed);
    using GraphicsForensics::Event;
    const u64 forced_flushes = GraphicsForensics::Read(Event::DrawBatchFlush);
    const u64 pass_splits = GraphicsForensics::Read(Event::DrawBatchPassSplit);
    const u64 boundary_flushes = GraphicsForensics::Read(Event::DrawBatchBoundaryFlush);
    static auto started = now;
    static auto previous = timing;
    static auto previous_driver = driver;
    static auto previous_idle_ns = idle_ns;
    static auto previous_draw_calls = draw_calls;
    static auto previous_submit_tick = submit_tick;
    static auto previous_forced_flushes = forced_flushes;
    static auto previous_pass_splits = pass_splits;
    static auto previous_boundary_flushes = boundary_flushes;
    const u64 vrs_draws = GraphicsForensics::Read(Event::SceneVrsDraw);
    const u64 vrs_scaled_draws = GraphicsForensics::Read(Event::SceneVrsScaledDraw);
    const u64 vrs_scaled_candidates = GraphicsForensics::Read(Event::SceneVrsScaledCandidate);
    static auto previous_vrs_draws = vrs_draws;
    static auto previous_vrs_scaled_draws = vrs_scaled_draws;
    static auto previous_vrs_scaled_candidates = vrs_scaled_candidates;
    const u64 depth_copies = GraphicsForensics::Read(Event::Depth32Copy);
    const u64 depth_reuses = GraphicsForensics::Read(Event::Depth32LinearReuse);
    const u64 depth_visible = GraphicsForensics::Read(Event::Depth32VisibleTiling);
    const u64 alias_copies = BbAndroidPerf::ordered_alias_copies.load(std::memory_order_relaxed);
    const u64 alias_bytes = BbAndroidPerf::alias_scratch_bytes_avoided.load(std::memory_order_relaxed);
    static auto previous_depth_copies = depth_copies;
    static auto previous_depth_reuses = depth_reuses;
    static auto previous_depth_visible = depth_visible;
    static auto previous_alias_copies = alias_copies;
    static auto previous_alias_bytes = alias_bytes;
    const u64 disjoint_boundaries =
        BbAndroidPerf::disjoint_render_boundaries.load(std::memory_order_relaxed);
    const u64 continued_clears = BbAndroidPerf::contiguous_clear_passes.load(std::memory_order_relaxed);
    static auto previous_disjoint_boundaries = disjoint_boundaries;
    static auto previous_continued_clears = continued_clears;
    static auto previous_batch_limit = batch_limit;
    static CriticalPathBudget critical_path;
#if defined(ARCH_ARM64)
    static auto previous_srt = Shader::ReadSrtWalkerStats();
#endif
    static double previous_cpu_ms = CpuClockMs();
    static u32 frames = 0;
    static double prepare_total = 0.0, lease_total = 0.0, ahead_total = 0.0;
    const auto start_window = [&](double cpu_ms) {
        started = now;
        previous = timing;
        previous_driver = driver;
        previous_idle_ns = idle_ns;
        previous_draw_calls = draw_calls;
        previous_submit_tick = submit_tick;
        previous_forced_flushes = forced_flushes;
        previous_pass_splits = pass_splits;
        previous_boundary_flushes = boundary_flushes;
        previous_alias_copies = alias_copies;
        previous_alias_bytes = alias_bytes;
        previous_depth_copies = depth_copies;
        previous_depth_reuses = depth_reuses;
        previous_depth_visible = depth_visible;
        previous_disjoint_boundaries = disjoint_boundaries;
        previous_continued_clears = continued_clears;
        previous_batch_limit = batch_limit;
        previous_cpu_ms = cpu_ms;
        frames = 0;
        prepare_total = lease_total = ahead_total = 0.0;
    };
    if (batch_limit != previous_batch_limit) {
        critical_path.Reset();
        scheduler.ReportSampledRenderPasses(0);
#if defined(ARCH_ARM64)
        previous_srt = Shader::ReadSrtWalkerStats();
#endif
        start_window(CpuClockMs());
        return;
    }
    ++frames;
    prepare_total += prepare_ms;
    lease_total += lease_ms;
    ahead_total += ahead_ms;
    const double seconds = std::chrono::duration<double>(now - started).count();
    if (seconds < 5.0) {
        return;
    }
    const double cpu_ms = CpuClockMs();
    const double thread_delta = cpu_ms >= 0 && previous_cpu_ms >= 0 ? cpu_ms - previous_cpu_ms : -1;
    const double gpu_ms = timing.available ? timing.gpu_span_ms - previous.gpu_span_ms : -1;
    BbPerformance::SetDrawQueueLoad(gpu_ms > 0 ? gpu_ms / (seconds * 1000.0) : -1.0);
    std::printf("PERF_DRAW frames=%u interval=%.2f s source=%ux%u composed=%ux%u "
                "pm4_cpu_ms/frame=%.2f pm4_submit_idle_ms/frame=%.2f "
                "prepare_ms/frame=%.2f frame_lease_ms/frame=%.2f frames_ahead_ms/frame=%.2f "
                "draw_timeline_wait_ms/frame=%.2f draw_submit_lock_ms/frame=%.2f gpu_draw_span_ms/frame=%.2f "
                "gpu_queries=%llu gpu_pending=%u gpu_skipped=%llu query_read_ms/frame=%.3f "
                "batch_limit=%u draw_submits/frame=%.2f forced_batches/frame=%.2f "
                "batch_pass_splits/frame=%.2f boundary_batches/frame=%.2f guest_draw_calls/frame=%.2f\n",
                frames, seconds, input.width, input.height, composed.width, composed.height,
                thread_delta >= 0 ? thread_delta / frames : -1.0,
                double(idle_ns - previous_idle_ns) / 1e6 / frames, prepare_total / frames,
                lease_total / frames, ahead_total / frames,
                (timing.waiting_ms - previous.waiting_ms) / frames,
                (timing.submit_lock_ms - previous.submit_lock_ms) / frames,
                gpu_ms >= 0 ? gpu_ms / frames : -1.0,
                static_cast<unsigned long long>(timing.completed - previous.completed), timing.pending,
                static_cast<unsigned long long>(timing.skipped - previous.skipped),
                (timing.query_cpu_ms - previous.query_cpu_ms) / frames, batch_limit,
                double(submit_tick - previous_submit_tick) / frames,
                double(forced_flushes - previous_forced_flushes) / frames,
                double(pass_splits - previous_pass_splits) / frames,
                double(boundary_flushes - previous_boundary_flushes) / frames,
                double(draw_calls - previous_draw_calls) / frames);
    std::printf("PERF_GPU_DRIVER frames=%u draw_submit_ms/frame=%.3f "
                "timeline_query_ms/frame=%.3f timeline_queries=%llu "
                "timeline_refreshes_skipped=%llu command_pool_growths=%llu\n",
                frames, (timing.submit_driver_ms - previous.submit_driver_ms) / frames,
                double(driver.query_ns - previous_driver.query_ns) / 1e6 / frames,
                static_cast<unsigned long long>(driver.queries - previous_driver.queries),
                static_cast<unsigned long long>(driver.refreshes_skipped -
                                                previous_driver.refreshes_skipped),
                static_cast<unsigned long long>(driver.pool_growths - previous_driver.pool_growths));
    using Work = Scheduler::SampledWork;
    const auto samples = [&](Work work) {
        return timing.work_samples[u32(work)] - previous.work_samples[u32(work)];
    };
    const auto sample_ms = [&](Work work) {
        const u64 count = samples(work);
        return count ? (timing.work_ms[u32(work)] - previous.work_ms[u32(work)]) / count : -1.0;
    };
    std::printf("PERF_DEPTH32 frames=%u copies=%llu linear_reused=%llu visible_tiled=%llu "
                "gpu_ms_per_sample full=%.3f/%llu reuse=%.3f/%llu visible=%.3f/%llu\n",
                frames, static_cast<unsigned long long>(depth_copies - previous_depth_copies),
                static_cast<unsigned long long>(depth_reuses - previous_depth_reuses),
                static_cast<unsigned long long>(depth_visible - previous_depth_visible),
                sample_ms(Work::DepthCopy), static_cast<unsigned long long>(samples(Work::DepthCopy)),
                sample_ms(Work::ReusedDepthCopy),
                static_cast<unsigned long long>(samples(Work::ReusedDepthCopy)),
                sample_ms(Work::VisibleDepthCopy),
                static_cast<unsigned long long>(samples(Work::VisibleDepthCopy)));
    std::printf("PERF_GPU_COPY frames=%u ordered_alias_copies=%llu scratch_bytes_avoided=%llu\n",
                frames, static_cast<unsigned long long>(alias_copies - previous_alias_copies),
                static_cast<unsigned long long>(alias_bytes - previous_alias_bytes));
    std::printf("PERF_GPU_PASS frames=%u sampling=1/97 gpu_ms_per_sample "
                "no_color=%.3f/%llu color=%.3f/%llu multi_color=%.3f/%llu\n", frames,
                sample_ms(Work::NoColorPass),
                static_cast<unsigned long long>(samples(Work::NoColorPass)),
                sample_ms(Work::ColorPass), static_cast<unsigned long long>(samples(Work::ColorPass)),
                sample_ms(Work::MultiColorPass),
                static_cast<unsigned long long>(samples(Work::MultiColorPass)));
    std::printf("PERF_GPU_BOUNDARY frames=%u disjoint_skips=%llu continued_after_clear=%llu\n",
                frames, static_cast<unsigned long long>(disjoint_boundaries - previous_disjoint_boundaries),
                static_cast<unsigned long long>(continued_clears - previous_continued_clears));
    const auto take = [](auto& counter) {
        return static_cast<unsigned long long>(counter.exchange(0, std::memory_order_relaxed));
    };
    std::printf("PERF_GPU_BATCH frames=%u extended_batches=%llu soft_limit=%u maximum_extension_limit=%u\n",
                frames, take(BbAndroidPerf::draw_batch_extensions), batch_limit,
                batch_limit == 256 ? 512u : batch_limit);
    std::printf("PERF_DEPTH_ATLAS frames=%u candidates=%llu partial_passes=%llu "
                "full_area_reopens=%llu pixels_excluded=%llu fragment_binds_elided=%llu\n", frames,
                take(BbAndroidPerf::depth_atlas_area_candidates),
                take(BbAndroidPerf::depth_atlas_area_passes),
                take(BbAndroidPerf::depth_atlas_area_reopens),
                take(BbAndroidPerf::depth_atlas_pixels_excluded),
                take(BbAndroidPerf::depth_fragment_bindings_elided));
    std::printf("PERF_GBUFFER_AREA frames=%u candidates=%llu partial_passes=%llu "
                "reopens=%llu pixels_excluded=%llu\n", frames,
                take(BbAndroidPerf::color_area_candidates), take(BbAndroidPerf::color_area_passes),
                take(BbAndroidPerf::color_area_reopens), take(BbAndroidPerf::color_area_pixels_excluded));
    std::printf("PERF_READBACK_SUBMIT frames=%u reused_submits=%llu forced_submits=%llu "
                "ticket_hits=%llu prefetch_copies_skipped=%llu\n", frames,
                take(BbAndroidPerf::readback_submitted_reused), take(BbAndroidPerf::readback_forced_submit),
                take(BbAndroidPerf::readback_ticket_hits), take(BbAndroidPerf::readback_prefetch_copies_skipped));
    std::printf("PERF_SHADER_INLINE frames=%u reused=%llu\n",
                frames, take(BbAndroidPerf::shader_inline_reuses));
    std::printf("PERF_PM4_REGISTERS frames=%u identical_writes_skipped=%llu\n", frames,
                take(BbAndroidPerf::unchanged_register_writes));
    auto& pm4_packets = BbAndroidPerf::pm4_decoded_packets;
    std::printf("PERF_PM4_WORK frames=%u graphics_packets=%llu compute_packets=%llu "
                "constant_packets=%llu register_only_packets=%llu ordered_host_commands=%llu "
                "ordered_readbacks=%llu inline_readbacks=%llu queued_retirements=%llu\n",
                frames, take(pm4_packets[0]), take(pm4_packets[1]), take(pm4_packets[2]),
                take(BbAndroidPerf::pm4_register_only_packets),
                take(BbAndroidPerf::pm4_ordered_host_commands),
                take(BbAndroidPerf::pm4_ordered_readbacks),
                take(BbAndroidPerf::pm4_inline_readbacks),
                take(BbAndroidPerf::pm4_queued_retirements));
    std::printf("PERF_VRS frames=%u draws=%llu scaled_draws=%llu scaled_candidates=%llu "
                "primed_scene=%llu primed_reflection=%llu\n", frames,
                static_cast<unsigned long long>(vrs_draws - previous_vrs_draws),
                static_cast<unsigned long long>(vrs_scaled_draws - previous_vrs_scaled_draws),
                static_cast<unsigned long long>(vrs_scaled_candidates - previous_vrs_scaled_candidates),
                take(BbAndroidPerf::vrs_primed_scene), take(BbAndroidPerf::vrs_primed_reflection));
    previous_vrs_draws = vrs_draws;
    previous_vrs_scaled_draws = vrs_scaled_draws;
    previous_vrs_scaled_candidates = vrs_scaled_candidates;
    if (const u64 fsr_samples = samples(Work::Fsr31Dispatch)) {
        const char* lite_mode = std::getenv("DC_LITE");
        std::printf("%s frames=%u samples=%llu gpu_ms_per_sample=%.3f\n",
                    lite_mode && (*lite_mode == 'n' || *lite_mode == 'g') ? "PERF_LITE_ROUTE" : "PERF_FSR31", frames,
                    static_cast<unsigned long long>(fsr_samples), sample_ms(Work::Fsr31Dispatch));
    }
    const auto lite_samples = [&](Work w) { return static_cast<unsigned long long>(samples(w)); };
    if (samples(Work::LitePost) || samples(Work::LitePre) || samples(Work::LiteWait)) {
        std::printf("PERF_LITE_PHASE gpu_ms/samples exposure=%.4f/%llu pre=%.4f/%llu "
                    "htp_sync=%.4f/%llu k1=%.4f/%llu k2=%.4f/%llu retire=%.4f/%llu\n",
                    sample_ms(Work::LiteExposure), lite_samples(Work::LiteExposure),
                    sample_ms(Work::LitePre), lite_samples(Work::LitePre),
                    sample_ms(Work::LiteWait), lite_samples(Work::LiteWait),
                    sample_ms(Work::LitePost), lite_samples(Work::LitePost),
                    sample_ms(Work::LiteK2), lite_samples(Work::LiteK2),
                    sample_ms(Work::LiteRetire), lite_samples(Work::LiteRetire));
    }
    const u64 guest_temporal_samples = samples(Work::GuestTemporalDispatch);
    const u64 motion_prep_samples = samples(Work::FsrMotionPreparation);
    const auto temporal_replaced = take(BbAndroidPerf::guest_temporal_replaced);
    if (guest_temporal_samples || motion_prep_samples || temporal_replaced) {
        std::printf("PERF_TEMPORAL frames=%u guest_ms_per_sample=%.3f/%llu "
                    "motion_ms_per_sample=%.3f/%llu replaced=%llu\n", frames,
                    sample_ms(Work::GuestTemporalDispatch),
                    static_cast<unsigned long long>(guest_temporal_samples),
                    sample_ms(Work::FsrMotionPreparation),
                    static_cast<unsigned long long>(motion_prep_samples), temporal_replaced);
    }
    std::printf("PERF_DRAW_BINDINGS frames=%u descriptor_writes_elided=%llu "
                "constant_bytes_reused=%llu\n", frames,
                take(BbAndroidPerf::graphics_descriptor_writes_elided),
                take(BbAndroidPerf::draw_constant_bytes_reused));
    const int trial = AndroidGraphicsCapture::Trial();
    std::printf("PERF_TEXTURE_VIEW trial=%d frame=%llu rebinds=%llu changed=%llu\n", trial,
                (unsigned long long)BbStats::gpu_frames.load(std::memory_order_relaxed),
                (unsigned long long)BbStats::texture_rebinds.load(std::memory_order_relaxed),
                (unsigned long long)BbStats::texture_view_changes.load(std::memory_order_relaxed));
    const bool stable = BbStats::stable_reflections.load(std::memory_order_relaxed) &&
                        trial != 8 && !AndroidGraphicsCapture::BypassPerformanceChanges();
    if (stable || BbStats::mirror_skipping.load(std::memory_order_relaxed)) {
        const auto skipped = BbStats::mirror_skipped.exchange(0, std::memory_order_relaxed);
        std::printf("PERF_MIRROR frames=%u skipped_draws=%llu stable=%d\n", frames,
                    static_cast<unsigned long long>(skipped), int(stable));
    }
    scheduler.ReportSampledRenderPasses(frames);
#if defined(ARCH_ARM64)
    const auto srt = Shader::ReadSrtWalkerStats();
    const u64 checks = srt.checks - previous_srt.checks;
    std::printf("PERF_SRT native/frame=%.2f interpreter/frame=%.2f checks=%llu fallbacks=%llu "
                "native_us/check=%.3f interpreter_us/check=%.3f\n",
                double(srt.native_calls - previous_srt.native_calls) / frames,
                double(srt.interpreted_calls - previous_srt.interpreted_calls) / frames,
                static_cast<unsigned long long>(checks),
                static_cast<unsigned long long>(srt.fallbacks - previous_srt.fallbacks),
                checks ? double(srt.native_check_ns - previous_srt.native_check_ns) /
                             double(checks) / 1000.0 : -1.0,
                checks ? double(srt.interpreter_check_ns - previous_srt.interpreter_check_ns) /
                             double(checks) / 1000.0 : -1.0);
    previous_srt = srt;
#endif
    critical_path.Report(frames);
    start_window(cpu_ms);
}
#endif
} // namespace


bool CanBlitToSwapchain(const vk::PhysicalDevice physical_device, vk::Format format) {
    const vk::FormatProperties props{physical_device.getFormatProperties(format)};
    return static_cast<bool>(props.optimalTilingFeatures & vk::FormatFeatureFlagBits::eBlitDst);
}

[[nodiscard]] vk::ImageSubresourceLayers MakeImageSubresourceLayers() {
    return vk::ImageSubresourceLayers{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .mipLevel = 0,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };
}

[[nodiscard]] vk::ImageBlit MakeImageBlit(s32 frame_width, s32 frame_height, s32 dst_width,
                                          s32 dst_height, s32 offset_x, s32 offset_y) {
    return vk::ImageBlit{
        .srcSubresource = MakeImageSubresourceLayers(),
        .srcOffsets =
            std::array{
                vk::Offset3D{
                    .x = 0,
                    .y = 0,
                    .z = 0,
                },
                vk::Offset3D{
                    .x = frame_width,
                    .y = frame_height,
                    .z = 1,
                },
            },
        .dstSubresource = MakeImageSubresourceLayers(),
        .dstOffsets =
            std::array{
                vk::Offset3D{
                    .x = offset_x,
                    .y = offset_y,
                    .z = 0,
                },
                vk::Offset3D{
                    .x = offset_x + dst_width,
                    .y = offset_y + dst_height,
                    .z = 1,
                },
            },
    };
}

[[nodiscard]] vk::ImageBlit MakeImageBlitStretch(s32 frame_width, s32 frame_height,
                                                 s32 swapchain_width, s32 swapchain_height) {
    return MakeImageBlit(frame_width, frame_height, swapchain_width, swapchain_height, 0, 0);
}

static vk::Rect2D FitImage(s32 frame_width, s32 frame_height, s32 swapchain_width,
                           s32 swapchain_height) {
    float frame_aspect = static_cast<float>(frame_width) / frame_height;
    float swapchain_aspect = static_cast<float>(swapchain_width) / swapchain_height;

    u32 dst_width = swapchain_width;
    u32 dst_height = swapchain_height;

    if (frame_aspect > swapchain_aspect) {
        dst_height = static_cast<s32>(swapchain_width / frame_aspect);
    } else {
        dst_width = static_cast<s32>(swapchain_height * frame_aspect);
    }

    const s32 offset_x = (swapchain_width - dst_width) / 2;
    const s32 offset_y = (swapchain_height - dst_height) / 2;

    return vk::Rect2D{{offset_x, offset_y}, {dst_width, dst_height}};
}

[[nodiscard]] vk::ImageBlit MakeImageBlitFit(s32 frame_width, s32 frame_height, s32 swapchain_width,
                                             s32 swapchain_height) {
#ifdef __ANDROID__
    if (android_fill_screen.load(std::memory_order_relaxed))
        return MakeImageBlitStretch(frame_width, frame_height, swapchain_width, swapchain_height);
#endif
    const auto& dst_rect = FitImage(frame_width, frame_height, swapchain_width, swapchain_height);

    return MakeImageBlit(frame_width, frame_height, dst_rect.extent.width, dst_rect.extent.height,
                         dst_rect.offset.x, dst_rect.offset.y);
}

// bbport: screenshot capture and ImGui overlays removed; the port presents directly.

Presenter::Presenter(Frontend::WindowSDL& window_, AmdGpu::Liverpool* liverpool_)
    : window{window_}, liverpool{liverpool_},
      instance{window, EmulatorSettings.GetGpuId(), EmulatorSettings.IsVkValidationEnabled(),
               EmulatorSettings.IsVkCrashDiagnosticEnabled()},
      draw_scheduler{instance, true}, present_scheduler{instance}, flip_scheduler{instance},
      swapchain{instance, window}, runtime{instance, draw_scheduler},
      rasterizer{std::make_unique<Rasterizer>(instance, draw_scheduler, runtime, liverpool)},
      texture_cache{rasterizer->GetTextureCache()} {
    const u32 num_images = swapchain.GetImageCount();
    const vk::Device device = instance.GetDevice();

    // Create presentation frames.
    present_frames.resize(num_images);
    for (u32 i = 0; i < num_images; i++) {
        Frame& frame = present_frames[i];
        frame.id = i;
        auto fence = Check<"create present done fence">(
            device.createFence({.flags = vk::FenceCreateFlagBits::eSignaled}));
        frame.present_done = fence;
        free_queue.push(&frame);
    }

    fsr_settings.enable = EmulatorSettings.IsFsrEnabled();
    fsr_settings.use_rcas = EmulatorSettings.IsRcasEnabled();
    fsr_settings.rcas_attenuation =
        static_cast<float>(EmulatorSettings.GetRcasAttenuation() / 1000.f);

    fsr_pass.Create(device, instance.GetAllocator(), num_images);
    // bbport: frames are composed in RGBA8 (what frame generation reads and writes) and
    // blitted into the swapchain's format.
    pp_pass.Create(device, FrameGenerator::ColorFormat);
    // bbport: HDR output (BB_HDR=1, display in HDR mode): the swapchain in HDR10 from the start,
    // each frame converted by hdr_pass, and the overlay drawn into the SDR frame before that.
    if (EmulatorSettings.IsHdrAllowed()) {
        if (swapchain.HasHDR()) {
            swapchain.SetHDR(true);
            hdr_output = true;
            hdr_pass.Create(device, instance.GetAllocator(), vk::Format::eA2B10G10R10UnormPack32);
            BbSettings::Get().hdr_output = true;
            std::printf("HDR: HDR10 output, paper white %.0f nits, peak %.0f nits\n",
                        BbSettings::Get().hdr_paper.load(), BbSettings::Get().hdr_peak.load());
        } else {
            std::printf("HDR: the display offers no HDR10 output (Windows HDR off?): SDR\n");
        }
    }
    // bbport: the overlay draws over every presented image, generated ones included: its
    // vertex buffers must not be reused while one of them is still drawn.
    BbOverlay::Init(instance, hdr_output ? FrameGenerator::ColorFormat : swapchain.GetSurfaceFormat().format,
                    num_images * (FrameGenerator::MaxGenerated + 1));

    frame_generator = std::make_unique<FrameGenerator>(instance, draw_scheduler);
    neural = std::make_unique<NeuralRendering>(instance, draw_scheduler);
#ifdef __ANDROID__
    draw_scheduler.EnableQueueTiming();
    present_scheduler.EnableQueueTiming();
#endif
    swapchain_frame_gen = frame_generator->Wanted();
    rasterizer->GetUpscaler().SetFrameGenerator(frame_generator.get());
    const vk::Extent2D extent = swapchain.GetExtent();
    if (extent.width > 0 && extent.height > 0) {
        expected_ratio = static_cast<float>(extent.width) / static_cast<float>(extent.height);
        SetExpectedGameSize(s32(extent.width), s32(extent.height));
    }
}

Presenter::~Presenter() {
    rasterizer->GetUpscaler().SetFrameGenerator(nullptr);

    // Frame generation reads the frames and their generated images: drain it before them.
    frame_generator.reset();
    draw_scheduler.Finish();
    present_scheduler.Finish();
    flip_scheduler.Finish();
    Check(instance.GetDevice().waitIdle());
    BbOverlay::Shutdown();
    Check(draw_scheduler.CommandBuffer().reset());
    Check(present_scheduler.CommandBuffer().reset());
    Check(flip_scheduler.CommandBuffer().reset());

    const vk::Device device = instance.GetDevice();
    for (auto& frame : present_frames) {
        DestroyGenerated(&frame);
        vmaDestroyImage(instance.GetAllocator(), frame.image, frame.allocation);
        device.destroyImageView(frame.image_view);
        device.destroyFence(frame.present_done);
    }
    if (hudless_frame.image) {
        vmaDestroyImage(instance.GetAllocator(), hudless_frame.image, hudless_frame.allocation);
        device.destroyImageView(hudless_frame.image_view);
    }
}

void Presenter::DestroyGenerated(Frame* frame, u32 from) {
    const vk::Device device = instance.GetDevice();
    for (u32 i = from; i < frame->generated.size(); ++i) {
        auto& generated = frame->generated[i];
        if (generated.view) {
            device.destroyImageView(generated.view);
        }
        if (generated.image) {
            vmaDestroyImage(instance.GetAllocator(), generated.image, generated.allocation);
        }
        generated = {};
    }
    frame->generated_count = std::min(frame->generated_count, from);
}

u32 Presenter::EnsureGenerated(Frame* frame, u32 count) {
    // Only as many as the setting asks for (FSR 3.1 and DLSS 2x: one): at 4K each is 33 MB,
    // and every presentation frame has its own. The rest are freed (the frame's fence was
    // waited for in GetRenderFrame, so the GPU is done with them).
    count = std::min<u32>(count, u32(frame->generated.size()));
    DestroyGenerated(frame, count);
    const vk::Device device = instance.GetDevice();
    for (u32 i = 0; i < count; ++i) {
        auto& generated = frame->generated[i];
        if (generated.image) {
            continue;
        }
        const VkImageCreateInfo image_info = static_cast<VkImageCreateInfo>(vk::ImageCreateInfo{
            .imageType = vk::ImageType::e2D,
            .format = FrameGenerator::ColorFormat,
            .extent = {frame->width, frame->height, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = vk::SampleCountFlagBits::e1,
            .usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled |
                     vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst,
        });
        const VmaAllocationCreateInfo alloc_info = {
            .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
        };
        VkImage image{};
        if (vmaCreateImage(instance.GetAllocator(), &image_info, &alloc_info, &image,
                           &generated.allocation, nullptr) != VK_SUCCESS) {
            LOG_ERROR(Render_Vulkan, "Frame generation: no memory for the generated frames");
            DestroyGenerated(frame, i);
            return i;
        }
        generated.image = vk::Image{image};
        SetObjectName(device, generated.image, "Generated frame #{}.{}", frame->id, i);
        generated.view = Check<"create generated frame view">(device.createImageView({
            .image = generated.image,
            .viewType = vk::ImageViewType::e2D,
            .format = FrameGenerator::ColorFormat,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        }));
    }
    return count;
}

void Presenter::ReleaseFrameGen(Frame* frame) {
    DestroyGenerated(frame);
    if (frame_generator->Wanted()) {
        return; // HDR output only: the rest is kept for when it is off again
    }
    // Switched off: the other frames free theirs when they are next used.
    if (hudless_frame.image) {
        // The previous frames' commands may still read it.
        draw_scheduler.DeferOperation([allocator = instance.GetAllocator(),
                                       device = instance.GetDevice(),
                                       image = hudless_frame.image, view = hudless_frame.image_view,
                                       allocation = hudless_frame.allocation] {
            device.destroyImageView(view);
            vmaDestroyImage(allocator, image, allocation);
        });
        hudless_frame.image = vk::Image{};
        hudless_frame.image_view = vk::ImageView{};
        hudless_frame.allocation = {};
        hudless_frame.width = hudless_frame.height = 0;
    }
    frame_generator->Release();
}

bool Presenter::IsVideoOutSurface(const AmdGpu::ColorBuffer& color_buffer) const {
    return std::ranges::find(vo_buffers_addr, color_buffer.Address()) != vo_buffers_addr.cend();
}

void Presenter::RecreateFrame(Frame* frame, u32 width, u32 height) {
    const vk::Device device = instance.GetDevice();
    if (frame->image_view) {
        device.destroyImageView(frame->image_view);
    }
    if (frame->image) {
        vmaDestroyImage(instance.GetAllocator(), frame->image, frame->allocation);
    }
    DestroyGenerated(frame); // made again at the new size when needed

    const vk::Format format = FrameGenerator::ColorFormat;
    const vk::ImageCreateInfo image_info = {
        .flags = vk::ImageCreateFlagBits::eMutableFormat,
        .imageType = vk::ImageType::e2D,
        .format = format,
        .extent = {width, height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = vk::SampleCountFlagBits::e1,
        .usage = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferDst |
                 vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eSampled,
    };

    const VmaAllocationCreateInfo alloc_info = {
        .flags = VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT,
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
        .requiredFlags = 0,
        .preferredFlags = 0,
        .pool = VK_NULL_HANDLE,
        .pUserData = nullptr,
    };

    VkImage unsafe_image{};
    VkImageCreateInfo unsafe_image_info = static_cast<VkImageCreateInfo>(image_info);

    VkResult result = vmaCreateImage(instance.GetAllocator(), &unsafe_image_info, &alloc_info,
                                     &unsafe_image, &frame->allocation, nullptr);
    if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY) {
        // bbport: VRAM full (the texture cache fills the budget on 4-8 GB cards): past the
        // budget, in system memory if need be, as buffers and images do (buffer.cpp).
        LOG_WARNING(Render_Vulkan, "Presentation frame: out of video memory, using system memory");
        VmaAllocationCreateInfo over_budget = alloc_info;
        over_budget.flags &= ~VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT;
        result = vmaCreateImage(instance.GetAllocator(), &unsafe_image_info, &over_budget,
                                &unsafe_image, &frame->allocation, nullptr);
    }
    if (result != VK_SUCCESS) [[unlikely]] {
        LOG_CRITICAL(Render_Vulkan, "Failed allocating texture with error {}",
                     vk::to_string(vk::Result{result}));
        UNREACHABLE();
    }
    frame->image = vk::Image{unsafe_image};
    SetObjectName(device, frame->image, "Frame image #{}", frame->id);

    const vk::ImageViewCreateInfo view_info = {
        .image = frame->image,
        .viewType = vk::ImageViewType::e2D,
        .format = format,
        .subresourceRange{
            .aspectMask = vk::ImageAspectFlagBits::eColor,
            .baseMipLevel = 0,
            .levelCount = 1,
            .baseArrayLayer = 0,
            .layerCount = 1,
        },
    };
    auto view = Check<"create frame image view">(device.createImageView(view_info));
    frame->image_view = view;
    frame->width = width;
    frame->height = height;

    frame->is_hdr = GameHdr();

    // bbport: HDR output: the HDR10 picture presented in place of the frame (same size).
    if (frame->hdr_view) {
        device.destroyImageView(frame->hdr_view);
        frame->hdr_view = vk::ImageView{};
    }
    if (frame->hdr_image) {
        vmaDestroyImage(instance.GetAllocator(), frame->hdr_image, frame->hdr_allocation);
        frame->hdr_image = vk::Image{};
    }
    frame->hdr_ready = false;
    if (hdr_output) {
        VkImageCreateInfo hdr_info = static_cast<VkImageCreateInfo>(vk::ImageCreateInfo{
            .imageType = vk::ImageType::e2D,
            .format = vk::Format::eA2B10G10R10UnormPack32,
            .extent = {width, height, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = vk::SampleCountFlagBits::e1,
            .usage = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferSrc,
        });
        VkImage hdr_image{};
        VmaAllocationCreateInfo over_budget = alloc_info;
        over_budget.flags &= ~VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT;
        if (vmaCreateImage(instance.GetAllocator(), &hdr_info, &over_budget, &hdr_image,
                           &frame->hdr_allocation, nullptr) == VK_SUCCESS) {
            frame->hdr_image = vk::Image{hdr_image};
            frame->hdr_view = Check<"create hdr frame view">(device.createImageView({
                .image = frame->hdr_image,
                .viewType = vk::ImageViewType::e2D,
                .format = vk::Format::eA2B10G10R10UnormPack32,
                .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
            }));
        }
    }
}

Frame* Presenter::PrepareLastFrame() {
    if (last_submit_frame == nullptr) {
        return nullptr;
    }

    Frame* frame = last_submit_frame;

    while (true) {
        vk::Result result = instance.GetDevice().waitForFences(frame->present_done, false,
                                                               std::numeric_limits<u64>::max());
        if (result == vk::Result::eSuccess) {
            break;
        }
        if (result == vk::Result::eTimeout) {
            continue;
        }
        if (result == vk::Result::eErrorDeviceLost) {
            instance.LogDeviceLost();
        }
        ASSERT_MSG(result != vk::Result::eErrorDeviceLost,
                   "Device lost during waiting for a frame");
    }

    auto& scheduler = flip_scheduler;
    scheduler.EndRendering();
    const auto cmdbuf = scheduler.CommandBuffer();

    const auto frame_subresources = vk::ImageSubresourceRange{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .baseMipLevel = 0,
        .levelCount = 1,
        .baseArrayLayer = 0,
        .layerCount = VK_REMAINING_ARRAY_LAYERS,
    };

    const auto pre_barrier =
        vk::ImageMemoryBarrier2{.srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                                .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentRead,
                                .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                                .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
                                .oldLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
                                .newLayout = vk::ImageLayout::eGeneral,
                                .image = frame->image,
                                .subresourceRange{frame_subresources}};

    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &pre_barrier,
    });

    // Flush frame creation commands.
    frame->ready_semaphore = scheduler.GetWorkSemaphore()->Handle();
    frame->ready_tick = scheduler.CurrentTick();
    frame->source_scheduler = &scheduler;
    SubmitInfo info{};
    scheduler.Flush(info);
    return frame;
}

static vk::Format GetFrameViewFormat(const Libraries::VideoOut::PixelFormat format) {
    switch (format) {
    case Libraries::VideoOut::PixelFormat::A8B8G8R8Srgb:
        return vk::Format::eR8G8B8A8Srgb;
    case Libraries::VideoOut::PixelFormat::A8R8G8B8Srgb:
        return vk::Format::eB8G8R8A8Srgb;
    case Libraries::VideoOut::PixelFormat::A2R10G10B10:
    case Libraries::VideoOut::PixelFormat::A2R10G10B10Srgb:
    case Libraries::VideoOut::PixelFormat::A2R10G10B10Bt2020Pq:
        return vk::Format::eA2R10G10B10UnormPack32;
    default:
        break;
    }
    UNREACHABLE_MSG("Unknown format={}", static_cast<u32>(format));
    return {};
}

// bbport: raw copy of an image for BB_FRAME_DUMP_TRIGGER, written once the GPU is done.
static void DumpRaw(const Instance& instance, Scheduler& scheduler, vk::CommandBuffer cmdbuf,
                    vk::Image image, vk::ImageLayout layout, u32 w, u32 h, const char* name,
                    int index) {
    const VkBufferCreateInfo buffer_ci{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                       .size = VkDeviceSize(w) * h * 4,
                                       .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    const VmaAllocationCreateInfo alloc_ci{
        .flags = VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT,
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST};
    VkBuffer buffer{};
    VmaAllocation allocation{};
    VmaAllocationInfo info{};
    if (vmaCreateBuffer(instance.GetAllocator(), &buffer_ci, &alloc_ci, &buffer, &allocation,
                        &info) != VK_SUCCESS) {
        return;
    }
    cmdbuf.copyImageToBuffer(image, layout, buffer,
                             vk::BufferImageCopy{.imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
                                                 .imageExtent = {w, h, 1}});
    const char* dir = BB_DIAGNOSTIC_ENV("BB_DUMP_DIR");
    char path[512];
    std::snprintf(path, sizeof(path), "%s/%s_%03d_%ux%u.raw", dir && *dir ? dir : "out/dump", name,
                  index, w, h);
    scheduler.DeferPriorityOperation([allocator = instance.GetAllocator(), buffer, allocation, info,
                                      size = buffer_ci.size, file = std::string{path}] {
        vmaInvalidateAllocation(allocator, allocation, 0, VK_WHOLE_SIZE);
        if (FILE* f = std::fopen(file.c_str(), "wb")) {
            std::fwrite(info.pMappedData, 1, size, f);
            std::fclose(f);
        }
        vmaDestroyBuffer(allocator, buffer, allocation);
    });
}

extern "C" void bbgpu_overlay_note(const char* text_utf8);

// Print Screen: the picture the game made for the display (RGBA8, the size it is presented at: with an upscaler the
// output size, with the overlays, before any HDR conversion) is saved as a PNG in the user folder's screenshots
// folder once the GPU is done with it. The PNG is made on a thread of its own, so a frame is never held for it.
static std::atomic<bool> g_screenshot_requested{false};
static void SaveScreenshot(const Instance& instance, Scheduler& scheduler, vk::CommandBuffer cmdbuf,
                           vk::Image image, vk::ImageLayout layout, u32 w, u32 h) {
    const VkBufferCreateInfo buffer_ci{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                       .size = VkDeviceSize(w) * h * 4,
                                       .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    const VmaAllocationCreateInfo alloc_ci{
        .flags = VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT,
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST};
    VkBuffer buffer{};
    VmaAllocation allocation{};
    VmaAllocationInfo info{};
    if (vmaCreateBuffer(instance.GetAllocator(), &buffer_ci, &alloc_ci, &buffer, &allocation,
                        &info) != VK_SUCCESS) {
        LOG_ERROR(Render_Vulkan, "Screenshot: no memory for the copy");
        return;
    }
    cmdbuf.copyImageToBuffer(image, layout, buffer,
                             vk::BufferImageCopy{.imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
                                                 .imageExtent = {w, h, 1}});
    const auto folder = Common::FS::GetUserPath(Common::FS::PathType::UserDir) / "screenshots";
    scheduler.DeferPriorityOperation([allocator = instance.GetAllocator(), buffer, allocation, info,
                                      w, h, folder] {
        vmaInvalidateAllocation(allocator, allocation, 0, VK_WHOLE_SIZE);
        std::vector<u8> rgb(size_t(w) * h * 3);
        const u8* src = static_cast<const u8*>(info.pMappedData);
        for (size_t i = 0; i < size_t(w) * h; ++i) {
            rgb[i * 3 + 0] = src[i * 4 + 0];
            rgb[i * 3 + 1] = src[i * 4 + 1];
            rgb[i * 3 + 2] = src[i * 4 + 2];
        }
        vmaDestroyBuffer(allocator, buffer, allocation);
        std::thread([rgb = std::move(rgb), w, h, folder] {
            size_t png_size = 0;
            void* png = tdefl_write_image_to_png_file_in_memory_ex(rgb.data(), int(w), int(h), 3, &png_size, 6,
                                                                   0);
            if (!png) {
                LOG_ERROR(Render_Vulkan, "Screenshot: the PNG could not be made");
                return;
            }
            std::error_code ec;
            std::filesystem::create_directories(folder, ec);
            const std::time_t now = std::time(nullptr);
            std::tm local{};
#ifdef _WIN32
            localtime_s(&local, &now);
#else
            localtime_r(&now, &local);
#endif
            char name[64];
            std::strftime(name, sizeof(name), "DriveClub_%Y%m%d_%H%M%S.png", &local);
            const auto file = folder / name;
            bool ok = false;
            if (std::ofstream out{file, std::ios::binary}) {
                out.write(static_cast<const char*>(png), std::streamsize(png_size));
                ok = bool(out);
            }
            std::free(png);
            if (ok) {
                LOG_INFO(Render_Vulkan, "Screenshot saved: {}", file.string());
                const std::string note = std::string{"Screenshot saved: "} + name;
                bbgpu_overlay_note(note.c_str());
            } else {
                LOG_ERROR(Render_Vulkan, "Screenshot: {} could not be written", file.string());
            }
        }).detach();
    });
}

Frame* Presenter::PrepareFrame(const Libraries::VideoOut::BufferAttributeGroup& attribute,
                               VAddr cpu_address, u64 content_frame_id) {
    const s64 trace_start = BbTrace::enabled ? BbTrace::NowNs() : 0;
#ifdef __ANDROID__
    const auto prepare_start = FrameClock::now();
#endif
#ifdef _WIN32
    {
        // Neural rendering (off unless nr_enabled is set): F11 switches it off and on, Shift+F11 steps through the
        // styles. (F5 and F6 are the field of view, F7 the mouse look: no other key was free.)
        static bool f11_down = false, prtsc_down = false;
        {
            // Print Screen saves a screenshot (SaveScreenshot), while a window of this game is in front.
            const bool prtsc = (GetAsyncKeyState(VK_SNAPSHOT) & 0x8000) != 0;
            DWORD focus_pid = 0;
            GetWindowThreadProcessId(GetForegroundWindow(), &focus_pid);
            if (prtsc && !prtsc_down && focus_pid == GetCurrentProcessId()) {
                g_screenshot_requested = true;
            }
            prtsc_down = prtsc;
        }
        static const bool requested = BbNeural::Snapshot().enabled;
        if (requested) {
            const bool f11 = (GetAsyncKeyState(VK_F11) & 0x8000) != 0;
            if (f11 && !f11_down) {
                if (GetAsyncKeyState(VK_SHIFT) & 0x8000) {
                    auto config = BbNeural::Snapshot();
                    config.passes[0].style = (config.passes[0].style + 1) % BbNeural::StyleCount;
                    BbNeural::Set(config);
                } else {
                    BbNeural::Toggle();
                }
            }
            f11_down = f11;
        }
    }
#endif
    // Before any command buffer of this frame is taken: a settings change finishes the scheduler.
    neural->BeginFrame();
    // bbport: BB_FRAME_DUMP_TRIGGER=<file>: when the file exists it is removed and this frame's
    // guest display buffer and presented image are written to BB_DUMP_DIR (default out/dump)
    // as raw 32-bit pixels (menus and movies included; the upscaler dumps scene frames only).
    static const char* frame_dump_trigger = BB_DIAGNOSTIC_ENV("BB_FRAME_DUMP_TRIGGER");
    static int frame_dump_index = 0;
    const bool frame_dump = frame_dump_trigger && std::remove(frame_dump_trigger) == 0;
    const bool screenshot = g_screenshot_requested.exchange(false);
    // bbport: scaled upscaler presets: the output-size display buffer drawn by the port.
    TemporalUpscaler::Display display{};
    const bool upscaled = rasterizer->GetUpscaler().DisplayOverride(cpu_address, display);
    VideoCore::ImageId image_id{};
    if (!upscaled) {
        auto desc = VideoCore::TextureCache::ImageDesc{attribute, cpu_address};
        image_id = texture_cache.FindImage(desc);
        texture_cache.UpdateImage(image_id);
    }

    const u32 src_w = upscaled ? display.width : attribute.attrib.width;
    const u32 src_h = upscaled ? display.height : attribute.attrib.height;
    if (src_w > 0 && src_h > 0) {
        const float new_ratio = static_cast<float>(src_w) / static_cast<float>(src_h);
        if (new_ratio != expected_ratio) {
            expected_ratio = new_ratio;
            const vk::Extent2D extent = swapchain.GetExtent();
            SetExpectedGameSize(s32(extent.width), s32(extent.height));
        }
    }

#ifdef __ANDROID__
    const auto lease_start = FrameClock::now();
#endif
    Frame* frame = GetRenderFrame();
#ifdef __ANDROID__
    const auto lease_end = FrameClock::now();
#endif
    // bbport: the accepted flip identity is authoritative (zero at startup is intentional);
    // the live counter is what a frame with no accepted flip falls back to.
    frame->content_frame_id = content_frame_id;
    frame->reflex_frame_id = content_frame_id;
#ifdef __ANDROID__
    frame->graphics_capture = AndroidGraphicsCapture::Take(content_frame_id, cpu_address);
#endif

    const auto frame_subresources = vk::ImageSubresourceRange{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .baseMipLevel = 0,
        .levelCount = 1,
        .baseArrayLayer = 0,
        .layerCount = VK_REMAINING_ARRAY_LAYERS,
    };

    const auto pre_barrier = vk::ImageMemoryBarrier2{
        .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentRead,
        .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
        .oldLayout = vk::ImageLayout::eUndefined,
        .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .image = frame->image,
        .subresourceRange{frame_subresources},
    };

    draw_scheduler.EndRendering();
    draw_scheduler.NoteExternalRendering();
    const auto cmdbuf = draw_scheduler.CommandBuffer();
    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &pre_barrier,
    });

    VideoCore::ImageViewInfo view_info{};
    view_info.format = GetFrameViewFormat(attribute.attrib.pixel_format);
    // Exclude alpha from output frame to avoid blending with UI.
    view_info.mapping.a = vk::ComponentSwizzle::eOne;

    vk::ImageView image_view{};
    vk::Extent2D image_size{};
    if (upscaled) {
        const auto device = instance.GetDevice();
        image_view = Check(device.createImageView({
            .image = display.image,
            .viewType = vk::ImageViewType::e2D,
            .format = view_info.format,
            .components = {vk::ComponentSwizzle::eIdentity, vk::ComponentSwizzle::eIdentity,
                           vk::ComponentSwizzle::eIdentity, vk::ComponentSwizzle::eOne},
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        }));
        draw_scheduler.DeferOperation([device, image_view] { device.destroyImageView(image_view); });
        image_size = vk::Extent2D{display.width, display.height};
        const vk::ImageMemoryBarrier2 to_read{
            .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
            .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
            .oldLayout = vk::ImageLayout::eGeneral,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .image = display.image,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        };
        cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &to_read});
#ifdef __ANDROID__
        if (auto& capture = frame->graphics_capture) {
            // The temporal override has already composited the game display.
            auto to_transfer = to_read;
            to_transfer.srcStageMask = vk::PipelineStageFlagBits2::eAllCommands;
            to_transfer.srcAccessMask = vk::AccessFlagBits2::eMemoryWrite;
            to_transfer.dstStageMask = vk::PipelineStageFlagBits2::eCopy;
            to_transfer.dstAccessMask = vk::AccessFlagBits2::eTransferRead;
            to_transfer.oldLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
            to_transfer.newLayout = vk::ImageLayout::eTransferSrcOptimal;
            cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &to_transfer});
            capture->Read(AndroidGraphicsCapture::Stage::Game, instance, draw_scheduler, cmdbuf,
                          display.image, vk::ImageLayout::eTransferSrcOptimal, display.format,
                          image_size, "temporal display override");
            auto restore = to_read;
            restore.srcStageMask = vk::PipelineStageFlagBits2::eCopy;
            restore.srcAccessMask = vk::AccessFlagBits2::eTransferRead;
            restore.oldLayout = vk::ImageLayout::eTransferSrcOptimal;
            cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &restore});
        }
#endif
    } else {
        auto& image = texture_cache.GetImage(image_id);
#ifdef __ANDROID__
        if (auto& capture = frame->graphics_capture) {
            const auto& backing = image.backing->image.image_ci;
            if (backing.samples == vk::SampleCountFlagBits::e1 &&
                (backing.usage & vk::ImageUsageFlagBits::eTransferSrc)) {
                runtime.Transit(&image, vk::ImageLayout::eTransferSrcOptimal,
                                vk::PipelineStageFlagBits2::eCopy, vk::AccessFlagBits2::eTransferRead);
                runtime.FlushBarriers();
                capture->Read(AndroidGraphicsCapture::Stage::Game, instance, draw_scheduler, cmdbuf,
                              image.GetImage(), vk::ImageLayout::eTransferSrcOptimal, backing.format,
                              {image.info.size.width, image.info.size.height},
                              fmt::format("guest={:#x} image_uid={} draw_tick={} view={}", cpu_address,
                                          image.image_uid, draw_scheduler.CurrentTick(),
                                          vk::to_string(view_info.format)));
            } else {
                capture->Skip(AndroidGraphicsCapture::Stage::Game, "display image is not copyable");
            }
        }
#endif
        if (frame_dump) {
            runtime.Transit(&image, vk::ImageLayout::eTransferSrcOptimal,
                            vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferRead);
            runtime.FlushBarriers();
            DumpRaw(instance, draw_scheduler, cmdbuf, image.GetImage(),
                    vk::ImageLayout::eTransferSrcOptimal, image.info.size.width,
                    image.info.size.height, "display", frame_dump_index);
        }
        image_view = *image.FindView(view_info).image_view;
        image_size = vk::Extent2D{image.info.size.width, image.info.size.height};
        runtime.Transit(&image, vk::ImageLayout::eShaderReadOnlyOptimal,
                        vk::PipelineStageFlagBits2::eFragmentShader,
                        vk::AccessFlagBits2::eShaderRead);
        runtime.FlushBarriers();
    }
    BbFrame::NoteOutput(image_size.width, image_size.height);
    expected_ratio = static_cast<float>(image_size.width) / static_cast<float>(image_size.height);

    image_view = fsr_pass.Render(cmdbuf, image_view, image_size, {frame->width, frame->height},
                                 fsr_settings, frame->is_hdr);

    // Vulkan has no sRGB variant of the 10-bit format, so an A2R10G10B10Srgb buffer reaches
    // the post process pass still sRGB encoded and has to be decoded there instead.
    pp_settings.srgb_input =
        attribute.attrib.pixel_format == Libraries::VideoOut::PixelFormat::A2R10G10B10Srgb;
    // bbport: TV gamma: the game was made for TVs that decode with 2.4, PC displays decode sRGB
    // (about 2.2) and showed it washed out. The encoded values to the power gamma / 2.2 look on a PC
    // display as the picture did on a display of that gamma (2.4 by default, 2.2 as encoded).
    // Then contrast around mid grey and brightness, all from picture.ini or F4 while playing.
    // SDR only (HDR maps the picture itself).
    const auto& picture = BbSettings::Get();
    pp_settings.power = hdr_output ? 1.0f : float(picture.picture_gamma.load()) / 220.0f;
    pp_settings.contrast = hdr_output ? 1.0f : float(picture.picture_contrast.load()) / 100.0f;
    pp_settings.brightness = hdr_output ? 0.0f : float(picture.picture_brightness.load()) / 400.0f;
    pp_pass.Render(cmdbuf, image_view, image_size, *frame, pp_settings);

    // Neural rendering on the finished, display-referred frame (the UI is in it), before the HDR conversion.
    if (!frame->is_hdr) {
        neural->Record(cmdbuf, BbNeural::Present,
                       {frame->image, frame->image_view, FrameGenerator::ColorFormat, frame->width,
                        frame->height, false, false},
                       {}, false);
    }

    // bbport: HDR output: the overlay over the SDR frame, then the frame and the game's picture
    // before its UI into the HDR10 image presented in its place.
    frame->hdr_ready = false;
    if (hdr_output && frame->hdr_image) {
        const auto frame_barrier = [&](vk::Image image, vk::ImageLayout from, vk::ImageLayout to,
                                       vk::PipelineStageFlags2 src, vk::AccessFlags2 src_access,
                                       vk::PipelineStageFlags2 dst, vk::AccessFlags2 dst_access) {
            const vk::ImageMemoryBarrier2 b{
                .srcStageMask = src,
                .srcAccessMask = src_access,
                .dstStageMask = dst,
                .dstAccessMask = dst_access,
                .oldLayout = from,
                .newLayout = to,
                .image = image,
                .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
            };
            cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b});
        };
        const auto attachment = vk::PipelineStageFlagBits2::eColorAttachmentOutput;
        const auto write = vk::AccessFlagBits2::eColorAttachmentWrite;
        const auto read_access = vk::AccessFlagBits2::eColorAttachmentRead | write;
        if (BbOverlay::Visible()) {
            frame_barrier(frame->image, vk::ImageLayout::eGeneral,
                          vk::ImageLayout::eColorAttachmentOptimal, attachment, write, attachment,
                          read_access);
            BbOverlay::Render(cmdbuf, frame->image_view, {frame->width, frame->height});
            frame_barrier(frame->image, vk::ImageLayout::eColorAttachmentOptimal,
                          vk::ImageLayout::eShaderReadOnlyOptimal, attachment, write,
                          vk::PipelineStageFlagBits2::eFragmentShader,
                          vk::AccessFlagBits2::eShaderRead);
        } else {
            frame_barrier(frame->image, vk::ImageLayout::eGeneral,
                          vk::ImageLayout::eShaderReadOnlyOptimal, attachment, write,
                          vk::PipelineStageFlagBits2::eFragmentShader,
                          vk::AccessFlagBits2::eShaderRead);
        }
        frame_barrier(frame->hdr_image, vk::ImageLayout::eUndefined,
                      vk::ImageLayout::eColorAttachmentOptimal, vk::PipelineStageFlagBits2::eAllCommands,
                      vk::AccessFlagBits2::eNone, attachment, write);
        const vk::ImageView hudless = rasterizer->HdrHudless(cpu_address);
        const vk::ImageView scene = rasterizer->HdrScene(cpu_address);
        const auto& s = BbSettings::Get();
        const HostPasses::HdrPass::Params params{
            .paper_nits = s.hdr_paper.load(),
            .peak_nits = s.hdr_peak.load(),
            .has_hudless = hudless ? 1.0f : 0.0f,
        };
        hdr_pass.Render(cmdbuf, frame->image_view, hudless, scene, frame->hdr_view,
                        {frame->width, frame->height}, params);
        frame_barrier(frame->hdr_image, vk::ImageLayout::eColorAttachmentOptimal,
                      vk::ImageLayout::eGeneral, attachment, write,
                      vk::PipelineStageFlagBits2::eAllCommands, vk::AccessFlagBits2::eMemoryRead);
        frame_barrier(frame->image, vk::ImageLayout::eShaderReadOnlyOptimal, vk::ImageLayout::eGeneral,
                      vk::PipelineStageFlagBits2::eFragmentShader, vk::AccessFlagBits2::eShaderRead,
                      vk::PipelineStageFlagBits2::eAllCommands,
                      vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite);
        frame->hdr_ready = true;
    }

    // bbport: frame generation: the frames between the previous frame and this one.
    frame->generated_count = 0;
    frame_generator->SetOutputSize(frame->width, frame->height);
    constexpr auto fg_color_usage =
        vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferDst |
        vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eSampled;
    std::array<FrameGenerator::Output, FrameGenerator::MaxGenerated> fg_outputs{};
    // bbport: also for the upscaled display (outputs other than 1080p): composed the same way.
    if (frame_generator->Wanted() && frame_generator->Paused()) {
        frame_generator->Skip(); // paused with F8: everything stays set up
    } else if (!frame_generator->Wanted() || frame->is_hdr || hdr_output) {
        ReleaseFrameGen(frame);
        frame_generator->Skip(); // HDR: this frame's inputs are not used
    } else {
        // At most the frames the display can show between two of the game's (present thread):
        // more are dropped by Mailbox, and with FIFO they would slow the game to the display.
        const u32 count = std::min(EnsureGenerated(frame, frame_generator->WantedCount()),
                                   frame_gen_limit.load(std::memory_order_relaxed));
        // The picture before the UI, composed like the frame (equal outside the UI).
        vk::Image hudless{};
        vk::ImageView hudless_view{};
        vk::Extent2D hudless_size{};
        if (const auto source = frame_generator->Hudless(view_info.format, hudless_size, cpu_address);
            count && source && hudless_size == image_size) {
            if (hudless_frame.width != frame->width || hudless_frame.height != frame->height ||
                !hudless_frame.image) {
                // A single image: the previous frames' commands may still read the old one.
                draw_scheduler.WaitSubmitted();
                RecreateFrame(&hudless_frame, frame->width, frame->height);
            }
            const vk::ImageMemoryBarrier2 to_target{
                .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
                .srcAccessMask = vk::AccessFlagBits2::eShaderRead,
                .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
                .oldLayout = vk::ImageLayout::eUndefined,
                .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
                .image = hudless_frame.image,
                .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
            };
            cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &to_target});
            if (auto* prof = FgProfiler::Get()) {
                prof->Mark(cmdbuf, FgProfileHudless, "fg hudless upscale+pp");
            }
            const auto scaled = fsr_pass.Render(cmdbuf, source, hudless_size,
                                                {frame->width, frame->height}, fsr_settings,
                                                frame->is_hdr);
            pp_pass.Render(cmdbuf, scaled, hudless_size, hudless_frame, pp_settings);
            if (auto* prof = FgProfiler::Get()) {
                prof->Mark(cmdbuf, FgProfileFrame, "rest of the game's frame (draw queue)");
            }
            hudless = hudless_frame.image;
            hudless_view = hudless_frame.image_view;
        }
        // Also with none: a frame without generation starts the sequence over.
        for (u32 i = 0; i < count; ++i) {
            fg_outputs[i] = {frame->generated[i].image, frame->generated[i].view};
        }
        frame->generated_count = frame_generator->Generate(
            cmdbuf, frame->image, frame->image_view, fg_color_usage, hudless, hudless_view,
            frame->width, frame->height,
            std::span<const FrameGenerator::Output>{fg_outputs.data(), count}, cpu_address);
    }
    if (frame_dump) {
        // The presented image as the swapchain blit reads it (General after the pass), and
        // the generated frames shown before it.
        const vk::MemoryBarrier2 done{.srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
                                      .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
                                      .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
                                      .dstAccessMask = vk::AccessFlagBits2::eTransferRead};
        cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &done});
        for (u32 i = 0; i < frame->generated_count; ++i) {
            char name[16];
            std::snprintf(name, sizeof(name), "generated%u", i);
            DumpRaw(instance, draw_scheduler, cmdbuf, frame->generated[i].image,
                    vk::ImageLayout::eGeneral, frame->width, frame->height, name,
                    frame_dump_index);
        }
        DumpRaw(instance, draw_scheduler, cmdbuf, frame->image, vk::ImageLayout::eGeneral,
                frame->width, frame->height, "output", frame_dump_index);
    }
    if (screenshot) {
        const vk::MemoryBarrier2 done{.srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
                                      .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
                                      .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
                                      .dstAccessMask = vk::AccessFlagBits2::eTransferRead};
        cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &done});
        SaveScreenshot(instance, draw_scheduler, cmdbuf, frame->image, vk::ImageLayout::eGeneral, frame->width,
                       frame->height);
    }

#ifdef __ANDROID__
    AndroidGraphicsCapture::Probe(rasterizer->glass_probe, instance, draw_scheduler, cmdbuf, frame->image,
                                  cpu_address, content_frame_id,
                                  frame->width, frame->height, frame->is_hdr);
#endif
    // Flush frame creation commands.
    frame->ready_semaphore = draw_scheduler.GetWorkSemaphore()->Handle();
    frame->ready_tick = draw_scheduler.CurrentTick();
    frame->source_scheduler = &draw_scheduler;
    SubmitInfo info{};
    draw_scheduler.Flush(info);
#ifdef __ANDROID__
    if (BbAdpf::Enabled()) BbAdpf::ReportFrame(draw_scheduler.TimelineWaitNanoseconds());
#endif

    if (frame_dump) {
        ++frame_dump_index;
    }

    // bbport: the GPU command thread runs at most BB_FRAMES_AHEAD (default 1) guest frames
    // ahead of the GPU: it waits here for the frame that many flips back. When the GPU is the
    // bottleneck it finishes frames at an even rate; without this bound the command thread ran
    // ahead and then blocked wherever a resource ran out, so flips (and the guest's frame
    // timing) came in bursts: 12.5/25 ms alternation at 80 FPS. 0 turns it off.
    static const u32 frames_ahead = [] {
        const char* env = std::getenv("BB_FRAMES_AHEAD");
        return env ? u32(std::max(0, std::atoi(env))) : 1u;
    }();
    s64 ahead_start = 0, ahead_end = 0;
#ifdef __ANDROID__
    const auto ahead_begin = FrameClock::now();
#endif
    if (frames_ahead) {
        recent_frame_ticks.push_back(frame->ready_tick);
        while (recent_frame_ticks.size() > frames_ahead) {
            const u64 tick = recent_frame_ticks.front();
            recent_frame_ticks.pop_front();
            if (recent_frame_ticks.size() == frames_ahead) {
                ahead_start = BbTrace::enabled ? BbTrace::NowNs() : 0;
                draw_scheduler.Wait(tick, 3);
                ahead_end = BbTrace::enabled ? BbTrace::NowNs() : 0;
            }
        }
    }
    if (BbTrace::enabled) {
        BbTrace::prep_ns.store(u64(BbTrace::NowNs() - trace_start), std::memory_order_relaxed);
        BbTrace::ahead_wait_ns.store(u64(ahead_end - ahead_start), std::memory_order_relaxed);
    }
#ifdef __ANDROID__
    const auto end = FrameClock::now();
    ReportDrawBudget(draw_scheduler,
                     rasterizer->DrawBatchLimit(), image_size, {frame->width, frame->height},
                     std::chrono::duration<double, std::milli>(end - prepare_start).count(),
                     std::chrono::duration<double, std::milli>(lease_end - lease_start).count(),
                     std::chrono::duration<double, std::milli>(end - ahead_begin).count());
#endif
    return frame;
}

Frame* Presenter::PrepareBlankFrame(bool present_thread, u64 content_frame_id) {
    // Request a free presentation frame.
    Frame* frame = GetRenderFrame();
    frame->generated_count = 0;
    frame->hdr_ready = false; // black: the frame itself is presented
    // The present thread has no accepted flip and keeps the live identity; the flip path
    // carries the accepted identity explicitly, including zero at startup.
    frame->content_frame_id = content_frame_id;
    frame->reflex_frame_id = present_thread ? Reflex::CurrentSimFrameId() : content_frame_id;

    auto& scheduler = present_thread ? present_scheduler : draw_scheduler;
    scheduler.EndRendering();

    const auto cmdbuf = scheduler.CommandBuffer();

    constexpr vk::ImageSubresourceRange simple_subresource = {
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .levelCount = 1,
        .layerCount = 1,
    };
    const auto pre_barrier = vk::ImageMemoryBarrier2{
        .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentRead,
        .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
        .oldLayout = vk::ImageLayout::eUndefined,
        .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .image = frame->image,
        .subresourceRange = simple_subresource,
    };

    const auto post_barrier = vk::ImageMemoryBarrier2{
        .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
        .oldLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .newLayout = vk::ImageLayout::eGeneral,
        .image = frame->image,
        .subresourceRange = simple_subresource,
    };

    const vk::RenderingAttachmentInfo attachment = {
        .imageView = frame->image_view,
        .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eClear,
        .storeOp = vk::AttachmentStoreOp::eStore,
    };
    const vk::RenderingInfo rendering_info = {
        .renderArea =
            {
                .extent = {frame->width, frame->height},
            },
        .layerCount = 1,
        .colorAttachmentCount = 1u,
        .pColorAttachments = &attachment,
    };

    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &pre_barrier,
    });

    scheduler.NoteExternalRendering();
    cmdbuf.beginRendering(rendering_info);
    cmdbuf.endRendering();

    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &post_barrier,
    });

    // Flush frame creation commands.
    frame->ready_semaphore = scheduler.GetWorkSemaphore()->Handle();
    frame->ready_tick = scheduler.CurrentTick();
    frame->source_scheduler = &scheduler;
    SubmitInfo info{};
    scheduler.Flush(info);
    return frame;
}

void Presenter::Present(Frame* frame, bool is_reusing_frame, bool is_game_frame) {
    // Free the frame for reuse
    const auto free_frame = [&] {
        if (!is_reusing_frame) {
#ifdef __ANDROID__
            if (auto capture = std::exchange(frame->graphics_capture, {})) {
                capture->Skip(AndroidGraphicsCapture::Stage::Port, "frame was not presented");
                capture->Skip(AndroidGraphicsCapture::Stage::Swapchain, "frame was not presented");
                capture->Finish("not submitted");
            }
#endif
            last_submit_frame = frame;
            std::scoped_lock fl{free_mutex};
            free_queue.push(frame);
            free_cv.notify_one();
        }
    };

    // bbport: a minimized window has no pixels on Windows (0x0); keep the swapchain and skip
    // presenting until the window is restored.
    if (window.GetWidth() == 0 || window.GetHeight() == 0) {
        free_frame();
        return;
    }

    // Recreate the swapchain if the window was resized.
    // bbport: also when frame generation was switched in the menu: it presents several images
    // per game frame and the swapchain gets one more for them (Swapchain::SetSurfaceProperties).
    const bool frame_gen = frame_generator->Wanted();
    if (window.GetWidth() != swapchain.GetWidth() || window.GetHeight() != swapchain.GetHeight() ||
        frame_gen != swapchain_frame_gen) {
        swapchain_frame_gen = frame_gen;
        swapchain.Recreate(window.GetWidth(), window.GetHeight());
    }

    // bbport: frame generation: the generated frames first, then the game's own, evenly
    // spaced over the interval between the game's frames (the generated ones belong to the
    // time before this frame). A frame shown again has none.
    u32 generated = is_reusing_frame ? 0 : frame->generated_count;
    const auto entered = std::chrono::steady_clock::now();
    auto start = entered;
    // bbport: the deliberate waiting in this frame, and the wait for the source on the GPU. Both
    // are the pacer working as designed, so neither may count as the presenter being busy.
    double slept_ms = 0.0;
    if (!is_reusing_frame && is_game_frame) {
        const double ms =
            std::chrono::duration<double, std::milli>(start - last_game_present).count();
        if (ms > 1.0 && ms < 100.0) {
            game_frame_ms = game_frame_ms + (ms - game_frame_ms) * 0.1;
        }
        last_game_present = start;
    }
    const auto step = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
        std::chrono::duration<double, std::milli>(game_frame_ms / (generated + 1)));
    // The game must never wait for generated frames: when every frame is in use (the GPU
    // thread would block on the next one, and the game on its GPU work: Uncharted 3 asserts
    // in FrameBegin) they are dropped and the game's frame goes out at once.
    const auto behind = [this] {
        std::scoped_lock lock{free_mutex};
        return free_queue.empty();
    };
    if (generated && behind()) {
        generated = 0;
    }
    const auto wait_until = [&slept_ms](std::chrono::steady_clock::time_point at) {
        const auto began = std::chrono::steady_clock::now();
        Common::PreciseSleepUntil(at);
        slept_ms += std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - began)
                        .count();
    };
    // A game frame that arrives early must not bunch its frames up behind the last one shown:
    // the first of them waits one step after it.
    if (generated && !BbSettings::Get().fg_pacing_gpu.load(std::memory_order_relaxed) &&
        g_last_shown.time_since_epoch().count() != 0) {
        const auto earliest = g_last_shown + step;
        if (start < earliest && earliest - start < std::chrono::milliseconds(50)) {
            wait_until(earliest);
            start = earliest;
        }
    }
    // DCport #69: pace images the GPU has actually finished, not CPU submissions. Until the
    // source frame is complete on the GPU, an evenly spaced batch of copies is not an evenly
    // spaced sequence on the panel.
    // The source must be complete on the GPU before its images are spaced out.
    bool wait_for_source = frame->source_scheduler != nullptr;
#ifdef __ANDROID__
    const bool bypass_performance = AndroidGraphicsCapture::BypassPerformanceChanges();
    const bool recreate_suboptimal = AndroidGraphicsCapture::RepeatSuboptimalRecreation();
    // PresentImage queues a timeline wait for the exact source tick. Keep the
    // CPU timestamp for interpolation, capture and latency pacing.
    const bool use_gpu_source_wait = !bypass_performance &&
                                     is_game_frame && !is_reusing_frame &&
                                     !frame_gen && generated == 0 &&
                                     !Reflex::IsActive() && frame->ready_semaphore &&
                                     !frame->graphics_capture;
    wait_for_source &= !use_gpu_source_wait;
#endif
    const auto source_began = std::chrono::steady_clock::now();
    if (wait_for_source) {
        frame->source_scheduler->Wait(frame->ready_tick, 8);
    }
    const auto paced = std::chrono::steady_clock::now();
    const double source_wait_ms = std::chrono::duration<double, std::milli>(paced - source_began).count();
    // GPU timing (Ctrl+F8, BB_FG_PACING=gpu): the generated images are spread evenly from the last real image shown to
    // the moment the GPU finished this frame (or one interval after the last one, when that is later), not from when
    // the CPU reached this point, so the spacing follows the game's rendered cadence and not the presenter's jitter.
    static std::chrono::steady_clock::time_point last_completed{}, last_real_shown{};
    static double completion_ms = 16.7;
    if (!is_reusing_frame && is_game_frame) {
        if (wait_for_source && last_completed.time_since_epoch().count() != 0) {
            const double ms = std::chrono::duration<double, std::milli>(paced - last_completed).count();
            if (ms > 1.0 && ms < 100.0) {
                completion_ms += (ms - completion_ms) * 0.1;
            }
        }
        last_completed = wait_for_source ? paced : std::chrono::steady_clock::time_point{};
    }
    const bool gpu_pacing = BbSettings::Get().fg_pacing_gpu.load(std::memory_order_relaxed) && generated &&
                            !is_reusing_frame && is_game_frame;
    std::chrono::steady_clock::time_point anchor{}, real_target{};
    if (gpu_pacing) {
        const auto interval = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
            std::chrono::duration<double, std::milli>(completion_ms));
        anchor = last_real_shown.time_since_epoch().count() != 0 && paced - last_real_shown < interval * 3
                     ? last_real_shown
                     : paced - interval;
        real_target = std::max(paced, anchor + interval);
    }
    const auto image_target = [&](u32 k) { return anchor + (real_target - anchor) * (k + 1) / (generated + 1); };
    // The input gate bounds unfinished source work, not the CPU sleeps that spread the
    // generated images over the display interval: let the guest start its next source as soon
    // as this one is rendered. Holding the slot until the last present starves the GPU.
    if (is_game_frame && !is_reusing_frame) {
        Reflex::OnSourceReady(frame->flip_ticket);
    }
    // One application-rendered frame owns the whole interpolation group: the ordinary present
    // markers wrap it and each physical present inside carries out-of-band markers, so the
    // driver attributes every image to this source instead of mapping one ID several times.
    reflex_grouped = generated > 0;
    if (reflex_grouped) {
        Reflex::OnPresentBegin(frame->reflex_frame_id, true);
    }
    Reflex::OnSourceCadence(reflex_grouped ? static_cast<int>(EmulatorSettings.GetFrameLimit())
                                            : 0,
                            static_cast<std::int64_t>(game_frame_ms.load() * 1e6),
                            reflex_grouped);
    u32 shown = 0;
    for (; shown < generated; ++shown) {
        if (gpu_pacing) {
            if (shown > 0 && behind()) {
                break;
            }
            wait_until(image_target(shown));
        } else if (shown > 0) {
            if (behind()) {
                break;
            }
            wait_until(start + step * shown);
        }
        PresentImage(frame, frame->generated[shown].image, false);
    }
    if (shown && !behind()) {
        wait_until(gpu_pacing ? real_target : start + step * shown);
    }
    const auto presented_generated = std::chrono::steady_clock::now();
    if (is_game_frame && !is_reusing_frame) {
        AntiLag::Present(EmulatorSettings.GetFrameLimit());   // AMD Anti-Lag 2: the real frame reaches the display
    }
    if (!PresentImage(frame, frame->image, true, is_game_frame && !is_reusing_frame)) {
        if (reflex_grouped) {
            Reflex::OnPresentEnd(frame->reflex_frame_id, true);
            reflex_grouped = false;
        }
        if (shown) {
            // The frame's fence was not reset and so does not cover the generated frames'
            // blits: they must be done before the frame is drawn again.
            present_scheduler.Finish();
        }
#ifdef __ANDROID__
        // No present fence was submitted. The draw GPU still owns the source image.
        if (use_gpu_source_wait && frame->source_scheduler) {
            frame->source_scheduler->Wait(frame->ready_tick, 8);
        }
#endif
        free_frame();
        return;
    }
    if (!is_reusing_frame && is_game_frame) {
        last_real_shown = std::chrono::steady_clock::now();   // the anchor of GPU timing pacing
    }
    if (!is_reusing_frame && is_game_frame) {
        // The presenter's own cost: acquire, copy and vkQueuePresent for every image. The waits
        // above are the pacing, and the GPU wait is the game's render, so counting them made a
        // healthy frame look like a presenter that cannot keep up.
        UpdateFrameGenLimit(frame_gen, std::max(0.0, std::chrono::duration<double, std::milli>(
                                                         std::chrono::steady_clock::now() - entered)
                                                         .count() - slept_ms - source_wait_ms));
    }
    if (reflex_grouped) {
        Reflex::OnPresentEnd(frame->reflex_frame_id, true);
        reflex_grouped = false;
    }
    // Every real source frame leaves the bounded backlog when this call returns, including a
    // minimized window or a skipped present, so a slot can never leak.
    if (!is_reusing_frame && is_game_frame) {
        Reflex::OnPresentRetired(frame->flip_ticket);
    }
    // The log shows whether frame generation really made frames: every 10 seconds.
    if (frame_gen && !is_reusing_frame && is_game_frame) {
        static auto window_start = std::chrono::steady_clock::now();
        static u32 game_frames = 0, with_generated = 0;
        ++game_frames;
        with_generated += frame->generated_count ? 1 : 0;
        const auto now_time = std::chrono::steady_clock::now();
        if (now_time - window_start >= std::chrono::seconds(10)) {
            std::printf("Frame generation: %u of %u game frames got a generated frame in the last 10 s\n",
                        with_generated, game_frames);
            {
                // GPU memory by the allocator, to tell a leak from the game's own growth (compare across lines).
                VmaTotalStatistics totals{};
                vmaCalculateStatistics(instance.GetAllocator(), &totals);
                std::printf("Memory: GPU allocator %u allocations, %.0f MB in use; driver says %.0f MB used by this process; FSR 3.1 frames waiting %zu\n",
                            totals.total.statistics.allocationCount,
                            totals.total.statistics.allocationBytes / 1048576.0,
                            instance.CanReportMemoryUsage() ? instance.GetDeviceMemoryUsage() / 1048576.0 : 0.0,
                            frame_generator->PendingFsr3());
            }
            window_start = now_time;
            game_frames = with_generated = 0;
        }
    }
    // bbport: BB_FPS_LOG=1: frame generation's pacing every 5 seconds.
    static const bool fg_trace = [] {
        const char* env = BB_DIAGNOSTIC_ENV("BB_FPS_LOG");
        return env && env[0] == '1';
    }();
    if (fg_trace && is_game_frame && !is_reusing_frame) {
        static auto window = start;
        static u32 frames = 0, made = 0, shown_total = 0;
        static double busy_ms = 0.0, present_ms = 0.0;
        ++frames;
        made += frame->generated_count;
        shown_total += shown;
        const auto end = std::chrono::steady_clock::now();
        busy_ms += std::chrono::duration<double, std::milli>(end - start).count();
        present_ms += std::chrono::duration<double, std::milli>(end - presented_generated).count();
        const double elapsed = std::chrono::duration<double>(end - window).count();
        if (elapsed >= 5.0) {
            std::printf("Frame generation pacing: %.1f game frames/s, %u generated, %u shown, "
                        "Present %.2f ms/frame (last image %.2f ms), interval %.2f ms\n",
                        frames / elapsed, made, shown_total, busy_ms / frames, present_ms / frames,
                        game_frame_ms.load());
            window = end;
            frames = made = shown_total = 0;
            busy_ms = present_ms = 0.0;
        }
    }

#ifdef __ANDROID__
    const auto present_timing = present_scheduler.ReadQueueTiming();
#endif
    // A line every 30 s for support: how the game was running when something went wrong.
    if (is_game_frame && !is_reusing_frame) {
        static auto status_window = std::chrono::steady_clock::now();
        static u32 status_games = 0, status_images = 0, status_hitches = 0;
        static double status_worst_ms = 0.0;
        static auto status_prev = status_window;
#ifdef __ANDROID__
        using GraphicsForensics::Event;
        constexpr u32 max_bucket_ms = 2048;
        static std::array<u32, max_bucket_ms + 1> frame_times{};
        static u32 samples = 0, gpu_source_wait_frames = 0;
        static double source_wait_total = 0.0, present_total = 0.0;
        static PresentCpuTimes present_parts{};
        static bool status_bypass = bypass_performance;
        static bool status_recreate_suboptimal = recreate_suboptimal;
        static auto last_wsi = swapchain.GetWsiStats();
        static auto last_present_timing = present_timing;
        static u64 last_texture_hits = GraphicsForensics::Read(Event::TextureMemoHit);
        static u64 last_texture_misses = GraphicsForensics::Read(Event::TextureMemoMiss);
#endif
        const auto status_now = std::chrono::steady_clock::now();
#ifdef __ANDROID__
        if (status_bypass != bypass_performance || status_recreate_suboptimal != recreate_suboptimal) {
            status_bypass = bypass_performance;
            status_recreate_suboptimal = recreate_suboptimal;
            status_window = status_prev = status_now;
            status_games = status_images = status_hitches = 0;
            status_worst_ms = 0.0;
            frame_times.fill(0);
            samples = gpu_source_wait_frames = 0;
            source_wait_total = present_total = 0.0;
            present_parts = {};
            last_wsi = swapchain.GetWsiStats();
            last_present_timing = present_timing;
            last_texture_hits = GraphicsForensics::Read(Event::TextureMemoHit);
            last_texture_misses = GraphicsForensics::Read(Event::TextureMemoMiss);
        }
        source_wait_total += wait_for_source ? source_wait_ms : 0.0;
        gpu_source_wait_frames += use_gpu_source_wait;
        present_total +=
            std::chrono::duration<double, std::milli>(last_real_shown - presented_generated).count();
        present_parts.acquire_ms += last_present_cpu.acquire_ms;
        present_parts.submit_ms += last_present_cpu.submit_ms;
        present_parts.ready_wait_ms += last_present_cpu.ready_wait_ms;
        present_parts.ready_waits += last_present_cpu.ready_waits;
        present_parts.ready_timeouts += last_present_cpu.ready_timeouts;
        present_parts.queue_lock_ms += last_present_cpu.queue_lock_ms;
        present_parts.queue_present_ms += last_present_cpu.queue_present_ms;
#endif
        ++status_games;
        status_images += 1 + shown;
        {
            const double frame_ms = std::chrono::duration<double, std::milli>(status_now - status_prev).count();
#ifdef __ANDROID__
            if (status_now > status_prev) {
                const auto bucket =
                    static_cast<u32>(std::min(std::ceil(frame_ms), double(max_bucket_ms)));
                ++frame_times[bucket];
                ++samples;
            }
#endif
            status_prev = status_now;
            status_worst_ms = std::max(status_worst_ms, frame_ms);
            status_hitches += frame_ms > 50.0 ? 1 : 0;
        }
        const double status_s = std::chrono::duration<double>(status_now - status_window).count();
        if (status_s >= 30.0) {
            const auto& cfg = BbSettings::Get();
            std::printf("Status: %.1f game fps, %.1f shown fps over %.0f s; frame generation %s, anti-aliasing %s",
                        status_games / status_s, status_images / status_s, status_s,
                        cfg.frame_gen == BbSettings::FrameGenOff ? "off"
                        : cfg.frame_gen_paused              ? "paused"
                                                            : BbSettings::FrameGenName(cfg.frame_gen),
                        BbSettings::AaName(cfg.aa_mode));
            std::printf("; worst frame %.0f ms, %u over 50 ms", status_worst_ms, status_hitches);
#ifdef __ANDROID__
            const auto percentile = [&](u32 percent) {
                const u32 rank = (samples * percent + 99) / 100;
                u32 total = 0;
                for (u32 bucket = 0; bucket < frame_times.size(); ++bucket) {
                    total += frame_times[bucket];
                    if (total >= rank) {
                        return bucket;
                    }
                }
                return max_bucket_ms;
            };
            const auto hits = GraphicsForensics::Read(Event::TextureMemoHit);
            const auto misses = GraphicsForensics::Read(Event::TextureMemoMiss);
            std::printf("; perf=%s p95=%u ms p99=%u ms cpu_source_wait=%.2f ms/frame "
                        "cpu_present=%.2f ms/frame gpu_source_wait_frames=%u/%u "
                        "texture_memo_hits=%llu texture_memo_misses=%llu",
                        status_bypass ? "baseline" : "auto", percentile(95), percentile(99),
                        source_wait_total / status_games, present_total / status_games,
                        gpu_source_wait_frames, status_games,
                        static_cast<unsigned long long>(hits - last_texture_hits),
                        static_cast<unsigned long long>(misses - last_texture_misses));
            std::printf("; present_cpu_ms/frame acquire=%.2f submit=%.2f ready_wait=%.2f "
                        "queue_lock=%.2f queue_present=%.2f ready_wait_frames=%u ready_timeouts=%u",
                        present_parts.acquire_ms / status_games,
                        present_parts.submit_ms / status_games,
                        present_parts.ready_wait_ms / status_games,
                        present_parts.queue_lock_ms / status_games,
                        present_parts.queue_present_ms / status_games,
                        present_parts.ready_waits, present_parts.ready_timeouts);
            const auto wsi = swapchain.GetWsiStats();
            std::printf("; wsi=%s suboptimal_acquire=%llu suboptimal_present=%llu "
                        "swapchain_recreates=%llu swapchain_recreate=%.2f ms/frame",
                        status_recreate_suboptimal ? "recreate_029" : "auto",
                        static_cast<unsigned long long>(wsi.suboptimal_acquires - last_wsi.suboptimal_acquires),
                        static_cast<unsigned long long>(wsi.suboptimal_presents - last_wsi.suboptimal_presents),
                        static_cast<unsigned long long>(wsi.recreations - last_wsi.recreations),
                        (wsi.recreation_ms - last_wsi.recreation_ms) / status_games);
            last_wsi = wsi;
            const double present_gpu = present_timing.available
                                           ? (present_timing.gpu_span_ms - last_present_timing.gpu_span_ms) / status_games
                                           : -1.0;
            std::printf("; gpu_present_span=%.2f ms/frame gpu_present_queries=%llu gpu_present_skipped=%llu",
                        present_gpu,
                        static_cast<unsigned long long>(present_timing.completed - last_present_timing.completed),
                        static_cast<unsigned long long>(present_timing.skipped - last_present_timing.skipped));
            last_present_timing = present_timing;
            last_texture_hits = hits;
            last_texture_misses = misses;
            frame_times.fill(0);
            samples = gpu_source_wait_frames = 0;
            source_wait_total = present_total = 0.0;
            present_parts = {};
#endif
            {
                // Game files looked for and not found (runtime_file.c): on disk, and answered from memory.
                static u64 last_slow = 0, last_fast = 0, last_us = 0;
                u64 slow = 0, fast = 0, us = 0;
                runtime_file_miss_stats(&slow, &fast, &us);
                if (slow != last_slow || fast != last_fast) {
                    std::printf("; missing game files %llu on disk (%.0f ms), %llu from memory",
                                static_cast<unsigned long long>(slow - last_slow), (us - last_us) / 1000.0,
                                static_cast<unsigned long long>(fast - last_fast));
                }
                last_slow = slow, last_fast = fast, last_us = us;
            }
#ifdef _WIN32
            {
                PROCESS_MEMORY_COUNTERS counters{};
                if (K32GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters))) {
                    std::printf("; process memory %zu MB (peak %zu MB, commit %zu MB)",
                                size_t(counters.WorkingSetSize >> 20), size_t(counters.PeakWorkingSetSize >> 20),
                                size_t(counters.PagefileUsage >> 20));
                }
            }
#endif
            std::puts("");
            status_window = status_now;
            status_games = status_images = status_hitches = 0;
            status_worst_ms = 0.0;
        }
    }
    free_frame();
    if (!is_reusing_frame && is_game_frame) {
        DebugState.IncFlipFrameNum();
    }
}

void Presenter::UpdateFrameGenLimit(bool wanted, double work_ms) {
    auto& settings = BbSettings::Get();
    settings.game_fps = float(1000.0 / game_frame_ms.load(std::memory_order_relaxed));
    if (!wanted) {
        frame_gen_limit = 0;
        settings.frame_gen_now = 0;
        settings.frame_gen_flip_limit = 0;
        present_busy = 0.0;
        return;
    }
    const double interval = game_frame_ms.load(std::memory_order_relaxed);
    const u32 hz = BbDisplayRefreshHz();
    const auto now = std::chrono::steady_clock::now();
    const u32 before = frame_gen_limit.load(std::memory_order_relaxed);
    u32 limit = before;
    // The images the display shows per game frame: 60 FPS on 144 Hz has room for one generated
    // frame, on 240 Hz for three. Decided once a second from that second's game frame rate
    // (single slow frames while an area loads do not count): down at once when 10% short, up
    // after two seconds with 5% to spare.
    ++limit_frames;
    const double window_s = std::chrono::duration<double>(now - limit_window).count();
    if (window_s >= 1.0) {
        const double ratio = hz * window_s / limit_frames;
        limit_window = now;
        limit_frames = 0;
        if (window_s < 2.0) { // not the first, nor after a pause of the game
            if (limit > 0 && ratio < (limit + 1) * 0.9) {
                while (limit > 0 && ratio < (limit + 1) * 0.9) {
                    --limit;
                }
                limit_up_seconds = 0;
            } else if (limit < FrameGenerator::MaxGenerated && ratio >= (limit + 2) * 0.95) {
                if (++limit_up_seconds >= 2) {
                    ++limit;
                    limit_up_seconds = 0;
                }
            } else {
                limit_up_seconds = 0;
            }
        }
    }
    const bool fifo = swapchain.WaitsForDisplay();
    if (!settings.frame_gen_fit_display || fifo) {
        // The multiplier as chosen, past the display's refresh rate with an uncapped game (the
        // display shows the newest image at each refresh); with FIFO the game is capped below
        // instead. The pause below still applies.
        limit = FrameGenerator::MaxGenerated;
    }
    if (fifo && settings.frame_gen_auto) {
        // Automatic multiplier: with V-Sync the game is paced to refresh / (generated + 1), so a fixed 4x on a
        // 240 Hz display holds the game at 60 FPS even when it could run 120. Here the count follows the game: down
        // a step when the game sits at its pacing limit for 3 s (it may be faster, and the lower count lifts the
        // limit), up a step when it runs well below the limit for 5 s and the display has room. After a step no
        // opposite step for 15 to 30 s, so a game that sits right on a boundary does not flip back and forth.
        static u32 auto_count = 0;
        static auto auto_window = now;
        static int auto_frames = 0, auto_up_s = 0, auto_capped_s = 0, auto_hold_s = 0;
        const u32 chosen = std::max(1u, frame_generator->WantedCount());   // the multiplier chosen, within what the card can do
        if (!auto_count || auto_count > chosen) {
            auto_count = chosen;
        }
        ++auto_frames;
        const double secs = std::chrono::duration<double>(now - auto_window).count();
        if (secs >= 1.0) {
            const double fps = auto_frames / secs;
            auto_window = now;
            auto_frames = 0;
            if (secs < 2.0) { // not the first window, nor after a pause of the game
                const double cap = double(hz) / (auto_count + 1);
                if (auto_hold_s > 0) {
                    --auto_hold_s;
                }
                if (fps < cap * 0.92) {
                    auto_capped_s = 0;
                    const u32 fit = u32(std::clamp(int(hz / fps) - 1, 1, int(chosen)));
                    if (fit > auto_count && auto_hold_s <= 0) {
                        if (++auto_up_s >= 5) {
                            ++auto_count;
                            auto_up_s = 0;
                            auto_hold_s = 30;
                            std::printf("Frame generation: automatic multiplier up to %ux (game %.0f FPS, display %u Hz)\n",
                                        auto_count + 1, fps, hz);
                        }
                    } else {
                        auto_up_s = 0;
                    }
                } else {
                    auto_up_s = 0;
                    if (auto_count > 1 && auto_hold_s <= 0 && ++auto_capped_s >= 8) {
                        --auto_count;
                        auto_capped_s = 0;
                        auto_hold_s = 15;   // a step changes the pacing: let the game settle before the next one
                        std::printf("Frame generation: automatic multiplier down to %ux (game held at %.0f FPS, display %u Hz)\n",
                                    auto_count + 1, fps, hz);
                    }
                }
            }
        }
        limit = auto_count;
    }
    // The share of the game's frame interval spent on presentation work: acquire, copy and
    // vkQueuePresent for every image. Near one the presentation holds the game back (FIFO on a
    // display slower than measured, a GPU too slow for generation): off for a while, longer each
    // time. The pacing sleeps and the GPU wait are excluded; they are the pacer and the game, not
    // this thread failing.
    present_busy += (work_ms / interval - present_busy) * 0.1;
    if (before && present_busy > 0.97) {
        frame_gen_hold_seconds =
            now - frame_gen_hold_until > std::chrono::seconds(60)
                ? 5
                : std::min(frame_gen_hold_seconds * 2, 120);
        frame_gen_hold_until = now + std::chrono::seconds(frame_gen_hold_seconds);
        std::printf("Frame generation: paused for %d s, presenting does not keep up (%.1f ms of "
                    "presenter work in a %.1f ms game frame; is the display slower than measured?)\n",
                    frame_gen_hold_seconds, work_ms, interval);
        present_busy = 0.0;
    }
    if (now < frame_gen_hold_until) {
        limit = 0;
    }
    if (settings.frame_gen == BbSettings::FrameGenZero)
        limit = std::min(limit, frame_generator->WantedCount());
    if (limit != before && settings.frame_gen_fit_display) {
        std::printf("Frame generation: %u generated per game frame (display %u Hz, game %.0f "
                    "FPS)\n",
                    limit, hz, 1000.0 / interval);
    }
    // FIFO (V-Sync; AMD's Windows driver has no Mailbox) shows at most `hz` images a second
    // and makes each one more wait for the display: the game is capped so that its frames and
    // the generated ones fit, e.g. 72 FPS for 2x on 144 Hz (VideoOut applies it).
    int flip_limit = 0;
    if (fifo && limit) {
        const u32 count = std::min(frame_generator->WantedCount(), limit);
        flip_limit = count ? int(hz / (count + 1)) : 0;
    }
    if (flip_limit != settings.frame_gen_flip_limit.exchange(flip_limit) && flip_limit) {
        std::printf("Frame generation: V-Sync (FIFO) at %u Hz: the game is capped at %d FPS so "
                    "its frames and the generated ones fit\n",
                    hz, flip_limit);
    }
    frame_gen_limit = limit;
    settings.frame_gen_now = int(limit);
    settings.frame_gen_display_hz = int(hz);
}

bool Presenter::PresentImage(Frame* frame, vk::Image image, bool last, bool notify_launcher) {
#ifdef __ANDROID__
    using Clock = std::chrono::steady_clock;
    if (notify_launcher) {
        last_present_cpu = {};
    }
    const auto acquire_start = notify_launcher ? Clock::now() : Clock::time_point{};
    const auto elapsed_ms = [](Clock::time_point start, Clock::time_point end) {
        return std::chrono::duration<double, std::milli>(end - start).count();
    };
#endif
    if (!swapchain.AcquireNextImage(present_scheduler)) {
        swapchain.Recreate(window.GetWidth(), window.GetHeight());
        if (!swapchain.AcquireNextImage(present_scheduler)) {
            // User resizes the window too fast and GPU can't keep up. Skip this frame.
            LOG_WARNING(Render_Vulkan, "Skipping frame!");
            return false;
        }
    }
#ifdef __ANDROID__
    if (notify_launcher) {
        last_present_cpu.acquire_ms = elapsed_ms(acquire_start, Clock::now());
    }
#endif

    // Reset fence for queue submission. Do it here instead of GetRenderFrame() because we may
    // skip frame because of slow swapchain recreation. If a frame skip occurs, we skip signal
    // the frame's present fence and future GetRenderFrame() call will hang waiting for this frame.
    if (last) {
        const auto reset_result = instance.GetDevice().resetFences(frame->present_done);
        ASSERT_MSG(reset_result == vk::Result::eSuccess,
                   "Unexpected error resetting present done fence: {}",
                   vk::to_string(reset_result));
    }

    // bbport: the frame is blitted (letterboxed) straight into the swapchain image; with HDR
    // output its HDR10 picture, which already has the overlay.
    const bool hdr_frame = hdr_output && frame->hdr_ready && image == frame->image;
    if (hdr_frame) {
        image = frame->hdr_image;
    }
    const vk::Image swapchain_image = swapchain.Image();
    auto& scheduler = present_scheduler;
    // Attribute the copy submission to the source it belongs to. Only a real, ungrouped
    // present owns the driver's ordinary PRESENT markers.
    Reflex::SetRecordingFrameId(frame->reflex_frame_id);
    scheduler.SetFrameId(frame->reflex_frame_id);
    const bool reflex_ordinary = last && !reflex_grouped;
    const auto cmdbuf = scheduler.CommandBuffer();
#ifdef __ANDROID__
    auto capture = last && notify_launcher ? std::exchange(frame->graphics_capture, {}) : nullptr;
#endif
    const bool capture_swapchain =
#ifdef __ANDROID__
        bool(capture);
#else
        false;
#endif

    if (EmulatorSettings.IsVkHostMarkersEnabled()) {
        cmdbuf.beginDebugUtilsLabelEXT(vk::DebugUtilsLabelEXT{
            .pLabelName = "Present",
        });
    }

    {
        const vk::Extent2D extent = swapchain.GetExtent();
    BbFrame::NoteDisplay(extent.width, extent.height);
        SetExpectedGameSize(s32(extent.width), s32(extent.height));
        const vk::ImageSubresourceRange color_range{
            .aspectMask = vk::ImageAspectFlagBits::eColor,
            .baseMipLevel = 0,
            .levelCount = 1,
            .baseArrayLayer = 0,
            .layerCount = VK_REMAINING_ARRAY_LAYERS,
        };
        const std::array pre_barriers{
            vk::ImageMemoryBarrier{
                .srcAccessMask = vk::AccessFlagBits::eNone,
                .dstAccessMask = vk::AccessFlagBits::eTransferWrite,
                .oldLayout = vk::ImageLayout::eUndefined,
                .newLayout = vk::ImageLayout::eTransferDstOptimal,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = swapchain_image,
                .subresourceRange = color_range,
            },
            vk::ImageMemoryBarrier{
                .srcAccessMask =
                    vk::AccessFlagBits::eColorAttachmentWrite | vk::AccessFlagBits::eShaderWrite,
                .dstAccessMask = vk::AccessFlagBits::eTransferRead,
                .oldLayout = vk::ImageLayout::eGeneral,
                .newLayout = vk::ImageLayout::eTransferSrcOptimal,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = image,
                .subresourceRange = color_range,
            },
        };
        cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands,
                               vk::PipelineStageFlagBits::eTransfer, vk::DependencyFlagBits::eByRegion,
                               {}, {}, pre_barriers);
#ifdef __ANDROID__
        if (capture) {
            const auto format = hdr_frame ? vk::Format::eA2B10G10R10UnormPack32
                                          : FrameGenerator::ColorFormat;
            capture->Read(AndroidGraphicsCapture::Stage::Port, instance, scheduler, cmdbuf,
                          image, vk::ImageLayout::eTransferSrcOptimal, format,
                          {frame->width, frame->height},
                          fmt::format("present_tick={} hdr={}", scheduler.CurrentTick(), hdr_frame));
        }
#endif
        const vk::ImageBlit blit =
            MakeImageBlitFit(frame->width, frame->height, extent.width, extent.height);
        // bbport: the clear only fills the bars around a frame of another aspect ratio; a blit covering the
        // whole swapchain image skips it (a 4K clear and a barrier per frame). BB_PRESENT_CLEAR=1: always clear.
        static const bool always_clear = [] {
            const char* env = std::getenv("BB_PRESENT_CLEAR");
            return env && env[0] == '1';
        }();
        const bool covers = blit.dstOffsets[0].x == 0 && blit.dstOffsets[0].y == 0 &&
                            blit.dstOffsets[1].x == s32(extent.width) &&
                            blit.dstOffsets[1].y == s32(extent.height);
        if (always_clear || !covers) {
            const vk::ClearColorValue black{std::array<float, 4>{0.0f, 0.0f, 0.0f, 1.0f}};
            cmdbuf.clearColorImage(swapchain_image, vk::ImageLayout::eTransferDstOptimal, black,
                                   color_range);
            const vk::MemoryBarrier clear_done{
                .srcAccessMask = vk::AccessFlagBits::eTransferWrite,
                .dstAccessMask = vk::AccessFlagBits::eTransferWrite,
            };
            cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer,
                                   vk::PipelineStageFlagBits::eTransfer,
                                   vk::DependencyFlagBits::eByRegion, clear_done, {}, {});
        }
        cmdbuf.blitImage(image, vk::ImageLayout::eTransferSrcOptimal, swapchain_image,
                         vk::ImageLayout::eTransferDstOptimal, blit, vk::Filter::eLinear);
        // bbport: the settings menu / FPS counter over the frame, at display resolution.
        BbOverlay::NotePresent();
        const bool overlay = BbOverlay::Visible() && !hdr_output;
        const auto final_layout = capture_swapchain ? vk::ImageLayout::eTransferSrcOptimal
                                                   : vk::ImageLayout::ePresentSrcKHR;
        const auto final_access = capture_swapchain ? vk::AccessFlagBits::eTransferRead
                                                   : vk::AccessFlagBits::eNone;
        const std::array post_barriers{
            vk::ImageMemoryBarrier{
                .srcAccessMask = vk::AccessFlagBits::eTransferWrite,
                .dstAccessMask = overlay ? vk::AccessFlagBits::eColorAttachmentRead |
                                               vk::AccessFlagBits::eColorAttachmentWrite
                                         : final_access,
                .oldLayout = vk::ImageLayout::eTransferDstOptimal,
                .newLayout = overlay ? vk::ImageLayout::eColorAttachmentOptimal
                                     : final_layout,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = swapchain_image,
                .subresourceRange = color_range,
            },
            vk::ImageMemoryBarrier{
                .srcAccessMask = vk::AccessFlagBits::eTransferRead,
                .dstAccessMask = vk::AccessFlagBits::eColorAttachmentWrite,
                .oldLayout = vk::ImageLayout::eTransferSrcOptimal,
                .newLayout = vk::ImageLayout::eGeneral,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = image,
                .subresourceRange = color_range,
            },
        };
        cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer,
                               vk::PipelineStageFlagBits::eAllCommands,
                               vk::DependencyFlagBits::eByRegion, {}, {}, post_barriers);
        if (overlay) {
            BbOverlay::Render(cmdbuf, swapchain.ImageView(), extent);
            const vk::ImageMemoryBarrier to_present{
                .srcAccessMask = vk::AccessFlagBits::eColorAttachmentWrite,
                .dstAccessMask = final_access,
                .oldLayout = vk::ImageLayout::eColorAttachmentOptimal,
                .newLayout = final_layout,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = swapchain_image,
                .subresourceRange = color_range,
            };
            cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eColorAttachmentOutput,
                                   capture_swapchain ? vk::PipelineStageFlagBits::eTransfer
                                                     : vk::PipelineStageFlagBits::eBottomOfPipe,
                                   vk::DependencyFlagBits::eByRegion, {}, {}, to_present);
        }
#ifdef __ANDROID__
        if (capture) {
            const auto format = swapchain.GetHDR() ? vk::Format::eA2B10G10R10UnormPack32
                                                   : swapchain.GetSurfaceFormat().format;
            capture->Read(AndroidGraphicsCapture::Stage::Swapchain, instance, scheduler, cmdbuf,
                          swapchain_image, vk::ImageLayout::eTransferSrcOptimal, format, extent,
                          fmt::format("blit=({},{})->({},{}) port_overlay={} hdr={}",
                                      blit.dstOffsets[0].x, blit.dstOffsets[0].y, blit.dstOffsets[1].x,
                                      blit.dstOffsets[1].y, overlay, swapchain.GetHDR()));
            const vk::ImageMemoryBarrier2 to_present{
                .srcStageMask = vk::PipelineStageFlagBits2::eCopy,
                .srcAccessMask = vk::AccessFlagBits2::eTransferRead,
                .oldLayout = vk::ImageLayout::eTransferSrcOptimal,
                .newLayout = vk::ImageLayout::ePresentSrcKHR,
                .image = swapchain_image,
                .subresourceRange = color_range,
            };
            cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &to_present});
        }
#endif
    }
    if (EmulatorSettings.IsVkHostMarkersEnabled()) {
        cmdbuf.endDebugUtilsLabelEXT();
    }

    // Flush vulkan commands.

    SubmitInfo info{};
    info.AddWait(swapchain.GetImageAcquiredSemaphore());
    // The source is read by a transfer, before any color attachment output.
    info.AddWait(frame->ready_semaphore, frame->ready_tick);
    info.AddSignal(swapchain.GetPresentReadySemaphore());
    if (last) {
        // Also covers the generated frames' submissions before it on this queue.
        info.AddSignal(frame->present_done);
    }
#ifdef __ANDROID__
    const auto submit_start = notify_launcher ? Clock::now() : Clock::time_point{};
#endif
    const u64 submission_tick = scheduler.CurrentTick();
    scheduler.Flush(info);
#ifdef __ANDROID__
    if (notify_launcher) {
        last_present_cpu.submit_ms = elapsed_ms(submit_start, Clock::now());
    }
    static const auto ready_wait_enabled = [] {
        const char* setting = std::getenv("BB_ANDROID_PRESENT_READY_WAIT");
        return !setting || setting[0] != '0';
    }();
    const bool watch_present = ready_wait_enabled && notify_launcher && !capture &&
                               !frame_generator->Wanted() && swapchain.UsesMailbox();
    const bool wait_ready = watch_present && mailbox_present_wait.UseTimelineWait();
    if (wait_ready) {
        const auto start = Clock::now();
        const auto timeline = scheduler.GetWorkSemaphore()->Handle();
        const vk::SemaphoreWaitInfo wait{
            .semaphoreCount = 1,
            .pSemaphores = &timeline,
            .pValues = &submission_tick,
        };
        // Let graphics submissions proceed while waiting for the copy's timeline. Keep
        // the binary WSI semaphore in the present call, including on timeout.
        const auto result = instance.GetDevice().waitSemaphores(wait, 4'000'000);
        last_present_cpu.ready_wait_ms = elapsed_ms(start, Clock::now());
        last_present_cpu.ready_waits = 1;
        last_present_cpu.ready_timeouts = result == vk::Result::eTimeout;
    }
#endif

    if (last) {
        Reflex::TraceCpuPresent(frame->content_frame_id);
    }
    Reflex::OnPresentBegin(frame->reflex_frame_id, reflex_ordinary);
    // Present to swapchain.
    {
#ifdef __ANDROID__
        const auto lock_start = notify_launcher ? Clock::now() : Clock::time_point{};
#endif
        std::scoped_lock submit_lock{Scheduler::submit_mutex};
#ifdef __ANDROID__
        const auto present_start = notify_launcher ? Clock::now() : Clock::time_point{};
#endif
        const auto presentation = swapchain.Present(submission_tick);
#ifdef __ANDROID__
        if (notify_launcher) {
            last_present_cpu.queue_lock_ms = elapsed_ms(lock_start, present_start);
            last_present_cpu.queue_present_ms = elapsed_ms(present_start, Clock::now());
        }
        if (watch_present && !wait_ready) {
            mailbox_present_wait.ObserveDriver(last_present_cpu.queue_present_ms);
        }
        if (capture) {
            capture->Finish(presentation.CountsGameFrame(true) ? "queued" : "not queued");
        }
#endif
        if (presentation.CountsGameFrame(notify_launcher)) {
            const auto output = swapchain.GetExtent();
            BbPerformance::GameFramePresented(frame->width, frame->height,
                                              output.width, output.height);
            BbLauncherReady::GameFramePresented(true, false);
        }
        if (presentation.recreate && window.GetWidth() != 0 && window.GetHeight() != 0) {
            swapchain.Recreate(window.GetWidth(), window.GetHeight());
        }
    }
    Reflex::OnPresentEnd(frame->reflex_frame_id, reflex_ordinary);
    static const bool latency_log = [] {
        if (std::getenv("BB_REFLEX_TIMING")) {
            return true;
        }
        return false;
    }();
    if (last && latency_log) {
        // Driver report queries disturb presentation under GPU load: sample at 1 Hz, or on every
        // frame when a detailed run asks for it.
        static auto last_report = std::chrono::steady_clock::time_point{};
        static auto window_start = std::chrono::steady_clock::now();
        static u64 last_present_id{};
        static double sum_input_to_present{}, sum_input_to_gpu{}, sum_sim{}, sum_submit_wait{};
        static int samples{};
        const bool raw = std::getenv("BB_REFLEX_TIMING") != nullptr;
        const bool every = [] {
            const char* v = std::getenv("BB_REFLEX_DRIVER_TIMING_FULL");
            return v && v[0] == '1';
        }();
        const auto now = std::chrono::steady_clock::now();
        if (every || now - last_report >= std::chrono::seconds(1)) {
            last_report = now;
            Reflex::LatencyReport r{};
            if (Reflex::QueryLatencyTimings(&r) && r.present_id > last_present_id) {
                last_present_id = r.present_id;
                if (raw) {
                    std::printf("reflex timing: id=%llu input=%llu sim=%llu..%llu render=%llu..%llu "
                                "present=%llu..%llu gpu=%llu..%llu\n",
                                (unsigned long long)r.present_id, (unsigned long long)r.input_sample_us,
                                (unsigned long long)r.sim_start_us, (unsigned long long)r.sim_end_us,
                                (unsigned long long)r.render_submit_start_us,
                                (unsigned long long)r.render_submit_end_us,
                                (unsigned long long)r.present_start_us,
                                (unsigned long long)r.present_end_us,
                                (unsigned long long)r.gpu_render_start_us,
                                (unsigned long long)r.gpu_render_end_us);
                }
                if (r.input_sample_us && r.present_end_us > r.input_sample_us && r.gpu_render_end_us > r.input_sample_us) {
                    sum_input_to_present += double(r.present_end_us - r.input_sample_us) / 1000.0;
                    sum_input_to_gpu += double(r.gpu_render_end_us - r.input_sample_us) / 1000.0;
                    sum_sim += double(r.sim_end_us - r.sim_start_us) / 1000.0;
                    sum_submit_wait += double(r.render_submit_start_us - r.sim_end_us) / 1000.0;
                    ++samples;
                }
            }
        }
        if (now - window_start >= std::chrono::seconds(10)) {
            window_start = now;
            if (samples) {
                std::printf("Latency (Reflex, %d samples in 10 s, frame generation %u): input to the end of the game's GPU work %.1f ms, "
                            "input to the picture handed to the display %.1f ms (game simulation %.1f ms, wait before render submit %.1f ms)\n",
                            samples, frame_gen_limit.load(), sum_input_to_gpu / samples, sum_input_to_present / samples,
                            sum_sim / samples, sum_submit_wait / samples);
            }
            sum_input_to_present = sum_input_to_gpu = sum_sim = sum_submit_wait = 0;
            samples = 0;
        }
    }
    g_last_shown = std::chrono::steady_clock::now();
    return true;
}

Frame* Presenter::GetRenderFrame() {
    // Wait for free presentation frames
    Frame* frame;
    {
        std::unique_lock lock{free_mutex};
        free_cv.wait(lock, [this] { return !free_queue.empty(); });
        LOG_DEBUG(Render_Vulkan, "Got render frame, remaining {}", free_queue.size() - 1);

        // Take the frame from the queue
        frame = free_queue.front();
        free_queue.pop();
    }

    const vk::Device device = instance.GetDevice();
    vk::Result result{};

    const auto wait = [&]() {
        result = device.waitForFences(frame->present_done, false, std::numeric_limits<u64>::max());
        return result;
    };

    // Wait for the presentation to be finished so all frame resources are free
    while (wait() != vk::Result::eSuccess) {
        if (result == vk::Result::eErrorDeviceLost) {
            instance.LogDeviceLost();
        }
        ASSERT_MSG(result != vk::Result::eErrorDeviceLost,
                   "Device lost during waiting for a frame");
        // Retry if the waiting times out
        if (result == vk::Result::eTimeout) {
            continue;
        }
    }

    if (frame->width != expected_frame_width || frame->height != expected_frame_height ||
        frame->is_hdr != GameHdr() || (hdr_output && !frame->hdr_image)) {
        RecreateFrame(frame, expected_frame_width, expected_frame_height);
    }

    return frame;
}

void Presenter::SetExpectedGameSize(s32 width, s32 height) {
    if (width <= 0 || height <= 0) {
        return; // no surface (minimized window): keep the last frame size
    }
#ifdef __ANDROID__
    // The explicit Android output size is the requested intermediate render
    // target, not just the guest display buffer. The final swapchain blit
    // already scales/letterboxes it to the physical surface and draws the HUD.
    static const auto output = [] {
        GraphicsCompat::CompositionViewport size{};
        if (const char* res = std::getenv("BB_OUTPUT_RES")) {
            unsigned w = 0, h = 0;
            if (std::sscanf(res, "%ux%u", &w, &h) == 2 && w && h) {
                size = {w, h};
            }
        }
        return size;
    }();
    static const bool constrain = [] {
        const char* setting = std::getenv("BB_ANDROID_COMPOSITION_LIMIT");
        return !setting || setting[0] != '0';
    }();
    if (constrain) {
        const auto viewport = GraphicsCompat::LimitCompositionViewport(
            u32(width), u32(height), output.width, output.height);
        width = s32(viewport.width);
        height = s32(viewport.height);
    }
#endif
    const float ratio = (float)width / (float)height;

    expected_frame_height = height;
    expected_frame_width = width;
    if (ratio > expected_ratio) {
        expected_frame_width = static_cast<s32>(height * expected_ratio);
    } else {
        expected_frame_height = static_cast<s32>(width / expected_ratio);
    }
}

} // namespace Vulkan
