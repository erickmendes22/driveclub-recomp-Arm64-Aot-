// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: two-stage draw pipeline (docs/parallel_gpu.md, "Two-stage draw pipeline").
//
// The GPU command thread (stage A) decodes PM4, keeps the register file and selects pipelines;
// for a direct draw it writes a packet (the register blocks changed since the previous packet,
// the stages' user data, the draw parameters) into this ring and goes on decoding. The draw
// recording thread (stage B) owns the caches, the barriers and the command recording while
// packets are in flight: it applies each packet to its own copy of the registers and runs the
// rest of the draw. Anything else stage A does on that state waits for stage B to run dry
// (Drain) and then runs on stage A as before.

#pragma once

#include "bbport_android_adpf.h"
#include <cstdlib>
#include "bbport_android_perf.h"
#include "bbport_threads.h"
#include "bbport_copy.h"
#include "bbport_toggles.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#ifdef __ANDROID__
#include "bbport_android_draw_affinity.h"
#include <cerrno>
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif
#include <memory>
#include <thread>
#include "bbport_cpu.h"

#include "common/assert.h"
#include "common/thread.h"
#include "common/types.h"

namespace Vulkan {

class DrawPipe {
public:
    /// Runs a packet on stage B.
    using Handler = void (*)(void* context, const u8* packet, u32 size);

    DrawPipe(Handler handler_, void* context_, bool prefer_fast_cores)
        : handler{handler_}, context{context_} {
        ring = std::make_unique<u8[]>(Capacity);
        thread = std::jthread([this, prefer_fast_cores](std::stop_token stop) {
            Run(stop, prefer_fast_cores);
        });
    }

    ~DrawPipe() {
        Drain();
        thread.request_stop();
        published.fetch_add(0, std::memory_order_seq_cst);
        wake.fetch_add(1, std::memory_order_seq_cst);
        wake.notify_one();
    }

    /// True on the draw recording thread.
    [[nodiscard]] static bool OnStageB() noexcept {
        return on_stage_b;
    }

    [[nodiscard]] u32 StageBThreadId() const noexcept {
        return stage_b_tid.load(std::memory_order_acquire);
    }

    /// Stage A: space for a packet of `size` bytes (8-byte aligned), valid until Commit().
    u8* Begin(u32 size) {
        size = Align(size + sizeof(Header));
        ASSERT(size <= Capacity / 4);
        u64 at = head;
        const u64 offset = at % Capacity;
        if (offset + size > Capacity) {
            // Wrap: the rest of the ring is skipped (a header with zero size marks it).
            WaitForSpace(at, Capacity - offset);
            reinterpret_cast<Header*>(ring.get() + offset)->size = 0;
            at += Capacity - offset;
            head = at;
            published.store(at, std::memory_order_release);
        }
        WaitForSpace(at, size);
        pending_size = size;
        auto* header = reinterpret_cast<Header*>(ring.get() + at % Capacity);
        header->size = size;
        return reinterpret_cast<u8*>(header + 1);
    }

    /// Stage A: hands the packet from Begin() to stage B.
    void Commit(u32 payload_size) {
        reinterpret_cast<Header*>(ring.get() + head % Capacity)->payload = payload_size;
        head += pending_size;
        published.store(head, std::memory_order_seq_cst);
        ++packets;
        if (sleeping.load(std::memory_order_seq_cst)) {
            wake.fetch_add(1, std::memory_order_seq_cst);
            wake.notify_one();
        }
    }

    /// Why stage A drained (statistics): a PM4 opcode, or one of these.
    enum Reason : u32 {
        ReasonConstRam = 256,
        ReasonCommands,
        ReasonCompute,
        ReasonSubmissionEnd,
        ReasonDraw,
        ReasonRasterizer,
        NumReasons,
    };
    std::array<u64, NumReasons> drains_by_reason{};
    std::array<u64, NumReasons> cycles_by_reason{};

