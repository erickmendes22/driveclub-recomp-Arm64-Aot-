#!/usr/bin/env python3
"""Run the production readback miss-cache path with mutable image availability.

Only the dependency interfaces are mocked. The cache lookup/update statements
are extracted unchanged from BufferCache::SynchronizeMemoryFromImage, so an
image becoming GPU-readable without changing registry membership must be seen.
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
                        / "gpu/shadps4/video_core/buffer_cache/buffer_cache.cpp")
    args = parser.parse_args()
    text = args.source.read_text()
    function = text.index("bool BufferCache::SynchronizeMemoryFromImage(")
    start = text.index("    const u64 generation = texture_cache.RegistryGeneration();", function)
    end = text.index("    // bbport: the lookups above", start)
    path = text[start:end]
    cache_header = args.source.with_suffix(".h").read_text()
    cache_start = cache_header.index("    struct ImageMiss {")
    cache_end = cache_header.index("image_miss_cache{};", cache_start) + len("image_miss_cache{};")
    cache_declaration = cache_header[cache_start:cache_end]
    harness = r"""
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include "video_core/renderer_vulkan/vk_graphics_forensics.h"
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using VAddr = u64;
using ImageId = u32;
namespace BbToggle {
constexpr u64 TextureBindingMemo = 1;
bool Disabled(u64) { return false; }
}
struct TextureCache {
    u64 generation = 1;
    unsigned lookups = 0;
    bool registered = false;
    bool safe_to_download = false;
    bool stencil_ready = false;
    unsigned stencil_lookups = 0;
    u64 RegistryGeneration() const { return generation; }
    ImageId FindImageFromRange(VAddr, u32, bool = true, bool* has_registered = nullptr,
                               const char* = nullptr) {
        ++lookups;
        if (has_registered) *has_registered = registered;
        return registered && safe_to_download ? 1u : 0u;
    }
    template<class Buffer>
    bool ReadStencilMemory(VAddr, u32, const Buffer*, u64) {
        ++stencil_lookups;
        return stencil_ready;
    }
};
struct BufferCache {
    struct Buffer { u64 Offset(VAddr) const { return 0; } } backing;
    const Buffer* arena = &backing;
PRODUCTION_CACHE_DECLARATION
    TextureCache texture_cache;
    bool NeedsReadback(VAddr device_addr, u32 size) {
PRODUCTION_PATH
        return true; // production continues into the image-to-buffer conversion
    }
};
int main() {
    constexpr VAddr address = 0x5000000000ull;
    constexpr u32 bytes = 0x3c0000;
    BufferCache cache;
    // A genuinely absent image stays memoized while registration is unchanged.
    assert(!cache.NeedsReadback(address, bytes));
    assert(!cache.NeedsReadback(address, bytes));
    assert(cache.texture_cache.lookups == 1);
    assert(Vulkan::GraphicsForensics::Read(
        Vulkan::GraphicsForensics::Event::TexelMissMemoHit) == 1);
    // A newly registered image is not ready yet (dirty/CPU upload only).
    cache.texture_cache.registered = true;
    // Exercise the full-width registry generation, not a truncated 32-bit key.
    cache.texture_cache.generation += 1ULL << 32;
    assert(!cache.NeedsReadback(address, bytes));
    // Rendering/copying into that image changes availability, not membership.
    cache.texture_cache.safe_to_download = true;
    if (!cache.NeedsReadback(address, bytes)) {
        std::fputs("FAIL: readback skipped after existing image became GPU-readable\n", stderr);
        return 1;
    }
    // A subsequent buffer/CPU write dirties it; another render can make it
    // readable at the same generation. The transient miss must not persist.
    cache.texture_cache.safe_to_download = false;
    assert(!cache.NeedsReadback(address, bytes));
    cache.texture_cache.safe_to_download = true;
    assert(cache.NeedsReadback(address, bytes));
    // Stencil is represented by a placeholder linked to a depth image. Its
    // changing availability must not be hidden by a color-image miss cache.
    cache.texture_cache.safe_to_download = false;
    assert(!cache.NeedsReadback(address, bytes));
    cache.texture_cache.stencil_ready = true;
    assert(cache.NeedsReadback(address, bytes));
    cache.texture_cache.stencil_ready = false;
    assert(!cache.NeedsReadback(address, bytes));
    // Removing it changes membership; the stable absent case is cached again.
    cache.texture_cache.registered = false;
    ++cache.texture_cache.generation;
    assert(!cache.NeedsReadback(address, bytes));
    const auto previous = cache.texture_cache.lookups;
    assert(!cache.NeedsReadback(address, bytes));
    assert(cache.texture_cache.lookups == previous);
    std::puts("PASS: production readback cache observes dirty-to-GPU-ready transitions without registration changes");
}
""".replace("PRODUCTION_PATH", path).replace("PRODUCTION_CACHE_DECLARATION", cache_declaration)
    with tempfile.TemporaryDirectory(prefix="driveclub-readback-memo-") as temporary:
        source = Path(temporary) / "readback.cpp"
        binary = Path(temporary) / "readback"
        source.write_text(harness)
        subprocess.run([args.cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-I", str(args.source.parents[2]),
                        str(source), "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
