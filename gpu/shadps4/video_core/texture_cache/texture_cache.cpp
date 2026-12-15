#include <algorithm>
#include <array>
#include <map>
#include <tuple>
#include <vector>
#include "../../../shim/bbport_diagnostics.h"
#include "cmask_metadata.h"
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <chrono>
#include <cstdio>
#include <unordered_map>
#include <xxhash.h>

#include "bbport_android_perf.h"
#include "video_core/renderer_vulkan/vk_graphics_compat.h"
#include "bbport_toggles.h"
#include "bbport_frametrace.h"
#include "common/assert.h"
#include "common/debug.h"
#include "common/div_ceil.h"
#include "common/hash.h"
#include "common/scope_exit.h"
#include "core/emulator_settings.h"
#include "core/memory.h"
#include "video_core/buffer_cache/buffer_cache.h"
#include "video_core/page_manager.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_graphics_forensics.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/texture_cache/host_compatibility.h"
#include "video_core/texture_cache/texture_cache.h"
#include "video_core/texture_cache/image_alias_policy.h"
#include "bbport_prompts.h"
#include "video_core/texture_cache/tile_manager.h"

namespace VideoCore {
namespace {
// Leaf-only, independent of TextureCache::mutex.
std::mutex metadata_mutex;
}

static constexpr u64 PageShift = 12;
static constexpr u64 NumFramesBeforeRemoval = 32;

TextureCache::TextureCache(const Vulkan::Instance& instance_, Vulkan::Scheduler& scheduler_,
                           Vulkan::Runtime& runtime_, AmdGpu::Liverpool* liverpool_,
                           BufferCache& buffer_cache_, PageManager& tracker_)
    : instance{instance_}, scheduler{scheduler_}, runtime{runtime_}, liverpool{liverpool_},
      buffer_cache{buffer_cache_}, tracker{tracker_}, blit_helper{instance, scheduler},
      tile_manager{instance, scheduler, runtime, buffer_cache},
      readback_linear_images{EmulatorSettings.IsReadbackLinearImagesEnabled()} {

    u32 max_samplers = instance.GetMaxSamplerAllocationCount();
    trigger_gc_samplers = max_samplers * 3 / 4;
    pressure_gc_samplers = max_samplers * 7 / 8;
    critical_gc_samplers = max_samplers * 15 / 16;

    // Set up garbage collection parameters.
    if (!instance.CanReportMemoryUsage()) {
        trigger_gc_memory = 0;
        pressure_gc_memory = DEFAULT_PRESSURE_GC_MEMORY;
        critical_gc_memory = DEFAULT_CRITICAL_GC_MEMORY;
        return;
    }

    const s64 device_local_memory = static_cast<s64>(instance.GetTotalMemoryBudget());
    const s64 min_spacing_expected = device_local_memory - 1_GB;
    const s64 min_spacing_critical = device_local_memory - 512_MB;
    const s64 mem_threshold = std::min<s64>(device_local_memory, TARGET_GC_THRESHOLD);
    const s64 min_vacancy_expected = (6 * mem_threshold) / 10;
    const s64 min_vacancy_critical = (2 * mem_threshold) / 10;
    pressure_gc_memory = static_cast<u64>(
        std::max<u64>(std::min(device_local_memory - min_vacancy_expected, min_spacing_expected),
                      DEFAULT_PRESSURE_GC_MEMORY));
    critical_gc_memory = static_cast<u64>(
        std::max<u64>(std::min(device_local_memory - min_vacancy_critical, min_spacing_critical),
                      DEFAULT_CRITICAL_GC_MEMORY));
    trigger_gc_memory = static_cast<u64>((device_local_memory - mem_threshold) / 2);
}

TextureCache::~TextureCache() = default;

void TextureCache::ProcessDownloadImages() {
    std::unique_lock lk{download_images_mutex};
    // A fence does not wait for the GPU: each linear image is copied into its own staging buffer and
    // written to guest memory once the GPU is done, so the game sees the pixels up to a frame late.
    // That suits what the game reads every frame (exposure, lighting). BB_LINEAR_ASYNC=0 waits as before.
    static const bool async = [] {
        const char* env = std::getenv("BB_LINEAR_ASYNC");
        return !(env && env[0] == '0');
    }();
    if (!async) {
        for (const ImageId image_id : download_images) {
            DownloadImageMemory(image_id, true);
        }
        download_images.clear();
        return;
    }
    bool recorded = false;
    for (const ImageId image_id : download_images) {
        Image& image = slot_images[image_id];
        if (image.info.num_samples > 1) {
            DownloadImageMemory(image_id, true);  // a copy into a buffer needs a single-sample image
            continue;
        }
        if (True(image.flags & ImageFlagBits::GpuModified)) {
            DownloadImageMemory(image_id, false);
            recorded = true;
        }
    }
    download_images.clear();
    if (recorded) {
        // Makes the copies visible to the host reads of the deferred write-back.
        const vk::MemoryBarrier2 barrier = {
            .srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
            .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eHost,
            .dstAccessMask = vk::AccessFlagBits2::eHostRead,
        };
        // Recorded in order with the other commands: taking the command buffer here made the GPU
        // thread wait for the recording thread to drain at every fence.
        scheduler.Record([barrier](vk::CommandBuffer cmdbuf) {
            cmdbuf.pipelineBarrier2(vk::DependencyInfo{
                .memoryBarrierCount = 1,
                .pMemoryBarriers = &barrier,
            });
        });
    }
}

void TextureCache::DownloadImageMemory(ImageId image_id, bool sync) {
    Image& image = slot_images[image_id];
    if (False(image.flags & ImageFlagBits::GpuModified)) {
        return;
    }
    const u32 download_size = image.info.pitch * image.info.size.height * image.info.size.depth *
                              image.info.resources.layers * (image.info.num_bits / 8);
    ASSERT(download_size <= image.info.guest_size);
    const auto download =
        runtime.GetStagingPool().Request(download_size, MemoryType::HostCached, 16, !sync);
    const vk::BufferImageCopy image_download = {
        .bufferOffset = download.offset,
        .bufferRowLength = image.info.pitch,
        .bufferImageHeight = image.info.size.height,
        .imageSubresource =
            {
                .aspectMask = image.info.props.is_depth ? vk::ImageAspectFlagBits::eDepth
                                                        : vk::ImageAspectFlagBits::eColor,
                .mipLevel = 0,
                .baseArrayLayer = 0,
                .layerCount = image.info.resources.layers,
            },
        .imageOffset = {0, 0, 0},
        .imageExtent = {image.info.size.width, image.info.size.height, image.info.size.depth},
    };
    runtime.DownloadImage(&image, download.buffer, std::span{&image_download, 1});
    if (sync) {
        scheduler.Finish(6);
        download.Invalidate();
        Core::Memory::Instance()->TryWriteBacking(std::bit_cast<u8*>(image.info.guest_address),
                                                  download.mapped, download_size);
    } else {
        scheduler.DeferPriorityOperation(
            [this, device_addr = image.info.guest_address, download, download_size] {
                download.Invalidate();
                Core::Memory::Instance()->TryWriteBacking(std::bit_cast<u8*>(device_addr),
                                                          download.mapped, download_size);
                runtime.GetStagingPool().FreeDeferred(download);
            });
    }
}

namespace {
// bbport: the hash of guest memory read through the backing view: a page the GPU wrote is protected, and
// hashing it through the guest view faulted (a download, or a deadlock when the caller holds this cache's lock
// in a guest-thread fault handler).
extern "C" int runtime_memory_read_backing(uintptr_t address, void* data, uint64_t size);
u64 HashGuestMemory(VAddr addr, u64 size) {
    static thread_local XXH3_state_t* state = XXH3_createState(); // opaque in this xxhash build
    XXH3_64bits_reset(state);
    alignas(64) static thread_local u8 chunk[64 * 1024];
    for (u64 done = 0; done < size;) {
        const u64 n = std::min<u64>(sizeof(chunk), size - done);
        if (!runtime_memory_read_backing(addr + done, chunk, n)) {
            return XXH3_64bits(std::bit_cast<const u8*>(addr), size);
        }
        XXH3_64bits_update(state, chunk, n);
        done += n;
    }
    return XXH3_64bits_digest(state);
}
} // namespace

void TextureCache::MarkAsMaybeDirty(ImageId image_id, Image& image) {
    if (image.hash == 0) {
        // Initialize hash
        image.hash = HashGuestMemory(image.info.guest_address, image.info.guest_size);
    }
    image.flags |= ImageFlagBits::MaybeCpuDirty;
    MarkStencilDirty(image);
    UntrackImage(image_id);
}

void TextureCache::InvalidateMemory(VAddr addr, size_t size) {
    std::scoped_lock lock{mutex};
    const auto pages_start = PageManager::GetPageAddr(addr);
    const auto pages_end = PageManager::GetNextPageAddr(addr + size - 1);
    ForEachImageInRegion(pages_start, pages_end - pages_start, [&](ImageId image_id, Image& image) {
        const auto image_begin = image.info.guest_address;
        const auto image_end = image.info.guest_address + image.info.guest_size;
        if (image.Overlaps(addr, size)) {
            // Modified region overlaps image, so the image was definitely accessed by this fault.
            // Untrack the image, so that the range is unprotected and the guest can write freely.
            image.flags |= ImageFlagBits::CpuDirty;
            MarkStencilDirty(image);
            UntrackImage(image_id);
        } else if (pages_end < image_end) {
            // This page access may or may not modify the image.
            // We should not mark it as dirty now. If it really was modified
            // it will receive more invalidations on its other pages.
            // Remove tracking from this page only.
            UntrackImageHead(image_id);
        } else if (image_begin < pages_start) {
            // This page access does not modify the image but the page should be untracked.
            // We should not mark this image as dirty now. If it really was modified
            // it will receive more invalidations on its other pages.
            UntrackImageTail(image_id);
        } else {
            // Image begins and ends on this page so it can not receive any more invalidations.
            // We will check it's hash later to see if it really was modified.
            MarkAsMaybeDirty(image_id, image);
        }
    });
}

void TextureCache::InvalidateMemoryFromGPU(VAddr address, size_t max_size,
                                           const Image* preserved_depth) {
    std::scoped_lock lock{mutex};
    ForEachImageInRegion(address, max_size, [&](ImageId, Image& image) {
        // GPU buffer writes may begin *inside* an image's memory allocation.
        // The previous base-address test silently retained stale cached pixels.
        if (!ImageAliasPolicy::Overlaps(image.info.guest_address, image.info.guest_size,
                                        address, max_size)) {
            return;
        }
        // An overlapping auxiliary resolve writes the buffer, not the Vulkan
        // depth attachment. Keep the live source until its next real write.
        // Invalidate every other alias, even a different image at the same base.
        if (&image == preserved_depth && image.info.props.is_depth && image.SafeToDownload()) {
            return;
        }
        static std::atomic<u32> interior_reports{};
        if (image.info.guest_address != address &&
            interior_reports.fetch_add(1, std::memory_order_relaxed) < 8) {
            LOG_WARNING(Render_Vulkan,
                        "GPU partial image invalidation: write={:#x}+{:#x}, "
                        "image={:#x}+{:#x} uid={} (first 8 reported)",
                        address, max_size, image.info.guest_address,
                        image.info.guest_size, image.image_uid);
        }
        image.flags |= ImageFlagBits::GpuDirty;
        MarkStencilDirty(image);
    });
}

void TextureCache::UnmapMemory(VAddr cpu_addr, size_t size) {
    std::scoped_lock lk{mutex};

    ImageIds deleted_images;
    ForEachImageInRegion(cpu_addr, size, [&](ImageId id, Image&) { deleted_images.push_back(id); });
    for (const ImageId id : deleted_images) {
        // TODO: Download image data back to host.
        // The guest allocation is being removed; do not resurrect buffer pages
        // or attempt a stencil writeback into memory that is being unmapped.
        FreeImage(id, false);
    }
}

namespace {
// bbport: BB_FRAME_STATS - images recreated because one address is used as a depth and as a color
// image, by address, binding and shape; printed every 5 s with the time they took.
struct DepthRecreate {
    u64 count = 0, ns = 0;
    u32 binding = 0, width = 0, height = 0, bits = 0;
    bool from_depth = false;
    vk::Format format{};
};
std::unordered_map<VAddr, DepthRecreate> depth_recreates;
u64 depth_recreate_ns = 0, depth_recreate_count = 0;
std::chrono::steady_clock::time_point depth_recreate_window = std::chrono::steady_clock::now();

void PrintDepthRecreates() {
    const auto now = std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(now - depth_recreate_window).count();
    if (seconds < 5.0) {
        return;
    }
    std::vector<std::pair<VAddr, DepthRecreate>> top(depth_recreates.begin(), depth_recreates.end());
    std::ranges::sort(top, [](const auto& a, const auto& b) { return a.second.count > b.second.count; });
    static constexpr const char* bindings[] = {"texture", "storage", "color target", "depth target",
                                               "video out"};
    std::printf("Depth overlap recreates: %.0f/s, %.1f ms/s, %zu addresses\n",
                depth_recreate_count / seconds, depth_recreate_ns / 1e6 / seconds, top.size());
    for (size_t i = 0; i < top.size() && i < 8; ++i) {
        const auto& [address, r] = top[i];
        std::printf("  %#llx: %.1f/s, %.0f us each, %s to %s for %s, %ux%u %u bits %s\n",
                    static_cast<unsigned long long>(address), r.count / seconds,
                    r.count ? r.ns / 1e3 / r.count : 0.0, r.from_depth ? "depth" : "color",
                    r.from_depth ? "color" : "depth", bindings[std::min<u32>(r.binding, 4)],
                    r.width, r.height, r.bits, vk::to_string(r.format).c_str());
    }
    depth_recreates.clear();
    depth_recreate_ns = depth_recreate_count = 0;
    depth_recreate_window = now;
}
} // namespace

ImageId TextureCache::ResolveDepthOverlap(const ImageInfo& requested_info, BindingType binding,
                                          ImageId cache_image_id) {
    auto& cache_image = slot_images[cache_image_id];

    if (!cache_image.info.props.is_depth && !requested_info.props.is_depth) {
        return {};
    }

    const bool stencil_match =
        requested_info.props.has_stencil == cache_image.info.props.has_stencil;
    const bool bpp_match = requested_info.num_bits == cache_image.info.num_bits;

    // If an image in the cache has less slices we need to expand it
    bool recreate = cache_image.info.resources < requested_info.resources;

    switch (binding) {
    case BindingType::Texture:
        // The guest requires a depth sampled texture, but cache can offer only Rxf. Need to
        // recreate the image.
        recreate |= requested_info.props.is_depth && !cache_image.info.props.is_depth;
        break;
    case BindingType::Storage:
        // If the guest is going to use previously created depth as storage, the image needs to be
        // recreated. (TODO: Probably a case with linear rgba8 aliasing is legit)
        recreate |= cache_image.info.props.is_depth;
        break;
    case BindingType::RenderTarget:
        // Render target can have only Rxf format. If the cache contains only Dx[S8] we need to
        // re-create the image.
        ASSERT(!requested_info.props.is_depth);
        recreate |= cache_image.info.props.is_depth;
        break;
    case BindingType::DepthTarget:
        // The guest has requested previously allocated texture to be bound as a depth target.
        // In this case we need to convert Rx float to a Dx[S8] as requested
        recreate |= !cache_image.info.props.is_depth;

        // The guest is trying to bind a depth target and cache has it. Need to be sure that aspects
        // and bpp match
        recreate |= cache_image.info.props.is_depth && !(stencil_match && bpp_match);
        break;
    default:
        break;
    }

    if (recreate) {
        const auto stats_start = BbStats::enabled ? std::chrono::steady_clock::now()
                                                  : std::chrono::steady_clock::time_point{};
        const bool from_depth = cache_image.info.props.is_depth;
        const VAddr stats_address = cache_image.info.guest_address;
        auto new_info = requested_info;
        new_info.resources = std::max(requested_info.resources, cache_image.info.resources);
        new_info.UpdateSize();
        if constexpr (BB_DIAGNOSTICS) BbStats::image_creates[0].fetch_add(1, std::memory_order_relaxed);
        if (new_info.size.width == 768 && new_info.size.height == 512) {
            if constexpr (BB_DIAGNOSTICS) BbStats::mirror_img_created[0].fetch_add(1, std::memory_order_relaxed);
            if constexpr (BB_DIAGNOSTICS) BbStats::mirror_img_created_stale.fetch_add(BbStats::MirrorStale(new_info.guest_address), std::memory_order_relaxed);
        }
        ImageId new_image_id;
        // bbport: DriveClub switches a few images between the two forms twice per frame (a depth
        // target that a pass renders as color or uses as storage). Creating and freeing an image
        // each time, with its registration and page tracking, was ~8% of the GPU thread. The same
        // memory keeps its registered image; the Vulkan image of the other form is kept aside.
        if (!BbToggle::Disabled(BbToggle::DepthFormSwap) && !cache_image.scene_proxy &&
            new_info.guest_address == cache_image.info.guest_address &&
            new_info.guest_size == cache_image.info.guest_size) {
            SwapDepthForm(cache_image_id, new_info);
            new_image_id = cache_image_id;
        } else {
            new_image_id = slot_images.insert(instance, runtime, slot_image_views, new_info);
            RegisterImage(new_image_id);

            // Inherit image usage (the insert may have moved the storage: take both images again)
            auto& new_image = slot_images[new_image_id];
            auto& old_image = slot_images[cache_image_id];
            new_image.usage = old_image.usage;
            if (runtime.CopyColorAndDepth(&old_image, &new_image)) {
                // When creating a depth buffer through overlap resolution don't clear it on first use.
                new_image.flags &= ~ImageFlagBits::Dirty;
                new_image.info.meta_info.htile_clear_mask = 0;
            }

            // Free the cache image.
            FreeImage(cache_image_id);
        }
        if (BbStats::enabled) {
            const u64 ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                               std::chrono::steady_clock::now() - stats_start)
                               .count();
            auto& r = depth_recreates[stats_address];
            r.count++;
            r.ns += ns;
            r.binding = static_cast<u32>(binding);
            r.from_depth = from_depth;
            r.width = new_info.size.width;
            r.height = new_info.size.height;
            r.bits = new_info.num_bits;
            r.format = new_info.pixel_format;
            depth_recreate_ns += ns;
            ++depth_recreate_count;
            PrintDepthRecreates();
        }
        return new_image_id;
    }

