// SPDX-License-Identifier: GPL-2.0-or-later
#include "video_core/renderer_vulkan/vk_android_graphics_capture.h"

#ifdef __ANDROID__
#include "video_core/renderer_vulkan/vk_graphics_compat.h"
#include "bbport_toggles.h"
#include "video_core/renderer_vulkan/vk_glass_probe.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <span>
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
std::atomic<bool> probe_requested{};
std::mutex request_mutex;
std::shared_ptr<AndroidGraphicsCapture> pending_capture;
std::atomic<bool> wants_composite{};
std::atomic<VAddr> trace_target{};
std::atomic<int> trial{};
VAddr composite_display{};
unsigned unmatched_flips{};
std::atomic<int> status{0}; // 0 idle, 1 pending, 2 stored, -1 failed
constexpr std::array names{"00-cena-entrada.png", "00-cena-auxiliar.png", "00-composicao.png",
                           "01-jogo.png", "02-port.png", "03-swapchain.png",
                           "04-entrada-9eff1777.png", "05-temporal-entrada.png",
                           "06-temporal-saida.png", "07-temporal-profundidade.png",
                           "08-temporal-movimento.png", "09-origem-entrada.png",
                           "10-apos-63b26ca4.png", "11-apos-e40b5f55.png", "12-apos-6c96ab56.png",
                           "passo-1.png", "passo-2.png",
                           "passo-3.png", "passo-4.png", "origem-1.png", "origem-2.png",
                           "origem-3.png", "origem-4.png", "13-fsr-entrada.png", "14-fsr-saida.png"};
static_assert(names.size() == static_cast<size_t>(AndroidGraphicsCapture::Stage::Count));
static_assert(names.size() < 32);
constexpr size_t first_optional = static_cast<size_t>(AndroidGraphicsCapture::Stage::SourceCopyInput);
constexpr size_t first_producer = static_cast<size_t>(AndroidGraphicsCapture::Stage::Producer0);
constexpr size_t first_source = static_cast<size_t>(AndroidGraphicsCapture::Stage::SourceProducer0);

