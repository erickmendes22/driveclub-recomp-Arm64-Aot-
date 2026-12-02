// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstdint>
#include <optional>
#include <span>

namespace VideoCore::TilingDispatch {

struct Range {
    std::uint32_t bytes;
    std::uint32_t groups;
};

constexpr std::optional<std::uint32_t> VisibleD32Groups(std::uint32_t width, std::uint32_t height,
                                                       std::uint32_t pitch, std::uint32_t rows,
                                                       std::uint32_t bytes) {
    // The linear download and the tiled image describe the same padded
    // single-layer allocation. The kernel dispatches only visible coordinates.
    if (width == 0 || height == 0 || width > pitch || height > rows ||
        bytes % 4 != 0 || std::uint64_t{pitch} * rows != bytes / 4) {
        return std::nullopt;
    }
    return static_cast<std::uint32_t>((std::uint64_t{width} * height + 63) / 64);
}

// The shader walks a contiguous prefix of mip levels. A download can stop at an
// arena boundary, so its dispatch/descriptor range must end at the last copied
// mip, not at the end of the complete image allocation.
template <typename Mip>
constexpr std::optional<Range> Plan(std::span<const Mip> mips, std::uint32_t bits,
                                    std::uint64_t available_bytes) {
    if (mips.empty() || mips.size() > 16 || bits == 0 || bits % 8 != 0) {
        return std::nullopt;
    }
    const std::uint64_t bytes_per_texel = bits / 8;
    std::uint64_t end = 0;
    for (const auto& mip : mips) {
        if (mip.offset != end || mip.size == 0 || mip.pitch == 0 || mip.height == 0 ||
            mip.size % bytes_per_texel != 0) {
            return std::nullopt;
        }
        end += mip.size;
        if (end > available_bytes || end > UINT32_MAX) {
            return std::nullopt;
        }
    }
    const auto groups = (end / bytes_per_texel + 63) / 64;
    return Range{static_cast<std::uint32_t>(end), static_cast<std::uint32_t>(groups)};
}

} // namespace VideoCore::TilingDispatch
