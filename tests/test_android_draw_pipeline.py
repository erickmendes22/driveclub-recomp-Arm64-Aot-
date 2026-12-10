#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Exercise the production draw handoff and stream-watch retirement against fakes."""
import os
from pathlib import Path
import subprocess
import tempfile

from test_texel_buffer_stream import function

ROOT = Path(__file__).resolve().parents[1]
VIDEO = ROOT / "gpu/shadps4/video_core"

COMMON = r'''
#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <linux/futex.h>
#include <mutex>
#include <optional>
#include <thread>
#include <sys/syscall.h>
#include <unistd.h>
#include <vector>
#include "bbport_android_perf.h"
using u8 = uint8_t;
using u32 = uint32_t;
using u64 = uint64_t;
'''

PIPE = r'''
#define ASSERT(value) assert(value)
namespace BbCopy { void FlushBatch() {} }
namespace BbThreads {
bool CoreOwners() { return false; }
constexpr int kDrawThread = 1;
void MakeImportant() {}
void ReserveCoreForCurrentThread(int) {}
unsigned Available() { return 8; }
}
namespace Common { void SetCurrentThreadName(const char*) {} }
namespace BbCpu {
void Pause() { std::atomic_signal_fence(std::memory_order_seq_cst); }
u64 Cycles() { return std::chrono::steady_clock::now().time_since_epoch().count(); }
}
namespace BbStats {
std::atomic<u32> pipe_stage_b{}, pipe_owner{};
bool PipeCheckEnabled() { return false; }
}
PRODUCTION_PIPE

struct Work {
    u32 next = 0;
    bool delay = false;
    static void Run(void* context, const u8* packet, u32 size) {
        auto& self = *static_cast<Work*>(context);
        assert(Vulkan::DrawPipe::OnStageB());
        assert(size >= sizeof(u32));
        u32 number{};
        std::memcpy(&number, packet, sizeof(number));
        assert(number == self.next++);
        assert(packet[size - 1] == u8(number ^ 0xa5));
        if (self.delay && (number % 100 != 0)) {
            std::this_thread::sleep_for(std::chrono::microseconds(60));
        }
    }
};

static double CpuMs() {
    timespec now{};
    assert(clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now) == 0);
    return 1e3 * now.tv_sec + 1e-6 * now.tv_nsec;
}

static void Enqueue(Vulkan::DrawPipe& pipe, u32 number, u32 size) {
    auto* packet = pipe.Begin(size);
    std::memcpy(packet, &number, sizeof(number));
    packet[size - 1] = u8(number ^ 0xa5);
    pipe.Commit(size);
}

int main() {
    BbAndroidPerf::enabled = true;
    Work state;
    Vulkan::DrawPipe pipe(&Work::Run, &state);
    // More than four complete turns of the ring, with varied packet sizes.
    constexpr u32 wrap_packets = 110000;
    for (u32 i = 0; i < wrap_packets; ++i) {
        Enqueue(pipe, i, 120 + (i % 3000));
        if (i % 977 == 0) {
            pipe.WaitFor(pipe.Head());
            assert(pipe.Reached(pipe.Head()));
        }
    }
    pipe.Drain();
    assert(state.next == wrap_packets && pipe.Idle());
    // The consumer can meet the second position while the producer is
    // finishing its first wait. Repeatedly re-arm the handoff in both orders.
    constexpr u32 handoffs = 12000;
    for (u32 i = wrap_packets; i < wrap_packets + handoffs; i += 2) {
        Enqueue(pipe, i, 128);
        const u64 first = pipe.Head();
        Enqueue(pipe, i + 1, 256);
        pipe.WaitFor(first, BbAndroidPerf::MemoryWait::ConstDump);
        assert(pipe.Reached(first));
        pipe.WaitFor(pipe.Head(), BbAndroidPerf::MemoryWait::Compute);
        assert(state.next == i + 2);
    }
    state.delay = true;
    const auto wall = std::chrono::steady_clock::now();
    const double begin = CpuMs();
    for (u32 i = wrap_packets + handoffs; i < wrap_packets + handoffs + 2000; ++i) {
        Enqueue(pipe, i, 1024);
        if (i % 2) {
            pipe.Drain(pipe.ReasonConstRam);
        } else {
            pipe.WaitFor(pipe.Head());
        }
        assert(state.next == i + 1);
    }
    std::printf("producer CPU %.2f ms, wall %.2f ms, park scopes %llu\n",
                CpuMs() - begin,
                std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - wall).count(),
                static_cast<unsigned long long>(
                    BbAndroidPerf::phases[BbAndroidPerf::DrawPipePark].samples.load()));
}
'''

