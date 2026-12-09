#!/usr/bin/env python3
"""Exercise the production ordered guest-memory wait selection without Vulkan."""
import os
from pathlib import Path
import subprocess
import tempfile
from test_texel_buffer_stream import function

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.cpp"

STUB = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <vector>
#include "bbport_android_perf.h"
#include "common/ordered_guest_reads.h"
struct DrawPipe {
    u64 tail{};
    std::vector<u64> waits;
    u64 ConsumedPosition() const { return tail; }
    void WaitFor(u64 position, BbAndroidPerf::MemoryWait) {
        if (position > tail) {
            waits.push_back(position);
            tail = position;
        }
    }
};
struct Rasterizer {
    struct PendingWrite { VAddr begin, end; u64 position; };
    DrawPipe* draw_pipe{};
    std::vector<PendingWrite> ordered_guest_writes{};
    VAddr ordered_guest_min = ~VAddr{0}, ordered_guest_max = 0;
    u64 last_memory_task{}, last_unknown_memory_task{};
    BbAndroidPerf::MemoryWait current_guest_read_source{};
    bool address_order{true};
    bool stage_a{true};
    bool AddressOrder() const { return address_order; }
    bool OnStageA() const { return stage_a; }
    void WaitQueuedMemoryWrites(BbAndroidPerf::MemoryWait source) {
        draw_pipe->WaitFor(last_memory_task, source);
    }
    void WaitGuestRanges(std::span<const Common::OrderedGuestReads::Range>, BbAndroidPerf::MemoryWait);
    Common::OrderedGuestReads OrderGuestReads(BbAndroidPerf::MemoryWait);
};
'''

TEST = r'''
int main() {
    DrawPipe pipe{};
    pipe.tail = 64;
    Rasterizer rasterizer{};
    rasterizer.draw_pipe = &pipe;
    rasterizer.ordered_guest_writes = {{0x1000, 0x1010, 128}, {0x1008, 0x1018, 192},
                                       {0x2000, 0x2010, 256}};
    rasterizer.ordered_guest_min = 0x1000;
    rasterizer.ordered_guest_max = 0x2010;
    rasterizer.last_memory_task = 256;
    rasterizer.last_unknown_memory_task = 96;
    using Order = Common::OrderedGuestReads;
    const auto before = [](VAddr address, u64 size) {
        Order::Before(reinterpret_cast<const void*>(address), size);
    };
    {
        const auto order = rasterizer.OrderGuestReads(BbAndroidPerf::MemoryWait::Graphics);
        assert(Order::Active() && pipe.waits == std::vector<u64>{96});
        before(0x3000, 4);
        before(0x1008, 0);
        before(0x1018, 1);
        assert(pipe.waits.size() == 1);
        const Order::Range ranges[]{{0x1001, 4}, {0x1800, 32}, {0x1009, 4}};
        Order::BeforeRanges(ranges);
        assert((pipe.waits == std::vector<u64>{96, 192}));
        before(0x1001, 4);
        assert(pipe.waits.size() == 2);
        const Order::Range later[]{{0x1001, 4}, {0x1fff, 1}, {0x2000, 4}};
        Order::BeforeRanges(later);
        assert((pipe.waits == std::vector<u64>{96, 192, 256}));
        const auto no_wait = rasterizer.OrderGuestReads(BbAndroidPerf::MemoryWait::Graphics);
        // A nested empty scope leaves the caller's hook intact.
        assert(Order::Active());
    }
    assert(!Order::Active());
    rasterizer.last_memory_task = 320; // no pending known range (zero-byte producer)
    {
        const auto order = rasterizer.OrderGuestReads(BbAndroidPerf::MemoryWait::Graphics);
        assert(!Order::Active());
    }
    rasterizer.last_unknown_memory_task = 320;
    {
        const auto order = rasterizer.OrderGuestReads(BbAndroidPerf::MemoryWait::Graphics);
        assert(!Order::Active());
    }
    assert(pipe.waits.back() == 320);
    rasterizer.last_memory_task = 384;
    rasterizer.address_order = false;
    {
        const auto order = rasterizer.OrderGuestReads(BbAndroidPerf::MemoryWait::Graphics);
        assert(!Order::Active());
    }
    assert(pipe.waits.back() == 384);
    std::puts("PASS: latest overlapping producer, unknown ordering, empty ranges and conservative fallback");
}
'''

def main():
    source = SOURCE.read_text()
    code = STUB + "\n" + "\n".join([
        function(source, "void Rasterizer::WaitGuestRanges("),
        function(source, "Common::OrderedGuestReads Rasterizer::OrderGuestReads("),
    ]) + TEST
    with tempfile.TemporaryDirectory(prefix="driveclub-order-") as directory:
        cpp = Path(directory) / "test.cpp"
        exe = Path(directory) / "test"
        cpp.write_text(code)
        subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", "-D__ANDROID__", "-O2",
                        "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "gpu/shim"), "-I", str(ROOT / "gpu/shadps4"),
                        str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)

if __name__ == "__main__":
    main()
