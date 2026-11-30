// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
namespace Vulkan::BufferCopyPolicy {
constexpr std::uint64_t CeilBlocks(std::uint64_t texels, std::uint64_t block_extent) {
    return texels / block_extent + (texels % block_extent != 0);
}
// Exactly the last referenced byte for a buffer->image or image->buffer copy.
// Vulkan bufferRowLength/imageHeight are in *texels*, including for BC mips.
// Each row and slice is rounded to whole blocks, even for 1x1 and 2x2 mips.
constexpr std::uint64_t ByteSpan(std::uint64_t width, std::uint64_t height,
                                  std::uint64_t depth, std::uint64_t layers,
                                  std::uint64_t row_length, std::uint64_t image_height,
                                  std::uint64_t block_width, std::uint64_t block_height,
                                  std::uint64_t block_bytes) {
    if (!width || !height || !depth || !layers || !block_width || !block_height || !block_bytes)
        return 0;
    const auto row_texels = row_length ? row_length : width;
    const auto slice_texels = image_height ? image_height : height;
    if (row_texels < width || slice_texels < height) return 0;
    const auto row_bytes = CeilBlocks(row_texels, block_width) * block_bytes;
    const auto slice_bytes = CeilBlocks(slice_texels, block_height) * row_bytes;
    return (depth * layers - 1) * slice_bytes +
           (CeilBlocks(height, block_height) - 1) * row_bytes +
           CeilBlocks(width, block_width) * block_bytes;
}
} // namespace Vulkan::BufferCopyPolicy