STREAM = r'''
#define ASSERT_MSG(value, ...) assert(value)
constexpr u64 operator ""_MB(unsigned long long megabytes) { return megabytes << 20; }
enum class MemoryType { Stream };
struct Scheduler {
    u64 completed = 1, submitted = 3;
    std::vector<u64> waits;
    Scheduler* GetWorkSemaphore() { return this; }
    bool IsFree(u64 tick) const { return tick <= completed; }
    void Wait(u64 tick, u32 site) {
        assert(site == 9);
        waits.push_back(tick);
        completed = tick;
    }
};
struct Buffer {};
struct StreamBuffer : Buffer {
    struct Watch { u64 tick, upper_bound; };
    Scheduler& scheduler;
    std::optional<size_t> invalidation_mark{3};
    std::vector<Watch> previous_watches{{1, 8}, {2, 16}, {3, 24}};
    size_t wait_cursor = 0;
    u64 wait_bound = 0;
    std::array<u8, 64> memory{};
    std::vector<u8> mapped_data{0};
    bool busy = false;
    bool committed = false;
    explicit StreamBuffer(Scheduler& s) : scheduler(s) {}
    StreamBuffer(int, Scheduler& s, MemoryType, u64) : scheduler(s) {}
    std::pair<u8*, u64> Map(u64 size, u64 alignment, bool allow_wait = true) {
        assert(alignment == 4);
        if (busy && !allow_wait) return {nullptr, 0};
        if (busy) scheduler.Wait(99, 9);
        assert(size < memory.size() - 12);
        return {memory.data() + 12, 12};
    }
    void Commit() { committed = true; }
    bool WaitPendingOperations(u64 requested_upper_bound, bool allow_wait);
};
struct BufferCache {
    struct StreamMapping { StreamBuffer* buffer; u8* data; u64 offset; };
    int instance = 0;
    Scheduler scheduler;
    StreamBuffer stream_buffer{scheduler};
    std::array<std::unique_ptr<StreamBuffer>, 2> spill_buffers;
    size_t unavailable_spills = 0;
    StreamMapping MapStream(u64 size, u64 alignment);
    std::pair<const Buffer*, u64> CopyToStream(const void* source, u64 size, u64 alignment);
    bool IsHostWrittenBuffer(const Buffer* b) const noexcept;
};
PRODUCTION_STREAM
int main() {
    {
        Scheduler scheduler;
        StreamBuffer stream{scheduler};
        assert(stream.WaitPendingOperations(8, true));
        assert(scheduler.waits.empty() && stream.wait_cursor == 1);
        assert(!stream.WaitPendingOperations(24, false) && stream.wait_cursor == 1);
        assert(stream.WaitPendingOperations(24, true));
        assert(scheduler.waits == std::vector<u64>{3} && stream.wait_cursor == 3);
        assert(stream.WaitPendingOperations(88, true) && scheduler.waits.size() == 1);
    }
    {
        Scheduler scheduler;
        StreamBuffer stream{scheduler};
        assert(stream.WaitPendingOperations(88, true));
        assert(scheduler.waits == std::vector<u64>{3});
        assert(stream.wait_bound == 24 && stream.wait_cursor == 3);
    }
    {
        BufferCache cache;
        cache.stream_buffer.busy = true;
        const u32 payload = 0xf00d1234;
        const auto [buffer, offset] = cache.CopyToStream(&payload, sizeof(payload), 4);
        assert(cache.IsHostWrittenBuffer(buffer));
        assert(buffer == cache.spill_buffers[0].get() && offset == 12);
        assert(cache.spill_buffers[0]->committed && cache.scheduler.waits.empty());
        assert(std::memcmp(cache.spill_buffers[0]->memory.data() + offset, &payload, sizeof(payload)) == 0);
        cache.spill_buffers[0]->busy = true;
        assert(cache.MapStream(sizeof(payload), 4).buffer == cache.spill_buffers[1].get());
        cache.spill_buffers[1]->busy = true;
        assert(cache.MapStream(sizeof(payload), 4).buffer == &cache.stream_buffer);
        assert(cache.scheduler.waits == std::vector<u64>{99});
        assert(BbAndroidPerf::stream_spills.load() == 2);
    }
    std::puts("Stream watch coalescing, second buffer, binding data and bounded fallback passed");
}
'''