    /// Stage A: waits until stage B has run every committed packet.
    void Drain(u32 reason = ReasonRasterizer) {
        if (consumed.load(std::memory_order_acquire) == head) {
            return;
        }
        [[maybe_unused]] BbAndroidPerf::Scope<BbAndroidPerf::DrawPipeDrain, 1> timing;
        ++drains;
        const u32 slot = reason < NumReasons ? reason : ReasonRasterizer;
        ++drains_by_reason[slot];
        const u64 start = BbCpu::Cycles();
        const auto wall = std::chrono::steady_clock::now();
#ifdef __ANDROID__
        if (ParkEnabled()) {
            WaitForPosition(head, reason);
        } else
#endif
        {
            bool reported = false;
            for (u32 spins = 0; consumed.load(std::memory_order_acquire) != head; ++spins) {
                if (spins < 4096) {
                    BbCpu::Pause();
                } else {
                    std::this_thread::yield();
                    // bbport: a recording thread stuck for 2 s (a GPU hang inside it) is reported once, with the
                    // reason of this drain, so a freeze leaves a trace in the log.
                    if (!reported && !(spins & 1023) && std::chrono::steady_clock::now() - wall > std::chrono::seconds(2)) {
                        reported = true;
                        std::printf("Draw pipe: the recording thread has not finished its packets for 2 s (drain reason "
                                    "%u, %llu ring bytes queued)\n",
                                    reason, static_cast<unsigned long long>(head - consumed.load()));
                        std::fflush(stdout);
                    }
                }
            }
        }
#ifdef __ANDROID__
        const u32 bucket = reason >= ReasonConstRam && reason < NumReasons
                               ? reason - ReasonConstRam : u32(BbAndroidPerf::PipePm4);
        const auto elapsed = BbAndroidPerf::Clock::now() - wall;
        BbAndroidPerf::Add(BbAndroidPerf::pipe_waits[bucket], elapsed);
        if (reason < BbAndroidPerf::pm4_drains.size()) {
            BbAndroidPerf::Add(BbAndroidPerf::pm4_drains[reason], elapsed);
        }
#endif
        const u64 waited = BbCpu::Cycles() - start;
        drain_cycles += waited;
        cycles_by_reason[slot] += waited;
    }

    /// Stage A: position after the last committed packet; Reached(position) once B ran it.
    [[nodiscard]] u64 Head() const noexcept {
        return head;
    }
    [[nodiscard]] u64 ConsumedPosition() const noexcept {
        return consumed.load(std::memory_order_acquire);
    }

    [[nodiscard]] bool Reached(u64 position) const noexcept {
        return ConsumedPosition() >= position;
    }

    /// Stage A: waits until stage B has run everything before `position` (it keeps going after it).
    void WaitFor(u64 position, [[maybe_unused]] BbAndroidPerf::MemoryWait source =
                                   BbAndroidPerf::MemoryWait::Graphics,
                 [[maybe_unused]] bool label_producer = false) {
        if (Reached(position)) {
            return;
        }
        [[maybe_unused]] BbAndroidPerf::Scope<BbAndroidPerf::DrawPipeDrain, 1> timing;
#ifdef __ANDROID__
        if (ParkEnabled()) {
            const auto started = BbAndroidPerf::Clock::now();
            WaitForPosition(position, ReasonRasterizer);
            const auto elapsed = BbAndroidPerf::Clock::now() - started;
            if (label_producer) {
                BbAndroidPerf::Add(BbAndroidPerf::pm4_label_producer_waits, elapsed);
            } else {
                BbAndroidPerf::Add(BbAndroidPerf::pipe_waits[BbAndroidPerf::PipeMemory], elapsed);
                BbAndroidPerf::Add(BbAndroidPerf::memory_waits[static_cast<unsigned>(source)], elapsed);
            }
            return;
        }
#endif
        for (u32 spins = 1; !Reached(position); ++spins) {
            BbCpu::Pause();
            if (!(spins & 1023)) {
                std::this_thread::yield();
            }
        }
    }

    /// Packets published that stage B has not finished (any thread; BB_PIPE_CHECK).
    [[nodiscard]] bool InFlight() const noexcept {
        return consumed.load(std::memory_order_acquire) != published.load(std::memory_order_acquire);
    }

