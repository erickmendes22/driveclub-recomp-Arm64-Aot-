#include "bbport_android_adpf.h"
#include "../../../shim/bbport_diagnostics.h"
// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "bbport_android_perf.h"
#ifdef __ANDROID__
#include "bbport_android_draw_affinity.h"
#endif
#include "bbport_frame_info.h"
#include "bbport_cpu.h"
#include <thread>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <unordered_map>
#ifndef _WIN32
#include <dlfcn.h>
#endif
#include <functional>

#include "bbport_copy.h"
#include "video_core/renderer_vulkan/vk_gpu_profiler.h"
#include "bbport_toggles.h"
#include "common/assert.h"
#include "common/debug.h"
#include "common/thread.h"
#include "imgui/renderer/texture_manager.h"
#include "video_core/renderer_vulkan/rendering_boundary.h"
#include "video_core/renderer_vulkan/gpu_timestamp_coverage.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_reflex.h"
#include "bbport_threads.h"

extern "C" void bbgpu_print_recent_passes(void);
extern "C" void bbgpu_note_device_lost(void);

namespace VideoCore {
bool FewerBarriers(); // texture_cache/image.cpp
}

namespace Vulkan {

#ifdef __ANDROID__
class AndroidQueueTiming {
public:
    explicit AndroidQueueTiming(const Instance& instance, u32 valid_bits)
        : device{instance.GetDevice()}, coverage{valid_bits},
          timestamp_mask{~u64{0} >> (64 - valid_bits)} {
        const vk::QueryPoolCreateInfo info{
            .queryType = vk::QueryType::eTimestamp,
            .queryCount = Slots * 2,
        };
        auto [result, query_pool] = device.createQueryPoolUnique(info);
        if (result == vk::Result::eSuccess) {
            pool = std::move(query_pool);
            period_ns = instance.GetPhysicalDevice().getProperties().limits.timestampPeriod;
            stats.available = period_ns > 0.0;
        }
    }

    void Begin(vk::CommandBuffer commands) {
        recording = stats.available && stats.pending < Slots;
        if (recording) {
            const u32 query = ((tail + stats.pending) % Slots) * 2;
            commands.resetQueryPool(*pool, query, 2);
            commands.writeTimestamp2(vk::PipelineStageFlagBits2::eTopOfPipe, *pool, query);
        } else if (stats.available) {
            ++stats.skipped;
        }
    }

    void End(vk::CommandBuffer commands, u64 tick) {
        if (!recording) {
            return;
        }
        const u32 slot = (tail + stats.pending) % Slots;
        commands.writeTimestamp2(vk::PipelineStageFlagBits2::eAllCommands, *pool, slot * 2 + 1);
        ticks[slot] = tick;
        ++stats.pending;
    }

    struct PassKey {
        u64 fragment_hash;
        u32 width;
        u32 height;
        u32 colors;
        bool partial_area;
        bool operator==(const PassKey&) const = default;
    };

    std::optional<u32> BeginSample(Scheduler& scheduler, Scheduler::SampledWork work, u32 interval) {
        // Sample individual operations without forcing completion of a frame.
        if (!stats.available || (++sample_sequence[u32(work)] % interval) != 0 ||
            samples_pending == Slots) {
            return std::nullopt;
        }
        if (!sample_pool) {
            const vk::QueryPoolCreateInfo info{.queryType = vk::QueryType::eTimestamp,
                                               .queryCount = Slots * 2};
            auto [result, created] = device.createQueryPoolUnique(info);
            if (result != vk::Result::eSuccess) {
                return std::nullopt;
            }
            sample_pool = std::move(created);
        }
        const u32 slot = (sample_tail + samples_pending) % Slots;
        samples[slot] = {~u64{0}, work, {}};
        ++samples_pending;
        scheduler.Record([pool = *sample_pool, query = slot * 2](vk::CommandBuffer commands) {
            commands.resetQueryPool(pool, query, 2);
            commands.writeTimestamp2(vk::PipelineStageFlagBits2::eAllCommands, pool, query);
        });
        return slot;
    }

    void NamePass(u32 slot, PassKey pass) {
        samples[slot].pass = pass;
    }

    void EndSample(Scheduler& scheduler, u32 slot) {
        scheduler.Record([pool = *sample_pool, query = slot * 2 + 1](vk::CommandBuffer commands) {
            commands.writeTimestamp2(vk::PipelineStageFlagBits2::eAllCommands, pool, query);
        });
        samples[slot].tick = scheduler.CurrentTick();
    }

    Scheduler::QueueTimingStats Read(const Semaphore& semaphore) {
        using Clock = std::chrono::steady_clock;
        const auto start = Clock::now();
        while (stats.pending) {
            const u32 contiguous = std::min(stats.pending, Slots - tail);
            u32 ready = 0;
            while (ready < contiguous && semaphore.IsFree(ticks[tail + ready])) {
                ++ready;
            }
            if (!ready) {
                break;
            }
            const auto result = device.getQueryPoolResults(*pool, tail * 2, ready * 2,
                ready * 2 * sizeof(u64), results.data(), sizeof(u64), vk::QueryResultFlagBits::e64);
            if (result != vk::Result::eSuccess) {
                break;
            }
            for (u32 i = 0; i < ready; ++i) {
                coverage.Add(results[i * 2], results[i * 2 + 1]);
            }
            tail = (tail + ready) % Slots;
            stats.pending -= ready;
            stats.completed += ready;
        }
        stats.gpu_span_ms = double(coverage.Ticks()) * period_ns / 1e6;
        while (samples_pending && semaphore.IsFree(samples[sample_tail].tick)) {
            const auto result = device.getQueryPoolResults(
                *sample_pool, sample_tail * 2, 2, 2 * sizeof(u64), results.data(), sizeof(u64),
                vk::QueryResultFlagBits::e64);
            if (result != vk::Result::eSuccess) {
                break;
            }
            const u32 mode = u32(samples[sample_tail].work);
            const double duration = double((results[1] - results[0]) & timestamp_mask) *
                                    period_ns / 1e6;
            stats.work_ms[mode] += duration;
            ++stats.work_samples[mode];
            if (const auto& pass = samples[sample_tail].pass; pass) {
                const auto it = std::ranges::find(pass_timings, *pass, &PassTiming::pass);
                if (it != pass_timings.end()) {
                    it->ms += duration;
                    ++it->count;
                } else if (pass_timings.size() < 256) {
                    pass_timings.push_back({*pass, duration, 1});
                }
            }
            sample_tail = (sample_tail + 1) % Slots;
            --samples_pending;
        }
        stats.waiting_ms = double(waiting_ns.load(std::memory_order_relaxed)) / 1e6;
        stats.submit_lock_ms = double(submit_lock_ns.load(std::memory_order_relaxed)) / 1e6;
        stats.submit_driver_ms = double(submit_driver_ns.load(std::memory_order_relaxed)) / 1e6;
        stats.query_cpu_ms += std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        return stats;
    }