WRITES = r'''
using VAddr = uintptr_t;
struct DrawPipe {
    u64 head = 0;
    u64 tail = 0;
    u64 Head() const { return head; }
    bool Reached(u64 position) const { return position <= tail; }
};
struct Rasterizer {
    struct PendingWrite { VAddr begin, end; u64 position; };
    static constexpr u64 UnresolvedWrite = ~u64{0};
    DrawPipe* draw_pipe;
    std::vector<PendingWrite> pending_writes{};
    VAddr pending_min = ~VAddr{0}, pending_max = 0;
    u32 pending_checks = 0;
    void NotePendingGpuWrite(VAddr, u64);
    void TrackPendingGpuWrite(VAddr, u64, u64);
    void ResolvePendingWrites();
    bool PendingWriteOverlaps(VAddr, u64);
    u64 LatestDrawWrite(VAddr, u64) const;
};
PRODUCTION_WRITES
int main() {
    DrawPipe pipe{.head = 64};
    Rasterizer rasterizer{&pipe};
    rasterizer.NotePendingGpuWrite(0x1000, 8);
    assert(rasterizer.LatestDrawWrite(0x1000, 4) == 64);

    // An unrelated packet must neither resolve the label a second time nor
    // advance its position through an adjacent or partly overlapping write.
    pipe.head = 128;
    rasterizer.NotePendingGpuWrite(0x1008, 4);
    pipe.head = 192;
    rasterizer.ResolvePendingWrites();
    assert(rasterizer.LatestDrawWrite(0x1000, 4) == 64);
    assert(rasterizer.LatestDrawWrite(0x1008, 4) == 128);

    rasterizer.TrackPendingGpuWrite(0x1004, 8, Rasterizer::UnresolvedWrite);
    assert(rasterizer.PendingWriteOverlaps(0x1004, 4));
    rasterizer.ResolvePendingWrites();
    assert(rasterizer.LatestDrawWrite(0x1000, 4) == 64);
    assert(rasterizer.LatestDrawWrite(0x1004, 4) == 192);

    pipe.tail = 64;
    assert(!rasterizer.PendingWriteOverlaps(0x1000, 4));
    assert(rasterizer.PendingWriteOverlaps(0x1004, 4));
    pipe.head = 256;
    rasterizer.NotePendingGpuWrite(0x1000, 8);
    assert(rasterizer.LatestDrawWrite(0x1000, 8) == 256);
    assert(rasterizer.LatestDrawWrite(0x1008, 4) == 192);
    std::puts("Ordered PM4 writes and overlapping draw ranges retain their producer positions");
}
'''


def main():
    header = (VIDEO / "renderer_vulkan/vk_draw_pipe.h").read_text()
    cache = (VIDEO / "buffer_cache/buffer_cache.cpp").read_text()
    stream = (VIDEO / "buffer_cache/buffer.cpp").read_text()
    rasterizer = (VIDEO / "renderer_vulkan/vk_rasterizer.cpp").read_text()
    parts = [
        function(stream, "bool StreamBuffer::WaitPendingOperations("),
        function(cache, "BufferCache::StreamMapping BufferCache::MapStream("),
        function(cache, "std::pair<const Buffer*, u64> BufferCache::CopyToStream("),
        function(cache, "bool BufferCache::IsHostWrittenBuffer("),
    ]
    writes = [
        function(rasterizer, "void Rasterizer::NotePendingGpuWrite("),
        function(rasterizer, "void Rasterizer::TrackPendingGpuWrite("),
        function(rasterizer, "void Rasterizer::ResolvePendingWrites("),
        function(rasterizer, "bool Rasterizer::PendingWriteOverlaps("),
        function(rasterizer, "u64 Rasterizer::LatestDrawWrite("),
    ]
    with tempfile.TemporaryDirectory() as directory:
        tmp = Path(directory)
        sources = [
            ("pipe", PIPE.replace("PRODUCTION_PIPE", header[header.index("namespace Vulkan {"):])),
            ("stream", STREAM.replace("PRODUCTION_STREAM", "\n".join(parts))),
            ("writes", WRITES.replace("PRODUCTION_WRITES", "\n".join(writes))),
        ]
        for name, source in sources:
            cpp, executable = tmp / f"{name}.cpp", tmp / name
            cpp.write_text(COMMON + source)
            subprocess.run([os.environ.get("CXX", "c++"), "-std=c++23", "-D__ANDROID__", "-O2",
                            "-Wall", "-Wextra", "-Werror", "-pthread", "-I", str(ROOT / "gpu/shim"),
                            str(cpp), "-o", str(executable)], check=True)
            if name == "pipe":
                for park in ("0", "1"):
                    print(f"Draw pipe with parking {park}", flush=True)
                    subprocess.run([str(executable)], check=True, timeout=15,
                                   env={**os.environ, "BB_ANDROID_PIPE_PARK": park})
            else:
                subprocess.run([str(executable)], check=True, timeout=5,
                               env={**os.environ, "BB_ANDROID_STREAM_SPILL": "1"})


if __name__ == "__main__":
    main()
