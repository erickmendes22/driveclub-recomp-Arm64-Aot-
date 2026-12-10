#!/usr/bin/env python3
"""Exercise the production GLSL mip walker with checked descriptor accesses.

The integer-only function is compiled as C++ after replacing its GLSL `inout`
qualifier with a reference. This catches an out-of-range UBO access even on hosts
without Vulkan, including the first unused invocation of a rounded workgroup.
"""
from pathlib import Path
import argparse
import os
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cxx", default=os.environ.get("CXX", "c++"))
    parser.add_argument("--shader", type=Path, default=Path(__file__).resolve().parents[1]
                        / "gpu/shadps4/video_core/host_shaders/tiling.comp")
    args = parser.parse_args()
    text = args.shader.read_text()
    start = text.index("uint GetMipLevel(inout uint texel)")
    brace = text.index("{", start)
    depth = 1
    end = brace + 1
    while depth:
        if text[end] == "{":
            depth += 1
        elif text[end] == "}":
            depth -= 1
        end += 1
    function = text[start:end].replace("inout uint texel", "uint& texel")
    visible = text[text.index("void main()"):].replace("void main()", "void DispatchLane()", 1)
    harness = r"""
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
using uint = std::uint32_t;
constexpr uint BYTES_PER_PIXEL = 4;
struct Mip { uint size, pitch, height, offset; };
struct CheckedMips {
    std::array<Mip, 16> data{};
    uint count = 0;
    const Mip& operator[](uint i) const {
        if (i >= count) throw std::out_of_range("mip descriptor read outside copied prefix");
        return data.at(i);
    }
};
struct { uint num_mips = 0; CheckedMips mips; uint visible_width, visible_height; } info;
FUNCTION
#define VISIBLE_D32 1
#define IS_MACRO_TILED 0
constexpr uint MICRO_TILE_THICKNESS = 1;
struct { uint x; } gl_GlobalInvocationID;
std::array<uint, 128> tiled_data{}, linear_data{};
// Keep a bijective, nonidentity surface layout so skipped padding is
// verified in tiled addresses, not just at the end of a linear buffer.
uint ComputeSurfaceAddrFromCoordMicroTiled(uint x, uint y, uint z, uint pitch, uint height,
                                          uint thickness, uint sample) {
    assert(z == 0 && height == 8 && thickness == 1 && sample == 0);
    return ((y * pitch + x) * 13 % tiled_data.size()) * BYTES_PER_PIXEL;
}
VISIBLE_SHADER
int main() {
    try {
        for (uint count : {1u, 3u, 16u, 0u}) {
            info.num_mips = info.mips.count = count;
            uint end = 0;
            for (uint mip = 0; mip < count; ++mip) {
                // The odd last length forces a partial 64-lane workgroup.
                uint texels = mip == count - 1 ? 65 : (mip + 1) * 64;
                info.mips.data[mip].size = texels * BYTES_PER_PIXEL;
                for (uint local : {0u, texels - 1}) {
                    uint id = end + local;
                    assert(GetMipLevel(id) == mip && id == local);
                }
                end += texels;
            }
            // Every excess invocation must return the sentinel without reading
            // a non-existent descriptor; main() rejects that sentinel.
            for (uint extra = 0; extra < 64; ++extra) {
                uint id = end + extra;
                assert(GetMipLevel(id) == count && id == extra);
            }
        }
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL: %s\n", error.what());
        return 1;
    }
    std::puts("PASS: production tiling shader stays inside mip descriptors (0/1/3/16 levels, tail lanes)");
    info.num_mips = info.mips.count = 1;
    info.mips.data[0] = {4 * 128, 16, 8, 0};
    info.visible_width = 13;
    info.visible_height = 5;
    tiled_data.fill(0xd00d);
    linear_data.fill(0xdead);
    for (uint y = 0; y < info.visible_height; ++y)
        for (uint x = 0; x < info.visible_width; ++x)
            linear_data[y * 16 + x] = 0x80000000u | (y * 16 + x);
    for (uint lane = 0; lane < 128; ++lane) {
        gl_GlobalInvocationID.x = lane;
        DispatchLane();
    }
    for (uint y = 0; y < 8; ++y)
        for (uint x = 0; x < 16; ++x) {
            const uint tiled = (y * 16 + x) * 13 % tiled_data.size();
            assert(tiled_data[tiled] == (x < 13 && y < 5 ? linear_data[y * 16 + x] : 0xd00d));
        }
    std::puts("PASS: visible D32 shader preserves tiled padding, exact pixel words and tail lanes");
}
""".replace("FUNCTION", function).replace("VISIBLE_SHADER", visible)
    with tempfile.TemporaryDirectory(prefix="driveclub-tiling-bounds-") as temporary:
        source = Path(temporary) / "bounds.cpp"
        binary = Path(temporary) / "bounds"
        source.write_text(harness)
        subprocess.run([args.cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
                        str(source), "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
