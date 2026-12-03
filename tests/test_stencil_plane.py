#!/usr/bin/env python3
"""Exercise production stencil geometry, aspect transfer sizes, and 8-bit tiling.

The ImageInfo constructor/StencilPlane and BufferImageCopySize are compiled from
the production sources, with only their unrelated format lookup dependency
replaced. The integer GLSL address/conversion code is compiled as C++ against
bounds-checked byte arrays. Tests include the padded resolutions from the device
log and preserve non-image padding through stencil replacement. This is a CPU
regression, not a claim to have exercised an Android GPU or a race in Driveclub.
"""
from pathlib import Path
import argparse
import os
import re
import subprocess
import tempfile


def function(text, signature):
    start = text.index(signature)
    brace = text.index("{", start)
    depth, end = 1, brace + 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def main():
    root = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX", "c++"))
    parser.add_argument("--source", type=Path, default=root /
                        "gpu/shadps4/video_core/texture_cache/image_info.cpp")
    parser.add_argument("--runtime-source", type=Path, default=root /
                        "gpu/shadps4/video_core/renderer_vulkan/vk_runtime.cpp")
    parser.add_argument("--shader", type=Path, default=root /
                        "gpu/shadps4/video_core/host_shaders/tiling.comp")
    parser.add_argument("--vulkan-headers", type=Path)
    args = parser.parse_args()
    candidates = [args.vulkan_headers, root / "out/android-gpu/prefix/include",
                  root / "out/android-vulkan-sources/Vulkan-Headers/include", Path("/usr/include")]
    headers = next((p for p in candidates if p and (p / "vulkan/vulkan.hpp").is_file()), None)
    if headers is None:
        parser.error("Vulkan headers unavailable; pass --vulkan-headers <include directory>")
    source = args.source.read_text()
    constructor = function(source, "ImageInfo::ImageInfo(const AmdGpu::DepthBuffer&")
    plane_signature = "ImageInfo ImageInfo::StencilPlane() const"
    plane = function(source, plane_signature) if plane_signature in source else ""
    runtime_text = args.runtime_source.read_text()
    copy_signature = ("static u64 BufferImageCopySize("
                      if "static u64 BufferImageCopySize(" in runtime_text
                      else "static u32 BufferImageCopySize(")
    copy_size = function(runtime_text, copy_signature)
    image_type = function((root / "gpu/shadps4/video_core/amdgpu/resource.h").read_text(),
                          "enum class ImageType") + ";"
    shader = args.shader.read_text()
    defines = shader[shader.index("#define BYTES_PER_PIXEL"):shader.index("struct MipInfo")]
    integer_shader = shader[shader.index("uint32_t ComputePixelIndexWithinMicroTile"):]
    integer_shader = integer_shader.replace("inout uint texel", "uint& texel")
    integer_shader = integer_shader.replace("void main()", "void RunInvocation()")
    harness = r'''
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>
#include "video_core/amdgpu/regs_depth.h"
namespace AmdGpu { PRODUCTION_IMAGE_TYPE }
#include "video_core/texture_cache/image_info.h"
#include "video_core/texture_cache/tile.h"
#include "video_core/renderer_vulkan/vk_buffer_copy_policy.h"
#include <vulkan/vulkan_format_traits.hpp>
namespace Vulkan::LiverpoolToVK {
vk::Format DepthFormat(AmdGpu::DepthBuffer::ZFormat z, AmdGpu::DepthBuffer::StencilFormat s) {
    if (z == AmdGpu::DepthBuffer::ZFormat::Z32Float)
        return s == AmdGpu::DepthBuffer::StencilFormat::Stencil8 ? vk::Format::eD32SfloatS8Uint : vk::Format::eD32Sfloat;
    return s == AmdGpu::DepthBuffer::StencilFormat::Stencil8 ? vk::Format::eD16UnormS8Uint : vk::Format::eD16Unorm;
}
}
namespace VideoCore {
using namespace Vulkan;
PRODUCTION_CONSTRUCTOR
PRODUCTION_PLANE
}
PRODUCTION_COPY_SIZE
namespace Test {
unsigned cases = 0, failures = 0;
void Check(bool value, const char* message) {
    ++cases;
    if (!value) { ++failures; std::fprintf(stderr, "FAIL: %s\n", message); }
}
struct Shape { u32 width, height, pitch, aligned_height; };
constexpr Shape shapes[] = {
    {256, 256, 256, 256}, {768, 512, 768, 512},
    {1280, 720, 1280, 768}, {384, 136, 512, 256},
    {640, 360, 768, 384}, {1920, 1080, 2048, 1152},
};
void Geometry() {
    for (const auto shape : shapes) for (const u32 bits : {16u, 32u})
        for (const u32 layers : {1u, 3u}) for (const u32 samples_log : {0u, 1u}) {
        AmdGpu::DepthBuffer regs{};
        regs.z_info.format = bits == 32 ? AmdGpu::DepthBuffer::ZFormat::Z32Float : AmdGpu::DepthBuffer::ZFormat::Z16;
        regs.z_info.num_samples = samples_log;
        regs.z_info.tile_mode_index = u32(AmdGpu::TileMode::Depth2DThin128);
        regs.stencil_info.format = AmdGpu::DepthBuffer::StencilFormat::Stencil8;
        regs.depth_size.pitch_tile_max = shape.pitch / 8 - 1;
        regs.depth_size.height_tile_max = shape.aligned_height / 8 - 1;
        regs.depth_slice.tile_max = shape.pitch * shape.aligned_height / 64 - 1;
        regs.z_read_base = 0x10000; regs.z_write_base = 0x20000;
        regs.stencil_read_base = 0x30000; regs.stencil_write_base = 0x40000;
        const AmdGpu::CbDbExtent hint{.width = u16(shape.width), .height = u16(shape.height)};
        for (const bool write : {false, true}) {
            const VideoCore::ImageInfo image{regs, layers, 0, hint, write};
            const u32 bytes = shape.pitch * shape.aligned_height * layers * (1u << samples_log);
            Check(image.stencil_size == bytes, "stencil allocation includes aligned rows, all layers and samples");
            Check(image.stencil_addr == (write ? regs.StencilWriteAddress() : regs.StencilAddress()),
                  "stencil read/write base selected independently of depth");
            Check(image.guest_size == bytes * (bits / 8), "depth allocation remains its own bytes-per-pixel");
#if HAS_STENCIL_PLANE
            const auto stencil = image.StencilPlane();
            Check(stencil.guest_address == image.stencil_addr && stencil.guest_size == bytes,
                  "stencil plane covers its own allocation");
            Check(stencil.num_bits == 8 && stencil.mips_layout[0].size == bytes &&
                  stencil.mips_layout[0].offset == 0 && stencil.mips_layout[0].pitch == shape.pitch &&
                  stencil.mips_layout[0].height == shape.aligned_height,
                  "stencil plane provides complete 8-bit tiling geometry");
            Check(stencil.resources.layers == layers && stencil.resources.levels == 1 &&
                  stencil.num_samples == (1u << samples_log) && stencil.size.width == shape.width &&
                  stencil.size.height == shape.height, "stencil plane retains visible shape and layers");
#endif
        }
    }
}
void TransferSizes() {
    for (const auto shape : shapes) for (u32 layers : {1u, 3u}) {
        vk::BufferImageCopy region{
            .bufferOffset = 4096, .bufferRowLength = shape.pitch, .bufferImageHeight = shape.aligned_height,
            .imageSubresource{.aspectMask = vk::ImageAspectFlagBits::eStencil, .mipLevel=0,
                              .baseArrayLayer=0, .layerCount=layers},
            .imageExtent{shape.width, shape.height, 1}};
        const u32 one_byte = (layers - 1) * shape.pitch * shape.aligned_height +
                             (shape.height - 1) * shape.pitch + shape.width;
        for (const auto format : {vk::Format::eD16UnormS8Uint, vk::Format::eD24UnormS8Uint,
                                  vk::Format::eD32SfloatS8Uint, vk::Format::eS8Uint})
            Check(BufferImageCopySize(region, format) == one_byte,
                  "stencil transfer uses one byte per pixel, never the packed depth/stencil size");
        region.imageSubresource.aspectMask = vk::ImageAspectFlagBits::eDepth;
        Check(BufferImageCopySize(region, vk::Format::eD16UnormS8Uint) == one_byte * 2,
              "D16 transfer excludes its separate stencil plane");
        Check(BufferImageCopySize(region, vk::Format::eD32SfloatS8Uint) == one_byte * 4,
              "D32 transfer excludes its separate stencil plane");
        Check(BufferImageCopySize(region, vk::Format::eD24UnormS8Uint) == one_byte * 4,
              "D24 transfer uses a four-byte depth plane");
    }
}
}
namespace ShaderTest {
using uint = u32;
using std::min; using std::max;
#define BITS_PER_PIXEL 8
#define IS_MACRO_TILED 1
uint NUM_SAMPLES = 1, MICRO_TILE_MODE = 2, MICRO_TILE_THICKNESS = 1, IS_TILER = 0;
uint ARRAY_MODE = 4, PIPE_CONFIG = 12, BANK_WIDTH = 1, BANK_HEIGHT = 4, NUM_BANKS = 16;
uint NUM_BANK_BITS = 4, TILE_SPLIT_BYTES = 64, MACRO_TILE_ASPECT = 4;
PRODUCTION_DEFINES
struct { uint bank_swizzle=0, micro_tiled_mips=0, num_mips=1;
         std::array<VideoCore::ImageInfo::MipInfo,16> mips{}; } info;
struct { uint x=0; } gl_GlobalInvocationID;
uint bitfieldExtract(uint x, uint offset, uint count) { return (x >> offset) & ((1u << count) - 1); }
struct CheckedBytes {
    std::vector<u8> bytes;
    u8& operator[](size_t i) { return bytes.at(i); }
} tiled_data, linear_data;
PRODUCTION_SHADER
void Configure(AmdGpu::TileMode mode) {
    const auto array = AmdGpu::GetArrayMode(mode);
    const auto micro = AmdGpu::GetMicroTileMode(mode);
    const auto macro = AmdGpu::CalculateMacrotileMode(mode, 8, 1);
    MICRO_TILE_MODE = u32(micro); MICRO_TILE_THICKNESS = AmdGpu::GetMicroTileThickness(array);
    ARRAY_MODE = u32(array); PIPE_CONFIG = u32(AmdGpu::GetPipeConfig(mode));
    BANK_WIDTH = AmdGpu::GetBankWidth(macro); BANK_HEIGHT = AmdGpu::GetBankHeight(macro);
    NUM_BANKS = AmdGpu::GetNumBanks(macro); NUM_BANK_BITS = std::bit_width(NUM_BANKS)-1;
    TILE_SPLIT_BYTES = AmdGpu::CalculateTileSplit(mode, array, micro, 8);
    MACRO_TILE_ASPECT = AmdGpu::GetMacrotileAspect(macro);
}
void GoldenAddresses() {
    // Fixed GCN depth-microtile vectors for 1280x768, 8-bit, 8 pipes,
    // 16 banks, bank height 4, macro aspect 4, swizzle zero. Coordinates
    // exercise Morton bits, pipe/bank XORs, macro boundaries and slice rotation.
    // Expected values are literals, not calculated by the GLSL under test.
    struct Golden {u32 x,y,layer,address;};
    constexpr Golden vectors[] = {
        {0,0,0,0}, {1,0,0,1}, {0,1,0,2}, {7,7,0,63},
        {8,0,0,256}, {0,8,0,320}, {16,0,0,768}, {0,16,0,640},
        {32,0,0,1024}, {0,32,0,17408}, {64,0,0,2048}, {0,64,0,8192},
        {128,0,0,4096}, {0,128,0,167936}, {256,0,0,40960},
        {512,0,0,81920}, {0,256,0,333824}, {0,0,1,997376}, {0,0,2,1994752},
    };
    Configure(AmdGpu::TileMode::Depth2DThin128); info.bank_swizzle=0;
    for(const auto v:vectors)
        Test::Check(ComputeSurfaceAddrFromCoordMacroTiled(v.x,v.y,v.layer,1280,768,0)==v.address,
                    "stencil GLSL address matches a fixed GCN byte-address vector");
}
void Conversion() {
    for (const auto shape : Test::shapes) for (const u32 layers : {1u, 3u})
        for (const u32 swizzle : {0u, 3u, 15u}) {
        const u32 bytes = shape.pitch * shape.aligned_height * layers;
        info.mips[0] = {bytes, shape.pitch, shape.aligned_height, 0};
        info.bank_swizzle = swizzle;
        Configure(AmdGpu::TileMode::Depth2DThin128);
        std::vector<u8> visited(bytes, 0), initial(bytes), expected(bytes);
        for (u32 i=0;i<bytes;++i) initial[i] = u8((i * 73u + (i >> 8) * 19u + (i >> 16)) & 255u);
        // Verify the address mapping independently of round-trip equality: every
        // allocated byte is selected exactly once, and no address crosses a guard.
        bool unique = true;
        for (u32 layer=0;layer<layers;++layer) for (u32 y=0;y<shape.aligned_height;++y)
            for (u32 x=0;x<shape.pitch;++x) {
                const auto a=ComputeSurfaceAddrFromCoordMacroTiled(x,y,layer,shape.pitch,shape.aligned_height,0);
                if (a>=bytes || visited.at(a)++) { unique=false; break; }
            }
        Test::Check(unique && std::all_of(visited.begin(),visited.end(),[](u8 x){return x==1;}),
                    "8-bit stencil tiling is bijective across padded allocation and layers");
        tiled_data.bytes=initial; linear_data.bytes.assign(bytes,0);
        IS_TILER=0;
        for (u32 i=0;i<bytes+63;++i) { gl_GlobalInvocationID.x=i; RunInvocation(); }
        expected=linear_data.bytes;
        // Overlay the visible Vulkan stencil pixels. Pitch and tail padding must
        // remain the previously resident guest bytes, not uninitialized staging.
        for (u32 layer=0;layer<layers;++layer) for (u32 y=0;y<shape.height;++y)
            for (u32 x=0;x<shape.width;++x) {
                const u32 i=(layer*shape.aligned_height+y)*shape.pitch+x;
                expected[i]=linear_data.bytes[i]=u8((x*17u+y*29u+layer*53u)&255u);
            }
        IS_TILER=1;
        for (u32 i=0;i<bytes+63;++i) { gl_GlobalInvocationID.x=i; RunInvocation(); }
        const auto result=tiled_data.bytes;
        linear_data.bytes.assign(bytes,0); IS_TILER=0;
        for (u32 i=0;i<bytes+63;++i) { gl_GlobalInvocationID.x=i; RunInvocation(); }
        Test::Check(linear_data.bytes==expected, "stencil upload/download conversion round-trips visible pixels and padding");
        bool padding_ok=true;
        for (u32 layer=0;layer<layers;++layer) for (u32 y=0;y<shape.aligned_height;++y)
            for (u32 x=0;x<shape.pitch;++x) if(x>=shape.width||y>=shape.height) {
                const auto a=ComputeSurfaceAddrFromCoordMacroTiled(x,y,layer,shape.pitch,shape.aligned_height,0);
                if(result.at(a)!=initial.at(a)) padding_ok=false;
            }
        Test::Check(padding_ok, "partial stencil write preserves every tiled padding byte");
    }
}
}
int main() {
    try { Test::Geometry(); Test::TransferSizes(); ShaderTest::GoldenAddresses(); ShaderTest::Conversion(); }
    catch(const std::exception& e) { std::fprintf(stderr,"FAIL: checked conversion: %s\n",e.what());return 1; }
    std::printf("Stencil geometry/aspect/tiling: %u/%u cases passed\n",Test::cases-Test::failures,Test::cases);
    return Test::failures ? 1 : 0;
}
'''
    for key, value in {"PRODUCTION_CONSTRUCTOR": constructor, "PRODUCTION_PLANE": plane,
                       "PRODUCTION_IMAGE_TYPE": image_type,
                       "PRODUCTION_COPY_SIZE": copy_size, "PRODUCTION_DEFINES": defines,
                       "PRODUCTION_SHADER": integer_shader}.items():
        harness = harness.replace(key, value)
    with tempfile.TemporaryDirectory(prefix="driveclub-stencil-") as tmp:
        tmp = Path(tmp)
        (tmp / "common").mkdir()
        (tmp / "magic_enum").mkdir()
        (tmp / "common/assert.h").write_text("#pragma once\n#include <cassert>\n#include <stdexcept>\n"
            "#define ASSERT(x) assert(x)\n#define ASSERT_MSG(x,...) assert(x)\n"
            '#define UNREACHABLE_MSG(...) throw std::runtime_error("unreachable")\n')
        (tmp / "common/slot_vector.h").write_text("#pragma once\nnamespace Common { using SlotId=unsigned; }\n")
        (tmp / "magic_enum/magic_enum.hpp").write_text("#pragma once\n#include <string_view>\n"
            "namespace magic_enum {template<class T> std::string_view enum_name(T) {return {};}}\n")
        (tmp / "test.cpp").write_text(harness)
        subprocess.run([args.cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-Wno-unknown-pragmas", "-Wno-unused-value", f"-DHAS_STENCIL_PLANE={bool(plane):d}",
                        "-I", str(tmp), "-I", str(root / "gpu/shadps4"), "-I", str(headers),
                        str(tmp / "test.cpp"), str(root / "gpu/shadps4/video_core/amdgpu/tiling.cpp"),
                        "-o", str(tmp / "test")], check=True)
        subprocess.run([str(tmp / "test")], check=True)


if __name__ == "__main__":
    main()