enum class Packing { Rgba, Bgra, Rgb10, Bgr10, Rgb111110, Rgba16f, DepthPreview, Unknown };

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
    case vk::Format::eR32Sfloat:
        return Packing::DepthPreview;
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
        } else if (packing == Packing::DepthPreview) {
            float depth;
            std::memcpy(&depth, src, sizeof(depth));
            const float normalized = depth > 0.0f && std::isfinite(depth)
                                         ? std::clamp((24.0f + std::log2(depth)) / 24.0f, 0.0f, 1.0f)
                                         : 0.0f;
            std::fill_n(dst, 3, u8(std::lround(normalized * 255.0f)));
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

struct AndroidGlassProbe {
    struct Slot {
        std::atomic<bool> busy{};
        std::unique_ptr<VideoCore::Buffer> buffer;
    };
    struct Source {
        unsigned long long uid{};
        std::atomic<int> luma{-1};
        GlassDraws draws;
    };
    GlassLink link;
    GlassDraws draws;
    std::shared_ptr<Source> pending;
    std::array<std::shared_ptr<Slot>, 4> sources{};
    struct Context {
        unsigned long long frame, rebinds, changes, shader, uid, rebound_frame;
    };
    std::array<Slot, 4> slots{};
    int submitted{}, dropped{};
    // Only the priority queue worker touches these fields, in submission order.
    GlassDetector detector;
    Context onset{};
    struct Result {
        unsigned long long content{};
        std::shared_ptr<Source> source;
        int value() const { return source ? source->luma.load() : -1; }
    };
    Result previous, before, low;
    int paired{}, candidates{};
};

void AndroidGraphicsCapture::GlassDraw(AndroidGlassProbe& probe, u64 target, u64 ps,
                                       u32 indices, u32 flags, u64 resources) {
    probe.draws.Add(target, ps, indices, flags, resources);
}

void AndroidGraphicsCapture::GlassDisplay(AndroidGlassProbe& probe, u64 input, VAddr display) {
    probe.link.Connect(input, display, BbStats::gpu_frames.load());
    probe.draws = {};
}

void AndroidGraphicsCapture::GlassSource(AndroidGlassProbe& probe, const Instance& instance,
                                        Scheduler& scheduler, vk::CommandBuffer commands,
                                        vk::Image image, u32 width, u32 height, u64 source,
                                        u64 destination) {
    probe.link = {};
    probe.pending.reset();
    for (auto& slot : probe.sources) {
        if (!slot) slot = std::make_shared<AndroidGlassProbe::Slot>();
        if (slot->busy.exchange(true)) continue;
        constexpr u32 bytes = 3 * 256;
        if (!slot->buffer) {
            slot->buffer.reset(new (std::nothrow) VideoCore::Buffer(
                instance, 0, bytes, VideoCore::MemoryType::HostCached, "DriveClub HDR probe"));
        }
        if (!slot->buffer || !slot->buffer->Handle() || slot->buffer->mapped_data.size() < bytes) {
            slot->busy.store(false);
            return;
        }
        auto sample = std::make_shared<AndroidGlassProbe::Source>();
        sample->uid = source;
        if (probe.draws.target == source) sample->draws = probe.draws;
        probe.pending = sample;
        probe.link.destination = destination;
        std::array<vk::BufferImageCopy, 3> regions{};
        for (u32 i = 0; i < 3; ++i) {
            regions[i] = vk::BufferImageCopy{
                .bufferOffset = i * 256u,
                .imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
                .imageOffset = {int(width * (600 + 40 * i) / 1280) - 4,
                                int(height * 381 / 720) - 4, 0},
                .imageExtent = {8, 8, 1}};
        }
        commands.copyImageToBuffer(image, vk::ImageLayout::eTransferSrcOptimal,
                                   slot->buffer->Handle(), regions);
        scheduler.RequestHostReadBarrier();
        scheduler.DeferPriorityOperation([slot, sample] {
            slot->buffer->Invalidate(0, 3 * 256);
            const auto* p = slot->buffer->mapped_data.data();
            std::array<int, 3> values{};
            for (auto& value : values) {
                for (int i = 0; i < 64; ++i, p += 4) {
                    u32 word{};
                    std::memcpy(&word, p, sizeof(word));
                    value += 77 * PreviewFloat(word & 2047, 6) +
                             150 * PreviewFloat((word >> 11) & 2047, 6) +
                             29 * PreviewFloat(word >> 22, 5);
                }
                value >>= 14;
            }
            std::sort(values.begin(), values.end());
            sample->luma.store(values[1]);
            slot->busy.store(false);
        });
        return;
    }
}

static void CompareGlassDraws(int index, const GlassDraws& a, const GlassDraws& b,
                              const GlassDraws& c) {
    unsigned changed{}, printed{};
    for (auto* list : {&a, &b, &c}) {
        for (unsigned i = 0; i < list->count; ++i) {
            const auto ps = list->entries[i].shader;
            const auto& x = a.Get(ps);
            const auto& y = b.Get(ps);
            const auto& z = c.Get(ps);
            if ((list != &a && x.count) || (list == &c && y.count)) continue;
            if (x == y && y == z) continue;
            ++changed;
            if (printed >= 16) continue;
            ++printed;
            std::printf("GPU_GLASS_DRAW index=%d ps=%llx calls=%u/%u/%u indices=%u/%u/%u "
                        "flags=%x/%x/%x state_delta=%d/%d resources_delta=%d/%d restored=%d\n",
                        index, ps, x.count,y.count,z.count,x.indices,y.indices,z.indices,
                        x.flags,y.flags,z.flags,x.state != y.state,y.state != z.state,
                        x.resources != y.resources,y.resources != z.resources,x == z);
        }
    }
    std::printf("GPU_GLASS_DRAWS index=%d shaders=%u/%u/%u changed=%u printed=%u overflow=%u/%u/%u\n",
                index,a.count,b.count,c.count,changed,printed,a.overflow,b.overflow,c.overflow);
}

void AndroidGraphicsCapture::Probe(std::shared_ptr<AndroidGlassProbe>& state,
                                    const Instance& instance, Scheduler& scheduler,
                                    vk::CommandBuffer commands, vk::Image image,
                                    VAddr display, u64 content,
                                    u32 width, u32 height, bool hdr) {
    if (probe_requested.load(std::memory_order_relaxed) && probe_requested.exchange(false)) {
        state = std::make_shared<AndroidGlassProbe>();
        std::printf("GPU_GLASS start trial=%d size=%ux%u frames=900\n", Trial(), width, height);
    }
    if (!state) return;
    if (hdr || width < 64 || height < 64) {
        std::printf("GPU_GLASS unsupported hdr=%d size=%ux%u\n", int(hdr), width, height);
        state.reset();
        return;
    }
    auto probe = state;
    AndroidGlassProbe::Result result{content, nullptr};
    if (probe->link.Matches(display, BbStats::gpu_frames.load())) result.source = probe->pending;
    probe->link = {};
    probe->pending.reset();
    probe->draws = {};
    const int index = ++probe->submitted;
    if (index == 900) state.reset();
    constexpr u32 bytes = 5 * 256;
    AndroidGlassProbe::Slot* slot = nullptr;
    for (auto& entry : probe->slots) {
        if (!entry.busy.exchange(true)) {
            slot = &entry;
            break;
        }
    }
    if (!slot) {
        ++probe->dropped;
        if (index == 900 || probe->dropped == 1)
            std::printf("GPU_GLASS skipped index=%d dropped=%d\n", index, probe->dropped);
        return;
    }
    if (!slot->buffer) {
        slot->buffer.reset(new (std::nothrow) VideoCore::Buffer(
            instance, 0, bytes, VideoCore::MemoryType::HostCached, "DriveClub glass probe"));
        if (!slot->buffer || !slot->buffer->Handle() || slot->buffer->mapped_data.size() < bytes) {
            std::printf("GPU_GLASS allocation failed\n");
            state.reset();
            return;
        }
    }
    // SDR output. Sample three areas of the rear window
    // and two controls (roof and road), without retaining any screenshots.
    constexpr u32 x[]{640, 600, 680, 640, 281};
    constexpr u32 y[]{381, 381, 381, 302, 489};
    std::array<vk::BufferImageCopy, 5> regions{};
    for (u32 i = 0; i < regions.size(); ++i) {
        regions[i] = vk::BufferImageCopy{
            .bufferOffset = i * 256u,
            .imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
            .imageOffset = {int(width * x[i] / 1280) - 4, int(height * y[i] / 720) - 4, 0},
            .imageExtent = {8, 8, 1}};
    }
    const vk::MemoryBarrier2 done{.srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
                                  .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
                                  .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
                                  .dstAccessMask = vk::AccessFlagBits2::eTransferRead};
    commands.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &done});
    commands.copyImageToBuffer(image, vk::ImageLayout::eGeneral, slot->buffer->Handle(), regions);
    scheduler.RequestHostReadBarrier();
    const AndroidGlassProbe::Context context{
        BbStats::gpu_frames.load(), BbStats::texture_rebinds.load(),
        BbStats::texture_view_changes.load(), BbStats::last_rebind_shader.load(),
        BbStats::last_rebind_uid.load(), BbStats::last_rebind_frame.load()};
    scheduler.DeferPriorityOperation([probe, slot, index, context, result, mode = Trial(),
                                      dropped = probe->dropped] {
        slot->buffer->Invalidate(0, 5 * 256);
        const auto* p = slot->buffer->mapped_data.data();
        int luma[5]{};
        for (auto& value : luma) {
            for (int i = 0; i < 64; ++i, p += 4)
                value += 77 * p[0] + 150 * p[1] + 29 * p[2];
            value >>= 14;
        }
        slot->busy.store(false);
        std::sort(luma, luma + 3);
        if (result.value() >= 0) ++probe->paired;
        if (index == 2 || index % 100 == 0)
            std::printf("GPU_GLASS_LINK index=%d content=%llu paired=%d hdr=%d output=%d\n",
                        index, result.content, probe->paired, result.value(), luma[1]);
        auto& d = probe->detector;
        if (d.Observe({index, luma[1], luma[3], luma[4], mode})) {
            ++probe->candidates;
            const auto& c = probe->onset;
            std::printf("GPU_GLASS candidate trial=%d index=%d frame=%llu duration=%d "
                        "glass=%d/%d/%d roof=%d road=%d rebinds=%llu changes=%llu "
                        "last_rebind_shader=%016llx last_rebind_uid=%llu last_rebind_frame=%llu\n",
                        mode, d.low.index, c.frame, index - d.low.index,
                        d.before.glass, d.low.glass, luma[1], d.low.roof, d.low.road,
                        c.rebinds, c.changes, c.shader, c.uid, c.rebound_frame);
            const auto& a = probe->before;
            const auto& b = probe->low;
            const bool valid = a.value() >= 0 && b.value() >= 0 && result.value() >= 0;
            std::printf("GPU_GLASS_PAIR index=%d valid=%d content=%llu/%llu/%llu "
                        "pre_9eff1777=%d/%d/%d uid=%llu/%llu/%llu\n",
                        d.low.index, valid, a.content, b.content, result.content,
                        a.value(), b.value(), result.value(), a.source ? a.source->uid : 0ull,
                        b.source ? b.source->uid : 0ull, result.source ? result.source->uid : 0ull);
            if (valid) CompareGlassDraws(d.low.index, a.source->draws, b.source->draws,
                                         result.source->draws);
        }
        if (d.pending && d.low.index == index) {
            probe->onset = context;
            probe->before = probe->previous;
            probe->low = result;
        }
        probe->previous = result;
        if (index == 1 || index % 100 == 0)
            std::printf("GPU_GLASS trial=%d index=%d frame=%llu candidates=%d dropped=%d "
                        "glass=%d roof=%d road=%d rebinds=%llu changes=%llu\n",
                        mode, index, context.frame, probe->candidates, dropped, luma[1],
                        luma[3], luma[4], context.rebinds, context.changes);
    });
}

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
    trace_target.store(0, std::memory_order_relaxed);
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

