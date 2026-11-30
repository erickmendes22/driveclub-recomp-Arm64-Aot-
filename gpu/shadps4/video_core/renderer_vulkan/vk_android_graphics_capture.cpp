// SPDX-License-Identifier: GPL-2.0-or-later
#include "video_core/renderer_vulkan/vk_android_graphics_capture.h"

#ifdef __ANDROID__
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <sstream>
#include <thread>
#include <utility>

#include <miniz.h>

#include "video_core/buffer_cache/buffer.h"
#include "video_core/renderer_vulkan/lighting_diagnostics.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"

namespace Vulkan {
namespace {
std::mutex request_mutex;
std::filesystem::path pending_archive;
std::atomic<int> status{0}; // 0 idle, 1 pending, 2 stored, -1 failed
constexpr std::array names{"01-jogo.png", "02-port.png", "03-swapchain.png"};

enum class Packing { Rgba, Bgra, Rgb10, Bgr10, Unknown };

Packing ColorPacking(vk::Format format) {
    switch (format) {
    case vk::Format::eR8G8B8A8Unorm:
    case vk::Format::eR8G8B8A8Srgb:
    case vk::Format::eA8B8G8R8UnormPack32:
    case vk::Format::eA8B8G8R8SrgbPack32:
        return Packing::Rgba;
    case vk::Format::eB8G8R8A8Unorm:
    case vk::Format::eB8G8R8A8Srgb:
        return Packing::Bgra;
    case vk::Format::eA2R10G10B10UnormPack32:
        return Packing::Rgb10;
    case vk::Format::eA2B10G10R10UnormPack32:
        return Packing::Bgr10;
    default:
        return Packing::Unknown;
    }
}

std::vector<u8> MakeRgb(const std::vector<u8>& pixels, vk::Format format) {
    const auto packing = ColorPacking(format);
    std::vector<u8> rgb(pixels.size() / 4 * 3);
    for (size_t i = 0; i < pixels.size() / 4; ++i) {
        const auto* src = pixels.data() + i * 4;
        auto* dst = rgb.data() + i * 3;
        if (packing == Packing::Rgba || packing == Packing::Bgra) {
            const bool swap = packing == Packing::Bgra;
            dst[0] = src[swap ? 2 : 0];
            dst[1] = src[1];
            dst[2] = src[swap ? 0 : 2];
        } else {
            u32 word{};
            std::memcpy(&word, src, sizeof(word));
            const auto channel = [word](u32 shift) {
                return u8((((word >> shift) & 1023) * 255 + 511) / 1023);
            };
            const bool red_high = packing == Packing::Rgb10;
            dst[0] = channel(red_high ? 20 : 0);
            dst[1] = channel(10);
            dst[2] = channel(red_high ? 0 : 20);
        }
    }
    return rgb;
}
} // namespace

AndroidGraphicsCapture::AndroidGraphicsCapture(std::filesystem::path archive_, u64 frame_)
    : archive{std::move(archive_)}, frame{frame_} {}

bool AndroidGraphicsCapture::Request(std::filesystem::path archive) {
    std::scoped_lock lock{request_mutex};
    if (archive.empty() || status.load() == 1) {
        return false;
    }
    pending_archive = std::move(archive);
    status.store(1);
    return true;
}

int AndroidGraphicsCapture::Status() {
    return status.load();
}

std::shared_ptr<AndroidGraphicsCapture> AndroidGraphicsCapture::Take(u64 frame) {
    if (status.load(std::memory_order_relaxed) != 1) {
        return {};
    }
    std::scoped_lock lock{request_mutex};
    if (pending_archive.empty()) {
        return {};
    }
    auto capture = std::shared_ptr<AndroidGraphicsCapture>{
        new AndroidGraphicsCapture{std::exchange(pending_archive, {}), frame}};
    std::printf("GPU_FRAME_CAPTURE requested frame=%llu\n", static_cast<unsigned long long>(frame));
    std::fflush(stdout);
    return capture;
}

bool AndroidGraphicsCapture::Supports(vk::Format format) {
    return ColorPacking(format) != Packing::Unknown;
}

void AndroidGraphicsCapture::Read(Stage stage, const Instance& instance, Scheduler& scheduler,
                                  vk::CommandBuffer commands, vk::Image image,
                                  vk::ImageLayout layout, vk::Format format, vk::Extent2D extent,
                                  std::string context) {
    const u64 bytes = u64(extent.width) * extent.height * 4;
    if (!image || !Supports(format) || !bytes || bytes > (48u << 20)) {
        Skip(stage, context + "; unavailable format/size " + vk::to_string(format));
        return;
    }
    auto staging = std::unique_ptr<VideoCore::Buffer>(new (std::nothrow) VideoCore::Buffer(
        instance, 0, bytes, VideoCore::MemoryType::HostCached, "DriveClub graphics capture"));
    if (!staging || !staging->Handle() || staging->mapped_data.size() < bytes) {
        Skip(stage, context + "; readback allocation failed");
        return;
    }
    const vk::BufferImageCopy region{
        .imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
        .imageExtent = {extent.width, extent.height, 1},
    };
    commands.copyImageToBuffer(image, layout, staging->Handle(), region);
    scheduler.RequestHostReadBarrier();
    scheduler.DeferPriorityOperation(LightingDiagnostics::OwnReadback(
        std::move(staging), bytes,
        [capture = shared_from_this(), stage, format, extent, context = std::move(context)](
            std::span<const u8> data) {
            Complete(capture, stage, {format, extent, context, {data.begin(), data.end()}, true});
        }));
}

void AndroidGraphicsCapture::Skip(Stage stage, std::string reason) {
    Complete(shared_from_this(), stage, {{}, {}, std::move(reason), {}, true});
}

void AndroidGraphicsCapture::Complete(std::shared_ptr<AndroidGraphicsCapture> capture, Stage stage,
                                      Checkpoint checkpoint) {
    {
        std::scoped_lock lock{capture->mutex};
        capture->checkpoints[static_cast<size_t>(stage)] = std::move(checkpoint);
    }
    MaybeWrite(std::move(capture));
}

void AndroidGraphicsCapture::Finish(std::string result) {
    {
        std::scoped_lock lock{mutex};
        presentation = std::move(result);
        finished = true;
    }
    MaybeWrite(shared_from_this());
}

void AndroidGraphicsCapture::MaybeWrite(std::shared_ptr<AndroidGraphicsCapture> capture) {
    {
        std::scoped_lock lock{capture->mutex};
        if (!capture->finished || capture->writing ||
            !std::ranges::all_of(capture->checkpoints, &Checkpoint::complete)) {
            return;
        }
        capture->writing = true;
    }
    std::thread{&AndroidGraphicsCapture::Write, std::move(capture)}.detach();
}

void AndroidGraphicsCapture::Write(std::shared_ptr<AndroidGraphicsCapture> capture) {
    auto temporary = capture->archive;
    temporary += ".tmp";
    std::ostringstream description;
    description << "schema=1\ncontent_frame=" << capture->frame << '\n'
                << "presentation=" << capture->presentation << '\n'
                << "01-jogo: entrada selecionada para o processamento final do port\n"
                << "02-port: saida do port antes da escala e das barras da janela\n"
                << "03-swapchain: imagem entregue a fila Vulkan de apresentacao\n"
                << "As imagens de 10 bits sao reduzidas para PNG RGB de 8 bits, sem conversao HDR.\n";
    mz_zip_archive zip{};
    const bool opened = mz_zip_writer_init_file(&zip, temporary.c_str(), 0) != 0;
    bool ok = opened;
    unsigned count{};
    if (opened) {
        for (size_t stage = 0; stage < names.size(); ++stage) {
            auto& checkpoint = capture->checkpoints[stage];
            bool saved = false;
            if (!checkpoint.pixels.empty()) {
                auto rgb = MakeRgb(checkpoint.pixels, checkpoint.format);
                size_t png_size{};
                void* png = tdefl_write_image_to_png_file_in_memory_ex(
                    rgb.data(), int(checkpoint.extent.width), int(checkpoint.extent.height),
                    3, &png_size, 3, 0);
                saved = png && mz_zip_writer_add_mem(&zip, names[stage], png, png_size, 0);
                std::free(png);
            }
            count += saved;
            description << names[stage] << " saved=" << saved << " " << checkpoint.extent.width
                        << 'x' << checkpoint.extent.height << " format="
                        << vk::to_string(checkpoint.format) << " " << checkpoint.context << '\n';
        }
        const auto metadata = description.str();
        ok = mz_zip_writer_add_mem(&zip, "quadro.txt", metadata.data(), metadata.size(), 3) &&
             mz_zip_writer_finalize_archive(&zip);
        ok = mz_zip_writer_end(&zip) && ok;
    }
    std::error_code error;
    if (ok && count) {
        std::filesystem::rename(temporary, capture->archive, error);
        ok = !error;
    } else {
        ok = false;
    }
    if (!ok) {
        std::filesystem::remove(temporary, error);
    }
    std::printf("GPU_FRAME_CAPTURE frame=%llu images=%u saved=%d\n",
                static_cast<unsigned long long>(capture->frame), count, ok);
    std::fflush(stdout);
    status.store(ok ? 2 : -1);
}
} // namespace Vulkan

extern "C" int bbgpu_android_graphics_capture(const char* archive) {
    return archive ? Vulkan::AndroidGraphicsCapture::Request(archive)
                   : Vulkan::AndroidGraphicsCapture::Status();
}
#endif
