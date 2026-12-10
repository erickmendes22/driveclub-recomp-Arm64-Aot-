// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "video_core/buffer_cache/buffer_cache.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/texture_cache/image.h"
#include "video_core/texture_cache/image_info.h"
#include "video_core/texture_cache/image_view.h"
#include "video_core/texture_cache/tile_manager.h"
#include "video_core/texture_cache/tiling_dispatch.h"

#include "video_core/host_shaders/tiling_macro_128_comp.h"
#include "video_core/host_shaders/tiling_macro_16_comp.h"
#include "video_core/host_shaders/tiling_macro_32_comp.h"
#include "video_core/host_shaders/tiling_macro_64_comp.h"
#include "video_core/host_shaders/tiling_macro_8_comp.h"
#include "video_core/host_shaders/tiling_macro_96_comp.h"
#include "video_core/host_shaders/tiling_micro_128_comp.h"
#include "video_core/host_shaders/tiling_micro_16_comp.h"
#include "video_core/host_shaders/tiling_micro_32_comp.h"
#include "video_core/host_shaders/tiling_micro_64_comp.h"
#include "video_core/host_shaders/tiling_micro_8_comp.h"
#include "video_core/host_shaders/tiling_micro_96_comp.h"
#include "video_core/host_shaders/tiling_visible_macro_32_comp.h"
#include "video_core/host_shaders/tiling_visible_micro_32_comp.h"

#include <magic_enum/magic_enum.hpp>
#include <tuple>
#include <vk_mem_alloc.h>