    void ReportPasses(u32 frames) {
        if (frames == 0) {
            pass_timings.clear();
            return;
        }
        std::ranges::sort(pass_timings, std::greater{}, &PassTiming::ms);
        for (const auto& timing : std::span{pass_timings}.first(std::min<size_t>(8, pass_timings.size()))) {
            const auto& pass = timing.pass;
            std::printf("PERF_GPU_PASS_DETAIL frames=%u size=%ux%u colors=%u ps=%016llx "
                        "sample_ms=%.3f samples=%u partial_area=%u\n",
                        frames, pass.width, pass.height, pass.colors,
                        static_cast<unsigned long long>(pass.fragment_hash),
                        timing.ms / timing.count, timing.count, u32(pass.partial_area));
        }
        pass_timings.clear();
    }

    std::atomic<u64> waiting_ns{};
    std::atomic<u64> submit_lock_ns{};
    std::atomic<u64> submit_driver_ns{};

private:
    static constexpr u32 Slots = 128;
    vk::Device device;
    vk::UniqueQueryPool pool;
    Scheduler::QueueTimingStats stats{};
    GpuTimestampCoverage coverage;
    const u64 timestamp_mask;
    double period_ns{};
    std::array<u64, Slots> ticks{};
    std::array<u64, Slots * 2> results{};
    u32 tail{};
    bool recording{};
    struct Sample {
        u64 tick;
        Scheduler::SampledWork work;
        std::optional<PassKey> pass;
    };
    struct PassTiming {
        PassKey pass;
        double ms;
        u32 count;
    };
    vk::UniqueQueryPool sample_pool;
    std::array<Sample, Slots> samples{};
    std::array<u32, Scheduler::SampledWorkCount> sample_sequence{};
    u32 sample_tail{}, samples_pending{};
    std::vector<PassTiming> pass_timings;
};

void Scheduler::EnableQueueTiming() {
    BbAndroidPerf::enabled.store(true, std::memory_order_relaxed);
    const auto families = instance.GetPhysicalDevice().getQueueFamilyProperties();
    const auto valid_bits = families[instance.GetGraphicsQueueFamilyIndex()].timestampValidBits;
    const char* setting = std::getenv("BB_ANDROID_QUEUE_TIMING");
    if (!queue_timing && valid_bits && !(setting && setting[0] == '0')) {
        queue_timing = std::make_unique<AndroidQueueTiming>(instance, valid_bits);
    }
}

Scheduler::QueueTimingStats Scheduler::ReadQueueTiming() {
    return queue_timing ? queue_timing->Read(work_semaphore) : QueueTimingStats{};
}

u64 Scheduler::TimelineWaitNanoseconds() const {
    return queue_timing ? queue_timing->waiting_ns.load(std::memory_order_relaxed) : 0;
}

void Scheduler::ReportSampledRenderPasses(u32 frames) {
    if (queue_timing) {
        queue_timing->ReportPasses(frames);
    }
}

std::optional<u32> Scheduler::BeginDepthCopyTiming(bool reused_linear, bool visible_coverage) {
    // Depth copies need an out-of-rendering transfer. Only start a sample
    // after any natural render-pass sample has closed.
    EndRendering();
    const auto kind = visible_coverage ? SampledWork::VisibleDepthCopy :
                      reused_linear ? SampledWork::ReusedDepthCopy : SampledWork::DepthCopy;
    return queue_timing ? queue_timing->BeginSample(*this, kind, 17) : std::nullopt;
}

void Scheduler::EndDepthCopyTiming(u32 slot) {
    queue_timing->EndSample(*this, slot);
}

std::optional<u32> Scheduler::BeginTemporalTiming(SampledWork work) {
    return queue_timing ? queue_timing->BeginSample(*this, work, 17) : std::nullopt;
}

void Scheduler::EndTemporalTiming(u32 slot) {
    queue_timing->EndSample(*this, slot);
}
#endif

std::mutex Scheduler::submit_mutex;

Scheduler::Scheduler(const Instance& instance, bool threaded_recording)
    : instance{instance}, work_semaphore{instance}, command_pool{instance, &work_semaphore} {
#ifdef __ANDROID__
    if (threaded_recording && instance.PreferFastRecordingCores() &&
        BbThreads::AndroidRecordingAffinityEnabled()) {
        // Start upload workers before a restricted recorder can initialize the
        // copy pool. New threads inherit the CPU mask of their creator.
        (void)BbCopy::Enabled();
    }
#endif
    // bbport: BB_VK_RECORD_THREAD=0 records on the calling thread.
    const char* env = std::getenv("BB_VK_RECORD_THREAD");
    if (threaded_recording && !(env && env[0] == '0')) {
        record_chunk = AcquireChunk();
        recorder_thread = std::jthread(std::bind_front(&Scheduler::RecorderThread, this));
        recording_threaded = true;
    }
#if TRACY_GPU_ENABLED
    profiler_scope = reinterpret_cast<tracy::VkCtxScope*>(std::malloc(sizeof(tracy::VkCtxScope)));
#endif
    AllocateWorkerCommandBuffers();
    priority_pending_ops_thread =
        std::jthread(std::bind_front(&Scheduler::PriorityPendingOpsThread, this));
}

Scheduler::~Scheduler() {
    if (recorder_thread.joinable()) {
        SyncRecording();
        recorder_thread.request_stop();
        recorder_cv.notify_all();
        recorder_thread.join();
    }
#if TRACY_GPU_ENABLED
    std::free(profiler_scope);
#endif
}

void Scheduler::BeginRendering(const RenderState& new_state, [[maybe_unused]] u64 fragment_hash,
                               [[maybe_unused]] const vk::Rect2D* draw_scissor) {
    BB_PIPE_CHECK_OBJ("Scheduler::BeginRendering", static_cast<const void*>(this));
    const bool same_state = is_rendering && render_state == new_state;
    const vk::Rect2D full_area{{0, 0}, {new_state.width, new_state.height}};
    auto area = full_area;
#ifdef __ANDROID__
    const bool area_compatible = !open_depth_area.extent.width ||
        (draw_scissor && RenderingAreaContains(open_depth_area, *draw_scissor));
    if (same_state && !area_compatible) {
        // This scissor sequence needs the full attachment. Remember the failed
        // area so it doesn't repeatedly open an extra STORE/LOAD boundary.
        depth_area_reopens[depth_area_reopen_cursor++ % depth_area_reopens.size()] =
            {new_state.num_color_attachments ? new_state.color_attachments[0].image_view :
                                                new_state.depth_stencil_attachment.image_view,
             open_depth_area};
        (new_state.num_color_attachments ? BbAndroidPerf::color_area_reopens :
             BbAndroidPerf::depth_atlas_area_reopens).fetch_add(1, std::memory_order_relaxed);
    }
    if (same_state && area_compatible) {
        return;
    }
    static const bool attachment_order = [] {
        const char* value = std::getenv("BB_ANDROID_ATTACHMENT_BOUNDARIES");
        return !value || value[0] != '0';
    }();
    if (attachment_order && is_rendering && area_compatible &&
        render_state.CanContinueAfterClear(new_state)) {
        render_state = new_state;
        BbAndroidPerf::contiguous_clear_passes.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    const bool driveclub_gbuffer = new_state.num_color_attachments == 3 && draw_scissor &&
                                   !is_out_of_band && new_state.num_layers == 1 &&
                                   DriveclubGbufferExtent(full_area.extent);
    if (attachment_order && is_rendering && !open_depth_area.extent.width &&
        driveclub_gbuffer) {
        // Both instances address exactly the same views in the same layouts.
        // Keep the tile contents and execute the guest's explicit clears there.
        const auto driver = instance.GetDriverID();
        const auto& depth = new_state.depth_stencil_attachment;
        const auto colors = std::span{new_state.color_attachments}.first(3);
        const bool writable_depth = !depth.depth_clear ||
            (depth.has_depth && depth.image_view &&
             (depth.image_layout == vk::ImageLayout::eDepthAttachmentOptimal ||
              depth.image_layout == vk::ImageLayout::eDepthStencilAttachmentOptimal ||
              depth.image_layout == vk::ImageLayout::eDepthAttachmentStencilReadOnlyOptimal));
        const bool writable_stencil = !depth.stencil_clear ||
            (depth.has_stencil && depth.image_view &&
             (depth.image_layout == vk::ImageLayout::eStencilAttachmentOptimal ||
              depth.image_layout == vk::ImageLayout::eDepthStencilAttachmentOptimal ||
              depth.image_layout == vk::ImageLayout::eDepthReadOnlyStencilAttachmentOptimal));
        if ((driver == vk::DriverId::eMesaTurnip || driver == vk::DriverId::eQualcommProprietary) &&
            writable_depth && writable_stencil && std::ranges::all_of(colors, [](const auto& c) {
                return c.image_view && c.image_layout == vk::ImageLayout::eColorAttachmentOptimal;
            }) && render_state.WithoutClears() == new_state.WithoutClears()) {
            std::array<vk::ClearAttachment, 4> clears{};
            u32 count = 0;
            for (u32 i = 0; i < colors.size(); ++i) {
                if (colors[i].is_clear) {
                    clears[count++] = {.aspectMask = vk::ImageAspectFlagBits::eColor,
                                       .colorAttachment = i,
                                       .clearValue = vk::ClearValue{
                                           .color = vk::ClearColorValue{.uint32 = colors[i].clear_value}}};
                }
            }
            if (depth.depth_clear || depth.stencil_clear) {
                vk::ImageAspectFlags aspects;
                if (depth.depth_clear) {
                    aspects |= vk::ImageAspectFlagBits::eDepth;
                }
                if (depth.stencil_clear) {
                    aspects |= vk::ImageAspectFlagBits::eStencil;
                }
                clears[count++] = {.aspectMask = aspects, .clearValue = vk::ClearValue{
                    .depthStencil = {.depth = std::bit_cast<float>(depth.clear_value[0]),
                                     .stencil = depth.clear_value[1]}}};
            }
            if (count) {
                Record([clears, count, full_area](vk::CommandBuffer cmd) {
                    const vk::ClearRect region{.rect = full_area, .baseArrayLayer = 0, .layerCount = 1};
                    cmd.clearAttachments(std::span{clears}.first(count), region);
                });
                render_state = new_state;
                BbAndroidPerf::gbuffer_inline_clears.fetch_add(1, std::memory_order_relaxed);
                return;
            }
        }
    }
    if (driveclub_gbuffer) {
        BbAndroidPerf::gbuffer_boundaries.fetch_add(1, std::memory_order_relaxed);
    }
    if (draw_scissor && !same_state && !is_out_of_band && new_state.num_layers == 1) {
        const auto& target = new_state.depth_stencil_attachment;
        const auto colors = std::span{new_state.color_attachments}.first(new_state.num_color_attachments);
        const bool depth_atlas = colors.empty() && target.image && target.image_view &&
            target.has_depth && new_state.width == 2048 && new_state.height == 4096;
        const bool gbuffer = driveclub_gbuffer && *draw_scissor != full_area &&
            std::ranges::all_of(colors, [](const RenderAttachment& color) {
                return color.image_view && !color.is_clear;
            });
        if ((depth_atlas || gbuffer) && !target.depth_clear && !target.stencil_clear) {
            auto& candidates = depth_atlas ? BbAndroidPerf::depth_atlas_area_candidates :
                                             BbAndroidPerf::color_area_candidates;
            candidates.fetch_add(1, std::memory_order_relaxed);
            static const bool restrict_atlas = [] {
                const char* value = std::getenv("BB_ANDROID_DEPTH_ATLAS_AREA");
                return !value || value[0] != '0';
            }();
            static const bool restrict_gbuffer = [] {
                const char* value = std::getenv("BB_ANDROID_GBUFFER_AREA");
                return !value || value[0] != '0';
            }();
            const auto driver = instance.GetDriverID();
            if ((depth_atlas ? restrict_atlas : restrict_gbuffer) &&
                (driver == vk::DriverId::eMesaTurnip || driver == vk::DriverId::eQualcommProprietary)) {
                const auto region = RestrictedRenderArea(full_area.extent, *draw_scissor, depth_atlas);
                const auto view = depth_atlas ? target.image_view : colors[0].image_view;
                const auto reopened = [&](const DepthAreaReopen& entry) {
                    return entry.view == view && entry.area == region;
                };
                if (region != full_area && std::ranges::none_of(depth_area_reopens, reopened)) {
                    area = region;
                    auto& count = depth_atlas ? BbAndroidPerf::depth_atlas_area_passes :
                                                BbAndroidPerf::color_area_passes;
                    auto& pixels = depth_atlas ? BbAndroidPerf::depth_atlas_pixels_excluded :
                                                 BbAndroidPerf::color_area_pixels_excluded;
                    count.fetch_add(1, std::memory_order_relaxed);
                    pixels.fetch_add(u64(full_area.extent.width) * full_area.extent.height -
                                     u64(area.extent.width) * area.extent.height,
                                     std::memory_order_relaxed);
                }
            }
        }
    }
#else
    if (same_state) {
        return;
    }
#endif
    EndRendering();
    is_rendering = true;
    render_state = new_state;
#ifdef __ANDROID__
    open_depth_area = area != full_area ? area : vk::Rect2D{};
#endif
    if (render_state.num_color_attachments > 0) {
        BbFrame::NoteRender(render_state.width, render_state.height);
    }

    std::array<vk::RenderingAttachmentInfo, 8> color_attachments;
    for (u32 i = 0; i < render_state.num_color_attachments; ++i) {
        const auto& cb = render_state.color_attachments[i];
        color_attachments[i] = vk::RenderingAttachmentInfo{
            .imageView = cb.image_view,
            .imageLayout = cb.image_layout,
            .loadOp = cb.is_clear ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eLoad,
            .storeOp = vk::AttachmentStoreOp::eStore,
            .clearValue = vk::ClearValue{.color = vk::ClearColorValue{.uint32 = cb.clear_value}},
        };
    }

    const auto& db = render_state.depth_stencil_attachment;
    // bbport: BB_FEWER_BARRIERS: an aspect a read-only layout cannot write is not stored either (STORE writes even
    // when no draw did), so the target's barriers can treat the pass as reads only.
    const bool fewer = VideoCore::FewerBarriers();
    const bool depth_read_only = fewer && !db.depth_clear &&
                                 (db.image_layout == vk::ImageLayout::eDepthStencilReadOnlyOptimal ||
                                  db.image_layout == vk::ImageLayout::eDepthReadOnlyOptimal ||
                                  db.image_layout == vk::ImageLayout::eDepthReadOnlyStencilAttachmentOptimal);
    const bool stencil_read_only =
        fewer && !db.stencil_clear &&
        (db.image_layout == vk::ImageLayout::eDepthStencilReadOnlyOptimal ||
         db.image_layout == vk::ImageLayout::eStencilReadOnlyOptimal ||
         db.image_layout == vk::ImageLayout::eDepthAttachmentStencilReadOnlyOptimal);
    const vk::RenderingAttachmentInfo depth_attachment = {
        .imageView = db.image_view,
        .imageLayout = db.image_layout,
        .loadOp = db.depth_clear ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eLoad,
        .storeOp = depth_read_only ? vk::AttachmentStoreOp::eNone : vk::AttachmentStoreOp::eStore,
        .clearValue =
            vk::ClearValue{.depthStencil = vk::ClearDepthStencilValue{.depth = std::bit_cast<float>(
                                                                          db.clear_value[0])}},
    };
    const vk::RenderingAttachmentInfo stencil_attachment = {
        .imageView = db.image_view,
        .imageLayout = db.image_layout,
        .loadOp = db.stencil_clear ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eLoad,
        .storeOp = stencil_read_only ? vk::AttachmentStoreOp::eNone : vk::AttachmentStoreOp::eStore,
        .clearValue = vk::ClearValue{.depthStencil =
                                         vk::ClearDepthStencilValue{.stencil = db.clear_value[1]}},
    };

    auto colors = std::span<const vk::RenderingAttachmentInfo>{color_attachments.data(),
                                                              render_state.num_color_attachments};
    const auto* depth = db.has_depth ? &depth_attachment : nullptr;
    const auto* stencil = db.has_stencil ? &stencil_attachment : nullptr;
#ifdef __ANDROID__
    bool depth_synchronized = false;
    if (attachment_order && !is_out_of_band) {
        std::array<vk::Image, 8> active_colors{};
        u32 count = 0;
        for (u32 i = 0; i < colors.size(); ++i) {
            if (colors[i].imageView) {
                active_colors[count++] = render_state.color_attachments[i].image;
            }
        }
        const auto color_images = std::span{active_colors}.first(count);
        const auto depth_images = std::span{&db.image, (depth || stencil) && db.image_view ? 1u : 0u};
        const bool color_synchronized = color_history.NeedsDependency(color_images);
        depth_synchronized = depth_stencil_history.NeedsDependency(depth_images);
        color_history.Record(color_images, color_synchronized);
        depth_stencil_history.Record(depth_images, depth_synchronized);
        if (!color_synchronized) {
            colors = {};
        }
        if (!depth_synchronized) {
            depth = nullptr;
            stencil = nullptr;
        }
        if ((!color_images.empty() || !depth_images.empty()) &&
            !color_synchronized && !depth_synchronized) {
            BbAndroidPerf::disjoint_render_boundaries.fetch_add(1, std::memory_order_relaxed);
        }
    }
#endif
    auto boundary_barrier = RenderingBoundaryBarrier(colors, depth, stencil);
#ifdef __ANDROID__
    // A dependency retires the entire history of this attachment class.
    // Cover later writes as well, even if this pass only reads depth/stencil.
    if (depth_synchronized) {
        boundary_barrier.dstAccessMask |= vk::AccessFlagBits2::eDepthStencilAttachmentWrite;
    }
#endif
    if (boundary_barrier.dstStageMask) {
        // The early return above keeps consecutive draws in the same instance.
        // An overlapping reopening needs ordering even when layout/access
        // tracking still describes the same target.
        if (!recording_threaded) {
            current_cmdbuf.pipelineBarrier2(
                vk::DependencyInfo{.memoryBarrierCount = 1, .pMemoryBarriers = &boundary_barrier});
        } else {
            Record([boundary_barrier](vk::CommandBuffer cmdbuf) {
                cmdbuf.pipelineBarrier2(
                    vk::DependencyInfo{.memoryBarrierCount = 1, .pMemoryBarriers = &boundary_barrier});
            });
        }
        // Boot's color-only passes must not consume the depth/stencil evidence.
        // Keep two examples and four aggregate milestones per aspect combination.
        const u32 aspects = u32(render_state.num_color_attachments != 0) |
                            (u32(db.has_depth) << 1) | (u32(db.has_stencil) << 2);
        static std::array<std::atomic<unsigned long long>, 8> boundary_reports{};
        const auto count = boundary_reports[aspects].fetch_add(1, std::memory_order_relaxed) + 1;
        if (count <= 2 || count == 4096 || count == 65536 || count == 1048576 ||
            count == 16777216) {
            std::printf("GPU: rendering boundary dependency: color=%u depth=%u stencil=%u "
                        "size=%ux%u src_stages=%#llx dst_stages=%#llx aspect_total=%llu "
                        "(bounded per aspect combination)\n",
                        u32(render_state.num_color_attachments), u32(db.has_depth), u32(db.has_stencil),
                        render_state.width, render_state.height,
                        static_cast<unsigned long long>(
                            VkPipelineStageFlags2(boundary_barrier.srcStageMask)),
                        static_cast<unsigned long long>(
                            VkPipelineStageFlags2(boundary_barrier.dstStageMask)), count);
        }
    }

    const vk::RenderingInfo rendering_info = {
        .renderArea = area,
        .layerCount = render_state.num_layers,
        .colorAttachmentCount = render_state.num_color_attachments,
        .pColorAttachments = color_attachments.data(),
        .pDepthAttachment = db.has_depth ? &depth_attachment : nullptr,
        .pStencilAttachment = db.has_stencil ? &stencil_attachment : nullptr,
    };

#ifdef __ANDROID__
    if (queue_timing && !is_out_of_band) {
        const u32 color_count = render_state.num_color_attachments;
        const auto kind = color_count == 0 ? SampledWork::NoColorPass :
                          color_count == 1 ? SampledWork::ColorPass : SampledWork::MultiColorPass;
        render_timing_slot = queue_timing->BeginSample(*this, kind, 97);
        if (render_timing_slot) {
            queue_timing->NamePass(
                *render_timing_slot, {fragment_hash, render_state.width, render_state.height,
                                      color_count, area != full_area});
        }
    }
#endif
    if (!recording_threaded) {
        current_cmdbuf.beginRendering(rendering_info);
        return;
    }
    // The attachment infos live on this stack frame: the recorded closure keeps copies.
    Record([info = rendering_info, color_attachments, depth_attachment,
            stencil_attachment](vk::CommandBuffer cmdbuf) mutable {
        info.pColorAttachments = color_attachments.data();
        if (info.pDepthAttachment) {
            info.pDepthAttachment = &depth_attachment;
        }
        if (info.pStencilAttachment) {
            info.pStencilAttachment = &stencil_attachment;
        }
        cmdbuf.beginRendering(info);
    });
}

void Scheduler::EndRendering() {
    BB_PIPE_CHECK_OBJ("Scheduler::EndRendering", static_cast<const void*>(this));
    if (!is_rendering) {
        return;
    }
    is_rendering = false;
    ++graphics_binding_epoch;
    Record([](vk::CommandBuffer cmdbuf) { cmdbuf.endRendering(); });
#ifdef __ANDROID__
    if (render_timing_slot) {
        queue_timing->EndSample(*this, *render_timing_slot);
        render_timing_slot.reset();
    }
#endif
}

void Scheduler::NoteExternalRendering() {
    ++graphics_binding_epoch;
#ifdef __ANDROID__
    color_history.RecordExternal();
    depth_stencil_history.RecordExternal();
#endif
}

void Scheduler::TraceDirectRecording(void* caller) {
    static const bool enabled = [] {
        const char* env = BB_DIAGNOSTIC_ENV("BB_RECORDER_TRACE");
        return env && env[0] == '1';
    }();
    if (!enabled) {
        return;
    }
    static std::mutex mutex;
    static std::unordered_map<void*, u64> callers;
    static u64 calls;
    std::scoped_lock lk{mutex};
    ++callers[caller];
    if (++calls % 2000) {
        return;
    }
    std::vector<std::pair<u64, void*>> top;
    for (const auto& [address, count] : callers) {
        top.emplace_back(count, address);
    }
    std::ranges::sort(top, std::greater{});
    for (size_t i = 0; i < std::min<size_t>(top.size(), 8); ++i) {
#ifdef _WIN32
        struct { const char* dli_fname; void* dli_fbase; } info{nullptr, nullptr};
#else
        Dl_info info{};
        dladdr(top[i].second, &info);
#endif
        std::printf("Recorder sync caller: %llu x %s+0x%lx\n",
                    static_cast<unsigned long long>(top[i].first),
                    info.dli_fname ? info.dli_fname : "?",
                    static_cast<unsigned long>(reinterpret_cast<uintptr_t>(top[i].second) -
                                               reinterpret_cast<uintptr_t>(info.dli_fbase)));
    }
    callers.clear();
}

std::unique_ptr<RecordChunk> Scheduler::AcquireChunk() {
    std::scoped_lock lk{recorder_mutex};
    return AcquireChunkLocked();
}

std::unique_ptr<RecordChunk> Scheduler::AcquireChunkLocked() {
    if (free_chunks.empty()) {
        return std::make_unique<RecordChunk>();
    }
    auto chunk = std::move(free_chunks.back());
    free_chunks.pop_back();
    return chunk;
}

void Scheduler::SignalAfterHostCopies(std::function<void()> signal) {
    if (!IsRecordingDeferred()) {
        WaitHostCopies();
        signal();
        return;
    }
    BbCopy::FlushBatch();
    deferred_signals_issued.fetch_add(1, std::memory_order_relaxed);
    Record([signal = std::move(signal), done = deferred_signals_done](vk::CommandBuffer) mutable {
        BbCopy::AfterCopies([signal = std::move(signal), done = std::move(done)] {
            signal();
            done->fetch_add(1, std::memory_order_release);
        });
    });
    KickRecording(true);
}

void Scheduler::WaitDeferredSignals() {
    const u64 issued = deferred_signals_issued.load(std::memory_order_relaxed);
    if (deferred_signals_done->load(std::memory_order_acquire) >= issued ||
        BbToggle::Disabled(BbToggle::OrderedGuestWrites)) {
        return;
    }
    BbStats::WaitTimer timer{BbStats::host_copies_wait_ns};
    KickRecording(true);
    while (deferred_signals_done->load(std::memory_order_acquire) < issued) {
        // A signal is published by AfterCopies only after its prior copies.
        // Help one copy at a time so later uploads cannot keep this wait open.
        if (!BbCopy::TryRunOne()) {
            std::this_thread::yield();
        }
    }
}

void Scheduler::WaitHostCopies() {
    [[maybe_unused]] BbAndroidPerf::Scope<BbAndroidPerf::GuestUploads, 1> timing;
    if (host_copies_done.load(std::memory_order_acquire) < host_copies_issued) {
        BbStats::WaitTimer timer{BbStats::host_copies_wait_ns};
        if constexpr (BB_DIAGNOSTICS) BbStats::host_copy_waits.fetch_add(1, std::memory_order_relaxed);
        KickRecording(true);
        while (host_copies_done.load(std::memory_order_acquire) < host_copies_issued) {
            // The recorder is completing its ordered copies. Help the copy pool
            // concurrently instead of leaving stage B idle until the recorder
            // catches up. Do not change the guest-visible publication barrier.
            if (!BbCopy::TryRunOne()) {
                std::this_thread::yield();
            }
        }
    }
    BbStats::WaitTimer timer{BbStats::copy_threads_wait_ns};
    BbCopy::WaitAsync();
}

void Scheduler::KickRecording(bool force) {
    if (!recording_threaded) {
        return;
    }
    // Callers kick where nobody holds the raw command buffer: deferral resumes.
    direct_mode = false;
    // Batches of tens of KiB keep the queue handoff cheap relative to the work it carries.
    if (!force && full_chunks.empty() && CurrentChunk().Size() < 32 * 1024) {
        return;
    }
    if (full_chunks.empty() && CurrentChunk().Empty()) {
        return;
    }
    bool wake;
    {
        std::scoped_lock lk{recorder_mutex};
        // Recycle and publish under one lock. Swap in the replacement first so
        // an inline fault handler always has a live current chunk.
        auto next = record_chunk->Empty() ? nullptr : AcquireChunkLocked();
        for (auto& chunk : full_chunks) {
            recorder_queue.push_back(std::move(chunk));
        }
        if (next) {
            record_chunk.swap(next); // next: the chunk handed over
            recorder_queue.push_back(std::move(next));
        }
        wake = recorder_sleeping;
        queued_chunks.store(recorder_queue.size(), std::memory_order_release);
    }
    full_chunks.clear();
    // A busy recorder picks the new chunks up by itself: waking it is a syscall per draw.
    if (wake) {
        recorder_cv.notify_one();
    }
}

void Scheduler::SyncRecording() {
    if (!recording_threaded) {
        return;
    }
    KickRecording(true);
    [[maybe_unused]] BbAndroidPerf::Scope<BbAndroidPerf::RecorderJoin, 1> timing;
    BbStats::WaitTimer timer{BbStats::sync_recording_ns};
    std::unique_lock lk{recorder_mutex};
    recorder_idle_cv.wait(lk, [this] { return recorder_queue.empty() && !recorder_busy; });
}

void Scheduler::RecorderThread(std::stop_token stoken) {
    Common::SetCurrentThreadName("bb:VkRecorder");
#ifdef __ANDROID__
    BbAdpf::RegisterWorker(BbAdpf::VulkanRecorder);
#endif
#ifdef __ANDROID__
    if (instance.PreferFastRecordingCores()) {
        BbThreads::ApplyAndroidRecordingAffinity("VkRecorder");
    }
#endif
    BbThreads::MakeImportant();
    BbThreads::ReserveCoreForCurrentThread(BbThreads::kRecorderThread);
    while (true) {
        // Spin briefly before sleeping: the next chunk usually follows within microseconds,
        // and a sleeping recorder costs the GPU thread a wake-up syscall per kick. With few
        // hardware threads (Steam Deck: 8) the spin would take time from guest threads.
        static const auto spin_time = std::chrono::microseconds(
            BbThreads::Available() >= 12 ? 200 : 20);
        const auto spin_until = std::chrono::steady_clock::now() + spin_time;
        for (u32 spins = 1; queued_chunks.load(std::memory_order_acquire) == 0; ++spins) {
            BbCpu::Pause();
            // The clock is read every 256 pauses, not per iteration.
            if (!(spins & 255) &&
                (stoken.stop_requested() || std::chrono::steady_clock::now() >= spin_until)) {
                break;
            }
        }
        std::unique_ptr<RecordChunk> chunk;
        {
            std::unique_lock lk{recorder_mutex};
            recorder_sleeping = true;
            recorder_cv.wait(lk, stoken, [this] { return !recorder_queue.empty(); });
            recorder_sleeping = false;
            if (recorder_queue.empty()) {
                return; // stop requested
            }
            chunk = std::move(recorder_queue.front());
            recorder_queue.pop_front();
            queued_chunks.store(recorder_queue.size(), std::memory_order_release);
            recorder_busy = true;
        }
        // current_cmdbuf only changes after SyncRecording(), which waits for this thread.
        chunk->Execute(current_cmdbuf);
        {
            std::scoped_lock lk{recorder_mutex};
            free_chunks.push_back(std::move(chunk));
            recorder_busy = false;
            if (recorder_queue.empty()) {
                recorder_idle_cv.notify_all();
            }
        }
    }
}

void Scheduler::Flush(SubmitInfo& info) {
    BB_PIPE_CHECK_OBJ("Scheduler::Flush", static_cast<const void*>(this));
    // When flushing, we only send data to the driver; no waiting is necessary.
    SubmitExecution(info);
}

void Scheduler::Flush() {
    SubmitInfo info{};
    Flush(info);
}

void Scheduler::Finish(u32 site) {
    // When finishing, we need to wait for the submission to have executed on the device.
    const u64 presubmit_tick = CurrentTick();
    SubmitInfo info{};
    SubmitExecution(info);
    Wait(presubmit_tick, site);
}

void Scheduler::WaitSubmitted() {
    const u64 tick = CurrentTick();
    if (tick > 1) {
        Wait(tick - 1, 5);
    }
}

void Scheduler::Wait(u64 tick, u32 site) {
#ifdef __ANDROID__
    const auto wait_started = queue_timing ? std::chrono::steady_clock::now()
                                           : std::chrono::steady_clock::time_point{};
#endif
    if (tick >= work_semaphore.CurrentTick()) {
        // Make sure we are not waiting for the current tick without signalling
        SubmitInfo info{};
        Flush(info);
    }
    BbStats::WaitTimer timer{BbStats::tick_wait_ns};
    BbStats::WaitTimer site_timer{BbStats::wait_site_ns[site & 7]};
    work_semaphore.Wait(tick);
#ifdef __ANDROID__
    if (queue_timing) {
        const auto elapsed = std::chrono::steady_clock::now() - wait_started;
        queue_timing->waiting_ns.fetch_add(
            std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count(),
            std::memory_order_relaxed);
        BbAndroidPerf::AddTimelineWait(site, elapsed);
    }
#endif
}

void Scheduler::PopPendingOperations() {
    if (num_pending_ops.load(std::memory_order_acquire) == 0) {
        return; // every draw comes here
    }
    std::unique_lock lk(pending_ops_mutex);
    // bbport: this runs on every draw and dispatch. Querying the timeline semaphore is an
    // ioctl, so it is skipped when nothing waits and done once per 32 calls (~0.3 ms; reading
    // the clock per draw instead was itself a hot spot).
    if (pending_ops.empty()) {
        return;
    }
    if (!work_semaphore.IsFree(pending_ops.front().gpu_tick)) {
        if (pending_ops.front().gpu_tick >= CurrentTick()) {
            return;
        }
        if ((++pending_polls & 31) != 0 && !BbToggle::Disabled(BbToggle::PendingPollLimit)) {
            return;
        }
        work_semaphore.Refresh();
    }
    while (!pending_ops.empty() && work_semaphore.IsFree(pending_ops.front().gpu_tick)) {
        pending_ops.front().callback();
        pending_ops.pop();
        num_pending_ops.fetch_sub(1, std::memory_order_release);
    }
}

void Scheduler::SetSubmissionFrameId(u64 frame_id) {
    // The guest can submit the next source frame's graphics work before the previous source's
    // flip has been processed (no FIFO ordering is guaranteed across the submit and flip
    // paths), so the buffer open here can still hold the previous source's unflushed commands.
    // Submit them under the identity they were recorded with before adopting the new one;
    // otherwise that work would be attributed to this frame. The caller
    // (Rasterizer::SetSubmissionFrameId) has already drained the draw-recording thread, so
    // submitting here cannot race a draw into a submitted buffer.
    //
    // Only flush when something was actually recorded into the current buffer. When the natural
    // PrepareFrame boundary already flushed it, or a submission recorded nothing, an extra
    // empty submission would overwrite the driver's latency window with tiny work and add
    // markers for no reason. When the identity is unchanged (several submissions inside one
    // source frame) there is nothing to split and the buffer keeps accumulating.
    if (has_recorded_work && recording_id.RecordingId() != frame_id) {
        Flush();
    }
    // Apply immediately: the very next allocation records under the accepted identity, not
    // the stale one, and every later allocation in this submission reuses it because
    // AllocateWorkerCommandBuffers no longer clears the captured value.
    recording_id.BeginSubmission(frame_id);
    Reflex::SetRecordingFrameId(recording_id.RecordingId());
}

void Scheduler::AllocateWorkerCommandBuffers() {
    // bbport: while a top-level graphics submission owns the recording identity, every
    // command buffer allocated for it keeps that captured identity. Only a scheduler that
    // never captured one (presenter blits, compute, initialization) reads the live counter.
    // The value is deliberately NOT cleared here: clearing it after the first allocation made
    // later flushes inside the same submission fall back to the late-global counter.
    recording_id.Allocate(Reflex::CurrentSimFrameId());
    Reflex::SetRecordingFrameId(recording_id.RecordingId());
    has_recorded_work = false;

    const vk::CommandBufferBeginInfo begin_info = {
        .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit,
    };

    current_cmdbuf = command_pool.Commit();
    Check(current_cmdbuf.begin(begin_info));
#ifdef __ANDROID__
    if (queue_timing) {
        queue_timing->Begin(current_cmdbuf);
    }
#endif

    // Invalidate dynamic state so it gets applied to the new command buffer.
    dynamic_state.Invalidate();
    ++graphics_binding_epoch;

#if TRACY_GPU_ENABLED
    auto* profiler_ctx = instance.GetProfilerContext();
    if (profiler_ctx) {
        static const auto scope_loc =
            GPU_SCOPE_LOCATION("Guest Frame", MarkersPalette::GpuMarkerColor);
        new (profiler_scope) tracy::VkCtxScope{profiler_ctx, &scope_loc, current_cmdbuf, true};
        has_recorded_work = true;
    }
#endif
}

void Scheduler::SubmitExecution(SubmitInfo& info) {
#ifdef __ANDROID__
    const u64 signal_value = work_semaphore.CurrentTick();
#else
    std::unique_lock lk{submit_mutex};
    const u64 signal_value = work_semaphore.NextTick();
#endif

#if TRACY_GPU_ENABLED
    auto* profiler_ctx = instance.GetProfilerContext();
    if (profiler_ctx) {
        profiler_scope->~VkCtxScope();
        TracyVkCollect(profiler_ctx, current_cmdbuf);
    }
#endif

    if (prepare_submit) {
        prepare_submit(u64{signal_value});
    }
#ifndef __ANDROID__
    if (on_submit) {
        on_submit(info);
    }
#endif

    EndRendering();
    if (auto* profiler = GpuProfiler::Get(); profiler && profiler->Records(this)) {
        // Until the next submission's first timestamp: mostly the GPU waiting for it.
        profiler->Mark(0x5B317ull, [] { return std::string{"(between submissions: GPU idle)"}; });
    }
    SyncRecording();
    // Guest memory copies into staging read by this submission (copy threads).
    WaitHostCopies();
    if (host_read_barrier.exchange(false, std::memory_order_relaxed)) {
        const vk::MemoryBarrier2 barrier = {
            .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eHost,
            .dstAccessMask = vk::AccessFlagBits2::eHostRead,
        };
        current_cmdbuf.pipelineBarrier2(vk::DependencyInfo{
            .memoryBarrierCount = 1,
            .pMemoryBarriers = &barrier,
        });
    }
#ifdef __ANDROID__
    if (queue_timing) {
        queue_timing->End(current_cmdbuf, signal_value);
    }
#endif
    Check(current_cmdbuf.end());

#ifdef __ANDROID__
    // Only queue operations share this lock with the presenter. Recorder joins,
    // guest uploads and Vulkan command-buffer recording are local to this scheduler.
    std::unique_lock lk{submit_mutex, std::defer_lock};
    if (!queue_timing) {
        lk.lock();
    } else if (!lk.try_lock()) {
        const auto start = std::chrono::steady_clock::now();
        lk.lock();
        queue_timing->submit_lock_ns.fetch_add(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - start).count(),
            std::memory_order_relaxed);
    }
    const u64 reserved_tick = work_semaphore.NextTick();
    ASSERT(reserved_tick == signal_value);
    if (on_submit) {
        on_submit(info);
    }
#endif

    const vk::Semaphore timeline = work_semaphore.Handle();
    info.AddSignal(timeline, signal_value);

    const vk::TimelineSemaphoreSubmitInfo timeline_si = {
        .waitSemaphoreValueCount = info.num_wait_semas,
        .pWaitSemaphoreValues = info.wait_ticks.data(),
        .signalSemaphoreValueCount = info.num_signal_semas,
        .pSignalSemaphoreValues = info.signal_ticks.data(),
    };

    VkLatencySubmissionPresentIdNV attribution{};
    u64 submit_reflex_id = recording_id.RecordingId();
    vk::SubmitInfo submit_info = {
        .pNext = &timeline_si,
        .waitSemaphoreCount = info.num_wait_semas,
        .pWaitSemaphores = info.wait_semas.data(),
        .pWaitDstStageMask = info.wait_stages.data(),
        .commandBufferCount = 1U,
        .pCommandBuffers = &current_cmdbuf,
        .signalSemaphoreCount = info.num_signal_semas,
        .pSignalSemaphores = info.signal_semas.data(),
    };

    const auto queue = use_present_queue ? instance.GetPresentQueue() : instance.GetGraphicsQueue();
    const bool trace_reflex = submit_reflex_id && instance.IsReflexSupported() &&
        !(Reflex::UsesMarkerAttribution() && queue != instance.GetGraphicsQueue());
    if (trace_reflex) {
        // Presentation blits share the graphics queue. Their regular frame ID
        // would replace game-render attribution with a tiny copy submission.
        const auto attributed = Reflex::PrepareSubmit(queue,
            is_out_of_band ? 0 : submit_reflex_id, submit_info, attribution);
        if (!is_out_of_band) submit_reflex_id = attributed;
        if (is_out_of_band) {
            Reflex::OnForeignSubmitBegin(submit_reflex_id);
        } else {
            Reflex::OnRenderSubmitBegin(submit_reflex_id);
        }
    }

    ImGui::Core::TextureManager::Submit();
#ifdef __ANDROID__
    const auto driver_submit_start = queue_timing ? std::chrono::steady_clock::now()
                                                  : std::chrono::steady_clock::time_point{};
#endif
    auto submit_result = queue.submit(submit_info, info.fence);
#ifdef __ANDROID__
    if (queue_timing) {
        queue_timing->submit_driver_ns.fetch_add(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - driver_submit_start).count(),
            std::memory_order_relaxed);
    }
#endif
    if (submit_result == vk::Result::eErrorDeviceLost) {
        instance.LogDeviceLost();
    }
    if (trace_reflex && submit_reflex_id) {
        if (is_out_of_band) {
            Reflex::OnForeignSubmitEnd(submit_reflex_id);
        } else {
            Reflex::OnRenderSubmitEnd(submit_reflex_id);
        }
    }
    ASSERT_MSG(submit_result != vk::Result::eErrorDeviceLost, "Device lost during submit");

#ifdef __ANDROID__
    lk.unlock();
#endif
    work_semaphore.Refresh();
    AllocateWorkerCommandBuffers();

