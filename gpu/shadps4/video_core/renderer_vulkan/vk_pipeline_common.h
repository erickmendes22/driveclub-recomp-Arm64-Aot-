// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <vector>

#include "shader_recompiler/backend/bindings.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/runtime_info.h"
#include "video_core/renderer_vulkan/vk_common.h"
#ifdef __ANDROID__
#include "video_core/renderer_vulkan/graphics_push_template.h"
#endif

#include <boost/container/small_vector.hpp>

namespace Shader {
struct Info;
struct PushData;
} // namespace Shader

namespace Vulkan {

// Descriptor array lengths belong to the selected shader permutation. During
// preload the shared Info may already describe another permutation of the same
// bytecode, so retain these lengths separately until the layout is constructed.
using PipelineImageBindingCounts = std::array<std::vector<u32>, Shader::MaxStageTypes>;

static constexpr auto AllGraphicsStageBits =
    vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eTessellationControl |
    vk::ShaderStageFlagBits::eTessellationEvaluation | vk::ShaderStageFlagBits::eGeometry |
    vk::ShaderStageFlagBits::eFragment;

/// bbport: with the driver's cache cold (after a driver update) hundreds of pipelines are built at
/// once while the game loads, and the driver now and then fails one with an unknown or
/// out-of-memory error, which used to end the game. True when the result may go away and the
/// caller should build the pipeline again (after a pause). Gives up after 5 attempts.
bool RetryPipelineCreation(vk::Result result, u32 attempt, const char* kind, const char* name);

class Instance;
class Scheduler;
class DescriptorHeap;

class Pipeline {
public:
    Pipeline(const Instance& instance, Scheduler& scheduler, DescriptorHeap& desc_heap,
             const Shader::Profile& profile, vk::PipelineCache pipeline_cache,
             bool is_compute = false);
    virtual ~Pipeline();

    vk::Pipeline Handle() const noexcept {
        return *pipeline;
    }

    vk::PipelineLayout GetLayout() const noexcept {
        return *pipeline_layout;
    }

    auto GetStages() const {
        static_assert(static_cast<u32>(Shader::SwStage::Compute) == Shader::MaxStageTypes - 1);
        if (is_compute) {
            return std::span{stages.cend() - 1, stages.cend()};
        } else {
            return std::span{stages.cbegin(), stages.cend() - 1};
        }
    }

    const Shader::Info& GetStage(Shader::SwStage stage) const noexcept {
        return *stages[u32(stage)];
    }

    auto GetBoundStages() const {
        static_assert(u32(Shader::SwStage::Fragment) == 0);
        return GetStages().subspan(omits_fragment_stage ? 1 : 0);
    }

    bool OmitsFragmentStage() const { return omits_fragment_stage; }

    Shader::Backend::Bindings InitialResourceBinding() const {
        return omits_fragment_stage ? fragment_binding_end : Shader::Backend::Bindings{};
    }

    bool IsCompute() const {
        return is_compute;
    }

    using DescriptorWrites = std::vector<vk::WriteDescriptorSet>;
    void BindResources(DescriptorWrites& set_writes, const Shader::PushData& push_data) const;

protected:
    [[nodiscard]] std::string GetDebugString() const;

    const Instance& instance;
    Scheduler& scheduler;
    DescriptorHeap& desc_heap;
    const Shader::Profile& profile;
    vk::UniquePipeline pipeline;
    vk::UniquePipelineLayout pipeline_layout;
    vk::UniqueDescriptorSetLayout desc_layout;
#ifdef __ANDROID__
    vk::UniqueDescriptorUpdateTemplate descriptor_template;
    GraphicsPushTemplatePlan descriptor_template_plan;
#endif
    std::array<const Shader::Info*, Shader::MaxStageTypes> stages{};
    Shader::Backend::Bindings fragment_binding_end{};
    bool omits_fragment_stage{};
    bool uses_push_descriptors{};
    bool is_compute;
};

} // namespace Vulkan