    // Will be handled by view
    return cache_image_id;
}

namespace {
/// The twin can stand in for an image made from `info`: the same Vulkan image shape.
bool SameDepthForm(const ImageInfo& a, const ImageInfo& b) {
    return a.guest_address == b.guest_address && a.guest_size == b.guest_size &&
           a.pixel_format == b.pixel_format && a.type == b.type && a.size == b.size &&
           a.resources == b.resources && a.num_samples == b.num_samples &&
           a.num_bits == b.num_bits && a.pitch == b.pitch && a.tile_mode == b.tile_mode &&
           a.props.is_depth == b.props.is_depth && a.props.has_stencil == b.props.has_stencil &&
           a.props.is_tiled == b.props.is_tiled && a.props.is_block == b.props.is_block;
}
} // namespace

void TextureCache::SwapDepthForm(ImageId image_id, const ImageInfo& new_info) {
    ImageId twin_id{};
    if (const auto it = depth_twins.find(image_id.index); it != depth_twins.end()) {
        twin_id = it->second;
        if (!SameDepthForm(slot_images[twin_id].info, new_info)) {
            PreserveStencilForRetirement(twin_id);
            DeleteImage(twin_id);
            depth_twins.erase(it);
            twin_id = {};
        }
    }
    if (!twin_id) {
        twin_id = slot_images.insert(instance, runtime, slot_image_views, new_info);
    }
    // The insert may have moved the storage: take both images after it.
    Image& image = slot_images[image_id];
    Image& twin = slot_images[twin_id];
    twin.registered_parent_id = image_id;
    if (twin.info.props.has_stencil &&
        (twin.info.stencil_addr != new_info.stencil_addr ||
         twin.info.stencil_size != new_info.stencil_size ||
         twin.info.stencil_mip.pitch != new_info.stencil_mip.pitch ||
         twin.info.stencil_mip.height != new_info.stencil_mip.height)) {
        PreserveStencilForRetirement(twin_id);
        twin.backing->stencil_valid = false;
    }
    // The Vulkan shape matches (SameDepthForm); the guest description (tiling, bank swizzle, mip layout,
    // metadata) is the new one in full: a reused twin kept the old guest fields.
    twin.info = new_info;
    // When creating a depth buffer through overlap resolution don't clear it on first use.
    twin.info.meta_info.htile_clear_mask = 0;
    runtime.CopyColorAndDepth(&image, &twin);

    // The metadata of the form that goes away is dropped, as when its image was freed.
    const auto& meta_info = image.info.meta_info;
    BbCmaskMetadata::Erase(metadata_mutex, surface_metas,
                           std::array<VAddr, 3>{meta_info.cmask_addr, meta_info.fmask_addr,
                                                meta_info.htile_addr});

    // Everything that belongs to the Vulkan image changes hands; the registration, page tracking,
    // usage, LRU entry and the CPU/GPU state of the memory stay with the registered image.
    std::swap(image.info, twin.info);
    std::swap(image.aspect_mask, twin.aspect_mask);
    std::swap(image.supported_samples, twin.supported_samples);
    std::swap(image.usage_flags, twin.usage_flags);
    std::swap(image.format_features, twin.format_features);
    std::swap(image.backing_images, twin.backing_images);
    std::swap(image.backing, twin.backing);
    std::swap(image.image_uid, twin.image_uid);
    std::swap(image.mip_hashes, twin.mip_hashes);
    std::swap(image.hash, twin.hash);
    // Unlike the general depth/color dirty bits, pending stencil writes belong
    // to the form that owns the stencil aspect, which may now be the kept twin.
    const auto image_stencil_dirty = image.flags & ImageFlagBits::StencilDirty;
    const auto twin_stencil_dirty = twin.flags & ImageFlagBits::StencilDirty;
    image.flags = (image.flags & ~ImageFlagBits::StencilDirty) | twin_stencil_dirty;
    twin.flags = (twin.flags & ~ImageFlagBits::StencilDirty) | image_stencil_dirty;
    image.binding = {};
    twin.binding = {};
    // The kept form holds no metadata (dropped above), so deleting it later drops nothing in use.
    twin.info.meta_info = {};
    image.flags &= ~ImageFlagBits::Dirty;
    depth_twins[image_id.index] = twin_id;
    for (Image& stencil : slot_images) {
        if (stencil.depth_uid == image.image_uid) {
            stencil.depth_id = image_id;
        } else if (stencil.depth_uid == twin.image_uid) {
            stencil.depth_id = twin_id;
        }
    }
    // Lookups memoized on the registry (bindings, targets, views) must not reuse the old form.
    ++registry_generation;
    ++membership_generation;
}

void TextureCache::FreeDepthTwin(ImageId image_id, bool preserve_stencil) {
    if (const auto it = depth_twins.find(image_id.index); it != depth_twins.end()) {
        const ImageId twin_id = it->second;
        if (preserve_stencil) {
            PreserveStencilForRetirement(twin_id);
        }
        depth_twins.erase(it);
        DeleteImage(twin_id);
    }
}

