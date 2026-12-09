// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <vulkan/vulkan.hpp>

namespace Vulkan {

inline bool RenderingAreaContains(vk::Rect2D area, vk::Rect2D scissor) {
    return scissor.offset.x >= area.offset.x && scissor.offset.y >= area.offset.y &&
           int64_t(scissor.offset.x) + scissor.extent.width <=
               int64_t(area.offset.x) + area.extent.width &&
           int64_t(scissor.offset.y) + scissor.extent.height <=
               int64_t(area.offset.y) + area.extent.height;
}

inline vk::Rect2D RestrictedRenderArea(vk::Extent2D extent, vk::Rect2D scissor,
                                       bool depth_atlas) {
    const vk::Rect2D full{{0, 0}, extent};
    if (!scissor.extent.width || !scissor.extent.height || !RenderingAreaContains(full, scissor)) {
        return full;
    }
    // Group slightly different scissors over the same atlas tile. The stricter
    // guest scissor still controls rasterization.
    const uint32_t alignment = depth_atlas ? 64 : 16;
    const uint32_t x = uint32_t(scissor.offset.x) / alignment * alignment;
    const uint32_t y = uint32_t(scissor.offset.y) / alignment * alignment;
    const uint32_t right = std::min(full.extent.width,
        (uint32_t(scissor.offset.x) + scissor.extent.width + alignment - 1) / alignment * alignment);
    const uint32_t bottom = std::min(full.extent.height,
        (uint32_t(scissor.offset.y) + scissor.extent.height + alignment - 1) / alignment * alignment);
    const uint64_t full_pixels = uint64_t(extent.width) * extent.height;
    const uint64_t allowed = depth_atlas ? full_pixels / 2 : full_pixels * 15 / 16;
    if (uint64_t(right - x) * (bottom - y) > allowed) {
        return full;
    }
    return {{int32_t(x), int32_t(y)}, {right - x, bottom - y}};
}

inline vk::Rect2D DepthAtlasRenderArea(vk::Extent2D extent, vk::Rect2D scissor) {
    return RestrictedRenderArea(extent, scissor, true);
}

inline bool DriveclubGbufferExtent(vk::Extent2D extent) {
    return extent == vk::Extent2D{640, 360} || extent == vk::Extent2D{768, 512};
}

// Keep each attachment stage's history until a dependency includes both its
// reads and writes in the destination scope. A -> B -> A is still a hazard.
// Native identities are VkImages rather than VkImageViews so alternate views
// of a backing (including different aspects of D32S8) cannot bypass ordering.
class RenderingAttachmentHistory {
public:
    bool NeedsDependency(std::span<const vk::Image> next) const {
        if (next.empty()) {
            return false;
        }
        return unknown || used + next.size() > images.size() ||
               std::ranges::any_of(next, [&](vk::Image image) {
                   return !image || std::ranges::find(Previous(), image) != Previous().end();
               });
    }

    void Record(std::span<const vk::Image> next, bool synchronized) {
        if (synchronized) {
            used = 0;
            unknown = false;
        }
        for (vk::Image image : next) {
            if (!image || used == images.size()) {
                unknown = true;
            } else if (std::ranges::find(Previous(), image) == Previous().end()) {
                images[used++] = image;
            }
        }
    }

    void RecordExternal() { unknown = true; }

private:
    std::span<const vk::Image> Previous() const { return {images.data(), used}; }
    std::array<vk::Image, 64> images{};
    std::size_t used = 0;
    bool unknown = true;
};

// Dynamic rendering does not order attachment stores from an earlier instance
// against loads/clears in a later one, even when both use the same views/layouts.
// Image tracking can omit a same-layout attachment transition so consecutive
// draws remain in one pass. Supply the missing dependency at the actual pass
// boundary, rather than adding a barrier to every draw or every shader access.
// Use a memory barrier: different views may name overlapping image subresources.
inline vk::MemoryBarrier2 RenderingBoundaryBarrier(
    std::span<const vk::RenderingAttachmentInfo> color_attachments,
    const vk::RenderingAttachmentInfo* depth_attachment,
    const vk::RenderingAttachmentInfo* stencil_attachment) {
    vk::MemoryBarrier2 barrier{};
    for (const auto& color : color_attachments) {
        if (!color.imageView) {
            continue;
        }
        barrier.srcStageMask |= vk::PipelineStageFlagBits2::eColorAttachmentOutput;
        barrier.srcAccessMask |= vk::AccessFlagBits2::eColorAttachmentWrite;
        barrier.dstStageMask |= vk::PipelineStageFlagBits2::eColorAttachmentOutput;
        barrier.dstAccessMask |= vk::AccessFlagBits2::eColorAttachmentRead |
                                 vk::AccessFlagBits2::eColorAttachmentWrite;
    }
    const auto add_depth_stencil = [&](const vk::RenderingAttachmentInfo* attachment, bool depth) {
        if (!attachment || !attachment->imageView) {
            return;
        }
        // Stores execute in late tests; draws may write in early or late tests,
        // including when STORE_OP_NONE omits a store at the end of the instance.
        constexpr auto tests = vk::PipelineStageFlagBits2::eEarlyFragmentTests |
                               vk::PipelineStageFlagBits2::eLateFragmentTests;
        barrier.srcStageMask |= tests;
        barrier.srcAccessMask |= vk::AccessFlagBits2::eDepthStencilAttachmentWrite;
        barrier.dstStageMask |= tests;
        barrier.dstAccessMask |= vk::AccessFlagBits2::eDepthStencilAttachmentRead;
        const auto layout = attachment->imageLayout;
        const bool read_only =
            layout == vk::ImageLayout::eReadOnlyOptimal ||
            layout == vk::ImageLayout::eDepthStencilReadOnlyOptimal ||
            (depth ? (layout == vk::ImageLayout::eDepthReadOnlyOptimal ||
                      layout == vk::ImageLayout::eDepthReadOnlyStencilAttachmentOptimal)
                   : (layout == vk::ImageLayout::eStencilReadOnlyOptimal ||
                      layout == vk::ImageLayout::eDepthAttachmentStencilReadOnlyOptimal));
        // A writable layout allows draw writes even without a store. Conversely,
        // STORE and DONT_CARE are writes even when the aspect has a read-only layout.
        if (!read_only || attachment->loadOp == vk::AttachmentLoadOp::eClear ||
            attachment->storeOp != vk::AttachmentStoreOp::eNone) {
            barrier.dstAccessMask |= vk::AccessFlagBits2::eDepthStencilAttachmentWrite;
        }
    };
    add_depth_stencil(depth_attachment, true);
    add_depth_stencil(stencil_attachment, false);
    return barrier;
}

} // namespace Vulkan
