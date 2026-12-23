// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#ifdef __ANDROID__
#include <array>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan {
class Instance;
class Scheduler;

class AndroidGraphicsCapture : public std::enable_shared_from_this<AndroidGraphicsCapture> {
public:
    enum class Stage { Scene, SceneAux, Composite, Game, Port, Swapchain,
                       SourceCopyInput, TemporalInput, TemporalOutput, TemporalDepth,
                       TemporalMotion, SourceWriterInput, LateDraw0, LateDraw1, LateDraw2,
                       Producer0, Producer1, Producer2, Producer3,
                       SourceProducer0, SourceProducer1, SourceProducer2, SourceProducer3,
                       FsrInput, FsrOutput, Count };
    static bool Request(std::filesystem::path archive);
    static int Status();
    static bool WantsComposite();
    static VAddr TraceTarget();
    static std::shared_ptr<AndroidGraphicsCapture> Trace(VAddr address = 0);
    static std::shared_ptr<AndroidGraphicsCapture> BeginComposite(VAddr display_address,
                                                                 VAddr scene_address, u64 scene_uid);
    static std::shared_ptr<AndroidGraphicsCapture> Take(u64 frame, VAddr display_address);

    void Read(Stage stage, const Instance& instance, Scheduler& scheduler,
              vk::CommandBuffer commands, vk::Image image, vk::ImageLayout layout,
              vk::Format format, vk::Extent2D extent, std::string context);
    void Skip(Stage stage, std::string reason);
    void Finish(std::string presentation);
    bool Reserve(Stage stage);
    bool ReserveLateDraw(u32 step, u64 uid);
    void SetSourceUid(u64 uid);
    void SetTemporalTrial(u32 applied, bool using_spatial);
    void SetSceneColorFix(bool enabled, u32 matched_draws, u32 masked_draws);

    std::optional<Stage> RecordProducer(u64 image_uid, u64 shader, u64 tick,
                                        bool compute, bool snapshot, bool source = false);
    static constexpr u64 SceneCopyShader = 0x9eff1777ull;
    static constexpr VAddr KnownSceneSource = 0x50078c0000ull;
    static constexpr u64 CorruptColorShader = 0x6c96ab56ull;
    static constexpr bool IsCorruptColorDraw(u64 shader, VAddr target, u32 vertices, u32 target_mask) {
        return shader == CorruptColorShader && target == KnownSceneSource &&
               vertices == 4 && target_mask == 1;
    }
    static void SetTrial(int mode);
    static int Trial();
    static void Probe(std::shared_ptr<struct AndroidGlassProbe>& state, const Instance& instance,
                      Scheduler& scheduler, vk::CommandBuffer commands, vk::Image image,
                      VAddr display, u64 content, u32 width, u32 height, bool hdr);
    static void GlassSource(AndroidGlassProbe& probe, const Instance& instance, Scheduler& scheduler,
                            vk::CommandBuffer commands, vk::Image image, u32 width, u32 height,
                            u64 source, u64 destination);
    static void GlassDisplay(AndroidGlassProbe& probe, u64 input, VAddr display);
    static void GlassDraw(AndroidGlassProbe& probe, u64 target, u64 ps, u32 indices,
                          u32 flags, u64 resources);
    static bool IgnoreLocalLights();
    static bool BypassTemporal();
    static bool MaskCorruptColor();
    static bool BypassPerformanceChanges();
    static bool RepeatSuboptimalRecreation();
    static bool UseReferenceDrawBatch();

    static bool Supports(vk::Format format);

private:
    struct Checkpoint {
        vk::Format format{};
        vk::Extent2D extent{};
        std::string context;
        std::vector<u8> pixels;
        bool complete{};
    };
    struct Producer {
        u64 image_uid{}, shader{}, first_tick{}, last_tick{};
        bool compute{};
        bool source{};
        unsigned count{};
        std::optional<Stage> picture;
    };

    explicit AndroidGraphicsCapture(std::filesystem::path archive);
    static void Complete(std::shared_ptr<AndroidGraphicsCapture> capture, Stage stage,
                         Checkpoint checkpoint);
    static void MaybeWrite(std::shared_ptr<AndroidGraphicsCapture> capture);
    static void Write(std::shared_ptr<AndroidGraphicsCapture> capture);

    std::filesystem::path archive;
    u64 frame{};
    std::array<Checkpoint, static_cast<size_t>(Stage::Count)> checkpoints;
    std::vector<Producer> producers;
    std::array<unsigned, 2> producer_pictures{};
    std::array<u64, 3> late_draw_uids{};
    unsigned unrecorded_producers{};
    u64 composite_scene_uid{}, source_uid{};
    u32 reserved{}, temporal_applied{}, scene_color_draws{}, scene_color_masked{};
    bool spatial_trial{}, scene_color_fix_enabled{};
    std::string presentation;
    std::mutex mutex;
    bool finished{}, writing{};
};
}
#endif