std::tuple<ImageId, int, int> TextureCache::ResolveOverlap(const ImageInfo& image_info,
                                                           BindingType binding,
                                                           ImageId cache_image_id,
                                                           ImageId merged_image_id) {
    auto& cache_image = slot_images[cache_image_id];
    const bool safe_to_delete =
        scheduler.CurrentTick() - cache_image.tick_accessed_last > NumFramesBeforeRemoval;

    // Equal address
    if (image_info.guest_address == cache_image.info.guest_address) {
        const u32 lhs_block_size = image_info.num_bits * image_info.num_samples;
        const u32 rhs_block_size = cache_image.info.num_bits * cache_image.info.num_samples;
        if (image_info.BlockDim() != cache_image.info.BlockDim() ||
            lhs_block_size != rhs_block_size) {
            // Very likely this kind of overlap is caused by allocation from a pool.
            if (safe_to_delete) {
                FreeImage(cache_image_id);
            }
            return {merged_image_id, -1, -1};
        }

        if (const auto depth_image_id = ResolveDepthOverlap(image_info, binding, cache_image_id)) {
            return {depth_image_id, -1, -1};
        }

        // A cubemap and its overlapping views may describe different mip
        // counts (and therefore different computed micro_tiled_mips) without
        // owning different GPU memory. The strict 0.16 comparison rejected
        // these as "layout mismatches", repeatedly allocating >150 MiB images
        // which the GC cannot safely evict while GPU-written and tiled.
        // Keep strict layout identity for exact-cache hits; overlapping views
        // require only the core physical storage layout to agree. The format,
        // resource and subresource compatibility checks below still apply.
        if (!ImageAliasPolicy::CompatibleOverlapLayout(image_info, cache_image.info)) {
            static std::atomic<u32> incompatible_reports{};
            if (incompatible_reports.fetch_add(1, std::memory_order_relaxed) < 8) {
                LOG_WARNING(Render_Vulkan,
                            "Incompatible image allocation at {:#x}: new pitch={} tile={} "
                            "array={} bits={} samples={}, existing pitch={} tile={} "
                            "array={} bits={} samples={} (first 8)",
                            image_info.guest_address, image_info.pitch,
                            static_cast<u32>(image_info.tile_mode),
                            static_cast<u32>(image_info.array_mode),
                            image_info.num_bits, image_info.num_samples,
                            cache_image.info.pitch, static_cast<u32>(cache_image.info.tile_mode),
                            static_cast<u32>(cache_image.info.array_mode),
                            cache_image.info.num_bits, cache_image.info.num_samples);
            }
            if (safe_to_delete) {
                FreeImage(cache_image_id);
            }
            return {merged_image_id, -1, -1};
        }
        if (image_info.props.is_block != cache_image.info.props.is_block) {
            static std::atomic<u32> bc_view_reports{};
            if (bc_view_reports.fetch_add(1, std::memory_order_relaxed) < 8) {
                LOG_WARNING(Render_Vulkan,
                            "BC/linear 128-bit view of shared allocation at {:#x}: "
                            "guest pitches {} (block={}) and {} (block={}), "
                            "physical pitches {} and {} (first 8)",
                            image_info.guest_address, image_info.pitch,
                            static_cast<bool>(image_info.props.is_block), cache_image.info.pitch,
                            static_cast<bool>(cache_image.info.props.is_block),
                            image_info.pitch >> (image_info.props.is_block ? 2 : 0),
                            cache_image.info.pitch >> (cache_image.info.props.is_block ? 2 : 0));
            }
        }
        if (!ImageAliasPolicy::SameBackingLayout(image_info, cache_image.info)) {
            static std::atomic<u32> view_reports{};
            if (view_reports.fetch_add(1, std::memory_order_relaxed) < 8) {
                LOG_INFO(Render_Vulkan,
                         "Compatible subresource overlap at {:#x}: new mipmask={:#x} "
                         "cached mipmask={:#x}, alt_tile={}/{}, bank_swizzle={}/{} "
                         "(first 8; Vulkan view resolution, not new backing)",
                         image_info.guest_address, image_info.micro_tiled_mips,
                         cache_image.info.micro_tiled_mips,
                         image_info.alt_tile, cache_image.info.alt_tile,
                         image_info.bank_swizzle, cache_image.info.bank_swizzle);
            }
        }

        // Compressed view of uncompressed image with same block size.
        if (image_info.props.is_block && !cache_image.info.props.is_block) {
            return {ExpandImage(image_info, cache_image_id), -1, -1};
        }

        if (image_info.guest_size == cache_image.info.guest_size &&
            (image_info.type == AmdGpu::ImageType::Color3D ||
             cache_image.info.type == AmdGpu::ImageType::Color3D)) {
            return {ExpandImage(image_info, cache_image_id), -1, -1};
        }

        const bool pow2_padding_only =
            image_info.props.is_pow2 != cache_image.info.props.is_pow2 &&
            image_info.tile_mode == cache_image.info.tile_mode &&
            image_info.size == cache_image.info.size &&
            image_info.pitch == cache_image.info.pitch && image_info.resources.levels == 1 &&
            cache_image.info.resources.levels == 1 && image_info.resources.layers == 1 &&
            cache_image.info.resources.layers == 1;

        // Size and resources are less than or equal, use image view.
        if (image_info.pixel_format != cache_image.info.pixel_format ||
            image_info.guest_size <= cache_image.info.guest_size || pow2_padding_only) {
            auto result_id = merged_image_id ? merged_image_id : cache_image_id;
            const auto& result_image = slot_images[result_id];
            const bool is_compatible =
                IsVulkanFormatCompatible(result_image.info.pixel_format, image_info.pixel_format);
            return {is_compatible ? result_id : ImageId{}, -1, -1};
        }

        // Size and resources are greater, expand the image.
        if (image_info.type == cache_image.info.type &&
            image_info.resources > cache_image.info.resources) {
            return {ExpandImage(image_info, cache_image_id), -1, -1};
        }

        // Size is greater but resources are not, because the tiling mode is different.
        // Likely the address is reused for a image with a different tiling mode.
        if (image_info.tile_mode != cache_image.info.tile_mode) {
            if (safe_to_delete) {
                FreeImage(cache_image_id);
            }
            return {merged_image_id, -1, -1};
        }

        // Reported for the first few only: this is not fatal any more, and a game that keeps
        // reusing one address for two shapes would fill the log with it.
        static std::atomic<u32> reported{};
        const bool tell = reported.fetch_add(1) < 3;
        // Calculate expected size based on format and dimensions
        u64 expected_size =
            (static_cast<u64>(image_info.size.width) * static_cast<u64>(image_info.size.height) *
             static_cast<u64>(image_info.size.depth) * static_cast<u64>(image_info.num_bits) / 8);
        if (tell) {
            LOG_ERROR(Render_Vulkan,
                  "Unresolvable image overlap with equal memory address:\n"
                  "=== OLD IMAGE (cached) ===\n"
                  "  Address:        {:#x}\n"
                  "  Size:           {:#x} bytes\n"
                  "  Format:         {}\n"
                  "  Type:           {}\n"
                  "  Width:          {}\n"
                  "  Height:         {}\n"
                  "  Depth:          {}\n"
                  "  Pitch:          {}\n"
                  "  Mip levels:     {}\n"
                  "  Array layers:   {}\n"
                  "  Samples:        {}\n"
                  "  Tile mode:      {:#x}\n"
                  "  Block size:     {} bits\n"
                  "  Is block-comp:  {}\n"
                  "  Guest size:     {:#x}\n"
                  "  Last accessed:  tick {}\n"
                  "  Safe to delete: {}\n"
                  "  isPow2:         {}\n"
                  "  Alt tile:       {}\n"
                  "\n"
                  "=== NEW IMAGE (requested) ===\n"
                  "  Address:        {:#x}\n"
                  "  Size:           {:#x} bytes\n"
                  "  Format:         {}\n"
                  "  Type:           {}\n"
                  "  Width:          {}\n"
                  "  Height:         {}\n"
                  "  Depth:          {}\n"
                  "  Pitch:          {}\n"
                  "  Mip levels:     {}\n"
                  "  Array layers:   {}\n"
                  "  Samples:        {}\n"
                  "  Tile mode:      {:#x}\n"
                  "  Block size:     {} bits\n"
                  "  Is block-comp:  {}\n"
                  "  Guest size:     {:#x}\n"
                  "  isPow2:         {}\n"
                  "  Alt tile:       {}\n"
                  "\n"
                  "=== COMPARISON ===\n"
                  "  Same format:           {}\n"
                  "  Same type:             {}\n"
                  "  Same tile mode:        {}\n"
                  "  Same block size:       {}\n"
                  "  Same BlockDim:         {}\n"
                  "  Same pitch:            {}\n"
                  "  Same pow2:             {}\n"
                  "  Same alt tile:         {}\n"
                  "  Old resources <= new:  {} (old: {}, new: {})\n"
                  "  Old size <= new size:  {}\n"
                  "  Expected size (calc):  {} bytes\n"
                  "  Size ratio (new/expected): {:.2f}x\n"
                  "  Size ratio (new/old):  {:.2f}x\n"
                  "  Old vs expected diff:  {} bytes ({:+.2f}%)\n"
                  "  New vs expected diff:  {} bytes ({:+.2f}%)\n"
                  "  Merged image ID:       {}\n"
                  "  Binding type:          {}\n"
                  "  Current tick:          {}\n"
                  "  Age (ticks since last access): {}",

                  // Old image details
                  cache_image.info.guest_address, cache_image.info.guest_size,
                  vk::to_string(cache_image.info.pixel_format),
                  static_cast<int>(cache_image.info.type), cache_image.info.size.width,
                  cache_image.info.size.height, cache_image.info.size.depth, cache_image.info.pitch,
                  cache_image.info.resources.levels, cache_image.info.resources.layers,
                  cache_image.info.num_samples, static_cast<u32>(cache_image.info.tile_mode),
                  cache_image.info.num_bits, +cache_image.info.props.is_block,
                  cache_image.info.guest_size, cache_image.tick_accessed_last, safe_to_delete,
                  bool(cache_image.info.props.is_pow2), cache_image.info.alt_tile,

                  // New image details
                  image_info.guest_address, image_info.guest_size,
                  vk::to_string(image_info.pixel_format), static_cast<int>(image_info.type),
                  image_info.size.width, image_info.size.height, image_info.size.depth,
                  image_info.pitch, image_info.resources.levels, image_info.resources.layers,
                  image_info.num_samples, static_cast<u32>(image_info.tile_mode),
                  image_info.num_bits, image_info.props.is_block, image_info.guest_size,
                  bool(image_info.props.is_pow2), image_info.alt_tile,

                  // Comparison
                  (image_info.pixel_format == cache_image.info.pixel_format),
                  (image_info.type == cache_image.info.type),
                  (image_info.tile_mode == cache_image.info.tile_mode),
                  (image_info.num_bits == cache_image.info.num_bits),
                  (image_info.BlockDim() == cache_image.info.BlockDim()),
                  (image_info.pitch == cache_image.info.pitch),
                  (image_info.props.is_pow2 == cache_image.info.props.is_pow2),
                  (image_info.alt_tile == cache_image.info.alt_tile),
                  (cache_image.info.resources <= image_info.resources),
                  cache_image.info.resources.levels, image_info.resources.levels,
                  (cache_image.info.guest_size <= image_info.guest_size), expected_size,

                  // Size ratios
                  static_cast<double>(image_info.guest_size) / expected_size,
                  static_cast<double>(image_info.guest_size) / cache_image.info.guest_size,

                  // Difference between actual and expected sizes with percentages
                  static_cast<s64>(cache_image.info.guest_size) - static_cast<s64>(expected_size),
                  (static_cast<double>(cache_image.info.guest_size) / expected_size - 1.0) * 100.0,

                  static_cast<s64>(image_info.guest_size) - static_cast<s64>(expected_size),
                  (static_cast<double>(image_info.guest_size) / expected_size - 1.0) * 100.0,

                  merged_image_id.index, static_cast<int>(binding), scheduler.CurrentTick(),
                  scheduler.CurrentTick() - cache_image.tick_accessed_last);
        }
        // The address holds a shape none of the cases above can turn into the requested one. As in
        // the other reuse cases, drop the old image when it is old enough and let the caller make a
        // new one: this ended the port before, which is what the crash reports were.
        if (safe_to_delete) {
            FreeImage(cache_image_id);
        }
        return {merged_image_id, -1, -1};
    }

    // Right overlap, the image requested is a possible subresource of the image from cache.
    if (image_info.guest_address > cache_image.info.guest_address) {
        if (auto mip = image_info.MipOf(cache_image.info); mip >= 0) {
            if (auto slice = image_info.SliceOf(cache_image.info, mip); slice >= 0) {
                return {cache_image_id, mip, slice};
            }
        }

        // Image isn't a subresource but a chance overlap.
        if (safe_to_delete) {
            FreeImage(cache_image_id);
        }

        return {{}, -1, -1};
    } else {
        // Left overlap, the image from cache is a possible subresource of the image requested
        if (auto mip = cache_image.info.MipOf(image_info); mip >= 0) {
            if (auto slice = cache_image.info.SliceOf(image_info, mip); slice >= 0) {
                // We have a larger image created and a separate one, representing a subres of it
                // bound as render target. In this case we need to rebind render target.
                if (cache_image.binding.is_target) {
                    cache_image.binding.needs_rebind = 1u;
                    if (merged_image_id) {
                        GetImage(merged_image_id).binding.is_target = 1u;
                    }

                    FreeImage(cache_image_id);
                    return {merged_image_id, -1, -1};
                }

                // We need to have a larger, already allocated image to copy this one into
                if (merged_image_id) {
                    auto& merged_image = slot_images[merged_image_id];
                    runtime.CopyMip(&cache_image, &merged_image, mip, slice);
                    FreeImage(cache_image_id);
                }
            }
        }
    }

    return {merged_image_id, -1, -1};
}