    [[nodiscard]] bool Idle() const noexcept {
        return consumed.load(std::memory_order_acquire) == head;
    }

    /// Statistics (stage A): packets, drains that had to wait, cycles waited, cycles stage B
    /// spent running packets.
    u64 packets = 0, drains = 0, drain_cycles = 0;
    /// Stage B adds to it after every packet: a cache line of its own, apart from stage A's counters above and its
    /// write position below (sharing one cost both stages a cache miss per packet).
    alignas(64) std::atomic<u64> busy_cycles{0};
    char busy_cycles_line[56]{};

private:
    struct Header {
        u32 size;    ///< bytes to the next packet (0: wrap to the ring start)
        u32 payload; ///< bytes written by the producer
    };
    static constexpr u64 Capacity = 16ull << 20;

    static constexpr u32 Align(u32 size) {
        return (size + 63) & ~63u;
    }

#ifdef __ANDROID__
    static bool ParkEnabled() {
        static const bool enabled = [] {
            const char* setting = std::getenv("BB_ANDROID_PIPE_PARK");
            return !(setting && setting[0] == '0');
        }();
        return enabled;
    }

    // A futex epoch closes the race between observing progress and entering
    // the kernel. The consumer never takes a mutex to hand the queue back.
    void WaitForPosition(u64 position, u32 reason) {
        for (u32 spins = 0; spins < 64; ++spins) {
            if (Reached(position)) {
                return;
            }
            BbCpu::Pause();
        }
        BbAndroidPerf::Scope<BbAndroidPerf::DrawPipePark, 1> timing;
        wait_position.store(position, std::memory_order_seq_cst);
        bool reported = false;
        for (;;) {
            const u32 observed = progress_epoch.load(std::memory_order_seq_cst);
            if (consumed.load(std::memory_order_seq_cst) >= position) {
                break;
            }
            const timespec timeout{2, 0};
            if (syscall(SYS_futex, &progress_epoch, FUTEX_WAIT_PRIVATE, observed, &timeout) == -1 &&
                errno == ETIMEDOUT && !reported) {
                reported = true;
                std::printf("Draw pipe: the recording thread has not reached %llu for 2 s "
                            "(reason %u)\n", static_cast<unsigned long long>(position), reason);
                std::fflush(stdout);
            }
        }
        wait_position.store(0, std::memory_order_seq_cst);
    }
#endif

    void PublishConsumed(u64 at) {
#ifdef __ANDROID__
        if (ParkEnabled()) {
            consumed.store(at, std::memory_order_seq_cst);
            u64 goal = wait_position.load(std::memory_order_seq_cst);
            if (goal && at >= goal && wait_position.compare_exchange_strong(goal, 0)) {
                progress_epoch.fetch_add(1, std::memory_order_seq_cst);
                syscall(SYS_futex, &progress_epoch, FUTEX_WAKE_PRIVATE, 1);
            }
            return;
        }
#endif
        consumed.store(at, std::memory_order_release);
    }

    void WaitForSpace(u64 at, u64 size) {
#ifdef __ANDROID__
        if (ParkEnabled() && at + size - consumed.load(std::memory_order_acquire) > Capacity) {
            const auto started = BbAndroidPerf::Clock::now();
            WaitForPosition(at + size - Capacity, ReasonDraw);
            BbAndroidPerf::Add(BbAndroidPerf::pipe_waits[BbAndroidPerf::PipeSpace],
                               BbAndroidPerf::Clock::now() - started);
            return;
        }
#endif
        while (at + size - consumed.load(std::memory_order_acquire) > Capacity) {
            BbCpu::Pause();
        }
    }

