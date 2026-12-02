// The same mip plan used by TileManager must not expose uncopied levels to the
// shader or address bytes beyond the destination arena. No Vulkan device needed.
#include "../gpu/shadps4/video_core/texture_cache/tiling_dispatch.h"
#include <array>
#include <cassert>
#include <cstdio>

struct Mip {
    std::uint32_t size, pitch, height, offset;
};

int main() {
    using VideoCore::TilingDispatch::Plan;
    using VideoCore::TilingDispatch::VisibleD32Groups;
    // A 720p RGBA target has padded rows. Keep all padding needed by the tiler;
    // clipping to visible 1280*720 would cut off part of the last macro tile.
    constexpr std::array<Mip, 3> image{{
        {0x3c0000, 1280, 768, 0},
        {0x0f0000, 640, 384, 0x3c0000},
        {0x03c000, 320, 192, 0x4b0000},
    }};
    const auto full = Plan(std::span<const Mip>{image}, 32, 0x4ec000);
    assert(full && full->bytes == 0x4ec000 && full->groups == 20160);
    const auto prefix = Plan(std::span<const Mip>{image.data(), 1}, 32, 0x500000);
    assert(prefix && prefix->bytes == 0x3c0000 && prefix->groups == 15360);
    assert(VisibleD32Groups(1280, 720, 1280, 768, 0x3c0000) == 14400);
    assert(VisibleD32Groups(65, 1, 128, 8, 4096) == 2);
    assert(!VisibleD32Groups(65, 1, 64, 8, 2048));
    assert(!VisibleD32Groups(64, 9, 64, 8, 2048));
    assert(!VisibleD32Groups(64, 8, 64, 8, 2047));
    // Prefix fits in a smaller arena; the complete image must not be dispatched.
    assert(Plan(std::span<const Mip>{image.data(), 1}, 32, 0x3c0000));
    assert(!Plan(std::span<const Mip>{image}, 32, 0x3c0000));
    assert(!Plan(std::span<const Mip>{image.data(), 1}, 32, 0x3bffff));

    const std::array<Mip, 1> tail{{{260, 65, 1, 0}}};
    const auto rounded = Plan(std::span<const Mip>{tail}, 32, 260);
    assert(rounded && rounded->groups == 2 && rounded->bytes == 260);
    const std::array<Mip, 1> compressed{{{1024, 8, 8, 0}}};
    const auto blocks = Plan(std::span<const Mip>{compressed}, 128, 1024);
    assert(blocks && blocks->groups == 1 && blocks->bytes == 1024);

    std::array<Mip, 17> too_many{};
    assert(!Plan(std::span<const Mip>{too_many}, 32, UINT32_MAX));
    assert(!Plan(std::span<const Mip>{}, 32, 1024));
    assert(!Plan(std::span<const Mip>{image}, 0, UINT32_MAX));
    assert(!Plan(std::span<const Mip>{image}, 7, UINT32_MAX));
    auto invalid = image;
    invalid[1].offset += 4; // a hole cannot be walked by GetMipLevel
    assert(!Plan(std::span<const Mip>{invalid}, 32, UINT32_MAX));
    invalid = image;
    invalid[0].pitch = 0;
    assert(!Plan(std::span<const Mip>{invalid}, 32, UINT32_MAX));
    invalid = image;
    invalid[0].height = 0;
    assert(!Plan(std::span<const Mip>{invalid}, 32, UINT32_MAX));
    invalid = image;
    invalid[0].size -= 1;
    assert(!Plan(std::span<const Mip>{invalid}, 32, UINT32_MAX));
    const std::array<Mip, 2> overflow{{{0xffffff00u, 64, 64, 0},
                                      {0x1000, 64, 64, 0xffffff00u}}};
    assert(!Plan(std::span<const Mip>{overflow}, 32, UINT64_MAX));
    std::puts("PASS: tiling mip prefix, arena bounds, padding, rounded groups and invalid ranges");
}
