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
    harness = r"""
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
using uint = std::uint32_t;
constexpr uint BYTES_PER_PIXEL = 4;
struct Mip { uint size; };
struct CheckedMips {
    std::array<Mip, 16> data{};
    uint count = 0;
    const Mip& operator[](uint i) const {
        if (i >= count) throw std::out_of_range("mip descriptor read outside copied prefix");
        return data.at(i);
    }
};
struct { uint num_mips = 0; CheckedMips mips; } info;
FUNCTION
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
}
""".replace("FUNCTION", function)
    with tempfile.TemporaryDirectory(prefix="driveclub-tiling-bounds-") as temporary:
        source = Path(temporary) / "bounds.cpp"
        binary = Path(temporary) / "bounds"
        source.write_text(harness)
        subprocess.run([args.cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
                        str(source), "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