namespace VideoCore {

struct TilingInfo {
    u32 bank_swizzle;
    u32 micro_tiled_mips;
    u32 num_mips;
    std::array<ImageInfo::MipInfo, 16> mips;
    u32 visible_width;
    u32 visible_height;
};

TileManager::TileManager(const Vulkan::Instance& instance_, Vulkan::Scheduler& scheduler_,
                         Vulkan::Runtime& runtime_, BufferCache& buffer_cache_)
    : instance{instance_}, scheduler{scheduler_}, runtime{runtime_}, buffer_cache{buffer_cache_} {
    const auto device = instance.GetDevice();
    const std::array<vk::DescriptorSetLayoutBinding, 3> bindings = {{
        {
            .binding = 0,
            .descriptorType = vk::DescriptorType::eStorageBuffer,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eCompute,
        },
        {
            .binding = 1,
            .descriptorType = vk::DescriptorType::eStorageBuffer,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eCompute,
        },
        {
            .binding = 2,
            .descriptorType = vk::DescriptorType::eUniformBuffer,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eCompute,
        },
    }};

    const vk::DescriptorSetLayoutCreateInfo desc_layout_ci = {
        .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
        .bindingCount = static_cast<u32>(bindings.size()),
        .pBindings = bindings.data(),
    };
    auto desc_layout_result = device.createDescriptorSetLayoutUnique(desc_layout_ci);
    ASSERT_MSG(desc_layout_result.result == vk::Result::eSuccess,
               "Failed to create descriptor set layout: {}",
               vk::to_string(desc_layout_result.result));
    desc_layout = std::move(desc_layout_result.value);

    const vk::DescriptorSetLayout set_layout = *desc_layout;
    const vk::PipelineLayoutCreateInfo layout_info = {
        .setLayoutCount = 1U,
        .pSetLayouts = &set_layout,
        .pushConstantRangeCount = 0U,
        .pPushConstantRanges = nullptr,
    };
    auto [layout_result, layout] = device.createPipelineLayoutUnique(layout_info);
    ASSERT_MSG(layout_result == vk::Result::eSuccess, "Failed to create pipeline layout: {}",
               vk::to_string(layout_result));
    pl_layout = std::move(layout);
}

TileManager::~TileManager() = default;

vk::Pipeline TileManager::GetTilingPipeline(const ImageInfo& info, bool is_tiler, bool visible_d32) {
    const TilingKey key{
        .tile_mode = info.tile_mode,
        .num_bits = info.num_bits,
        .num_samples = info.num_samples,
        .is_tiler = is_tiler,
        .visible_d32 = visible_d32,
    };
    if (const auto it = tiling_pipelines.find(key); it != tiling_pipelines.end()) {
        return *it->second;
    }

    const auto device = instance.GetDevice();
    const auto micro_tile_mode = AmdGpu::GetMicroTileMode(info.tile_mode);
    const bool is_macro = AmdGpu::IsMacroTiled(info.array_mode);
    std::array<u32, 12> spec_data{
        info.num_samples,
        u32(micro_tile_mode),
        AmdGpu::GetMicroTileThickness(info.array_mode),
        u32(is_tiler),
    };
    if (is_macro) {
        const auto macro_tile_mode =
            AmdGpu::CalculateMacrotileMode(info.tile_mode, info.num_bits, info.num_samples);
        spec_data[4] = u32(info.array_mode);
        spec_data[5] = u32(AmdGpu::GetPipeConfig(info.tile_mode));
        spec_data[6] = AmdGpu::GetBankWidth(macro_tile_mode);
        spec_data[7] = AmdGpu::GetBankHeight(macro_tile_mode);
        spec_data[8] = AmdGpu::GetNumBanks(macro_tile_mode);
        spec_data[9] = std::bit_width(spec_data[8]) - 1;
        spec_data[10] = AmdGpu::CalculateTileSplit(info.tile_mode, info.array_mode, micro_tile_mode,
                                                   info.num_bits);
        spec_data[11] = AmdGpu::GetMacrotileAspect(macro_tile_mode);
    }

    std::span<const u32> code;
    switch (info.num_bits) {
    case 8:
        code = is_macro ? std::span<const u32>{TILING_MACRO_8_COMP}
                        : std::span<const u32>{TILING_MICRO_8_COMP};
        break;
    case 16:
        code = is_macro ? std::span<const u32>{TILING_MACRO_16_COMP}
                        : std::span<const u32>{TILING_MICRO_16_COMP};
        break;
    case 32:
        if (visible_d32) {
            code = is_macro ? std::span<const u32>{TILING_VISIBLE_MACRO_32_COMP}
                            : std::span<const u32>{TILING_VISIBLE_MICRO_32_COMP};
        } else {
            code = is_macro ? std::span<const u32>{TILING_MACRO_32_COMP}
                            : std::span<const u32>{TILING_MICRO_32_COMP};
        }
        break;
    case 64:
        code = is_macro ? std::span<const u32>{TILING_MACRO_64_COMP}
                        : std::span<const u32>{TILING_MICRO_64_COMP};
        break;
    case 96:
        code = is_macro ? std::span<const u32>{TILING_MACRO_96_COMP}
                        : std::span<const u32>{TILING_MICRO_96_COMP};
        break;
    case 128:
        code = is_macro ? std::span<const u32>{TILING_MACRO_128_COMP}
                        : std::span<const u32>{TILING_MICRO_128_COMP};
        break;
    default:
        UNREACHABLE_MSG("Unsupported tiling pixel width {}", info.num_bits);
    }

    const auto module = Vulkan::CompileSPV(code, device);
    static constexpr auto spec_entries = [] {
        std::array<vk::SpecializationMapEntry, 12> entries{};
        for (u32 i = 0; i < entries.size(); ++i) {
            entries[i] = vk::SpecializationMapEntry{i, i * u32(sizeof(u32)), sizeof(u32)};
        }
        return entries;
    }();

    const u32 spec_count = is_macro ? 12 : 4;
    const vk::SpecializationInfo specialization{
        .mapEntryCount = spec_count,
        .pMapEntries = spec_entries.data(),
        .dataSize = spec_count * sizeof(u32),
        .pData = spec_data.data(),
    };

    const auto module_name = fmt::format("{}_{} {}", magic_enum::enum_name(info.tile_mode),
                                         info.num_bits, visible_d32 ? "visible tiler" :
                                                        is_tiler ? "tiler" : "detiler");
    LOG_INFO(Render_Vulkan, "Creating tiling pipeline {}", module_name);
    Vulkan::SetObjectName(device, module, module_name);

    const vk::PipelineShaderStageCreateInfo shader_ci = {
        .stage = vk::ShaderStageFlagBits::eCompute,
        .module = module,
        .pName = "main",
        .pSpecializationInfo = &specialization,
    };
    const vk::ComputePipelineCreateInfo compute_pipeline_ci = {
        .stage = shader_ci,
        .layout = *pl_layout,
    };

    auto [result, pipeline] =
        device.createComputePipelineUnique(VK_NULL_HANDLE, compute_pipeline_ci);
    ASSERT_MSG(result == vk::Result::eSuccess, "Detiler pipeline creation failed {}",
               vk::to_string(result));
    const auto handle = *pipeline;
    tiling_pipelines.emplace(key, std::move(pipeline));
    device.destroyShaderModule(module);
    return handle;
}

void TileManager::RecordTilingDispatch(vk::Pipeline pipeline, const vk::DescriptorBufferInfo& tiled,
                                       const vk::DescriptorBufferInfo& linear,
                                       const vk::DescriptorBufferInfo& params, u32 dim_x) {
    scheduler.Record([pipeline, layout = *pl_layout, tiled, linear, params,
                      dim_x](vk::CommandBuffer cmdbuf) {
        cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, pipeline);
        const std::array<vk::WriteDescriptorSet, 3> set_writes = {{
            {
                .dstBinding = 0,
                .descriptorCount = 1,
                .descriptorType = vk::DescriptorType::eStorageBuffer,
                .pBufferInfo = &tiled,
            },
            {
                .dstBinding = 1,
                .descriptorCount = 1,
                .descriptorType = vk::DescriptorType::eStorageBuffer,
                .pBufferInfo = &linear,
            },
            {
                .dstBinding = 2,
                .descriptorCount = 1,
                .descriptorType = vk::DescriptorType::eUniformBuffer,
                .pBufferInfo = &params,
            },
        }};
        cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, layout, 0, set_writes);
        cmdbuf.dispatch(dim_x, 1, 1);
    });
}

