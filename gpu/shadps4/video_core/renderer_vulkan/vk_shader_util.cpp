// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "common/assert.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#ifdef __ANDROID__
#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdio>
#include "shader_recompiler/backend/spirv/early_fragment_tests.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/runtime_info.h"
#endif

namespace Vulkan {

vk::ShaderModule CompileSPV(std::span<const u32> code, vk::Device device) {
    const vk::ShaderModuleCreateInfo shader_info = {
        .codeSize = code.size() * sizeof(u32),
        .pCode = code.data(),
    };

    auto [module_result, module] = device.createShaderModule(shader_info);
    ASSERT_MSG(module_result == vk::Result::eSuccess, "Failed to compile SPIR-V shader: {}",
               vk::to_string(module_result));
    return module;
}

vk::ShaderModule CompileGuestSPV(std::span<const u32> code, const Instance& instance,
                                [[maybe_unused]] const Shader::Info& info,
                                [[maybe_unused]] const Shader::RuntimeInfo& runtime) {
#ifdef __ANDROID__
    const auto driver = instance.GetDriverID();
    if ((driver == vk::DriverId::eMesaTurnip || driver == vk::DriverId::eQualcommProprietary) &&
        info.sw_stage == Shader::SwStage::Fragment && std::popcount(info.mrt_mask) == 3 &&
        (info.FragmentFlags() & Shader::Info::NoFragmentSideEffects)) {
        const auto& fs = runtime.hw.fs;
        const unsigned targets = std::ranges::count_if(fs.color_buffers, [](const auto& color) {
            return color.data_format != AmdGpu::DataFormat::FormatInvalid;
        });
        if (targets == 3 && fs.num_samples == 1 && !fs.addr_flags.persp_sample_ena &&
            !fs.addr_flags.linear_sample_ena && !fs.clip_distance_emulation && !fs.motion_vectors) {
            auto early = Shader::Backend::SPIRV::WithEarlyFragmentTests(code);
            if (!early.empty()) {
                static std::atomic<u32> modules{0};
                const u32 count = modules.fetch_add(1, std::memory_order_relaxed) + 1;
                if (count <= 8) {
                    std::printf("GPU_MRT_EARLY_DEPTH ps=%016llx modules=%u\n",
                                static_cast<unsigned long long>(info.pgm_hash), count);
                }
                return CompileSPV(early, instance.GetDevice());
            }
        }
    }
#endif
    return CompileSPV(code, instance.GetDevice());
}

} // namespace Vulkan
