#!/usr/bin/env python3
"""Exercise the production depth-copy probe and draw/fallback routing.

Vulkan command dispatch is replaced with a deterministic transfer/draw backend.
The production SelfTestFormCopy, its barriers, comparison, per-Runtime cache,
and the eligible CopyColorAndDepth branch are compiled unchanged. This checks
policy and ordering; it does not claim to validate any physical GPU driver.
"""
from pathlib import Path
import argparse
import os
import subprocess
import tempfile


def function(text, signature):
    start = text.index(signature)
    brace = text.index("{", start)
    depth, end = 1, brace + 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def main():
    root = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser()
    parser.add_argument("--cxx", default=os.environ.get("CXX", "c++"))
    parser.add_argument("--vulkan-headers", type=Path)
    parser.add_argument("--source", type=Path, default=root / "gpu/shadps4/video_core/renderer_vulkan/vk_runtime.cpp")
    args = parser.parse_args()
    candidates = [args.vulkan_headers, root / "out/android-gpu/prefix/include",
                  root / "out/android-vulkan-sources/Vulkan-Headers/include", Path("/usr/include")]
    headers = next((p for p in candidates if p and (p / "vulkan/vulkan.hpp").is_file()), None)
    if headers is None:
        parser.error("Vulkan headers unavailable; pass --vulkan-headers <include directory>")
    source = args.source.read_text()
    header = args.source.with_suffix(".h").read_text()
    cache_start = header.index("    enum class FormCopyTestState")
    cache_end = header.index("\n\n", cache_start)
    copy_start = source.index("    // bbport: BB_FORM_COPY_SHADER")
    copy_end = source.index("    if (src->info.num_samples == 1 && dst->info.num_samples == 1) {", copy_start)
    harness = r'''
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <utility>
#include <vector>
#include "video_core/renderer_vulkan/vk_common.h"
#include "common/scope_exit.h"
VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE
using u8 = std::uint8_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
constexpr u64 operator""_MB(unsigned long long n) { return n * 1024 * 1024; }
namespace Test {
struct Pixels {
    std::vector<u32> words;
    vk::ImageLayout layout = vk::ImageLayout::eUndefined;
    vk::Format format;
};
std::map<VkImage, Pixels> images;
std::map<VkBuffer, std::vector<u32>> buffers;
std::map<vk::Format, unsigned> queries, probes, game_draws;
std::map<vk::Format, bool> unsupported, corrupt;
uintptr_t next_handle = 1;
unsigned created = 0, upload_changes = 0, host_barriers = 0;
bool canonicalize_upload = true;
template<class T> T Handle() { return reinterpret_cast<T>(++next_handle); }
VKAPI_ATTR void VKAPI_CALL Barrier(VkCommandBuffer, const VkDependencyInfo* dep) {
    for (u32 i = 0; i < dep->imageMemoryBarrierCount; ++i) {
        const auto& barrier = dep->pImageMemoryBarriers[i];
        auto& image = images.at(barrier.image);
        assert(image.layout == vk::ImageLayout(barrier.oldLayout));
        image.layout = vk::ImageLayout(barrier.newLayout);
    }
    for (u32 i = 0; i < dep->memoryBarrierCount; ++i) {
        if (dep->pMemoryBarriers[i].dstAccessMask & VK_ACCESS_2_HOST_READ_BIT) ++host_barriers;
    }
}
VKAPI_ATTR void VKAPI_CALL Upload(VkCommandBuffer, VkBuffer buffer, VkImage image,
                                 VkImageLayout layout, u32 count, const VkBufferImageCopy* regions) {
    assert(count == 1);
    auto& destination = images.at(image);
    assert(destination.layout == vk::ImageLayout(layout));
    const auto& source = buffers.at(buffer);
    const auto& r = regions[0];
    assert(r.imageSubresource.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT);
    const auto offset = r.bufferOffset / 4;
    std::copy_n(source.begin() + offset, destination.words.size(), destination.words.begin());
    if (canonicalize_upload) {
        for (auto& word : destination.words) {
            // A legal backend may canonicalize subnormal depth or signed zero on upload.
            // A matching draw must pass even when it differs from the original upload.
            if (word == 0x80000000u || (word != 0 && word < 0x00800000u)) {
                word = 0;
                ++upload_changes;
            }
        }
    }
}
VKAPI_ATTR void VKAPI_CALL Download(VkCommandBuffer, VkImage image, VkImageLayout layout,
                                   VkBuffer buffer, u32 count, const VkBufferImageCopy* regions) {
    assert(count == 1);
    const auto& source = images.at(image);
    assert(source.layout == vk::ImageLayout(layout));
    auto& destination = buffers.at(buffer);
    const auto offset = regions[0].bufferOffset / 4;
    std::copy(source.words.begin(), source.words.end(), destination.begin() + offset);
}
struct PhysicalDevice {
    auto getImageFormatProperties2(const vk::PhysicalDeviceImageFormatInfo2& info) const {
        ++queries[info.format];
        vk::ImageFormatProperties2 properties{};
        properties.imageFormatProperties = {
            .maxExtent = {64, 64, 1}, .maxMipLevels = 1, .maxArrayLayers = 1,
            .sampleCounts = vk::SampleCountFlagBits::e1,
        };
        return vk::ResultValue<vk::ImageFormatProperties2>(
            unsupported[info.format] ? vk::Result::eErrorFormatNotSupported : vk::Result::eSuccess,
            properties);
    }
};
struct Instance {
    PhysicalDevice GetPhysicalDevice() const { return {}; }
    int GetDevice() const { return 0; }
    int GetAllocator() const { return 0; }
};
struct Scheduler {
    std::vector<std::function<void(vk::CommandBuffer)>> commands;
    std::function<void()> on_finish;
    unsigned finishes = 0, ends = 0;
    bool in_finish = false;
    void EndRendering() { ++ends; }
    template<class F> void Record(F f) { commands.emplace_back(std::move(f)); }
    void Drain() {
        auto pending = std::move(commands);
        commands.clear();
        for (auto& command : pending) command(vk::CommandBuffer{Test::Handle<VkCommandBuffer>()});
    }
    void Finish() {
        assert(!in_finish); // a nested validation would recursively submit/deadlock in production
        in_finish = true;
        if (on_finish) {
            auto callback = std::move(on_finish);
            on_finish = {};
            callback();
        }
        Drain();
        ++finishes;
        in_finish = false;
    }
};
}
namespace VideoCore {
enum class MemoryType { HostCached, DeviceLocal };
struct Buffer {
    vk::Buffer handle;
    vk::Buffer Handle() const { return handle; }
};
struct UniqueImage {
    vk::Image handle;
    vk::ImageCreateInfo image_ci{};
    UniqueImage(int, int) {}
    void Create(const vk::ImageCreateInfo& ci) {
        ++Test::created;
        image_ci = ci;
        handle = vk::Image{Test::Handle<VkImage>()};
        Test::images.emplace(VkImage(handle), Test::Pixels{
            std::vector<u32>(ci.extent.width * ci.extent.height, 0xcccccccc), ci.initialLayout, ci.format});
    }
    operator vk::Image() const { return handle; }
};
constexpr u32 GpuModified = 8, Dirty = 7;
namespace ImageFlagBits { constexpr u32 GpuModified = 8, Dirty = 7; }
struct Image {
    struct Info {
        u32 num_samples = 1;
        struct { bool is_depth = true; } props;
        vk::Format pixel_format = vk::Format::eD32Sfloat;
        struct { u32 width = 8, height = 8, depth = 1; } size;
        struct { u32 levels = 1, layers = 1; } resources;
        int type = 2;
    } info;
    struct Backing { UniqueImage image{0, 0}; } storage;
    Backing* backing = &storage;
    u32 flags = Dirty | GpuModified;
    explicit Image(vk::Format actual, vk::Format described = vk::Format::eUndefined) {
        info.pixel_format = described == vk::Format::eUndefined ? actual : described;
        info.props.is_depth = actual != vk::Format::eR32Sfloat;
        storage.image.Create({.format = actual, .extent = {8, 8, 1}});
        auto& pixels = Test::images.at(VkImage(GetImage())).words;
        for (u32 i = 0; i < pixels.size(); ++i) pixels[i] = 0x3f000000u + i;
        pixels[1] = 0x80000000u;
        pixels[2] = 1;
    }
    vk::Image GetImage() const { return storage.image; }
};
}
struct StagingBufferRef {
    VideoCore::Buffer* buffer;
    u64 offset = 0;
    u8* mapped;
    Test::Scheduler* scheduler;
    void Flush() const {}
    void Invalidate() const { assert(scheduler->commands.empty() && scheduler->finishes); }
};
struct Pool {
    Test::Scheduler& scheduler;
    std::vector<std::unique_ptr<VideoCore::Buffer>> allocations;
    unsigned freed = 0;
    StagingBufferRef Request(u64 bytes, VideoCore::MemoryType type, u64 = 0, bool = false) {
        auto buffer = std::make_unique<VideoCore::Buffer>();
        buffer->handle = vk::Buffer{Test::Handle<VkBuffer>()};
        auto& data = Test::buffers[VkBuffer(buffer->handle)];
        // The fallback's large scratch reservation need not be fully materialized in this backend.
        data.resize(type == VideoCore::MemoryType::DeviceLocal ? 64 : bytes / 4, 0xeeeeeeee);
        StagingBufferRef ref{buffer.get(), 0, reinterpret_cast<u8*>(data.data()), &scheduler};
        allocations.push_back(std::move(buffer));
        return ref;
    }
    void FreeDeferred(const StagingBufferRef&) { ++freed; }
};
struct BlitHelper {
    Test::Scheduler& scheduler;
    void CopyDepthToColor(u32 width, u32 height, vk::Format format, vk::Format,
                          vk::Image source, vk::Image destination) {
        (width == 64 && height == 64 ? Test::probes : Test::game_draws)[format]++;
        scheduler.Record([=](vk::CommandBuffer) {
            auto& drawn = Test::images.at(VkImage(destination)).words;
            drawn = Test::images.at(VkImage(source)).words;
            if (Test::corrupt[format]) drawn[1] ^= 0x80000000u; // +0 != -0, despite float equality
        });
    }
};
vk::ImageType ConvertImageType(int) { return vk::ImageType::e2D; }
struct Runtime {
    Test::Instance instance;
    Test::Scheduler scheduler;
    Pool staging_pool{scheduler};
    std::unique_ptr<BlitHelper> blit_helper = std::make_unique<BlitHelper>(scheduler);
    unsigned flushes = 0, buffer_copies = 0;
PRODUCTION_CACHE
    bool SelfTestFormCopy(vk::Format format);
    void FlushBarriers() { ++flushes; }
    void FlushImageBarriers() { ++flushes; }
    bool Transit(VideoCore::Image*, vk::ImageLayout, vk::PipelineStageFlags2, vk::AccessFlags2) { return false; }
    void VerifyFormCopy(VideoCore::Image*, VideoCore::Image*) {}
    void CopyImageWithBuffer(VideoCore::Image* src, VideoCore::Image* dst,
                             const VideoCore::Buffer*, u64) {
        ++buffer_copies;
        const auto s = src->GetImage(), d = dst->GetImage();
        scheduler.Record([s, d](vk::CommandBuffer) {
            Test::images.at(VkImage(d)).words = Test::images.at(VkImage(s)).words;
        });
        dst->flags = (dst->flags | (src->flags & VideoCore::GpuModified)) & ~VideoCore::Dirty;
    }
    bool CopyColorAndDepth(VideoCore::Image* src, VideoCore::Image* dst) {
PRODUCTION_COPY_BRANCH
        return false; // ineligible copies continue through other production paths, outside this guard
    }
};
PRODUCTION_HELPERS
PRODUCTION_SELF_TEST
void ExpectCopied(Runtime& runtime, VideoCore::Image& source, VideoCore::Image& target) {
    assert(runtime.CopyColorAndDepth(&source, &target));
    runtime.scheduler.Drain();
    assert(Test::images.at(VkImage(target.GetImage())).words == Test::images.at(VkImage(source.GetImage())).words);
    assert((target.flags & VideoCore::Dirty) == 0);
}
int main(int argc, char**) {
    VULKAN_HPP_DEFAULT_DISPATCHER.vkCmdPipelineBarrier2 = Test::Barrier;
    VULKAN_HPP_DEFAULT_DISPATCHER.vkCmdCopyBufferToImage = Test::Upload;
    VULKAN_HPP_DEFAULT_DISPATCHER.vkCmdCopyImageToBuffer = Test::Download;
    Runtime runtime;
    VideoCore::Image source(vk::Format::eD32Sfloat), target(vk::Format::eR32Sfloat);
    if (argc > 1) {
        assert(!runtime.CopyColorAndDepth(&source, &target));
        assert(Test::queries.empty() && Test::probes.empty());
        std::puts("PASS: explicit shader-copy disable does not probe or draw");
        return 0;
    }
#ifdef __ANDROID__
    // First real backing format only; upload changes are not draw mismatches.
    ExpectCopied(runtime, source, target);
    assert(Test::upload_changes > 0 && Test::host_barriers == 1);
    assert(Test::probes[vk::Format::eD32Sfloat] == 1 && Test::queries[vk::Format::eD32SfloatS8Uint] == 0);
    assert(runtime.scheduler.finishes == 1 && runtime.staging_pool.freed == 3 && runtime.buffer_copies == 0);
    Test::images.at(VkImage(source.GetImage())).words[5] = 0x3f012345;
    ExpectCopied(runtime, source, target);
    assert(Test::probes[vk::Format::eD32Sfloat] == 1 && runtime.scheduler.finishes == 1);

    // The real Vulkan backing may differ from guest metadata. D32S8 must be tested separately.
    VideoCore::Image stencil(vk::Format::eD32SfloatS8Uint, vk::Format::eD32Sfloat);
    Test::corrupt[vk::Format::eD32SfloatS8Uint] = true;
    ExpectCopied(runtime, stencil, target);
    assert(Test::probes[vk::Format::eD32SfloatS8Uint] == 1 && runtime.buffer_copies == 1);
    assert(Test::game_draws[vk::Format::eD32SfloatS8Uint] == 0);
    Test::images.at(VkImage(stencil.GetImage())).words[5] ^= 0x1234;
    ExpectCopied(runtime, stencil, target);
    assert(Test::probes[vk::Format::eD32SfloatS8Uint] == 1 && runtime.buffer_copies == 2);

    // The scratch buffer is fixed at 128 MiB. Describe larger images without
    // allocating them: neither reservation nor copy may occur after a failed probe.
    const auto allocations = runtime.staging_pool.allocations.size();
    for (u32 dimension : {8192u, 0x80000000u}) {
        stencil.info.size.width = stencil.info.size.height = dimension;
        target.info.size.width = target.info.size.height = dimension;
        assert(!runtime.CopyColorAndDepth(&stencil, &target));
        assert(runtime.buffer_copies == 2 && runtime.staging_pool.allocations.size() == allocations);
        assert(runtime.scheduler.commands.empty());
    }
    stencil.info.size.width = stencil.info.size.height = 8;
    target.info.size.width = target.info.size.height = 8;

    // A new Runtime/device must not inherit a failed or passing result.
    Test::corrupt[vk::Format::eD32SfloatS8Uint] = false;
    Runtime fresh;
    ExpectCopied(fresh, stencil, target);
    assert(Test::probes[vk::Format::eD32SfloatS8Uint] == 2 && fresh.buffer_copies == 0);

    // No image creation or submission for unsupported configurations, cached on repetition.
    Runtime unsupported;
    Test::unsupported[vk::Format::eD32SfloatS8Uint] = true;
    const auto created = Test::created;
    const auto queried = Test::queries[vk::Format::eD32SfloatS8Uint];
    ExpectCopied(unsupported, stencil, target);
    ExpectCopied(unsupported, stencil, target);
    assert(Test::created == created && unsupported.scheduler.finishes == 0);
    assert(Test::queries[vk::Format::eD32SfloatS8Uint] == queried + 1 && unsupported.buffer_copies == 2);
    Test::unsupported[vk::Format::eD32SfloatS8Uint] = false;

    // A submission callback can request another copy. Both same/different-format
    // reentries must use the transfer path and leave the untested second format eligible later.
    Runtime nested;
    const auto d32_probes = Test::probes[vk::Format::eD32Sfloat];
    const auto d32s8_probes = Test::probes[vk::Format::eD32SfloatS8Uint];
    nested.scheduler.on_finish = [&] {
        assert(nested.CopyColorAndDepth(&source, &target));
        assert(nested.CopyColorAndDepth(&stencil, &target));
        assert(nested.buffer_copies == 2);
    };
    ExpectCopied(nested, source, target);
    assert(Test::probes[vk::Format::eD32Sfloat] == d32_probes + 1);
    assert(Test::probes[vk::Format::eD32SfloatS8Uint] == d32s8_probes);
    ExpectCopied(nested, stencil, target);
    assert(Test::probes[vk::Format::eD32SfloatS8Uint] == d32s8_probes + 1);
    std::puts("PASS: production probe checks transfer bits, per-format/device reuse, failure/unsupported/nested buffer fallback");
#else
    // Desktop default must not allocate a probe or wait, even before the first draw.
    ExpectCopied(runtime, source, target);
    assert(Test::queries.empty() && Test::probes.empty() && runtime.scheduler.finishes == 0);
    Test::corrupt[vk::Format::eD32Sfloat] = true;
    assert(!runtime.SelfTestFormCopy(vk::Format::eD32Sfloat)); // explicit diagnostic remains available
    const auto probes = Test::probes[vk::Format::eD32Sfloat];
    assert(runtime.CopyColorAndDepth(&source, &target));
    assert(runtime.buffer_copies == 0 && Test::probes[vk::Format::eD32Sfloat] == probes);
    std::puts("PASS: desktop draw default is unchanged; explicit diagnostic reports failure without changing policy");
#endif
}
'''
    harness = harness.replace("PRODUCTION_CACHE", header[cache_start:cache_end])
    harness = harness.replace("PRODUCTION_COPY_BRANCH", source[copy_start:copy_end])
    helpers = function(source, "const char* DepthName(") + "\n" + function(source, "vk::ImageMemoryBarrier2 LayoutBarrier(")
    harness = harness.replace("PRODUCTION_HELPERS", helpers)
    harness = harness.replace("PRODUCTION_SELF_TEST", function(source, "bool Runtime::SelfTestFormCopy("))
    with tempfile.TemporaryDirectory(prefix="driveclub-depth-form-copy-") as temporary:
        source_file = Path(temporary) / "guard.cpp"
        source_file.write_text(harness)
        for android in (True, False):
            binary = Path(temporary) / ("android-guard" if android else "desktop-guard")
            command = [args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror",
                       "-Wno-unknown-pragmas", "-Wno-missing-field-initializers",
                       "-isystem", str(headers), "-I" + str(root / "gpu/shadps4")]
            if android:
                command.append("-D__ANDROID__")
            subprocess.run(command + [str(source_file), "-o", str(binary)], check=True)
            env = dict(os.environ, BB_FORM_COPY_SHADER="1")
            subprocess.run([str(binary)], env=env, check=True)
            subprocess.run([str(binary), "disabled"], env=dict(env, BB_FORM_COPY_SHADER="0"), check=True)
            if android:
                default_env = dict(os.environ)
                default_env.pop("BB_FORM_COPY_SHADER", None)
                subprocess.run([str(binary), "default-transfer"], env=default_env, check=True)


if __name__ == "__main__":
    main()