    void Run(std::stop_token stop, [[maybe_unused]] bool prefer_fast_cores) {
        Common::SetCurrentThreadName("bb:DrawRec");
#ifdef __ANDROID__
        BbAdpf::RegisterWorker(BbAdpf::DrawRecorder);
#endif
#ifdef __ANDROID__
        if (prefer_fast_cores) {
            BbThreads::ApplyAndroidRecordingAffinity("DrawRec");
        }
#endif
        // The renderer's bottleneck: a core of its own and the GPU threads' priority (BB_CORE_OWNERS bit 2).
        if (BbThreads::CoreOwners() & BbThreads::kDrawThread) {
            BbThreads::MakeImportant();
            BbThreads::ReserveCoreForCurrentThread(BbThreads::kDrawThread);
        }
        on_stage_b = true;
        stage_b_tid.store(static_cast<u32>(gettid()), std::memory_order_release);
        BbStats::pipe_stage_b.store(static_cast<u32>(gettid()), std::memory_order_relaxed);
        u64 at = 0;
        while (true) {
            // Packets follow each other within microseconds while a frame is decoded: spin,
            // and sleep only after a longer pause (between frames).
            u64 available = published.load(std::memory_order_acquire);
            if (available == at) {
                // With few hardware threads (Steam Deck: 8) a long spin takes time from the
                // game's own threads. BB_PIPE_SPIN_US overrides.
                static const auto spin_time = std::chrono::microseconds([] {
                    if (const char* env = std::getenv("BB_PIPE_SPIN_US")) {
                        return std::max(0, std::atoi(env));
                    }
                    return BbThreads::Available() >= 12 ? 200 : 50;
                }());
                const auto spin_until = std::chrono::steady_clock::now() + spin_time;
                for (u32 spins = 1; available == at; ++spins) {
                    if (stop.stop_requested()) {
                        return;
                    }
                    BbCpu::Pause();
                    if (!(spins & 255) && std::chrono::steady_clock::now() >= spin_until) {
                        const u32 seen = wake.load(std::memory_order_seq_cst);
                        sleeping.store(true, std::memory_order_seq_cst);
                        if (published.load(std::memory_order_seq_cst) == at &&
                            !stop.stop_requested()) {
                            wake.wait(seen, std::memory_order_seq_cst);
                        }
                        sleeping.store(false, std::memory_order_relaxed);
                    }
                    available = published.load(std::memory_order_acquire);
                }
            }
            const auto* header = reinterpret_cast<const Header*>(ring.get() + at % Capacity);
            if (header->size == 0) {
                at += Capacity - at % Capacity;
                PublishConsumed(at);
                continue;
            }
            const u64 start = BbCpu::Cycles();
            const bool check = BbStats::PipeCheckEnabled();
            if (check) {
                BbStats::pipe_owner.store(static_cast<u32>(gettid()), std::memory_order_release);
            }
            handler(context, reinterpret_cast<const u8*>(header + 1), header->payload);
            if (check) {
                BbStats::pipe_owner.store(0, std::memory_order_release);
            }
            busy_cycles.fetch_add(BbCpu::Cycles() - start, std::memory_order_relaxed);
            at += header->size;
            // bbport: guest copies this thread queued (BbCopy batches are per thread) must reach the copy pool
            // before stage A can see the ring empty: A drains, then submits or signals the guest, and waits only
            // for its own batch and the pool. Unpublished, the GPU read staging memory not yet written (missing
            // geometry and noise textures in DriveClub). Published when the ring runs dry, batched otherwise.
            if (published.load(std::memory_order_acquire) == at) {
                BbCopy::FlushBatch();
            }
            PublishConsumed(at);
        }
    }

    static inline thread_local bool on_stage_b = false;
    Handler handler;
    void* context;
    std::unique_ptr<u8[]> ring;
    u64 head = 0; ///< stage A's write position
    u32 pending_size = 0;
    alignas(64) std::atomic<u64> published{0};
    alignas(64) std::atomic<u64> consumed{0};
    alignas(64) std::atomic<u32> wake{0};
    std::atomic<bool> sleeping{false};
    std::atomic<u32> stage_b_tid{0};
#ifdef __ANDROID__
    alignas(64) std::atomic<u64> wait_position{};
    static_assert(std::atomic<u32>::is_always_lock_free && sizeof(std::atomic<u32>) == sizeof(u32));
    std::atomic<u32> progress_epoch{};
#endif
    std::jthread thread;
};

} // namespace Vulkan
