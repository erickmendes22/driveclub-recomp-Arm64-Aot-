#!/usr/bin/env python3
"""Check descriptor deltas and coherent readback tickets using the production logic."""
from pathlib import Path
import argparse
import os
import subprocess
import tempfile

from test_stencil_plane import function

ROOT = Path(__file__).resolve().parents[1]
RENDER = ROOT / "gpu/shadps4/video_core/renderer_vulkan"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--vulkan-headers", required=True, type=Path)
    args = parser.parse_args()
    header = (RENDER / "vk_scheduler.h").read_text()
    pipeline = (RENDER / "vk_pipeline_common.cpp").read_text()
    buffer_cache = (RENDER.parent / "buffer_cache/buffer_cache.cpp").read_text()
    code = '''
#define VULKAN_HPP_NO_CONSTRUCTORS
#include <vulkan/vulkan.hpp>
#include <array>
#include <atomic>
#include <cassert>
#include <vector>
using u32=uint32_t; using u64=uint64_t; using VAddr=u64;
namespace BbAndroidPerf { std::atomic<u64> descriptor_writes_reused{}; }
struct Pipeline { using DescriptorWrites=std::vector<vk::WriteDescriptorSet>; };
''' + function(header, "struct GraphicsResourceMemo") + ";\n" + function(
        pipeline, "void ReuseDescriptorWrites") + '''
constexpr u64 READBACK_WINDOW_SIZE = 65536;
struct BufferCache {
    bool early_readback{true}, early_binding_guard{true};
    struct SubmittedReadback { VAddr window, arena_base; u64 generation, tick; };
    std::array<SubmittedReadback, 4096> submitted_readbacks{};
    struct Scheduler { u64 tick{19}; u64 CurrentTick() const { return tick; } } scheduler;
    struct Memory { u64 generation{8}; u64 GpuWriteSeq(VAddr, u64) const { return generation; } };
    Memory memory;
    Memory* memory_tracker{&memory};
    u64 SubmittedReadbackTick(VAddr, VAddr, u64) const;
};
bool PrioritizeReadback() { return true; }
''' + function(buffer_cache, "u64 BufferCache::SubmittedReadbackTick") + '''
int main() {
    GraphicsResourceMemo memo;
    const vk::DescriptorBufferInfo buffer{
        .buffer = vk::Buffer{reinterpret_cast<VkBuffer>(1)}, .offset = 0, .range = 64};
    auto changed = buffer;
    changed.offset = 128;
    const vk::DescriptorImageInfo image{
        .imageView = vk::ImageView{reinterpret_cast<VkImageView>(2)},
        .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal};
    const Pipeline::DescriptorWrites original{
        {.dstBinding=0, .descriptorCount=1, .descriptorType=vk::DescriptorType::eStorageBuffer,
         .pBufferInfo=&buffer},
        {.dstBinding=1, .descriptorCount=1, .descriptorType=vk::DescriptorType::eSampledImage,
         .pImageInfo=&image},
    };
    auto writes = original;
    ReuseDescriptorWrites(memo, writes);
    assert(writes.size() == 2);
    writes = original;
    ReuseDescriptorWrites(memo, writes);
    assert(writes.empty());
    writes = original;
    writes.front().pBufferInfo = &changed;
    ReuseDescriptorWrites(memo, writes);
    assert(writes.size() == 1 && writes.front().pBufferInfo == &changed);
    writes = original;
    writes.back().descriptorCount = 2;
    ReuseDescriptorWrites(memo, writes);
    assert(writes.size() == 2 && memo.count == 0);
    writes = original;
    ReuseDescriptorWrites(memo, writes);
    assert(writes.size() == 2);

    BufferCache cache;
    constexpr u64 window = READBACK_WINDOW_SIZE;
    cache.submitted_readbacks[1] = {window, 0, 8, 18};
    assert(cache.SubmittedReadbackTick(window, 0, window) == 18);
    assert(cache.SubmittedReadbackTick(window, 65536, window) == 0);
    assert(cache.SubmittedReadbackTick(window + 1, 0, window) == 0);
    assert(cache.SubmittedReadbackTick(window, 0, window/2) == 0);
    assert(cache.SubmittedReadbackTick(window + 4096 * window, 0, window) == 0);
    cache.scheduler.tick = 18;
    assert(cache.SubmittedReadbackTick(window, 0, window) == 0);
    cache.scheduler.tick = 20;
    cache.memory.generation++;
    assert(cache.SubmittedReadbackTick(window, 0, window) == 0);
}
'''
    with tempfile.TemporaryDirectory(prefix="driveclub-hot-paths-") as directory:
        source = Path(directory) / "test.cpp"
        binary = Path(directory) / "test"
        source.write_text(code)
        subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", "-Wall", "-Wextra",
                        "-Werror", "-Wno-missing-field-initializers", "-I", str(args.vulkan_headers.resolve()),
                        str(source), "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True)
    print("Android descriptor deltas and submitted readback generation checks passed.")


if __name__ == "__main__":
    main()