VAddr AndroidGraphicsCapture::TraceTarget() {
    return trace_target.load(std::memory_order_relaxed);
}

std::shared_ptr<AndroidGraphicsCapture> AndroidGraphicsCapture::Trace(VAddr address) {
    std::scoped_lock lock{request_mutex};
    const auto root = TraceTarget();
    return root && (!address || address == root || address == KnownSceneSource) ? pending_capture
                                                                                 : nullptr;
}

std::shared_ptr<AndroidGraphicsCapture> AndroidGraphicsCapture::BeginComposite(
    VAddr display_address, VAddr scene_address, u64 scene_uid) {
    std::scoped_lock lock{request_mutex};
    if (!pending_capture || composite_display || !display_address) {
        return {};
    }
    if (TraceTarget() == 0 && scene_address) {
        // Start at a known frame boundary so the next capture includes the preceding scene passes.
        trace_target.store(scene_address, std::memory_order_relaxed);
        return {};
    }
    if (scene_address == TraceTarget()) {
        pending_capture->composite_scene_uid = scene_uid;
    }
    composite_display = display_address;
    trace_target.store(0, std::memory_order_relaxed);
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
        if ((!recorded_display || recorded_display != display_address) && ++unmatched_flips < 6) {
            return {};
        }
        // An unrelated buffer or a menu must never supply another frame's internal images.
        if (!recorded_display || recorded_display != display_address) {
            capture = std::shared_ptr<AndroidGraphicsCapture>{
                new AndroidGraphicsCapture{std::move(pending_capture->archive)}};
            pending_capture.reset();
        } else {
            capture = std::exchange(pending_capture, {});
        }
        wants_composite.store(false, std::memory_order_relaxed);
        trace_target.store(0, std::memory_order_relaxed);
    }
    capture->frame = frame;
    if (!recorded_display || recorded_display != display_address) {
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

int AndroidGraphicsCapture::Trial() {
    return trial.load(std::memory_order_relaxed);
}

void AndroidGraphicsCapture::SetTrial(int mode) {
    if (mode == 11) {
        probe_requested.store(true);
        return;
    }
    trial.store(std::clamp(mode, 0, 10), std::memory_order_relaxed);
    std::printf("GPU_FRAME_CAPTURE trial=%d\n", trial.load(std::memory_order_relaxed));
    std::fflush(stdout);
}

bool AndroidGraphicsCapture::IgnoreLocalLights() {
    return trial.load(std::memory_order_relaxed) == 1;
}

bool AndroidGraphicsCapture::BypassTemporal() {
    return trial.load(std::memory_order_relaxed) == 2;
}

bool AndroidGraphicsCapture::MaskCorruptColor() {
    const int mode = trial.load(std::memory_order_relaxed);
    return GraphicsCompat::MaskSceneColor(mode);
}

bool AndroidGraphicsCapture::BypassPerformanceChanges() {
    return trial.load(std::memory_order_relaxed) == 5;
}

bool AndroidGraphicsCapture::RepeatSuboptimalRecreation() {
    return trial.load(std::memory_order_relaxed) == 6;
}

bool AndroidGraphicsCapture::UseReferenceDrawBatch() {
    return trial.load(std::memory_order_relaxed) == 7;
}

bool AndroidGraphicsCapture::Reserve(Stage stage) {
    const u32 bit = 1u << static_cast<u32>(stage);
    if (reserved & bit) {
        return false;
    }
    reserved |= bit;
    return true;
}

bool AndroidGraphicsCapture::ReserveLateDraw(u32 step, u64 uid) {
    const auto stage = static_cast<Stage>(static_cast<u32>(Stage::LateDraw0) + step);
    if (step >= late_draw_uids.size() || !Reserve(stage)) {
        return false;
    }
    late_draw_uids[step] = uid;
    return true;
}

void AndroidGraphicsCapture::SetSourceUid(u64 uid) {
    source_uid = uid;
}

void AndroidGraphicsCapture::SetTemporalTrial(u32 applied, bool requested) {
    temporal_applied = applied;
    spatial_trial = requested;
}

void AndroidGraphicsCapture::SetSceneColorFix(bool enabled, u32 matched_draws, u32 masked_draws) {
    scene_color_fix_enabled = enabled;
    scene_color_draws = matched_draws;
    scene_color_masked = masked_draws;
}

std::optional<AndroidGraphicsCapture::Stage> AndroidGraphicsCapture::RecordProducer(
    u64 image_uid, u64 shader, u64 tick, bool compute, bool snapshot, bool source) {
    if (!producers.empty() && producers.back().image_uid == image_uid &&
        producers.back().shader == shader && producers.back().compute == compute) {
        ++producers.back().count;
        producers.back().last_tick = tick;
        return {};
    }
    if (producers.size() == 96) {
        ++unrecorded_producers;
        return {};
    }
    std::optional<Stage> photo;
    auto& count = producer_pictures[source];
    if (snapshot && count < first_source - first_producer) {
        photo = static_cast<Stage>((source ? first_source : first_producer) + count++);
        Reserve(*photo);
    }
    producers.push_back({image_uid, shader, tick, tick, compute, source, 1, photo});
    return photo;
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
        if (!capture->finished || capture->writing) {
            return;
        }
        for (size_t i = 0; i < capture->checkpoints.size(); ++i) {
            if ((i < first_optional || (capture->reserved & (1u << i))) &&
                !capture->checkpoints[i].complete) {
                return;
            }
        }
        capture->writing = true;
    }
    std::thread{&AndroidGraphicsCapture::Write, std::move(capture)}.detach();
}

