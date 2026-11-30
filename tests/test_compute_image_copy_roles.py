#!/usr/bin/env python3
"""Exercise production image-copy recognition with both buffer orders.

Fake image/cache/command interfaces make stale reads visible without Vulkan;
Rasterizer::IsComputeImageCopy itself is extracted unchanged from production.
"""
from pathlib import Path
import argparse
import os
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cxx", default=os.environ.get("CXX", "c++"))
    parser.add_argument("--source", type=Path, default=Path(__file__).resolve().parents[1]
                        / "gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.cpp")
    args = parser.parse_args()
    text = args.source.read_text()
    start = text.index("bool Rasterizer::IsComputeImageCopy(")
    brace = text.index("{", start)
    depth, end = 1, brace + 1
    while depth:
        if text[end] == "{":
            depth += 1
        elif text[end] == "}":
            depth -= 1
        end += 1
    function = text[start:end]
    harness = r"""
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <vector>
#include "video_core/renderer_vulkan/vk_graphics_forensics.h"
namespace GraphicsCompat = Vulkan::GraphicsCompat;
namespace GraphicsForensics = Vulkan::GraphicsForensics;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using VAddr = std::uint64_t;
#define LOG_WARNING(...) ((void)0)
namespace vk { enum class Format { eUndefined, eD16Unorm, eR16Unorm, eD32Sfloat, eD32SfloatS8Uint, eR32Sfloat }; }
namespace AmdGpu {
struct Buffer {
    VAddr base_address = 0;
    u32 bytes = 4096;
    u32 GetSize() const { return bytes; }
};
}
namespace VideoCore {
struct SubresourceRange { struct { u32 layer = 0; } base;
                          struct { u32 layers = 1; } extent; };
struct Image {
    struct {
        u32 guest_size = 4096, pitch = 32, num_bits = 32;
        vk::Format pixel_format = vk::Format::eUndefined;
        struct { bool is_depth = false; } props;
        struct { u32 layers = 1; } resources;
        struct { VAddr htile_addr = 0; } meta_info;
    } info;
    bool gpu_modified = false, dirty = false;
    int pixels = 0;
    bool SafeToDownload() const { return gpu_modified && !dirty; }
};
}
namespace Shader { enum class SwStage { Compute }; }
struct Info;
struct Descriptor {
    bool is_formatted = true, is_written = false;
    AmdGpu::Buffer buffer;
    AmdGpu::Buffer GetSharp(const Info&) const { return buffer; }
};
struct Info { std::vector<Descriptor> buffers; std::vector<int> images; u64 pgm_hash = 0; };
struct Pipeline {
    Info info;
    bool IsCompute() const { return true; }
    const Info& GetStage(Shader::SwStage) const { return info; }
};
struct TextureCache {
    std::array<VideoCore::Image, 3> images{};
    std::vector<std::pair<u32, bool>> lookups;
    bool destination_present = true;
    bool destination_other_size = false;
    u32 FindImageFromRange(VAddr address, u32, bool require_valid = true,
                          bool* registered = nullptr, const char* = nullptr) {
        u32 id = address == 0x10000 ? 1u : address == 0x20000 ? 2u : 0u;
        if (registered) *registered = id != 0;
        lookups.emplace_back(id, require_valid);
        if (id == 2 && (!destination_present || destination_other_size)) {
            if (registered) *registered = destination_other_size;
            return 0;
        }
        return id && (!require_valid || images[id].SafeToDownload()) ? id : 0u;
    }
    VideoCore::Image& GetImage(u32 id) { return images.at(id); }
    bool IsMetaCleared(VAddr, u32) const { return false; }
    void TouchMeta(VAddr, u32, bool) {}
};
struct Runtime {
    unsigned copies = 0;
    void ClearDepth(VideoCore::Image*, VideoCore::SubresourceRange, float) {}
    bool CopyColorAndDepth(VideoCore::Image* source, VideoCore::Image* destination) {
        ++copies;
        destination->pixels = source->pixels;
        return true;
    }
};
struct Rasterizer {
    TextureCache texture_cache;
    Runtime runtime;
    unsigned depth_buffer_copies = 0;
    int destination_arena = 0;
    bool CopyDepthToColorBuffer(VideoCore::Image& src, VideoCore::Image* dst,
                                const AmdGpu::Buffer& src_sharp, const AmdGpu::Buffer& dst_sharp) {
        assert(src_sharp.base_address == 0x10000 && dst_sharp.base_address == 0x20000);
        ++depth_buffer_copies;
        destination_arena = src.pixels;
        if (dst) dst->pixels = src.pixels;
        return true;
    }
    struct Cs {
        struct { u32 full = 64; } num_thread_x;
        struct { u32 full = 1; } num_thread_y, num_thread_z;
        u32 dim_x = 16, dim_y = 1, dim_z = 1;
    } cs;
    struct Reg { float depth_clear = 1.0f; } regs;
    const Cs& CsRegs() const { return cs; }
    const Reg& Regs() const { return regs; }
    bool IsComputeImageCopy(const Pipeline*);
};
PRODUCTION_FUNCTION
int main() {
    unsigned cases = 0;
    // Source image is always #1; descriptor 0 is alternatively read or written.
    for (bool destination_first : {true, false}) {
        for (unsigned source_state : {1u, 2u, 0u}) { // valid=0, dirty=1, never GPU-written=2
            for (bool destination_valid : {true, false}) {
                Rasterizer rasterizer;
                auto& source = rasterizer.texture_cache.images[1];
                auto& destination = rasterizer.texture_cache.images[2];
                source.gpu_modified = source_state != 2;
                source.dirty = source_state == 1;
                source.pixels = source.SafeToDownload() ? 123 : -999; // stale cached pixels
                destination.gpu_modified = destination_valid;
                destination.pixels = 456;
                Descriptor read, write;
                read.buffer.base_address = 0x10000;
                write.buffer.base_address = 0x20000;
                write.is_written = true;
                Pipeline pipeline;
                pipeline.info.buffers = destination_first
                    ? std::vector<Descriptor>{write, read}
                    : std::vector<Descriptor>{read, write};
                const bool copied = rasterizer.IsComputeImageCopy(&pipeline);
                const bool expected = source.SafeToDownload();
                if (copied != expected || rasterizer.runtime.copies != unsigned(expected) ||
                    destination.pixels != (expected ? 123 : 456)) {
                    std::fprintf(stderr, "FAIL: destination_first=%d source_state=%u destination_valid=%d "
                                         "copied=%d pixels=%d\n", destination_first, source_state,
                                         destination_valid, copied, destination.pixels);
                    return 1;
                }
                for (const auto& [id, require_valid] : rasterizer.texture_cache.lookups) {
                    if (require_valid != (id == 1)) {
                        std::fputs("FAIL: image validity was chosen by descriptor order, not copy role\n", stderr);
                        return 1;
                    }
                }
                ++cases;
            }
        }
    }
    for (int variant = 0; variant < 6; ++variant) {
        Rasterizer rasterizer;
        rasterizer.texture_cache.images[1].gpu_modified = true;
        Descriptor read, write;
        read.buffer.base_address = 0x10000;
        write.buffer.base_address = 0x20000;
        write.is_written = true;
        Pipeline pipeline;
        pipeline.info.buffers = {read, write};
        switch (variant) {
        case 0: rasterizer.cs.dim_y = 2; break;
        case 1: rasterizer.cs.dim_z = 2; break;
        case 2: rasterizer.cs.num_thread_y.full = 2; break;
        case 3: rasterizer.cs.num_thread_z.full = 2; break;
        case 4: pipeline.info.buffers[0].buffer.bytes = 4097;
                pipeline.info.buffers[1].buffer.bytes = 4097; break;
        case 5: rasterizer.cs.dim_x = 15; break;
        }
        assert(!rasterizer.IsComputeImageCopy(&pipeline));
        assert(rasterizer.runtime.copies == 0);
        ++cases;
    }
    assert(Vulkan::GraphicsForensics::Read(Vulkan::GraphicsForensics::Event::ComputeCopyNative) > 0);
    assert(Vulkan::GraphicsForensics::Read(Vulkan::GraphicsForensics::Event::ComputeCopySrcFallback) > 0);
    for (bool destination_first : {false, true}) {
        Rasterizer rasterizer;
        auto& source = rasterizer.texture_cache.images[1];
        auto& destination = rasterizer.texture_cache.images[2];
        source.gpu_modified = true;
        source.pixels = 123;
        source.info.pixel_format = vk::Format::eD16Unorm;
        destination.info.pixel_format = vk::Format::eR16Unorm;
        Descriptor read, write;
        read.buffer.base_address = 0x10000;
        write.buffer.base_address = 0x20000;
        write.is_written = true;
        Pipeline pipeline;
        pipeline.info.pgm_hash = 0x66315c56;
        pipeline.info.buffers = destination_first ? std::vector{write, read} : std::vector{read, write};
        assert(rasterizer.IsComputeImageCopy(&pipeline) && destination.pixels == 123);
        assert(rasterizer.depth_buffer_copies == 1 && rasterizer.runtime.copies == 0);
        ++cases;
    }
    for (const auto source_format : {vk::Format::eD32Sfloat, vk::Format::eD32SfloatS8Uint}) {
        for (const bool destination_first : {false, true}) {
            for (const bool title_shader : {false, true}) {
                for (const int destination_state : {0, 1, 2}) {
                    Rasterizer rasterizer;
                    auto& source = rasterizer.texture_cache.images[1];
                    auto& destination = rasterizer.texture_cache.images[2];
                    source.gpu_modified = true;
                    source.pixels = 789;
                    source.info.pixel_format = source_format;
                    destination.info.pixel_format = vk::Format::eR32Sfloat;
                    rasterizer.texture_cache.destination_present = destination_state == 0;
                    rasterizer.texture_cache.destination_other_size = destination_state == 1;
                    Descriptor read, write;
                    read.buffer.base_address = 0x10000;
                    write.buffer.base_address = 0x20000;
                    write.is_written = true;
                    Pipeline pipeline;
                    pipeline.info.pgm_hash = title_shader ? 0x66315c56 : 0x1234;
                    pipeline.info.buffers =
                        destination_first ? std::vector{write, read} : std::vector{read, write};

                    const bool copy_arena = title_shader && destination_state != 2;
                    const bool copy_image = !title_shader && destination_state == 0;
                    assert(rasterizer.IsComputeImageCopy(&pipeline) == (copy_arena || copy_image));
                    assert(rasterizer.depth_buffer_copies == unsigned(copy_arena));
                    assert(rasterizer.runtime.copies == unsigned(copy_image));
                    assert(rasterizer.destination_arena == (copy_arena ? 789 : 0));
                    assert(destination.pixels == (destination_state == 0 ? 789 : 0));
                    ++cases;
                }
            }
        }
    }
    std::printf("PASS: image copy validates roles, dispatch shape, byte coverage and diagnostic events (%u cases)\n", cases);
}
""".replace("PRODUCTION_FUNCTION", function)
    with tempfile.TemporaryDirectory(prefix="driveclub-copy-roles-") as temporary:
        source = Path(temporary) / "copy.cpp"
        binary = Path(temporary) / "copy"
        source.write_text(harness)
        subprocess.run([args.cxx, "-std=c++20", "-D__ANDROID__", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-I", str(args.source.parents[2]),
                        str(source), "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