ImageId TextureCache::ExpandImage(const ImageInfo& info_ref, ImageId image_id) {
    // `info_ref` may live inside a slot image: inserting can move the storage, so work on a copy.
    const ImageInfo info = info_ref;
    if constexpr (BB_DIAGNOSTICS) BbStats::image_creates[1].fetch_add(1, std::memory_order_relaxed);
    if (info.size.width == 768 && info.size.height == 512) {
        if constexpr (BB_DIAGNOSTICS) BbStats::mirror_img_created[1].fetch_add(1, std::memory_order_relaxed);
        if constexpr (BB_DIAGNOSTICS) BbStats::mirror_img_created_stale.fetch_add(BbStats::MirrorStale(info.guest_address), std::memory_order_relaxed);
    }
    const auto new_image_id = slot_images.insert(instance, runtime, slot_image_views, info);
    RegisterImage(new_image_id);

    auto& src_image = slot_images[image_id];
    auto& new_image = slot_images[new_image_id];

    RefreshImage(new_image);
    runtime.CopyImage(&src_image, &new_image, true);

    if (src_image.binding.is_bound || src_image.binding.is_target) {
        src_image.binding.needs_rebind = 1u;
    }

    FreeImage(image_id);
    TrackImage(new_image_id);
    return new_image_id;
}

ImageId TextureCache::FindImage(ImageDesc& desc, bool exact_fmt) {
    BB_PIPE_CHECK("TextureCache::FindImage");
    const auto& info = desc.info;
    ASSERT(info.guest_address != 0);

    runtime.BeforeImageAccess(); // overlap/form changes must not wait on a helper under mutex
    std::scoped_lock lock{mutex};

    u64 key_hash = info.guest_address ^ info.guest_size << 17 ^ u64(info.pixel_format) << 40 ^
                   u64(info.size.width) << 24 ^ info.size.height ^ u64(desc.type) << 58 ^
                   u64(exact_fmt) << 63;
    key_hash ^= (u64(info.pitch) << 9) ^ (u64(info.tile_mode) << 3) ^
                (u64(info.num_samples) << 37) ^ (u64(info.bank_swizzle) << 51);
    key_hash = (key_hash ^ key_hash >> 33) * 0xFF51AFD7ED558CCDull;
    key_hash = (key_hash ^ key_hash >> 33) * 0xC4CEB9FE1A85EC53ull;
    key_hash ^= key_hash >> 33;
    auto& cached = find_image_cache[key_hash % find_image_cache.size()];
    // An exact match stays valid while that image is registered with the same description;
    // resolved overlaps (views into other images) only until any image registration changes.
    const auto still_exact = [&] {
        if (cached.view_mip >= 0 || cached.view_slice >= 0 || !cached.image_id) {
            return false;
        }
        const Image& image = slot_images[cached.image_id];
        return True(image.flags & ImageFlagBits::Registered) &&
               image.info.guest_address == info.guest_address &&
               image.info.guest_size == info.guest_size && image.info.size == info.size &&
               image.info.pixel_format == info.pixel_format &&
               ImageAliasPolicy::SameBackingLayout(image.info, info);
    };
    if ((cached.generation == registry_generation.load(std::memory_order_relaxed) || still_exact()) &&
        cached.address == info.guest_address &&
        cached.size == info.guest_size && cached.extent == info.size &&
        cached.format == info.pixel_format && cached.type == info.type &&
        cached.exact_fmt == exact_fmt && cached.binding == desc.type &&
        ImageAliasPolicy::SameBackingLayout(cached, info) &&
        cached.levels == info.resources.levels && cached.layers == info.resources.layers &&
        !BbToggle::Disabled(BbToggle::FindImageCache)) {
        Image& image = slot_images[cached.image_id];
        image.tick_accessed_last = scheduler.CurrentTick();
        TouchImage(image);
        if (cached.view_mip > 0) {
            desc.view_info.range.base.level = cached.view_mip;
        }
        if (cached.view_slice > 0) {
            desc.view_info.range.base.layer = cached.view_slice;
        }
        return cached.image_id;
    }

    ImageIds image_ids;
    ForEachImageInRegion(info.guest_address, info.guest_size,
                         [&](ImageId image_id, Image& image) { image_ids.push_back(image_id); });

    ImageId image_id{};

    // Check for a perfect match first
    for (const auto& cache_id : image_ids) {
        auto& cache_image = slot_images[cache_id];
        if (cache_image.info.guest_address != info.guest_address) {
            continue;
        }
        if (cache_image.info.guest_size != info.guest_size) {
            continue;
        }
        if (cache_image.info.size != info.size ||
            !ImageAliasPolicy::SameBackingLayout(cache_image.info, info)) {
            continue;
        }
        if (!exact_fmt && desc.type == BindingType::Texture &&
            Vulkan::LiverpoolToVK::IsFormatStencilCompatible(info.pixel_format) &&
            cache_image.info.pitch == info.pitch && cache_image.info.tile_mode == info.tile_mode &&
            cache_image.info.resources == info.resources && GetAssociatedDepth(cache_image)) {
            // On its first sampled use the registration can still be an
            // Undefined placeholder. BindTextures redirects its ID to the
            // actual stencil aspect; allocating a new R8 image would read RAM.
            image_id = cache_id;
            break;
        }
        if (!IsVulkanFormatCompatible(cache_image.info.pixel_format, info.pixel_format) ||
            (cache_image.info.type != info.type && info.size != Extent3D{1, 1, 1})) {
            continue;
        }
        if (exact_fmt && info.pixel_format != cache_image.info.pixel_format) {
            continue;
        }
        image_id = cache_id;
    }

    // Try to resolve overlaps (if any)
    int view_mip{-1};
    int view_slice{-1};
    if (!image_id) {
        for (const auto& cache_id : image_ids) {
            view_mip = -1;
            view_slice = -1;

            // A copy: the overlap handling can add images, which moves the slot storage.
            const ImageInfo merged_info = image_id ? slot_images[image_id].info : info;
            auto [overlap_image_id, overlap_view_mip, overlap_view_slice] =
                ResolveOverlap(merged_info, desc.type, cache_id, image_id);
            if (overlap_image_id) {
                image_id = overlap_image_id;
                view_mip = overlap_view_mip;
                view_slice = overlap_view_slice;
            }
        }
    }

    if (image_id) {
        Image& image_resolved = slot_images[image_id];
        if (exact_fmt && info.pixel_format != image_resolved.info.pixel_format) {
            // Cannot reuse this image as we need the exact requested format.
            image_id = {};
        } else if (image_resolved.info.resources < info.resources) {
            // The image was clearly picked up wrong.
            FreeImage(image_id);
            image_id = {};
            LOG_WARNING(Render_Vulkan, "Image overlap resolve failed");
        }
    }
    // Create and register a new image
    if (!image_id) {
        if constexpr (BB_DIAGNOSTICS) BbStats::image_creates[2].fetch_add(1, std::memory_order_relaxed);
        if (info.size.width == 768 && info.size.height == 512) {
            if constexpr (BB_DIAGNOSTICS) BbStats::mirror_img_created[2].fetch_add(1, std::memory_order_relaxed);
            if constexpr (BB_DIAGNOSTICS) BbStats::mirror_img_created_stale.fetch_add(BbStats::MirrorStale(info.guest_address), std::memory_order_relaxed);
        }
        image_id = slot_images.insert(instance, runtime, slot_image_views, info);
        RegisterImage(image_id);
    }

    Image& image = slot_images[image_id];
    image.tick_accessed_last = scheduler.CurrentTick();
    TouchImage(image);

    // If the image requested is a subresource of the image from cache record its location.
    if (view_mip > 0) {
        desc.view_info.range.base.level = view_mip;
    }
    if (view_slice > 0) {
        desc.view_info.range.base.layer = view_slice;
    }

    cached = FindImageCacheEntry{
        .address = info.guest_address,
        .size = info.guest_size,
        .extent = info.size,
        .format = info.pixel_format,
        .type = info.type,
        .pitch = info.pitch,
        .num_bits = info.num_bits,
        .num_samples = info.num_samples,
        .micro_tiled_mips = info.micro_tiled_mips,
        .bank_swizzle = info.bank_swizzle,
        .tile_mode = info.tile_mode,
        .array_mode = info.array_mode,
        .alt_tile = info.alt_tile,
        .exact_fmt = exact_fmt,
        .binding = desc.type,
        .levels = info.resources.levels,
        .layers = info.resources.layers,
        .generation = registry_generation.load(std::memory_order_relaxed),
        .image_id = image_id,
        .view_mip = view_mip,
        .view_slice = view_slice,
    };
    return image_id;
}

