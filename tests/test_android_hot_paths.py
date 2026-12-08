#!/usr/bin/env python3
"""Check graphics push templates, PM4 dirty ranges and coherent readback tickets."""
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
    liverpool = (RENDER.parent / "amdgpu/liverpool.cpp").read_text()
    buffer_cache = (RENDER.parent / "buffer_cache/buffer_cache.cpp").read_text()
    code = '''
#define VULKAN_HPP_NO_CONSTRUCTORS
#include "video_core/renderer_vulkan/graphics_push_template.h"
#include <cassert>
#include <cstdint>
using u32=uint32_t; using u64=uint64_t; using VAddr=u64;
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
void TestRegisterUpdate() {
    struct { std::array<u32, 64> reg_array{}; } regs;
    struct Dirty {
        u32 first{}, count{}, writes{};
        void Mark(u32 word, u32 words) { first = word; count = words; ++writes; }
    } state;
    Dirty* dirty = &state;
    std::array<u32, 16> data{};
    const u32* payload = data.data();
''' + function(liverpool, "const auto write_registers =") + ''';
    write_registers(5, 1);
    assert(state.writes == 0);
    data[0] = 21;
    write_registers(31, 2);
    assert(state.writes == 1 && state.first == 31 && state.count == 2);
    assert(regs.reg_array[31] == 21);
    write_registers(31, 2);
    assert(state.writes == 1);
    data[8] = 32;
    write_registers(0, 9);
    assert(regs.reg_array[8] == 32 && state.writes == 2);
}

void TestTemplate() {
    using Plan = Vulkan::GraphicsPushTemplatePlan;
    std::array bindings{
        vk::DescriptorSetLayoutBinding{.binding = 5, .descriptorType = vk::DescriptorType::eStorageBuffer,
                                       .descriptorCount = 1},
        vk::DescriptorSetLayoutBinding{.binding = 6, .descriptorType = vk::DescriptorType::eSampledImage,
                                       .descriptorCount = 1},
        vk::DescriptorSetLayoutBinding{.binding = 7, .descriptorType = vk::DescriptorType::eSampler,
                                       .descriptorCount = 1},
    };
    std::array<Plan::Entry, Plan::MaxDescriptors> entries;
    const size_t count = Plan::Build(bindings, entries);
    assert(count == bindings.size());
    assert(entries[0].dstBinding == 5 && entries[0].offset == 0);
    assert(entries[1].dstBinding == 6 && entries[1].offset == sizeof(Plan::Slot));
    assert(entries[2].dstBinding == 7 && entries[2].offset == 2 * sizeof(Plan::Slot));
    Plan plan{.count = count, .first_binding = bindings.front().binding};
    for (size_t i = 0; i < count; ++i) plan.types[i] = bindings[i].descriptorType;

    const vk::DescriptorBufferInfo buffer{
        .buffer = vk::Buffer{reinterpret_cast<VkBuffer>(1)}, .offset = 128, .range = 64};
    const vk::DescriptorImageInfo image{
        .imageView = vk::ImageView{reinterpret_cast<VkImageView>(2)},
        .imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal};
    const vk::DescriptorImageInfo sampler{
        .sampler = vk::Sampler{reinterpret_cast<VkSampler>(3)}};
    std::array writes{
        vk::WriteDescriptorSet{.dstBinding=5, .descriptorCount=1,
            .descriptorType=vk::DescriptorType::eStorageBuffer, .pBufferInfo=&buffer},
        vk::WriteDescriptorSet{.dstBinding=6, .descriptorCount=1,
            .descriptorType=vk::DescriptorType::eSampledImage, .pImageInfo=&image},
        vk::WriteDescriptorSet{.dstBinding=7, .descriptorCount=1,
            .descriptorType=vk::DescriptorType::eSampler, .pImageInfo=&sampler},
    };
    Plan::Payload payload;
    assert(plan.Pack(writes, payload));
    assert(std::memcmp(payload[0].bytes, &buffer, sizeof(buffer)) == 0);
    assert(std::memcmp(payload[1].bytes, &image, sizeof(image)) == 0);
    assert(std::memcmp(payload[2].bytes, &sampler, sizeof(sampler)) == 0);
    assert(!plan.Pack(std::span{writes}.first(2), payload));
    writes[0].descriptorCount = 2;
    assert(!plan.Pack(writes, payload));
    bindings[0].descriptorCount = 2;
    assert(Plan::Build(bindings, entries) == 0);
}

int main() {
    TestTemplate();
    TestRegisterUpdate();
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
                        "-Werror", "-Wno-missing-field-initializers", "-I", str(ROOT / "gpu/shadps4"),
                        "-I", str(args.vulkan_headers.resolve()),
                        str(source), "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True)
    print("Android push templates, register deltas and submitted readback checks passed.")


if __name__ == "__main__":
    main()