    // Apply pending operations
    PopPendingOperations();
}

void Scheduler::PriorityPendingOpsThread(std::stop_token stoken) {
    Common::SetCurrentThreadName("shadPS4:GpuSchedPriorityPendingOpsRunner");

    while (!stoken.stop_requested()) {
        PendingOp op;
        {
            std::unique_lock lk(priority_pending_ops_mutex);
            priority_pending_ops_cv.wait(lk, stoken,
                                         [this] { return !priority_pending_ops.empty(); });
            if (stoken.stop_requested()) {
                break;
            }

            op = std::move(priority_pending_ops.front());
            priority_pending_ops.pop();
        }

        work_semaphore.Wait(op.gpu_tick);
        if (stoken.stop_requested()) {
            break;
        }

        op.callback();
    }
}

void DynamicState::Commit(const Instance& instance, const vk::CommandBuffer& cmdbuf) {
    // A null command buffer only updates the dirty flags, exactly as recording would.
    CommitWith(instance.IsDepthBoundsSupported(), instance.IsDynamicColorWriteMaskSupported(),
               instance.IsAttachmentFeedbackLoopLayoutSupported(), [&](auto&& command) {
                   if (cmdbuf) {
                       command(cmdbuf);
                   }
               });
}

} // namespace Vulkan