ImageId TextureCache::FindImageFromRange(VAddr address, size_t size, bool ensure_valid,
                                         bool* has_registered_image, const char* purpose) {
    ImageIds image_ids;
    size_t registered_candidates = 0;
    if (has_registered_image) {
        *has_registered_image = false;
    }
    const auto describe_candidate = [](size_t index, const Image& image) {
        const auto& info = image.info;
        LOG_WARNING(Render_Vulkan,
                    "  alias {} uid={} range=[{:#x},{:#x}) {} {}x{}x{} pitch={} "
                    "mips={} layers={} samples={} tile={} mip0_bytes={:#x} "
                    "cpu_dirty={} gpu_dirty={} maybe_cpu_dirty={} gpu_modified={} "
                    "safe_to_download={} last_tick={} render_target={} depth_target={}",
                    index, image.image_uid, info.guest_address,
                    info.guest_address + info.guest_size, vk::to_string(info.pixel_format),
                    info.size.width, info.size.height, info.size.depth, info.pitch,
                    info.resources.levels, info.resources.layers, info.num_samples,
                    static_cast<u32>(info.tile_mode), info.mips_layout[0].size,
                    True(image.flags & ImageFlagBits::CpuDirty),
                    True(image.flags & ImageFlagBits::GpuDirty),
                    True(image.flags & ImageFlagBits::MaybeCpuDirty),
                    True(image.flags & ImageFlagBits::GpuModified), image.SafeToDownload(),
                    image.tick_accessed_last, bool(image.usage.render_target),
                    bool(image.usage.depth_target));
    };
    // bbport (upstream shadPS4 #5240): only images that start at `address` qualify, and an image is registered on
    // every page it covers, its first one included: that page alone holds all of them. Walking every page of a
    // large texel buffer range cost tens of microseconds per bind (inFAMOUS: 23.2 -> 30.7 FPS).
    if (const auto it = page_table.find(address >> Traits::PageBits); it != nullptr) {
        for (const ImageId image_id : *it) {
            Image& image = slot_images[image_id];
            if (image.info.guest_address != address) {
                continue;
            }
            ++registered_candidates;
            if (has_registered_image) {
                *has_registered_image = true;
            }
            if (GetAssociatedDepth(image)) {
                // Even a real R8 alias can have an older backing after it was
                // associated with a depth image. Only ReadStencilMemory may
                // materialize this allocation while that association is live.
                continue;
            }
            if (ensure_valid && !image.SafeToDownload()) {
                continue;
            }
            image_ids.push_back(image_id);
        }
    }
    // A buffer copy must name exactly one current image with an exact byte
    // span. Reject a mismatched singleton and ambiguous repeated allocations.
    const int exact_index = ImageAliasPolicy::UniqueExactSizeIndex(
        image_ids, size, [&](ImageId id) { return slot_images[id].info.guest_size; });
    if (exact_index >= 0) {
        return image_ids[static_cast<size_t>(exact_index)];
    }
    if (!image_ids.empty()) {
        Vulkan::GraphicsForensics::Note(exact_index == -2
            ? Vulkan::GraphicsForensics::Event::ImageAmbiguous
            : Vulkan::GraphicsForensics::Event::ImageWrongSize);
        // A reused allocation can have several incompatible cached shapes. Do
        // not pick one arbitrarily: retain enough descriptor/state information
        // to distinguish a padded target from a stale alias in the device log.
        // Bound the details even when a title repeats the same miss every draw.
        static std::atomic<u64> ambiguous_copies{};
        const u64 miss = ambiguous_copies.fetch_add(1, std::memory_order_relaxed) + 1;
        if (miss <= 8) {
            LOG_WARNING(Render_Vulkan,
                        "Image copy alias miss #{} addr={:#x}, size={:#x}, candidates={}, "
                        "reason={}, require_valid={}, purpose={}, tick={} (details limited to first 8 misses)",
                        miss, address, size, image_ids.size(),
                        exact_index == -2 ? "multiple exact aliases" : "no exact-size alias",
                        ensure_valid, purpose, scheduler.CurrentTick());
            const size_t limit = std::min<size_t>(image_ids.size(), 8);
            for (size_t i = 0; i < limit; ++i) {
                describe_candidate(i, slot_images[image_ids[i]]);
            }
        } else if (miss == 9 || miss % 4096 == 0) {
            LOG_WARNING(Render_Vulkan,
                        "Image copy alias misses total={}; further candidate details suppressed", miss);
        }
    } else if (ensure_valid && registered_candidates != 0) {
        Vulkan::GraphicsForensics::Note(Vulkan::GraphicsForensics::Event::ImageUnreadable);
        // These candidates were filtered out before alias selection. Keep this
        // reason separate from ambiguous shapes, and sample distinct ranges so
        // a repeating early read cannot consume every diagnostic slot.
        struct UnreadableReports {
            std::atomic<u64> misses{};
            std::mutex mutex;
            std::array<std::pair<VAddr, size_t>, 8> ranges{};
            size_t used = 0;
        };
        static UnreadableReports reports;
        const u64 miss = reports.misses.fetch_add(1, std::memory_order_relaxed) + 1;
        bool report_details = false;
        {
            std::scoped_lock lock{reports.mutex};
            const auto range = std::pair{address, size};
            const auto end = reports.ranges.begin() + reports.used;
            if (reports.used < reports.ranges.size() &&
                std::find(reports.ranges.begin(), end, range) == end) {
                reports.ranges[reports.used++] = range;
                report_details = true;
            }
        }
        if (report_details) {
            LOG_WARNING(Render_Vulkan,
                        "Image range has no GPU-readable candidate: addr={:#x}, size={:#x}, "
                        "registered={}, purpose={}, tick={}, misses={} "
                        "(first 8 distinct unreadable ranges logged)",
                        address, size, registered_candidates, purpose, scheduler.CurrentTick(), miss);
            if (const auto it = page_table.find(address >> Traits::PageBits); it != nullptr) {
                size_t index = 0;
                for (const ImageId id : *it) {
                    const Image& image = slot_images[id];
                    if (image.info.guest_address == address && index < 8) {
                        describe_candidate(index++, image);
                    }
                }
            }
        } else if (miss % 4096 == 0) {
            LOG_WARNING(Render_Vulkan,
                        "Image ranges without a GPU-readable candidate total={}; "
                        "repeated candidate details suppressed", miss);
        }
    } else if (registered_candidates == 0) {
        const u64 misses = Vulkan::GraphicsForensics::Note(Vulkan::GraphicsForensics::Event::ImageAbsent);
        // Distinguish a normal unregistered texel buffer from a stale/ambiguous
        // registered image. Report sparse samples rather than spamming 30k lines.
        if (purpose && (misses <= 8 || misses % 8192 == 0)) {
            LOG_WARNING(Render_Vulkan,
                        "GPU_FORENSICS image absent addr={:#x} size={:#x} valid={} "
                        "purpose={} total={} (no registered image at this base)",
                        address, size, ensure_valid, purpose, misses);
        }
    }
    return {};
}

ImageView& TextureCache::FindTexture(ImageId image_id, const ImageDesc& desc, ViewMemo* memo,
                                     bool refresh) {
    Image& image = slot_images[image_id];
    if (desc.type == BindingType::Storage) {
        image.flags |= ImageFlagBits::GpuModified;
        if (readback_linear_images && (!image.info.props.is_tiled || image.info.size.width <= 8) &&
            image.info.guest_address != 0) {
            std::unique_lock lk{download_images_mutex};
            download_images.emplace(image_id);
        }
    }
    if (refresh) {
        UpdateImage(image_id);
    }
    if (memo && !BbToggle::Disabled(BbToggle::TextureViewMemo)) {
        if (memo->image_id == image_id && memo->backing == image.backing && memo->view_id) {
            return slot_image_views[memo->view_id];
        }
        ImageView& view = image.FindView(desc.view_info);
        const auto& ids = image.backing->image_view_ids;
        const u32 last = image.backing->last_view;
        memo->image_id = image_id;
        memo->backing = image.backing;
        memo->view_id = last < ids.size() && &slot_image_views[ids[last]] == &view ? ids[last]
                                                                                    : ids.back();
        return view;
    }
    return image.FindView(desc.view_info);
}

ImageView& TextureCache::FindRenderTarget(ImageId image_id, const ImageDesc& desc) {
    Image& image = slot_images[image_id];
    image.flags |= ImageFlagBits::GpuModified;
    if (readback_linear_images && (!image.info.props.is_tiled || image.info.size.width <= 8)) {
        std::unique_lock lk{download_images_mutex};
        download_images.emplace(image_id);
    }
    image.usage.render_target = 1u;
    UpdateImage(image_id);

    // Register meta data for this color buffer
    if (desc.info.meta_info.cmask_addr) {
        BbCmaskMetadata::Register(metadata_mutex, surface_metas, desc.info.meta_info.cmask_addr,
                                 MetaDataInfo{.type = MetaType::CMask}, MetaType::CMask,
                                 MetaType::CpuRevokedCMask);
        image.info.meta_info.cmask_addr = desc.info.meta_info.cmask_addr;
    }

    if (desc.info.meta_info.fmask_addr) {
        BbCmaskMetadata::Register(metadata_mutex, surface_metas, desc.info.meta_info.fmask_addr,
                                 MetaDataInfo{.type = MetaType::FMask}, MetaType::CMask,
                                 MetaType::CpuRevokedCMask);
        image.info.meta_info.fmask_addr = desc.info.meta_info.fmask_addr;
    }

    return image.FindView(desc.view_info, false);
}

ImageView& TextureCache::FindDepthTarget(ImageId image_id, const ImageDesc& desc) {
    Image& image = slot_images[image_id];
    image.flags |= ImageFlagBits::GpuModified;
    image.usage.depth_target = 1u;
    UpdateImage(image_id);

    // Register meta data for this depth buffer
    if (desc.info.meta_info.htile_addr) {
        BbCmaskMetadata::Register(metadata_mutex, surface_metas, desc.info.meta_info.htile_addr,
                                 MetaDataInfo{.type = MetaType::HTile,
                                              .clear_mask = image.info.meta_info.htile_clear_mask},
                                 MetaType::CMask, MetaType::CpuRevokedCMask);
        image.info.meta_info.htile_addr = desc.info.meta_info.htile_addr;
    }

    AssociateStencil(image_id, desc.info);
    // Registering a new stencil placeholder may move the slot storage.
    return slot_images[image_id].FindView(desc.view_info, false);
}

void TextureCache::AssociateStencil(ImageId depth_id, const ImageInfo& description) {
    // Copy it: inserting a placeholder can invalidate references into slot_images.
    const ImageInfo depth_info = description;
    if (!depth_info.props.has_stencil || depth_info.stencil_addr == 0 ||
        depth_info.stencil_addr == depth_info.guest_address || depth_info.stencil_size == 0) {
        return;
    }
    runtime.BeforeImageAccess(); // join before taking the cache mutex
    {
        std::scoped_lock lock{mutex};
        ImageId stencil_id{};
        ForEachImageInRegion(depth_info.stencil_addr, depth_info.stencil_size,
                             [&](ImageId id, Image& image) {
            if (image.info.guest_address == depth_info.stencil_addr &&
                image.info.guest_size == depth_info.stencil_size &&
                (image.info.pixel_format == vk::Format::eUndefined ||
                 Vulkan::LiverpoolToVK::IsFormatStencilCompatible(image.info.pixel_format))) {
                stencil_id = id;
            }
        });
        if (!stencil_id) {
            auto plane = depth_info.StencilPlane();
            // A registration record, not another Vulkan image: the depth image owns the aspect.
            plane.pixel_format = vk::Format::eUndefined;
            if constexpr (BB_DIAGNOSTICS) BbStats::image_creates[3].fetch_add(1, std::memory_order_relaxed);
            stencil_id = slot_images.insert(instance, runtime, slot_image_views, plane);
            RegisterImage(stencil_id);
        }
        Image& depth = slot_images[depth_id];
        Image& stencil = slot_images[stencil_id];
        const bool changed_owner = stencil.depth_id != depth_id ||
                                   stencil.depth_uid != depth.image_uid;
        const bool changed_layout = depth.info.stencil_addr != depth_info.stencil_addr ||
                                    depth.info.stencil_size != depth_info.stencil_size ||
                                    depth.info.stencil_mip.pitch != depth_info.stencil_mip.pitch ||
                                    depth.info.stencil_mip.height != depth_info.stencil_mip.height;
        bool inherited_gpu_plane = false;
        if ((changed_owner || changed_layout) && False(stencil.flags & ImageFlagBits::Dirty)) {
            if (const auto previous_id = GetAssociatedDepth(stencil)) {
                // Image writes and the buffer tracker are independent. Marking
                // StencilDirty alone would make ObtainBufferForImage read stale
                // RAM. Publish the previous owner's actual bytes into the arena
                // before changing the association or the layout.
                inherited_gpu_plane = MaterializeStencil(slot_images[previous_id]);
            }
        }
        depth.info.stencil_addr = depth_info.stencil_addr;
        depth.info.stencil_size = depth_info.stencil_size;
        depth.info.stencil_mip = depth_info.stencil_mip;
        if (stencil.info.pixel_format == vk::Format::eUndefined) {
            stencil.info = depth_info.StencilPlane();
            stencil.info.pixel_format = vk::Format::eUndefined;
        }
        stencil.AssociateDepth(depth_id, depth.image_uid);
        if (changed_layout || inherited_gpu_plane || !depth.backing->stencil_valid ||
            True(stencil.flags & ImageFlagBits::Dirty)) {
            depth.flags |= ImageFlagBits::StencilDirty;
        }
        if (changed_owner || changed_layout) {
            ++registry_generation;
            ++membership_generation;
        }
        TrackImage(stencil_id);
        TouchImage(stencil);
    }
    // FindDepthTarget refreshed depth before associating stencil. Refresh the
    // newly associated plane here, on the recording thread rather than a bind helper.
    UpdateImage(depth_id);
}

