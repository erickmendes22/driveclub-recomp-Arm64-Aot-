#!/usr/bin/env python3
"""Check graphics descriptor recording, PM4 dirty ranges and coherent readback tickets."""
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
    pipeline = (RENDER / "vk_pipeline_common.cpp").read_text()
    graphics = (RENDER / "vk_graphics_pipeline.cpp").read_text()
    assert "pushDescriptorSetWithTemplate" not in pipeline
    assert "createDescriptorUpdateTemplate" not in graphics
    assert "cmdbuf.pushDescriptorSetKHR" in pipeline
    code = '''
#define VULKAN_HPP_NO_CONSTRUCTORS
#include <array>
#include <cstring>
#include <vulkan/vulkan.hpp>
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

int main() {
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
    print("Android graphics descriptor recording, register deltas and submitted readback checks passed.")


if __name__ == "__main__":
    main()
