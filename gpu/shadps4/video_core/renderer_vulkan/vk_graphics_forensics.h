// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "video_core/renderer_vulkan/vk_graphics_compat.h"
// Lightweight cross-translation-unit counters. Do not allocate/read back GPU
// memory from the render path. They are included in the normal Android log,
// even if a later GPU/Android crash prevents a graceful shutdown.
namespace Vulkan::GraphicsForensics {
enum class Event : std::size_t {
    ImageAbsent, ImageUnreadable, ImageWrongSize, ImageAmbiguous,
    StencilReadback, ImageReadback, TexelMissMemoHit,
    ComputeCopySrcFallback, ComputeCopyDstFallback, ComputeCopyNative,
    ComputeCopyUnsupported, GeneralBarrierKept, GeneralBarrierSkipped,
    TextureMemoHit, TextureMemoMiss, TextureMemoDisabled,
    AttachmentlessPass, AttachmentlessScaleBlocked, HtileExpanded,
    ComputeCopyShapeMismatch, ShaderSharpRecovered,
    Depth16Copy, Depth16CopyRejected, Depth16SampleQueued, Depth16SampleChecked,
    Depth16SampleMismatch, Depth32Copy, Depth32BufferOnly, Depth32CopyRejected,
    Depth32SampleQueued, Depth32SampleChecked, Depth32SampleMismatch, Depth32TextureBound,
    DrawBatchFlush, DrawBatchPassSplit, Depth32LinearReuse, Depth32VisibleTiling,
    DrawBatchBoundaryFlush, DrawPipelineBindReused, DrawVertexLayoutReused,
    DrawVertexStreamsReused, DrawIndexBindReused, SceneVrsDraw, DepthFragmentStageOmitted, SceneVrsScaledDraw, SceneVrsScaledCandidate, Count
};
inline constexpr std::array<const char*, static_cast<std::size_t>(Event::Count)> Names{
    "image_absent","image_unreadable","image_size_mismatch","image_ambiguous",
    "stencil_readback","image_readback","texel_miss_memo_hit",
    "copy_src_fallback","copy_dst_fallback","copy_native",
    "copy_unsupported","range_barrier_kept","range_barrier_skipped",
    "texture_memo_hit","texture_memo_miss","texture_memo_disabled",
    "attachmentless_pass","attachmentless_scale_blocked","htile_expanded",
    "copy_shape_mismatch","sharp_shift_recovered",
    "depth16_copy","depth16_copy_rejected","depth16_sample_queued","depth16_sample_checked",
    "depth16_sample_mismatch","depth32_copy","depth32_buffer_only","depth32_copy_rejected",
    "depth32_sample_queued","depth32_sample_checked","depth32_sample_mismatch","depth32_texture_bound",
    "draw_batch_flush","draw_batch_pass_split","depth32_linear_reuse","depth32_visible_tiling",
    "draw_batch_boundary_flush","draw_pipeline_bind_reused","draw_vertex_layout_reused",
    "draw_vertex_streams_reused","draw_index_bind_reused","scene_vrs_2x2_draws",
    "depth_fragment_stage_omitted","scene_vrs_scaled_draws","scene_vrs_scaled_candidates"
};
inline std::array<std::atomic<std::uint64_t>, Names.size()> Counts{};
inline std::uint64_t Note(Event event) noexcept {
    return Counts[static_cast<std::size_t>(event)].fetch_add(1, std::memory_order_relaxed) + 1;
}
inline std::uint64_t Read(Event event) noexcept {
    return Counts[static_cast<std::size_t>(event)].load(std::memory_order_relaxed);
}
inline bool Enabled() noexcept {
    static const bool enabled = [] {
        const char* env = std::getenv("BB_GPU_FORENSICS");
        return env ? env[0] != '0' : GraphicsCompat::AndroidBuild;
    }();
    return enabled;
}
inline void Snapshot(std::uint64_t frame,
                     bool local_texture_sets = GraphicsCompat::LocalTextureSets(
                         std::getenv("BB_TEXTURE_SET_LOCAL"))) {
    constexpr std::uint64_t interval = GraphicsCompat::AndroidBuild ? 1200 : 240;
    if (!Enabled() || (frame != 1 && frame % interval != 0)) return;
    const char* ranges = std::getenv("BB_RANGE_BARRIERS");
    const char* cubes = std::getenv("BB_CUBE_LOD_RANGE");
    if (frame == 1) {
        std::printf("GPU_FORENSICS settings version=4 range_barriers=%d cube_lod=%d "
                    "texture_set_local=%d forensic=%d "
                    "driver_unchanged=1 (override with BB_RANGE_BARRIERS, "
                    "BB_CUBE_LOD_RANGE, BB_TEXTURE_SET_LOCAL)\n",
                    GraphicsCompat::RangeBarriers(ranges),
                    GraphicsCompat::CubeLodMode(cubes),
                    local_texture_sets, Enabled());
    }
    std::printf("GPU_FORENSICS snapshot version=4 frame=%llu",
                static_cast<unsigned long long>(frame));
    for (std::size_t i = 0; i < Counts.size(); ++i) {
        std::printf(" %s=%llu", Names[i],
                    static_cast<unsigned long long>(Counts[i].load(std::memory_order_relaxed)));
    }
    std::printf("\n");
    std::fflush(stdout);
}
} // namespace Vulkan::GraphicsForensics