void TextureCache::MarkStencilDirty(Image& stencil_image) {
    if (const auto depth_id = GetAssociatedDepth(stencil_image)) {
        Image& depth = slot_images[depth_id];
        if (depth.info.props.has_stencil &&
            depth.info.stencil_addr == stencil_image.info.guest_address) {
            depth.flags |= ImageFlagBits::StencilDirty;
        }
    }
}

void TextureCache::RefreshStencil(Image& image) {
    if (False(image.flags & ImageFlagBits::StencilDirty)) {
        return;
    }
    const auto& info = image.info;
    if (!info.props.has_stencil || info.stencil_addr == 0 ||
        info.stencil_addr == info.guest_address || info.num_samples != 1 ||
        !(image.aspect_mask & vk::ImageAspectFlagBits::eStencil)) {
        return;
    }
    const ImageInfo plane = info.StencilPlane();
    const auto& mip = plane.mips_layout[0];
    if (plane.guest_size == 0 || mip.pitch == 0 || mip.height == 0) {
        return;
    }
    vk::BufferImageCopy copy{
        .bufferOffset = 0,
        .bufferRowLength = mip.pitch,
        .bufferImageHeight = mip.height,
        .imageSubresource{
            .aspectMask = vk::ImageAspectFlagBits::eStencil,
            .mipLevel = 0,
            .baseArrayLayer = 0,
            .layerCount = plane.resources.layers,
        },
        .imageOffset = {0, 0, 0},
        .imageExtent = {std::min(mip.pitch, plane.size.width),
                        std::min(mip.height, plane.size.height), 1},
    };
    scheduler.EndRendering();
    const auto [in_buffer, in_offset] =
        buffer_cache.ObtainBufferForImage(plane.guest_address, plane.guest_size);
    const auto [buffer, offset] = tile_manager.DetileImage(in_buffer, in_offset, plane);
    copy.bufferOffset += offset;
    runtime.UploadImage(&image, buffer, {&copy, 1});
    image.flags &= ~ImageFlagBits::StencilDirty;
    // This function runs under the same cache lock as invalidation. Rearm the
    // separate allocation after uploading, so later guest writes cannot go unnoticed.
    ForEachImageInRegion(plane.guest_address, plane.guest_size, [&](ImageId id, Image& stencil) {
        if (stencil.info.guest_address == plane.guest_address &&
            stencil.depth_uid == image.image_uid) {
            stencil.flags &= ~ImageFlagBits::Dirty;
            TrackImage(id);
            TouchImage(stencil);
        }
    });
    static u32 reports{};
    if (reports++ < 8) {
        LOG_WARNING(Render_Vulkan,
                    "Stencil guest upload: addr={:#x} bytes={:#x} depth_uid={} {}x{} "
                    "pitch={} physical_height={} layers={} tile={} (first 8 uploads logged)",
                    plane.guest_address, plane.guest_size, image.image_uid,
                    plane.size.width, plane.size.height, mip.pitch, mip.height,
                    plane.resources.layers, static_cast<u32>(plane.tile_mode));
    }
}

bool TextureCache::ReadStencilMemory(VAddr address, u32 size, const Buffer* buffer, u64 offset) {
    runtime.BeforeImageAccess();
    std::scoped_lock lock{mutex};
    const auto entries = page_table.find(address >> Traits::PageBits);
    if (!entries) {
        return false;
    }
    ImageId source_id{}, source_stencil_id{};
    for (const ImageId stencil_id : *entries) {
        Image& stencil = slot_images[stencil_id];
        if (stencil.info.guest_address != address || True(stencil.flags & ImageFlagBits::Dirty)) {
            continue;
        }
        const auto depth_id = GetAssociatedDepth(stencil);
        if (!depth_id) {
            continue;
        }
        Image& depth = slot_images[depth_id];
        if (depth.info.stencil_addr != address || !depth.info.props.has_stencil ||
            depth.info.num_samples != 1 || !depth.backing || !depth.backing->stencil_valid ||
            True(depth.flags & ImageFlagBits::StencilDirty) ||
            !(depth.aspect_mask & vk::ImageAspectFlagBits::eStencil)) {
            continue;
        }
        const ImageInfo plane = depth.info.StencilPlane();
        const auto& mip = plane.mips_layout[0];
        if (plane.guest_size == 0 || plane.guest_size != size ||
            stencil.info.guest_size != plane.guest_size || stencil.info.size != plane.size ||
            stencil.info.pitch != plane.pitch || stencil.info.tile_mode != plane.tile_mode ||
            stencil.info.resources != plane.resources ||
            stencil.info.mips_layout[0].pitch != mip.pitch ||
            stencil.info.mips_layout[0].height != mip.height ||
            stencil.info.mips_layout[0].size != mip.size ||
            stencil.info.mips_layout[0].offset != mip.offset || offset > buffer->size_bytes ||
            plane.guest_size > buffer->size_bytes - offset || mip.pitch == 0 || mip.height == 0) {
            continue;
        }
        // Reused allocations can retain several former depth owners. An exact
        // shape is necessary, but is not enough to choose between two live ones.
        if (source_id && source_id != depth_id) {
            return false;
        }
        source_id = depth_id;
        source_stencil_id = stencil_id;
    }
    if (!source_id) {
        return false;
    }
    Image& depth = slot_images[source_id];
    Image& stencil = slot_images[source_stencil_id];
    const ImageInfo plane = depth.info.StencilPlane();
    const auto& mip = plane.mips_layout[0];
    CopyStencilToBuffer(depth, plane, buffer, offset);
    TouchImage(depth);
    TouchImage(stencil);
    static u32 reports{};
    if (reports++ < 8) {
        LOG_WARNING(Render_Vulkan,
                    "Stencil GPU readback: addr={:#x} bytes={:#x} requested={:#x} "
                    "depth_uid={} {}x{} pitch={} physical_height={} layers={} tile={} "
                    "(first 8 readbacks logged)",
                    address, plane.guest_size, size, depth.image_uid, plane.size.width,
                    plane.size.height, mip.pitch, mip.height, plane.resources.layers,
                    static_cast<u32>(plane.tile_mode));
    }
    return true;
}

bool TextureCache::MaterializeStencil(Image& image) {
    if (!image.info.props.has_stencil || image.info.num_samples != 1 ||
        !image.backing || !image.backing->stencil_valid ||
        True(image.flags & ImageFlagBits::StencilDirty)) {
        return false;
    }
    const ImageInfo plane = image.info.StencilPlane();
    if (plane.guest_address == 0 || plane.guest_size == 0 ||
        plane.mips_layout[0].pitch == 0 || plane.mips_layout[0].height == 0) {
        return false;
    }
    // The caller has joined the bind helper before taking mutex. ObtainBuffer's
    // unformatted path never calls back into image synchronization/invalidation.
    // is_written publishes this generated copy to the buffer memory tracker.
    const auto [buffer, offset] = buffer_cache.ObtainBuffer(plane.guest_address, plane.guest_size, true);
    CopyStencilToBuffer(image, plane, buffer, offset);
    return true;
}

void TextureCache::PreserveStencilForRetirement(ImageId image_id) {
    Image& owner = slot_images[image_id];
    if (const auto depth_id = GetAssociatedDepth(owner)) {
        // The registration itself can be collected while its owner's host
        // stencil remains current. Preserve those bytes before dropping the
        // last lookup/watch for the separate allocation.
        if (False(owner.flags & ImageFlagBits::Dirty)) {
            MaterializeStencil(slot_images[depth_id]);
        }
        owner.DisassociateDepth();
        ++registry_generation;
        ++membership_generation;
        return;
    }
    const auto& info = owner.info;
    if (!info.props.has_stencil || info.stencil_addr == 0 || info.stencil_size == 0) {
        return;
    }
    bool associated = false, guest_dirty = false;
    ForEachImageInRegion(info.stencil_addr, info.stencil_size, [&](ImageId, Image& stencil) {
        if (stencil.depth_id == image_id && stencil.depth_uid == owner.image_uid) {
            associated = true;
            guest_dirty |= True(stencil.flags & ImageFlagBits::Dirty);
        }
    });
    if (!associated) {
        return;
    }
    const bool copied = !guest_dirty && MaterializeStencil(owner);
    ForEachImageInRegion(info.stencil_addr, info.stencil_size, [&](ImageId, Image& stencil) {
        if (stencil.depth_id == image_id && stencil.depth_uid == owner.image_uid) {
            if (copied) {
                stencil.flags |= ImageFlagBits::GpuDirty;
            }
            stencil.DisassociateDepth();
        }
    });
    ++registry_generation;
    ++membership_generation;
}

void TextureCache::CopyStencilToBuffer(Image& image, const ImageInfo& plane,
                                      const Buffer* buffer, u64 offset) {
    const auto& mip = plane.mips_layout[0];
    vk::BufferImageCopy copy{
        .bufferOffset = 0,
        .bufferRowLength = mip.pitch,
        .bufferImageHeight = mip.height,
        .imageSubresource{
            .aspectMask = vk::ImageAspectFlagBits::eStencil,
            .mipLevel = 0,
            .baseArrayLayer = 0,
            .layerCount = plane.resources.layers,
        },
        .imageOffset = {0, 0, 0},
        .imageExtent = {std::min(mip.pitch, plane.size.width),
                        std::min(mip.height, plane.size.height), 1},
    };
    [[maybe_unused]] BbAndroidPerf::Scope<BbAndroidPerf::StencilTransfer, 1> timing;
    tile_manager.TileImage(image, {&copy, 1}, buffer, offset, &plane);
}

