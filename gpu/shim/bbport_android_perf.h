// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstddef>
#ifdef __ANDROID__
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#endif

namespace BbAndroidPerf {

enum class MemoryWait { Graphics, Compute, ConstDump, Count };
enum class Pm4Stream { Graphics, Compute, Constant, Count };

enum Phase {
    GraphicsLookup,
    ComputeLookup,
    DrawPacket,
    Targets,
    Resources,
    Rendering,
    DrawPipeDrain,
    DrawPipePark,
    RecorderJoin,
    GuestUploads,
    StencilTransfer,
    DepthTransfer,
    ShaderMetadata,
    ShaderSpecialization,
    PhaseCount,
};

#ifdef __ANDROID__
using Clock = std::chrono::steady_clock;
struct Counter {
    std::atomic<std::uint64_t> ns{};
    std::atomic<std::uint64_t> samples{};
};
inline std::array<Counter, PhaseCount> phases;
inline std::array<Counter, 10> timeline_waits;
enum PipeReason { PipeConstRam, PipeCommands, PipeCompute, PipeSubmit, PipeDraw,
                  PipeRasterizer, PipePm4, PipeMemory, PipeSpace, PipeReasonCount };
inline std::array<Counter, PipeReasonCount> pipe_waits;
inline std::array<Counter, 256> pm4_drains;
inline Counter pm4_label_producer_waits;
inline std::atomic<std::uint64_t> label_producer_yields{};
inline std::atomic<std::uint64_t> ordered_alias_copies{}, alias_scratch_bytes_avoided{};
inline std::atomic<std::uint64_t> disjoint_render_boundaries{}, contiguous_clear_passes{};
inline std::atomic<std::uint64_t> color_area_candidates{}, color_area_passes{},
    color_area_reopens{}, color_area_pixels_excluded{};
inline std::atomic<std::uint64_t> depth_atlas_area_candidates{}, depth_atlas_area_passes{},
    depth_atlas_area_reopens{}, depth_atlas_pixels_excluded{}, depth_fragment_bindings_elided{};
inline std::array<Counter, static_cast<unsigned>(MemoryWait::Count)> memory_waits;
struct ReadbackVolume {
    std::atomic<std::uint64_t> jobs{};
    std::atomic<std::uint64_t> bytes{};
};
inline ReadbackVolume sync_readback_direct, sync_readback_staging;
inline ReadbackVolume prefetched_readback;
inline std::atomic<std::uint64_t> prefetched_readback_hits{}, prefetched_readback_waits{};
inline std::atomic<std::uint64_t> readback_submitted_reused{}, readback_forced_submit{},
    readback_large_misses{}, unchanged_register_writes{};
inline std::atomic<std::uint64_t> pm4_write_faults_avoided{};
inline std::atomic<std::uint64_t> deferred_compute{};
inline std::atomic<std::uint64_t> range_order_scopes{}, forwarded_guest_reads{};
inline std::array<std::atomic<std::uint64_t>, static_cast<unsigned>(Pm4Stream::Count)>
    pm4_decoded_packets{};
inline std::atomic<std::uint64_t> pm4_register_only_packets{}, pm4_ordered_host_commands{};
inline std::atomic<std::uint64_t> pm4_ordered_readbacks{}, pm4_inline_readbacks{};
inline std::atomic<std::uint64_t> pm4_queued_retirements{};
inline std::atomic<std::uint64_t> readback_ticket_hits{}, readback_prefetch_copies_skipped{};
inline std::atomic<std::uint64_t> shader_inline_reuses{};

// One private count per decoder coroutine. Commit the counters when that
// command buffer ends, keeping shared writes out of the packet decoder loop.
template<Pm4Stream stream>
class Pm4PacketWork {
public:
    void NotePacket() { ++packets; }
    void NoteRegisterOnly() { ++register_only; }
    ~Pm4PacketWork() {
        if (packets) {
            pm4_decoded_packets[static_cast<unsigned>(stream)].fetch_add(
                packets, std::memory_order_relaxed);
        }
        if constexpr (stream == Pm4Stream::Graphics) {
            if (register_only) {
                pm4_register_only_packets.fetch_add(register_only, std::memory_order_relaxed);
            }
        }
    }

private:
    std::uint64_t packets{};
    std::uint64_t register_only{};
};
inline std::atomic<std::uint64_t> draw_batch_extensions{}, draw_batch_retargets{};
inline std::atomic<std::uint64_t> graphics_descriptor_writes_elided{}, guest_temporal_replaced{};
inline std::atomic<std::uint64_t> draw_constant_bytes_reused{};
inline std::atomic<std::uint64_t> vrs_primed_scene{}, vrs_primed_reflection{};
inline std::atomic<std::uint64_t> compute_fence_waits_avoided{};
inline std::atomic<std::uint64_t> stream_spill_bytes{};
inline std::atomic<std::uint64_t> stream_spills{};
inline std::atomic<bool> enabled{};

// Publish time before count so a snapshot that sees a new sample also sees its time.
inline void Add(Counter& counter, Clock::duration elapsed, unsigned weight = 1) {
    using namespace std::chrono;
    counter.ns.fetch_add(duration_cast<nanoseconds>(elapsed).count() * weight,
                         std::memory_order_relaxed);
    counter.samples.fetch_add(1, std::memory_order_release);
}

inline void AddTimelineWait(unsigned site, Clock::duration elapsed) {
    Add(timeline_waits[site < timeline_waits.size() ? site : 0], elapsed);
}

template<Phase phase, unsigned SampleRate = 32>
class Scope {
public:
    Scope() {
        if (!enabled.load(std::memory_order_relaxed)) {
            return;
        }
        if constexpr (SampleRate > 1) {
            // Consecutive guest commands can repeat with fixed periods, so a
            // fixed interval could sample the same draw in each pass.
            static thread_local std::uint32_t rng = 0x1c69b3f5u;
            rng = rng * 1664525u + 1013904223u;
            if ((rng >> 16) % SampleRate) {
                return;
            }
        }
        start = Clock::now();
    }
    ~Scope() {
        if (start != Clock::time_point{}) {
            Add(phases[phase], Clock::now() - start, SampleRate);
        }
    }

    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

private:
    Clock::time_point start{};
};
#else
template<Pm4Stream stream>
struct Pm4PacketWork {
    void NotePacket() {}
    void NoteRegisterOnly() {}
};
template<Phase phase, unsigned SampleRate = 32>
struct Scope {};
#endif
} // namespace BbAndroidPerf
