// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <span>
#include <vulkan/vulkan.hpp>

namespace Vulkan {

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