void TextureCache::RefreshImage(Image& image) {
    BbStats::CheckCeConflict(image.info.guest_address, image.info.guest_size, "an image upload");
    if (False(image.flags & ImageFlagBits::Dirty) || image.info.num_samples > 1) {
        return;
    }
    // The mirror scene's pictures live in memory the game reuses for other things. While its draws are
    // skipped the picture on the GPU is the only valid one: a refresh from guest memory would replace it
    // with whatever the game left there (cars sampling it flicker).
    if (BbStats::mirror_skipping.load(std::memory_order_relaxed) &&
        True(image.flags & ImageFlagBits::GpuModified) && image.info.size.width == 768 &&
        image.info.size.height == 512 && BbStats::IsMirrorTarget(image.info.guest_address) &&
        (!Vulkan::GraphicsCompat::AndroidBuild || (image.usage.render_target && !image.info.props.is_depth &&
         BbStats::MirrorStale(image.info.guest_address) && False(image.flags & ImageFlagBits::GpuDirty)))) {
        if constexpr (BB_DIAGNOSTICS) BbStats::mirror_refresh_blocked.fetch_add(1, std::memory_order_relaxed);
        image.flags &= ~ImageFlagBits::Dirty;
        return;
    }
    BbStats::Timer timer{BbStats::t_refresh};

    RENDERER_TRACE;
    TRACE_HINT(fmt::format("{:x}:{:x}", image.info.guest_address, image.info.guest_size));

    // DCport: button prompts that follow the input device (bbport_prompts.cpp)
    BbPrompts::OnUpload(image.info.guest_address, image.info.mips_layout[0].size, image.info.size.width,
                        image.info.size.height, image.info.resources.levels, image.info.num_bits);

    if (True(image.flags & ImageFlagBits::MaybeCpuDirty) &&
        False(image.flags & ImageFlagBits::CpuDirty)) {
        // The image size should be less than page size to be considered MaybeCpuDirty
        // So this calculation should be very uncommon and reasonably fast
        // For now we'll just check up to 64 first pixels
        const auto addr = std::bit_cast<u8*>(image.info.guest_address);
        const u32 w = std::min(image.info.size.width, u32(8));
        const u32 h = std::min(image.info.size.height, u32(8));

        const u32 s_w = image.info.props.is_block ? Common::DivCeil(w, 4u) : w;
        const u32 s_h = image.info.props.is_block ? Common::DivCeil(h, 4u) : h;
        const u32 size = s_w * s_h * (image.info.num_bits / 8);
        const u64 hash = XXH3_64bits(addr, size);
        if (image.hash == hash) {
            image.flags &= ~ImageFlagBits::MaybeCpuDirty;
            return;
        }
        image.hash = hash;
    }

    const u32 num_layers = image.info.resources.layers;
    const u32 num_mips = image.info.resources.levels;
    const bool is_gpu_modified = True(image.flags & ImageFlagBits::GpuModified);
    const bool is_gpu_dirty = True(image.flags & ImageFlagBits::GpuDirty);

    if constexpr (BB_DIAGNOSTICS) BbStats::image_upload_bytes.fetch_add(image.info.guest_size, std::memory_order_relaxed);
    boost::container::small_vector<vk::BufferImageCopy, 14> image_copies;
    for (u32 m = 0; m < num_mips; m++) {
        const u32 width = std::max(image.info.size.width >> m, 1u);
        const u32 height = std::max(image.info.size.height >> m, 1u);
        const u32 depth =
            image.info.props.is_volume ? std::max(image.info.size.depth >> m, 1u) : 1u;
        const auto [mip_size, mip_pitch, mip_height, mip_offset] = image.info.mips_layout[m];

        // Protect GPU modified resources from accidental CPU reuploads.
        if (is_gpu_modified && !is_gpu_dirty) {
            const u8* addr = std::bit_cast<u8*>(image.info.guest_address);
            const u64 hash = XXH3_64bits(addr + mip_offset, mip_size);
            if (image.mip_hashes[m] == hash) {
                continue;
            }
            image.mip_hashes[m] = hash;
        }

        const u32 extent_width = mip_pitch ? std::min(mip_pitch, width) : width;
        const u32 extent_height = mip_height ? std::min(mip_height, height) : height;
        image_copies.push_back({
            .bufferOffset = mip_offset,
            .bufferRowLength = mip_pitch,
            .bufferImageHeight = mip_height,
            .imageSubresource{
                .aspectMask = image.aspect_mask & ~vk::ImageAspectFlagBits::eStencil,
                .mipLevel = m,
                .baseArrayLayer = 0,
                .layerCount = num_layers,
            },
            .imageOffset = {0, 0, 0},
            .imageExtent = {extent_width, extent_height, depth},
        });
    }

    if (image_copies.empty()) {
        image.flags &= ~ImageFlagBits::Dirty;
        return;
    }

    scheduler.EndRendering();

    const auto [in_buffer, in_offset] =
        buffer_cache.ObtainBufferForImage(image.info.guest_address, image.info.guest_size);
    const auto [buffer, offset] = tile_manager.DetileImage(in_buffer, in_offset, image.info);
    for (auto& copy : image_copies) {
        copy.bufferOffset += offset;
    }

    runtime.UploadImage(&image, buffer, image_copies);
}

vk::Sampler TextureCache::GetSampler(const AmdGpu::Sampler& sampler,
                                     AmdGpu::BorderColorBuffer border_color_base,
                                     const bool is_depth, float extra_lod_bias, bool isotropic) {
    // Compare and plain uses of one S# need separate samplers; so do extra LOD biases and isotropic ones.
    const u64 hash = HashCombine(HashCombine(HashCombine(XXH3_64bits(&sampler, sizeof(sampler)), is_depth),
                                             u64(std::bit_cast<u32>(extra_lod_bias))),
                                 u64(isotropic));

    std::scoped_lock lock{samplers_mutex};
    const auto [it, new_sampler] = samplers.try_emplace(hash, instance, sampler, border_color_base,
                                                        is_depth, extra_lod_bias, isotropic);
    if (new_sampler) {
        samplers.at(hash).lru_id = sampler_lru_cache.Insert(hash, gc_tick);
    } else {
        sampler_lru_cache.Touch(it->second.lru_id, gc_tick);
    }

    return it->second.Handle();
}

void TextureCache::RegisterImage(ImageId image_id) {
    if constexpr (BB_DIAGNOSTICS) BbStats::images_registered.fetch_add(1, std::memory_order_relaxed);
    Image& image = slot_images[image_id];
    ASSERT_MSG(False(image.flags & ImageFlagBits::Registered),
               "Trying to register an already registered image");
    image.flags |= ImageFlagBits::Registered;
    ++registry_generation;
    ++membership_generation;
    total_used_memory += Common::AlignUp(image.info.guest_size, 1024);
    {
        // For the pressure report: what is being created, to tell a pile-up from images made again and again.
        static std::mutex created_mutex;
        std::scoped_lock lock{created_mutex};
        auto& slot = bb_created[{image.info.size.width, image.info.size.height, int(image.info.pixel_format)}];
        ++slot.first;
        slot.second += image.info.guest_size;
    }
    image.lru_id = lru_cache.Insert(image_id, gc_tick);
    image.lru_touched_tick = gc_tick;
    ForEachPage(image.info.guest_address, image.info.guest_size,
                [this, image_id](u64 page) { page_table[page].push_back(image_id); });
}

void TextureCache::UnregisterImage(ImageId image_id) {
    Image& image = slot_images[image_id];
    ASSERT_MSG(True(image.flags & ImageFlagBits::Registered),
               "Trying to unregister an already unregistered image");
    image.flags &= ~ImageFlagBits::Registered;
    ++registry_generation;
    ++membership_generation;
    lru_cache.Free(image.lru_id);
    total_used_memory -= Common::AlignUp(image.info.guest_size, 1024);
    ForEachPage(image.info.guest_address, image.info.guest_size, [this, image_id](u64 page) {
        const auto page_it = page_table.find(page);
        if (page_it == nullptr) {
            UNREACHABLE_MSG("Unregistering unregistered page=0x{:x}", page << PageShift);
            return;
        }
        auto& image_ids = *page_it;
        const auto vector_it = std::ranges::find(image_ids, image_id);
        if (vector_it == image_ids.end()) {
            ASSERT_MSG(false, "Unregistering unregistered image in page=0x{:x}", page << PageShift);
            return;
        }
        image_ids.erase(vector_it);
    });
}

void TextureCache::TrackImage(ImageId image_id) {
    if constexpr (BB_DIAGNOSTICS) BbStats::image_tracking[0].fetch_add(1, std::memory_order_relaxed);
    auto& image = slot_images[image_id];
    if (!(image.flags & ImageFlagBits::Registered)) {
        return;
    }
    const auto image_begin = image.info.guest_address;
    const auto image_end = image.info.guest_address + image.info.guest_size;
    if (image_begin == image.track_addr && image_end == image.track_addr_end) {
        return;
    }

    if (!image.IsTracked()) {
        // Re-track the whole image
        image.track_addr = image_begin;
        image.track_addr_end = image_end;
        tracker.UpdatePageWatchers<1>(image_begin, image.info.guest_size);
    } else {
        if (image_begin < image.track_addr) {
            TrackImageHead(image_id);
        }
        if (image.track_addr_end < image_end) {
            TrackImageTail(image_id);
        }
    }
}

void TextureCache::TrackImageHead(ImageId image_id) {
    auto& image = slot_images[image_id];
    if (!(image.flags & ImageFlagBits::Registered)) {
        return;
    }
    const auto image_begin = image.info.guest_address;
    if (image_begin == image.track_addr) {
        return;
    }
    ASSERT(image.track_addr != 0 && image_begin < image.track_addr);
    const auto size = image.track_addr - image_begin;
    image.track_addr = image_begin;
    tracker.UpdatePageWatchers<1>(image_begin, size);
}

void TextureCache::TrackImageTail(ImageId image_id) {
    auto& image = slot_images[image_id];
    if (!(image.flags & ImageFlagBits::Registered)) {
        return;
    }
    const auto image_end = image.info.guest_address + image.info.guest_size;
    if (image_end == image.track_addr_end) {
        return;
    }
    ASSERT(image.track_addr_end != 0 && image.track_addr_end < image_end);
    const auto addr = image.track_addr_end;
    const auto size = image_end - image.track_addr_end;
    image.track_addr_end = image_end;
    tracker.UpdatePageWatchers<1>(addr, size);
}

void TextureCache::UntrackImage(ImageId image_id) {
    if constexpr (BB_DIAGNOSTICS) BbStats::image_tracking[1].fetch_add(1, std::memory_order_relaxed);
    auto& image = slot_images[image_id];
    if (!image.IsTracked()) {
        return;
    }
    const auto addr = image.track_addr;
    const auto size = image.track_addr_end - image.track_addr;
    image.track_addr = 0;
    image.track_addr_end = 0;
    if (size != 0) {
        tracker.UpdatePageWatchers<false>(addr, size);
    }
}

void TextureCache::UntrackImageHead(ImageId image_id) {
    auto& image = slot_images[image_id];
    const auto image_begin = image.info.guest_address;
    if (!image.IsTracked() || image_begin < image.track_addr) {
        return;
    }
    const auto addr = tracker.GetNextPageAddr(image_begin);
    const auto size = addr - image_begin;
    image.track_addr = addr;
    if (image.track_addr == image.track_addr_end) {
        // This image spans only 2 pages and both are modified,
        // but the image itself was not directly affected.
        // Cehck its hash later.
        MarkAsMaybeDirty(image_id, image);
    }
    tracker.UpdatePageWatchers<false>(image_begin, size);
}

void TextureCache::UntrackImageTail(ImageId image_id) {
    auto& image = slot_images[image_id];
    const auto image_end = image.info.guest_address + image.info.guest_size;
    if (!image.IsTracked() || image.track_addr_end < image_end) {
        return;
    }
    ASSERT(image.track_addr_end != 0);
    const auto addr = tracker.GetPageAddr(image_end);
    const auto size = image_end - addr;
    image.track_addr_end = addr;
    if (image.track_addr == image.track_addr_end) {
        // This image spans only 2 pages and both are modified,
        // but the image itself was not directly affected.
        // Cehck its hash later.
        MarkAsMaybeDirty(image_id, image);
    }
    tracker.UpdatePageWatchers<false>(addr, size);
}