std::pair<const Buffer*, u64> TileManager::DetileImage(const VideoCore::Buffer* in_buffer,
                                                       u64 in_offset, const ImageInfo& info) {
    if (!info.props.is_tiled) {
        return {in_buffer, in_offset};
    }

    TilingInfo params{};
    params.bank_swizzle = info.bank_swizzle;
    params.micro_tiled_mips = info.micro_tiled_mips;
    params.num_mips = info.resources.levels;
    ASSERT_MSG(params.num_mips <= params.mips.size(), "Too many detiling mip levels");
    for (u32 mip = 0; mip < params.num_mips; ++mip) {
        auto& mip_info = params.mips[mip];
        mip_info = info.mips_layout[mip];
        if (info.props.is_block) {
            mip_info.pitch = std::max((mip_info.pitch + 3) / 4, 1U);
            mip_info.height = std::max((mip_info.height + 3) / 4, 1U);
        }
    }

    const auto dispatch = TilingDispatch::Plan(
        std::span<const ImageInfo::MipInfo>{params.mips.data(), params.num_mips},
        info.num_bits, info.guest_size);
    ASSERT_MSG(dispatch && in_offset <= in_buffer->size_bytes &&
                   dispatch->bytes <= in_buffer->size_bytes - in_offset,
               "Invalid detiling mip range");

    const auto [params_buffer, params_offset] =
        buffer_cache.CopyToStream(&params, sizeof(params), instance.UniformMinAlignment());
    const vk::DescriptorBufferInfo params_buffer_info{
        .buffer = params_buffer->Handle(),
        .offset = params_offset,
        .range = sizeof(params),
    };

    const auto staging = runtime.GetStagingPool().Request(dispatch->bytes, MemoryType::DeviceLocal);

    scheduler.EndRendering();
    runtime.FlushBarriers();

    const vk::DescriptorBufferInfo tiled_buffer_info{
        .buffer = in_buffer->Handle(),
        .offset = in_offset,
        .range = dispatch->bytes,
    };
    const vk::DescriptorBufferInfo linear_buffer_info{
        .buffer = staging.buffer->Handle(),
        .offset = staging.offset,
        .range = dispatch->bytes,
    };
    // bbport: recorded with copies of the descriptor infos (threaded recording).
    RecordTilingDispatch(GetTilingPipeline(info, false), tiled_buffer_info, linear_buffer_info,
                         params_buffer_info, dispatch->groups);

    // Keep reads in the tracker as well: the guest can overwrite a tiled source
    // through a later transfer/clear while this dispatch is still consuming it.
    runtime.AccessBuffer(in_buffer, in_offset, dispatch->bytes,
                         vk::PipelineStageFlagBits2::eComputeShader,
                         vk::AccessFlagBits2::eShaderRead);
    runtime.AccessBuffer(params_buffer, params_buffer_info.offset, params_buffer_info.range,
                         vk::PipelineStageFlagBits2::eComputeShader,
                         vk::AccessFlagBits2::eUniformRead);
    runtime.AccessBuffer(staging.buffer, staging.offset, dispatch->bytes,
                         vk::PipelineStageFlagBits2::eComputeShader,
                         vk::AccessFlagBits2::eShaderWrite);

    return {staging.buffer, staging.offset};
}