void AndroidGraphicsCapture::Write(std::shared_ptr<AndroidGraphicsCapture> capture) {
    auto temporary = capture->archive;
    temporary += ".tmp";
    std::ostringstream description;
    description << "schema=7\ncontent_frame=" << capture->frame << '\n'
                << "presentation=" << capture->presentation << '\n'
                << "00-cena-entrada: textura principal lida pelo primeiro passe de composicao encontrado\n"
                << "00-cena-auxiliar: segunda textura de cena do mesmo passe, quando disponivel\n"
                << "00-composicao: alvo do jogo imediatamente depois desse draw\n"
                << "01-jogo: entrada selecionada para o processamento final do port\n"
                << "02-port: saida do port antes da escala e das barras da janela\n"
                << "03-swapchain: imagem entregue a fila Vulkan de apresentacao\n"
                << "04-entrada-9eff1777: textura HDR efetivamente ligada antes do draw\n"
                << "05-temporal-entrada / 06-temporal-saida: antes e depois do dispatch do jogo\n"
                << "07-temporal-profundidade: previa logaritmica da textura R32F lida pelo shader\n"
                << "08-temporal-movimento: RGB do G-buffer usado na reconstrucao (nao e o vetor de velocidade decodificado)\n"
                << "09-origem-entrada: HDR lido antes de um escritor da textura de origem\n"
                << "10 a 12: HDR imediatamente apos cada draw investigado\n"
                << "13 e 14: cena imediatamente antes e depois da reconstrucao temporal (FSR 3.1 ou Lite, HTP assíncrono exibe a cena anterior), antes do HUD\n"
                << "origem: draws/dispatches que escreveram a textura lida por 9eff1777\n"
                << "Texturas float usam sqrt(linear/(1+linear)) em PNG, demais formatos usam os valores armazenados.\n"
                << "As imagens internas exigem leitura GPU e podem alterar o agrupamento de passes.\n";
    description << "temporal_trial_requested=" << capture->spatial_trial
                << " temporal_bypass_applied=" << capture->temporal_applied << '\n'
                << "scene_color_fix_enabled=" << capture->scene_color_fix_enabled
                << " scene_color_draws=" << capture->scene_color_draws
                << " scene_color_masked=" << capture->scene_color_masked << '\n'
                << "producer_trace_matching_uid=" << capture->composite_scene_uid
                << " source_trace_matching_uid=" << capture->source_uid
                << " omitted_events=" << capture->unrecorded_producers << '\n';
    const auto matches = [&](const Producer& producer) {
        return producer.image_uid == (producer.source ? capture->source_uid
                                                       : capture->composite_scene_uid);
    };
    for (const auto& producer : capture->producers) {
        if (!matches(producer)) {
            continue;
        }
        description << (producer.compute ? "cs=" : "ps=") << std::hex << producer.shader
                    << std::dec << " uid=" << producer.image_uid
                    << " ticks=" << producer.first_tick << '-' << producer.last_tick
                    << " commands=" << producer.count;
        if (producer.picture) {
            description << " picture=" << names[static_cast<size_t>(*producer.picture)];
        }
        description << '\n';
    }
    mz_zip_archive zip{};
    const bool opened = mz_zip_writer_init_file(&zip, temporary.c_str(), 0) != 0;
    bool ok = opened;
    unsigned count{};
    if (opened) {
        for (size_t stage = 0; stage < names.size(); ++stage) {
            constexpr size_t first_late = static_cast<size_t>(Stage::LateDraw0);
            if (stage >= first_late && stage < first_producer && (capture->reserved & (1u << stage)) &&
                capture->late_draw_uids[stage - first_late] != capture->source_uid) {
                description << names[stage] << " saved=0 source UID differs from 9eff1777 input\n";
                continue;
            }
            if (stage >= first_producer && stage < static_cast<size_t>(Stage::FsrInput) &&
                std::ranges::none_of(capture->producers, [&](const auto& producer) {
                    return matches(producer) && producer.picture == static_cast<Stage>(stage);
                })) {
                continue;
            }
            auto& checkpoint = capture->checkpoints[stage];
            if (stage >= first_optional && !(capture->reserved & (1u << stage))) {
                description << names[stage] << " saved=0 not observed in this frame\n";
                continue;
            }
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
extern "C" void bbgpu_android_graphics_trial(int mode) {
    Vulkan::AndroidGraphicsCapture::SetTrial(mode);
}
#endif