void TextureCache::GarbageCollectImages() {
    if (instance.CanReportMemoryUsage()) {
        total_used_memory = instance.GetDeviceMemoryUsage();
        // bbport: on integrated GPUs (Steam Deck) the usage covers system-memory heaps holding
        // much more than images (buffers backing guest memory), and the startup budget left
        // ~1 GB after its 8 GB system reserve: usage stayed above the critical mark, so the
        // collector evicted images used two or three frames ago on every submission and wrote
        // GPU-written ones back. Compare with the driver's current budget instead.
        // BB_GC_BUDGET_MB=N: this rule with a fixed budget on any GPU (tests on a desktop).
        static const u64 forced_budget = [] {
            const char* env = std::getenv("BB_GC_BUDGET_MB");
            return env ? std::strtoull(env, nullptr, 10) << 20 : 0;
        }();
        // bbport: on discrete GPUs too (BB_GC_DRIVER_BUDGET=0 reverts to the startup rule). With the startup
        // rule an 8 GB card got a 2.5 GB pressure mark, compared with all device memory in use (buffers,
        // swapchain, ...: ~3.6 GB in a race), so every submission evicted textures that were then created and
        // uploaded again (~67 evictions per 5 s). Measured, 3 pairs: day 1% low 39.3 -> 43.9, 0.1% 32.8 ->
        // 38.3, night 1% 46.9 -> 50.0 FPS (BB_GC_BUDGET_MB=7000 vs default).
        static const bool driver_budget = [] {
            const char* env = std::getenv("BB_GC_DRIVER_BUDGET");
            return !(env && env[0] == '0');
        }();
        if (instance.IsIntegrated() || driver_budget || forced_budget) {
            const u64 budget = forced_budget ? forced_budget : instance.GetDeviceMemoryBudgetNow();
            if (budget != 0) {
                trigger_gc_memory = budget / 10 * 7;
                pressure_gc_memory = budget / 100 * 85;
                critical_gc_memory = budget / 100 * 95;
            }
        }
    }
    if (total_used_memory < trigger_gc_memory) {
        return;
    }
    runtime.BeforeImageAccess(); // image retirement can now preserve a kept stencil plane
    std::scoped_lock lock{mutex};
    bool pressured = false;
    bool aggresive = false;
    u64 ticks_to_destroy = 0;
    size_t num_deletions = 0;

    const auto configure = [&](bool allow_aggressive) {
        pressured = total_used_memory >= pressure_gc_memory;
        aggresive = allow_aggressive && total_used_memory >= critical_gc_memory;
        ticks_to_destroy = aggresive ? 160 : pressured ? 80 : 16;
        ticks_to_destroy = std::min(ticks_to_destroy, gc_tick);
        num_deletions = aggresive ? 40 : pressured ? 20 : 10;
    };
    // bbport: an image that cannot be freed now (GPU-written tiled, or one that needs a download
    // while there is no pressure) used to use up a deletion and stay at the front of the queue.
    // When the oldest images were all of that kind every pass freed nothing and texture memory
    // only grew (12.5 GB on a 9.3 GB budget in our logs). Such an image now moves to the back of
    // the queue for free, and a pass looks at no more than 256 images. BB_GC_SKIP_FIX=0 reverts.
    static const bool skip_fix = [] {
        const char* env = std::getenv("BB_GC_SKIP_FIX");
        return !(env && env[0] == '0');
    }();
    u32 visits = 0;
    const auto clean_up = [&](ImageId image_id) {
        if (num_deletions == 0) {
            return true;
        }
        auto& image = slot_images[image_id];
        const bool download = image.SafeToDownload();
        const bool tiled = image.info.IsTiled();
        // This is a workaround for now. We can't handle non-linear image downloads.
        const bool cannot_free = (tiled && download) || (download && !pressured);
        if (skip_fix) {
            if (++visits > 256) {
                return true;
            }
            if (cannot_free) {
                lru_cache.Touch(image.lru_id, gc_tick);
                ++gc_skipped;
                return false;
            }
            --num_deletions;
        } else {
            --num_deletions;
            if (cannot_free) {
                return false;
            }
        }
        if (download) {
            // bbport: synchronously, while the image still protects its pages. A deferred
            // write-back landed after FreeImage had unprotected them, over whatever the game
            // had meanwhile stored there (e.g. its heap after unloading an area).
            DownloadImageMemory(image_id, true);
            ++gc_downloads;
        }
        ++gc_evictions;
        if constexpr (BB_DIAGNOSTICS) BbTrace::evictions.fetch_add(1, std::memory_order_relaxed);
        FreeImage(image_id);
        if (total_used_memory < critical_gc_memory) {
            if (aggresive) {
                num_deletions >>= 2;
                aggresive = false;
                return false;
            }
            if (pressured && total_used_memory < pressure_gc_memory) {
                num_deletions >>= 1;
                pressured = false;
            }
        }
        return false;
    };

    // Try to remove anything old enough and not high priority.
    configure(false);
    lru_cache.ForEachItemBelow(gc_tick - ticks_to_destroy, clean_up);

    if (total_used_memory >= critical_gc_memory) {
        // If we are still over the critical limit, run an aggressive GC
        configure(true);
        visits = 0;
        lru_cache.ForEachItemBelow(gc_tick - ticks_to_destroy, clean_up);
    }
    // bbport: evictions under memory pressure, at most every 5 s (BB_FRAME_STATS or not).
    if (pressured || gc_downloads != 0) {
        const auto now = std::chrono::steady_clock::now();
        if (now - gc_report_time >= std::chrono::seconds(5)) {
            std::printf("Texture cache: memory pressure, %llu of %llu MiB (critical %llu): "
                        "%llu images evicted, %llu written back, %llu could not be freed since "
                        "the last report\n",
                        (unsigned long long)(total_used_memory >> 20),
                        (unsigned long long)(pressure_gc_memory >> 20),
                        (unsigned long long)(critical_gc_memory >> 20),
                        (unsigned long long)gc_evictions, (unsigned long long)gc_downloads,
                        (unsigned long long)gc_skipped);
            {
                // What the cache holds: the biggest groups of images by size, format and kind, to see what piles up.
                struct Group { u64 bytes = 0, count = 0; u32 w = 0, h = 0; int format = 0; bool tiled = false, download = false; };
                std::map<std::tuple<u32, u32, int, bool, bool>, Group> groups;
                for (auto& image : slot_images) {
                    const bool tiled = image.info.IsTiled(), download = image.SafeToDownload();
                    auto& g = groups[{image.info.size.width, image.info.size.height, int(image.info.pixel_format), tiled, download}];
                    g.bytes += image.info.guest_size;
                    ++g.count;
                    g.w = image.info.size.width;
                    g.h = image.info.size.height;
                    g.format = int(image.info.pixel_format);
                    g.tiled = tiled;
                    g.download = download;
                }
                std::vector<Group> sorted;
                for (const auto& entry : groups) {
                    sorted.push_back(entry.second);
                }
                std::sort(sorted.begin(), sorted.end(), [](const Group& a, const Group& b) { return a.bytes > b.bytes; });
                for (size_t i = 0; i < sorted.size() && i < 4; ++i) {
                    std::printf("Texture cache: group %zu: %llu images %ux%u format %d%s%s, %llu MiB\n", i + 1,
                                (unsigned long long)sorted[i].count, sorted[i].w, sorted[i].h, sorted[i].format,
                                sorted[i].tiled ? " tiled" : "", sorted[i].download ? " GPU-written" : "",
                                (unsigned long long)(sorted[i].bytes >> 20));
                }
            }
            {
                std::vector<std::pair<std::tuple<u32, u32, int>, std::pair<u64, u64>>> made(bb_created.begin(), bb_created.end());
                u64 made_count = 0;
                for (const auto& m : made) {
                    made_count += m.second.first;
                }
                std::sort(made.begin(), made.end(), [](const auto& a, const auto& b) { return a.second.second > b.second.second; });
                std::printf("Texture cache: %llu images made since the last report\n", (unsigned long long)made_count);
                for (size_t i = 0; i < made.size() && i < 3; ++i) {
                    std::printf("Texture cache: made %llu of %ux%u format %d, %llu MiB\n", (unsigned long long)made[i].second.first,
                                std::get<0>(made[i].first), std::get<1>(made[i].first), std::get<2>(made[i].first),
                                (unsigned long long)(made[i].second.second >> 20));
                }
                bb_created.clear();
            }
            gc_report_time = now;
            gc_evictions = gc_downloads = gc_skipped = 0;
        }
    }
}

void TextureCache::GarbageCollectSamplers() {
    total_used_samplers = samplers.size();
    if (total_used_samplers < trigger_gc_samplers) {
        return;
    }
    std::scoped_lock lock{samplers_mutex};
    bool pressured = false;
    bool aggresive = false;
    u64 ticks_to_destroy = 0;
    size_t num_deletions = 0;

    const auto configure = [&](bool allow_aggressive) {
        pressured = total_used_samplers >= pressure_gc_samplers;
        aggresive = allow_aggressive && total_used_samplers >= critical_gc_samplers;
        ticks_to_destroy = aggresive ? 160 : pressured ? 80 : 16;
        ticks_to_destroy = std::min(ticks_to_destroy, gc_tick);
        num_deletions = aggresive ? 40 : pressured ? 20 : 10;
    };
    const auto clean_up = [&](u64 hash) {
        if (num_deletions == 0) {
            return true;
        }
        --num_deletions;
        const size_t lru_id = samplers.at(hash).lru_id;
        samplers.erase(hash);
        sampler_lru_cache.Free(lru_id);
        return false;
    };

    // Try to remove anything old enough and not high priority.
    configure(false);
    sampler_lru_cache.ForEachItemBelow(gc_tick - ticks_to_destroy, clean_up);

    if (total_used_samplers >= critical_gc_samplers) {
        // If we are still over the critical limit, run an aggressive GC
        configure(true);
        sampler_lru_cache.ForEachItemBelow(gc_tick - ticks_to_destroy, clean_up);
    }
}

void TextureCache::RunGarbageCollector() {
    SCOPE_EXIT {
        ++gc_tick;
    };

    GarbageCollectImages();
    GarbageCollectSamplers();
}

void TextureCache::TouchImage(const Image& image) {
    if (False(image.flags & ImageFlagBits::Registered)) {
        if (image.registered_parent_id && slot_images.is_allocated(image.registered_parent_id)) {
            const auto& parent = slot_images[image.registered_parent_id];
            const auto it = depth_twins.find(image.registered_parent_id.index);
            if (True(parent.flags & ImageFlagBits::Registered) && it != depth_twins.end() &&
                &slot_images[it->second] == &image) {
                TouchImage(parent);
            }
        }
        return;
    }
    if (image.lru_touched_tick == gc_tick) {
        return;
    }
    image.lru_touched_tick = gc_tick;
    lru_cache.Touch(image.lru_id, gc_tick);
}

void TextureCache::DeleteImage(ImageId image_id) {
    BbStats::NoteImageFree(reinterpret_cast<std::uint64_t>(__builtin_return_address(0)));
    {
        const auto& freed = slot_images[image_id].info;
        if (freed.size.width == 768 && freed.size.height == 512) {
            if constexpr (BB_DIAGNOSTICS) BbStats::mirror_img_freed.fetch_add(1, std::memory_order_relaxed);
            if constexpr (BB_DIAGNOSTICS) BbStats::mirror_img_freed_stale.fetch_add(BbStats::MirrorStale(freed.guest_address), std::memory_order_relaxed);
        }
    }
    Image& image = slot_images[image_id];
    ASSERT_MSG(!image.IsTracked(), "Image was not untracked");
    ASSERT_MSG(False(image.flags & ImageFlagBits::Registered), "Image was not unregistered");

    // Remove any registered meta areas.
    const auto& meta_info = image.info.meta_info;
    BbCmaskMetadata::Erase(metadata_mutex, surface_metas,
                           std::array<VAddr, 3>{meta_info.cmask_addr, meta_info.fmask_addr,
                                                meta_info.htile_addr});

    {
        std::unique_lock lk{download_images_mutex};
        if (download_images.contains(image_id)) {
            download_images.erase(image_id);
        }
    }

    // Reclaim image and any image views it references.
    scheduler.DeferOperation([this, image_id] {
        Image& image = slot_images[image_id];
        for (auto& backing : image.backing_images) {
            for (const ImageViewId image_view_id : backing.image_view_ids) {
                slot_image_views.erase(image_view_id);
            }
        }
        slot_images.erase(image_id);
    });
}

std::optional<TextureCache::MetaType> TextureCache::IsMeta(VAddr address) const {
    return BbCmaskMetadata::Query(metadata_mutex, surface_metas, address, MetaType::CpuRevokedCMask);
}

bool TextureCache::IsMetaCleared(VAddr address, u32 slice) const {
    return BbCmaskMetadata::Cleared(metadata_mutex, surface_metas, address, slice,
                                   MetaType::CpuRevokedCMask);
}

bool TextureCache::ClearMeta(VAddr address) {
    return BbCmaskMetadata::Clear(metadata_mutex, surface_metas, address, MetaType::CpuRevokedCMask);
}

bool TextureCache::TouchMeta(VAddr address, u32 slice, bool is_clear) {
    return BbCmaskMetadata::Touch(metadata_mutex, surface_metas, address, slice, is_clear,
                                 MetaType::CpuRevokedCMask);
}

void TextureCache::RevokeCmaskForCpuUpload(VAddr address, u64 size) {
    static_assert(sizeof(MetaType) == 4 && alignof(MetaType) == 4);
    static_assert(sizeof(MetaDataInfo) == 8 && alignof(MetaDataInfo) == 4);
    BbCmaskMetadata::Revoke(metadata_mutex, surface_metas, address, size, MetaType::CMask,
                            MetaType::CpuRevokedCMask, registry_generation);
}

} // namespace VideoCore