std::pair<const Buffer*, u64> TileManager::TileImage(
    Image& in_image, std::span<vk::BufferImageCopy> buffer_copies, const Buffer* out_buffer,
    u64 out_offset, const ImageInfo* guest_layout, bool visible_d32) {
    const auto& info = guest_layout ? *guest_layout : in_image.info;
    if (buffer_copies.empty()) {
        return {};
    }
    if (!info.props.is_tiled) {
        for (auto& copy : buffer_copies) {
            copy.bufferOffset += out_offset;
        }
        runtime.DownloadImage(&in_image, out_buffer, buffer_copies);
        return {out_buffer, out_offset};
    }

    TilingInfo params{};
    params.bank_swizzle = info.bank_swizzle;
    params.micro_tiled_mips = info.micro_tiled_mips;
    params.num_mips = static_cast<u32>(buffer_copies.size());
    ASSERT_MSG(params.num_mips <= params.mips.size(), "Too many tiling mip levels");
    for (u32 mip = 0; mip < params.num_mips; ++mip) {
        ASSERT_MSG(buffer_copies[mip].imageSubresource.mipLevel == mip,
                   "Tiling requires a contiguous mip prefix");
        auto& mip_info = params.mips[mip];
        mip_info = info.mips_layout[mip];
        if (info.props.is_block) {
            mip_info.pitch = std::max((mip_info.pitch + 3) / 4, 1U);
            mip_info.height = std::max((mip_info.height + 3) / 4, 1U);
        }
    }

    const auto dispatch = TilingDispatch::Plan(
        std::span<const ImageInfo::MipInfo>{params.mips.data(), params.num_mips},
        info.num_bits, info.guest_size);
    ASSERT_MSG(dispatch && out_offset <= out_buffer->size_bytes &&
                   dispatch->bytes <= out_buffer->size_bytes - out_offset,
               "Invalid tiling mip range");

    const u32 groups = [&] {
        if (!visible_d32) {
            return dispatch->groups;
        }
        const auto& copy = buffer_copies.front();
        const auto& mip = params.mips[0];
        const auto visible_groups = TilingDispatch::VisibleD32Groups(
            copy.imageExtent.width, copy.imageExtent.height, mip.pitch, mip.height, mip.size);
        ASSERT_MSG(visible_groups && params.num_mips == 1 && info.num_bits == 32 &&
                       info.num_samples == 1 && !info.props.is_block && !mip.offset &&
                       !copy.bufferOffset && copy.bufferRowLength == mip.pitch &&
                       copy.bufferImageHeight == mip.height && copy.imageExtent.depth == 1 &&
                       copy.imageSubresource.layerCount == 1 &&
                       (copy.imageOffset == vk::Offset3D{0, 0, 0}),
                   "Visible D32 tiling requires a complete single-layer image download");
        params.visible_width = copy.imageExtent.width;
        params.visible_height = copy.imageExtent.height;
        return *visible_groups;
    }();

    const auto [params_buffer, params_offset] =
        buffer_cache.CopyToStream(&params, sizeof(params), instance.UniformMinAlignment());
    const vk::DescriptorBufferInfo params_buffer_info{
        .buffer = params_buffer->Handle(),
        .offset = params_offset,
        .range = sizeof(params),
    };

    const Buffer* staging_buffer;
    u64 staging_offset;
    if (guest_layout && !visible_d32) {
        // A single-aspect download overwrites only visible texels. Seed the
        // linear staging with the guest plane so row/slice padding survives the
        // retiling dispatch rather than copying uninitialized staging bytes.
        std::tie(staging_buffer, staging_offset) = DetileImage(out_buffer, out_offset, info);
    } else {
        const auto staging = runtime.GetStagingPool().Request(dispatch->bytes, MemoryType::DeviceLocal);
        staging_buffer = staging.buffer;
        staging_offset = staging.offset;
    }
    for (auto& copy : buffer_copies) {
        copy.bufferOffset += staging_offset;
    }

    runtime.DownloadImage(&in_image, staging_buffer, buffer_copies);
    runtime.FlushBarriers();

    const vk::DescriptorBufferInfo tiled_buffer_info{
        .buffer = out_buffer->Handle(),
        .offset = out_offset,
        .range = dispatch->bytes,
    };
    const vk::DescriptorBufferInfo linear_buffer_info{
        .buffer = staging_buffer->Handle(),
        .offset = staging_offset,
        .range = dispatch->bytes,
    };
    // bbport: recorded with copies of the descriptor infos (threaded recording).
    RecordTilingDispatch(GetTilingPipeline(info, true, visible_d32), tiled_buffer_info,
                         linear_buffer_info, params_buffer_info, groups);

    runtime.AccessBuffer(staging_buffer, staging_offset, dispatch->bytes,
                         vk::PipelineStageFlagBits2::eComputeShader,
                         vk::AccessFlagBits2::eShaderRead);
    runtime.AccessBuffer(params_buffer, params_buffer_info.offset, params_buffer_info.range,
                         vk::PipelineStageFlagBits2::eComputeShader,
                         vk::AccessFlagBits2::eUniformRead);
    runtime.AccessBuffer(out_buffer, out_offset, dispatch->bytes,
                         vk::PipelineStageFlagBits2::eComputeShader,
                         vk::AccessFlagBits2::eShaderWrite);
    return {staging_buffer, staging_offset};
}

} // namespace VideoCore
