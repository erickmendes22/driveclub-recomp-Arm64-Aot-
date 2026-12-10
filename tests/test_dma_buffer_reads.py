#!/usr/bin/env python3
"""Run production BufferCache DMA preparation/recording with an access recorder.

Checks upload-before-query, shader-stage propagation and exact resident coverage
across 4-GiB arena pages, including aliases and a range too large for u32. The
Runtime implementation's hazard semantics are tested by test_buffer_aliasing.py.
"""
from pathlib import Path
import argparse
import os
import subprocess
import tempfile

from test_stencil_plane import function


def main():
    root = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX", "c++"))
    args = parser.parse_args()
    source = (root / "gpu/shadps4/video_core/buffer_cache/buffer_cache.cpp").read_text()
    header = (root / "gpu/shadps4/video_core/buffer_cache/buffer_cache.h").read_text()
    harness = r'''
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <vector>
using u32 = std::uint32_t; using u64 = std::uint64_t; using VAddr = u64;
#define ASSERT(condition) assert(condition)
namespace vk {
enum class PipelineStageFlags2 { Compute, Graphics };
enum class AccessFlagBits2 { eShaderRead };
}
namespace VideoCore {
struct Buffer { u64 cpu_addr, size; };
struct Event {
    enum Kind { Upload, Query, Read } kind;
    const Buffer* buffer;
    u64 address, bytes;
    vk::PipelineStageFlags2 stage{};
};
struct Runtime {
    std::vector<Event> events;
    bool conflict = true;
    bool IsBufferAccessed(const Buffer* buffer, u64 offset, u64 size) {
        assert(!events.empty() && events.back().kind == Event::Upload);
        assert(events.back().buffer == buffer && events.back().address == buffer->cpu_addr + offset);
        assert(events.back().bytes == size);
        events.push_back({Event::Query, buffer, buffer->cpu_addr + offset, size});
        return conflict;
    }
    void AccessBuffer(const Buffer* buffer, u64 offset, u64 size,
                      vk::PipelineStageFlags2 stage, vk::AccessFlagBits2 access) {
        assert(access == vk::AccessFlagBits2::eShaderRead);
        events.push_back({Event::Read, buffer, buffer->cpu_addr + offset, size, stage});
    }
};
class BufferCache {
public:
    struct Range { u64 start, end; };
    u32 arena_page_bits = 32, block_shift = 16;
    std::vector<Range> resident_ranges;
    std::array<const Buffer*, 8> address_space{};
    Runtime runtime;
    bool SynchronizeMemory(const Buffer* buffer, VAddr address, u32 size,
                           bool written, bool formatted) {
        assert(size != 0 && !written && !formatted);
        assert(address >= buffer->cpu_addr && address - buffer->cpu_addr <= buffer->size);
        assert(size <= buffer->size - (address - buffer->cpu_addr));
        runtime.events.push_back({Event::Upload, buffer, address, size});
        return false;
    }
    bool SynchronizeDmaBuffers();
    void RecordDmaReads(vk::PipelineStageFlags2 stage);
    template <typename Visit>
    PRODUCTION_ITERATOR
};
PRODUCTION_PREPARE
PRODUCTION_RECORD
}

int main() {
    using namespace VideoCore;
    constexpr u64 Page = 1ull << 32, Block = 1ull << 16;
    Buffer first{0, Page}, second{Page, Page}, merged{0, Page * 2};
    BufferCache cache;
    cache.address_space[0] = &first;
    cache.address_space[1] = &second;
    assert(!cache.SynchronizeDmaBuffers());
    cache.RecordDmaReads(vk::PipelineStageFlags2::Compute);
    assert(cache.runtime.events.empty());

    // One exact 4-GiB resident range must not truncate to a zero-sized u32.
    cache.resident_ranges = {{0, Page / Block}};
    assert(cache.SynchronizeDmaBuffers());
    auto& events = cache.runtime.events;
    assert(events.size() == 4);
    assert(events[0].bytes == Page - Block && events[2].bytes == Block);
    assert(events[2].address == Page - Block);
    events.clear();
    cache.RecordDmaReads(vk::PipelineStageFlags2::Compute);
    assert(events.size() == 2);
    assert(events[0].kind == Event::Read && events[0].stage == vk::PipelineStageFlags2::Compute);
    assert(events[0].bytes + events[1].bytes == Page);

    // Cross-page spans choose the arena for each half and preserve offsets.
    events.clear();
    cache.resident_ranges = {{Page / Block - 2, Page / Block + 3}};
    cache.runtime.conflict = false;
    assert(!cache.SynchronizeDmaBuffers());
    assert(events.size() == 4);
    assert(events[0].buffer == &first && events[0].address == Page - 2 * Block);
    assert(events[0].bytes == 2 * Block);
    assert(events[2].buffer == &second && events[2].address == Page);
    assert(events[2].bytes == 3 * Block);
    events.clear();
    cache.RecordDmaReads(vk::PipelineStageFlags2::Graphics);
    assert(events.size() == 2 && events[1].stage == vk::PipelineStageFlags2::Graphics);
    assert(events[0].bytes + events[1].bytes == 5 * Block);

    // After migration both page entries name the merged alias. The second
    // piece must retain its nonzero offset in that alias, not restart at zero.
    cache.address_space[0] = cache.address_space[1] = &merged;
    events.clear();
    cache.runtime.conflict = true;
    assert(cache.SynchronizeDmaBuffers());
    assert(events.size() == 4 && events[2].buffer == &merged && events[2].address == Page);
    events.clear();
    cache.RecordDmaReads(vk::PipelineStageFlags2::Compute);
    assert(events.size() == 2 && events[1].buffer == &merged && events[1].address == Page);
    assert(events[0].bytes + events[1].bytes == 5 * Block);

    // Disjoint ranges remain disjoint. No read is invented over the gap.
    cache.resident_ranges = {{1, 3}, {10, 11}};
    events.clear();
    cache.RecordDmaReads(vk::PipelineStageFlags2::Compute);
    assert(events.size() == 2 && events[0].address == Block && events[0].bytes == 2 * Block);
    assert(events[1].address == 10 * Block && events[1].bytes == Block);
    std::puts("DMA buffer reads: production prepare/record, page split, u32 bounds and migrated aliases PASS");
}
'''
    harness = harness.replace("PRODUCTION_ITERATOR", function(header, "void ForEachDmaReadRange("))
    harness = harness.replace("PRODUCTION_PREPARE", function(source, "bool BufferCache::SynchronizeDmaBuffers("))
    harness = harness.replace("PRODUCTION_RECORD", function(source, "void BufferCache::RecordDmaReads("))
    with tempfile.TemporaryDirectory(prefix="driveclub-dma-reads-") as temporary:
        tmp = Path(temporary)
        cpp, binary = tmp / "dma.cpp", tmp / "dma"
        cpp.write_text(harness)
        subprocess.run([args.cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
                        str(cpp), "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
