// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#ifdef __ANDROID__
#include <array>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan {
class Instance;
class Scheduler;

class AndroidGraphicsCapture : public std::enable_shared_from_this<AndroidGraphicsCapture> {
public:
    enum class Stage { Scene, SceneAux, Composite, Game, Port, Swapchain, Count };
    static bool Request(std::filesystem::path archive);
    static int Status();
    static bool WantsComposite();
    static std::shared_ptr<AndroidGraphicsCapture> BeginComposite(VAddr display_address);
    static std::shared_ptr<AndroidGraphicsCapture> Take(u64 frame, VAddr display_address);

    void Read(Stage stage, const Instance& instance, Scheduler& scheduler,
              vk::CommandBuffer commands, vk::Image image, vk::ImageLayout layout,
              vk::Format format, vk::Extent2D extent, std::string context);
    void Skip(Stage stage, std::string reason);
    void Finish(std::string presentation);

    static bool Supports(vk::Format format);

private:
    struct Checkpoint {
        vk::Format format{};
        vk::Extent2D extent{};
        std::string context;
        std::vector<u8> pixels;
        bool complete{};
    };

    explicit AndroidGraphicsCapture(std::filesystem::path archive);
    static void Complete(std::shared_ptr<AndroidGraphicsCapture> capture, Stage stage,
                         Checkpoint checkpoint);
    static void MaybeWrite(std::shared_ptr<AndroidGraphicsCapture> capture);
    static void Write(std::shared_ptr<AndroidGraphicsCapture> capture);

    std::filesystem::path archive;
    u64 frame{};
    std::array<Checkpoint, static_cast<size_t>(Stage::Count)> checkpoints;
    std::string presentation;
    std::mutex mutex;
    bool finished{}, writing{};
};
}
#endif
