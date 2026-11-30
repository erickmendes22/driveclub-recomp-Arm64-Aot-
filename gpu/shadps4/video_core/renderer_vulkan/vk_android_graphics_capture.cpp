// SPDX-License-Identifier: GPL-2.0-or-later
#include "video_core/renderer_vulkan/vk_android_graphics_capture.h"

#ifdef __ANDROID__
#include <algorithm>
#include <atomic>
#include <cmath>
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
std::shared_ptr<AndroidGraphicsCapture> pending_capture;
std::atomic<bool> wants_composite{};
VAddr composite_display{};
unsigned unmatched_flips{};
std::atomic<int> status{0}; // 0 idle, 1 pending, 2 stored, -1 failed
constexpr std::array names{"00-cena-entrada.png", "00-cena-auxiliar.png", "00-composicao.png",
                           "01-jogo.png", "02-port.png", "03-swapchain.png"};
static_assert(names.size() == static_cast<size_t>(AndroidGraphicsCapture::Stage::Count));

enum class Packing { Rgba, Bgra, Rgb10, Bgr10, Rgb111110, Rgba16f, Unknown };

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
    case vk::Format::eB10G11R11UfloatPack32:
        return Packing::Rgb111110;
    case vk::Format::eR16G16B16A16Sfloat:
        return Packing::Rgba16f;
    default:
        return Packing::Unknown;
    }
}

u8 PreviewFloat(u32 bits, u32 mantissa_bits) {
    const u32 exponent = bits >> mantissa_bits;
    const u32 mantissa = bits & ((1u << mantissa_bits) - 1);
    if (exponent == 31) {
        return mantissa == 0 ? 255 : 0;
    }
    const u32 significand = exponent ? (1u << mantissa_bits) | mantissa : mantissa;
    const float linear = std::ldexp(float(significand),
                                    int(std::max(exponent, 1u)) - 15 - int(mantissa_bits));
    return u8(std::lround(255.0f * std::sqrt(linear / (1.0f + linear))));
}

std::vector<u8> MakeRgb(const std::vector<u8>& pixels, vk::Format format) {
    const auto packing = ColorPacking(format);
    const size_t stride = packing == Packing::Rgba16f ? 8 : 4;
    std::vector<u8> rgb(pixels.size() / stride * 3);
    for (size_t i = 0; i < pixels.size() / stride; ++i) {
        const auto* src = pixels.data() + i * stride;
        auto* dst = rgb.data() + i * 3;
        if (packing == Packing::Rgba || packing == Packing::Bgra) {
            const bool swap = packing == Packing::Bgra;
            dst[0] = src[swap ? 2 : 0];
            dst[1] = src[1];
            dst[2] = src[swap ? 0 : 2];
        } else if (packing == Packing::Rgba16f) {
            for (u32 c = 0; c < 3; ++c) {
                const u32 half = src[2 * c] | (u32(src[2 * c + 1]) << 8);
                dst[c] = half & 0x8000 ? 0 : PreviewFloat(half, 10);
            }
        } else {
            u32 word{};
            std::memcpy(&word, src, sizeof(word));
            if (packing == Packing::Rgb111110) {
                dst[0] = PreviewFloat(word & 2047, 6);
                dst[1] = PreviewFloat((word >> 11) & 2047, 6);
                dst[2] = PreviewFloat(word >> 22, 5);
                continue;
            }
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

AndroidGraphicsCapture::AndroidGraphicsCapture(std::filesystem::path archive_)
    : archive{std::move(archive_)} {}

bool AndroidGraphicsCapture::Request(std::filesystem::path archive) {
    std::scoped_lock lock{request_mutex};
    if (archive.empty() || status.load() == 1) {
        return false;
    }
    pending_capture = std::shared_ptr<AndroidGraphicsCapture>{
        new AndroidGraphicsCapture{std::move(archive)}};
    composite_display = 0;
    unmatched_flips = 0;
    wants_composite.store(true);
    status.store(1);
    return true;
}

int AndroidGraphicsCapture::Status() {
    return status.load();
}

bool AndroidGraphicsCapture::WantsComposite() {
    return wants_composite.load(std::memory_order_relaxed);
}

std::shared_ptr<AndroidGraphicsCapture> AndroidGraphicsCapture::BeginComposite(VAddr display_address) {
    std::scoped_lock lock{request_mutex};
    if (!pending_capture || composite_display || !display_address) {
        return {};
    }
    composite_display = display_address;
    wants_composite.store(false, std::memory_order_relaxed);
    return pending_capture;
}

std::shared_ptr<AndroidGraphicsCapture> AndroidGraphicsCapture::Take(u64 frame, VAddr display_address) {
    if (status.load(std::memory_order_relaxed) != 1) {
        return {};
    }
    std::shared_ptr<AndroidGraphicsCapture> capture;
    VAddr recorded_display;
    {
        std::scoped_lock lock{request_mutex};
        if (!pending_capture) {
            return {};
        }
        recorded_display = composite_display;
        if (recorded_display != display_address && ++unmatched_flips < 4) {
            return {};
        }
        // An unrelated buffer or a menu must never supply another frame's internal images.
        if (recorded_display && recorded_display != display_address) {
            capture = std::shared_ptr<AndroidGraphicsCapture>{
                new AndroidGraphicsCapture{std::move(pending_capture->archive)}};
            pending_capture.reset();
        } else {
            capture = std::exchange(pending_capture, {});
        }
        wants_composite.store(false, std::memory_order_relaxed);
    }
    capture->frame = frame;
    if (recorded_display != display_address) {
        const char* reason = recorded_display ? "composite buffer was not flipped"
                                              : "no matching scene composite recorded";
        capture->Skip(Stage::Scene, reason);
        capture->Skip(Stage::SceneAux, reason);
        capture->Skip(Stage::Composite, reason);
    }
    std::printf("GPU_FRAME_CAPTURE requested frame=%llu display=%#llx composite=%#llx\n",
                static_cast<unsigned long long>(frame), static_cast<unsigned long long>(display_address),
                static_cast<unsigned long long>(recorded_display));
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
    const u32 stride = format == vk::Format::eR16G16B16A16Sfloat ? 8 : 4;
    const u64 bytes = u64(extent.width) * extent.height * stride;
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
    description << "schema=2\ncontent_frame=" << capture->frame << '\n'
                << "presentation=" << capture->presentation << '\n'
                << "00-cena-entrada: textura principal lida pelo primeiro passe de composicao encontrado\n"
                << "00-cena-auxiliar: segunda textura de cena do mesmo passe, quando disponivel\n"
                << "00-composicao: alvo do jogo imediatamente depois desse draw\n"
                << "01-jogo: entrada selecionada para o processamento final do port\n"
                << "02-port: saida do port antes da escala e das barras da janela\n"
                << "03-swapchain: imagem entregue a fila Vulkan de apresentacao\n"
                << "Texturas float usam sqrt(linear/(1+linear)) em PNG, demais formatos usam os valores armazenados.\n"
                << "As imagens internas exigem leitura GPU e podem alterar o agrupamento de passes.\n";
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
