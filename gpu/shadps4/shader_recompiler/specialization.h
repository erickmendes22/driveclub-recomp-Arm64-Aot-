// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <bitset>
#include <cstring>

#include "common/types.h"
#include "shader_recompiler/backend/bindings.h"
#include "shader_recompiler/frontend/fetch_shader.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/profile.h"

namespace Shader {

struct VsAttribSpecialization {
    u32 divisor{};
    AmdGpu::NumberClass num_class{};
    AmdGpu::CompMapping dst_select{};

    bool operator==(const VsAttribSpecialization&) const = default;
};

struct BufferSpecialization {
    u32 stride : 14;
    u32 is_formatted : 1;
    u32 swizzle_enable : 1;
    u32 data_format : 6;
    u32 num_format : 4;
    u32 index_stride : 2;
    u32 element_size : 2;
    // Both choices are baked into translated code, independently of format:
    // lane addressing changes buffer offsets and coherent writes carry a
    // SPIR-V decoration. They must survive normal permutation lookup too.
    bool add_tid_enable{};
    bool is_coherent{};
    u8 uniform_buffer_size_log2{};
    AmdGpu::CompMapping dst_select{};
    AmdGpu::NumberConversion num_conversion{};

    bool operator==(const BufferSpecialization& other) const {
        return stride == other.stride && is_formatted == other.is_formatted &&
               swizzle_enable == other.swizzle_enable &&
               add_tid_enable == other.add_tid_enable && is_coherent == other.is_coherent &&
               uniform_buffer_size_log2 == other.uniform_buffer_size_log2 &&
               (!is_formatted ||
                (data_format == other.data_format && num_format == other.num_format &&
                 dst_select == other.dst_select && num_conversion == other.num_conversion)) &&
               (!swizzle_enable ||
                (index_stride == other.index_stride && element_size == other.element_size));
    }
};

struct ImageSpecialization {
    AmdGpu::ImageType type = AmdGpu::ImageType::Color2D;
    // Repeat-sampling selection distinguishes compressed formats and signed,
    // unsigned and sRGB inputs even when their sampling conversions match.
    AmdGpu::DataFormat data_format = AmdGpu::DataFormat::FormatInvalid;
    AmdGpu::NumberFormat number_format = AmdGpu::NumberFormat::Unorm;
    bool is_integer = false;
    bool is_storage = false;
    bool is_cube = false;
    bool is_srgb = false;
    bool has_mip_chain = false;
    bool is_bc5 = false;
    AmdGpu::CompMapping dst_select{};
    AmdGpu::NumberConversion num_conversion{};
    // FIXME any pipeline cache changes needed?
    u32 num_bindings = 0;

    bool operator==(const ImageSpecialization&) const = default;
};

struct FMaskSpecialization {
    u32 width;
    u32 height;

    bool operator==(const FMaskSpecialization&) const = default;
};

struct SamplerSpecialization {
    u8 force_unnormalized : 1;
    u8 force_degamma : 1;
    u8 disable_cube_wrap : 1;
    u8 repeat_x : 1;
    u8 repeat_y : 1;
    u8 mirror_x : 1;
    u8 mirror_y : 1;

    bool operator==(const SamplerSpecialization&) const = default;
};

/**
 * Alongside runtime information, this structure also checks bound resources
 * for compatibility. Can be used as a key for storing shader permutations.
 * Is separate from runtime information, because resource layout can only be deduced
 * after the first compilation of a module.
 */
struct StageSpecialization {
    static constexpr size_t MaxStageResources = 128;

    const Info* info{};
    RuntimeInfo runtime_info{};
    std::bitset<MaxStageResources> bitset{};
    std::optional<Gcn::FetchShaderData> fetch_shader_data{};
    boost::container::small_vector<VsAttribSpecialization, 32> vs_attribs;
    boost::container::small_vector<BufferSpecialization, 16> buffers;
    boost::container::small_vector<ImageSpecialization, 16> images;
    boost::container::small_vector<FMaskSpecialization, 8> fmasks;
    boost::container::small_vector<SamplerSpecialization, 16> samplers;
    Backend::Bindings start{};

    StageSpecialization() = default;
    StageSpecialization(const Info& info_, RuntimeInfo runtime_info_, const Profile& profile_,
                        Backend::Bindings start_)
        : info{&info_}, runtime_info{runtime_info_}, start{start_} {
        fetch_shader_data = Gcn::ParseFetchShader(info_);
        if (info_.sw_stage == SwStage::Vertex && fetch_shader_data) {
            // Specialize shader on VS input number types to follow spec.
            ForEachSharp(vs_attribs, fetch_shader_data->attributes,
                         [this](auto& spec, const auto& desc, AmdGpu::Buffer sharp) {
                             using InstanceIdType = Shader::Gcn::VertexAttribute::InstanceIdType;
                             if (const auto step_rate = desc.GetStepRate();
                                 step_rate != InstanceIdType::None) {
                                 spec.divisor = step_rate == InstanceIdType::OverStepRate0
                                                    ? runtime_info.sw.vs.step_rate_0
                                                    : (step_rate == InstanceIdType::OverStepRate1
                                                           ? runtime_info.sw.vs.step_rate_1
                                                           : 1);
                             }
                             spec.num_class = AmdGpu::GetNumberClass(sharp.GetNumberFmt());
                             spec.dst_select = sharp.DstSelect();
                         });
        }
        u32 binding{};
        ForEachSharp(binding, buffers, info->buffers,
                     [&](auto& spec, const auto& desc, AmdGpu::Buffer sharp) {
                         spec.stride = sharp.GetStride();
                         spec.uniform_buffer_size_log2 =
                             UniformBufferSizeLog2(profile_, info_, desc, sharp, binding - 1);
                         spec.is_formatted = desc.is_formatted;
                         spec.swizzle_enable = sharp.swizzle_enable;
                         spec.add_tid_enable = sharp.add_tid_enable;
                         spec.is_coherent = desc.is_written &&
                             (desc.buffer_type == BufferType::SharedMemory || sharp.mtype == 3);
                         if (spec.is_formatted) {
                             spec.data_format = static_cast<u32>(sharp.GetDataFmt());
                             spec.num_format = static_cast<u32>(sharp.GetNumberFmt());
                             spec.dst_select = sharp.DstSelect();
                             spec.num_conversion = sharp.GetNumberConversion();
                         }
                         if (spec.swizzle_enable) {
                             spec.index_stride = sharp.index_stride;
                             spec.element_size = sharp.element_size;
                         }
                     });
        ForEachSharp(binding, images, info->images,
                     [&](auto& spec, const auto& desc, AmdGpu::Image sharp) {
                         spec.type = sharp.GetViewType(desc.is_array);
                         spec.data_format = sharp.GetDataFmt();
                         spec.number_format = sharp.GetNumberFmt();
                         spec.is_integer = AmdGpu::IsInteger(sharp.GetNumberFmt());
                         spec.is_storage = desc.is_written;
                         spec.is_cube = sharp.IsCube();
                         if (spec.is_storage) {
                             spec.dst_select = sharp.DstSelect();
                         } else {
                             spec.is_srgb = sharp.GetNumberFmt() == AmdGpu::NumberFormat::Srgb;
                             spec.has_mip_chain = sharp.NumLevels() > 1;
                             spec.is_bc5 = sharp.GetDataFmt() == AmdGpu::DataFormat::FormatBc5;
                         }
                         spec.num_conversion = sharp.GetNumberConversion();
                         spec.num_bindings = desc.NumBindings(*info);
                     });
        ForEachSharp(binding, fmasks, info->fmasks,
                     [](auto& spec, const auto& desc, AmdGpu::Image sharp) {
                         spec.width = sharp.width;
                         spec.height = sharp.height;
                     });
        ForEachSharp(samplers, info->samplers,
                     [](auto& spec, const auto& desc, AmdGpu::Sampler sharp) {
                         spec.force_unnormalized = sharp.force_unnormalized;
                         spec.force_degamma = sharp.force_degamma;
                         spec.disable_cube_wrap = sharp.disable_cube_wrap;
                         spec.repeat_x = sharp.clamp_x == AmdGpu::ClampMode::Wrap || sharp.clamp_x == AmdGpu::ClampMode::Mirror;
                         spec.repeat_y = sharp.clamp_y == AmdGpu::ClampMode::Wrap || sharp.clamp_y == AmdGpu::ClampMode::Mirror;
                         spec.mirror_x = sharp.clamp_x == AmdGpu::ClampMode::Mirror;
                         spec.mirror_y = sharp.clamp_y == AmdGpu::ClampMode::Mirror;
                     });

        // Initialize runtime_info fields that rely on analysis in tessellation passes
        if (info->sw_stage == SwStage::TessellationControl ||
            info->sw_stage == SwStage::TessellationEval) {
            TessellationDataConstantBuffer tess_constants{};
            info->ReadTessConstantBuffer(tess_constants);
            runtime_info.InitFromTessConstants(tess_constants);
        }
    }

    void ForEachSharp(auto& spec_list, auto& desc_list, auto&& func) {
        for (const auto& desc : desc_list) {
            auto& spec = spec_list.emplace_back();
            const auto sharp = desc.GetSharp(*info);
            if (!sharp) {
                continue;
            }
            func(spec, desc, sharp);
        }
    }

    void ForEachSharp(u32& binding, auto& spec_list, auto& desc_list, auto&& func) {
        for (const auto& desc : desc_list) {
            auto& spec = spec_list.emplace_back();
            const auto sharp = desc.GetSharp(*info);
            if (!sharp) {
                binding++;
                continue;
            }
            bitset.set(binding++);
            func(spec, desc, sharp);
        }
    }

    [[nodiscard]] bool Valid() const {
        return info != nullptr;
    }

    bool operator==(const StageSpecialization& other) const {
        if (!Valid()) {
            return false;
        }

        if (vs_attribs != other.vs_attribs) {
            return false;
        }

        if (runtime_info != other.runtime_info) {
            return false;
        }

        if (fetch_shader_data != other.fetch_shader_data) {
            return false;
        }

        if (fmasks != other.fmasks) {
            return false;
        }

        // For VS which only generates geometry and doesn't have any inputs, its start
        // bindings still may change as they depend on previously processed FS. The check below
        // handles this case and prevents generation of redundant permutations. This is also safe
        // for other types of shaders with no bindings.
        if (bitset.none() && other.bitset.none()) {
            return true;
        }

        if (start != other.start) {
            return false;
        }

        u32 binding{};
        for (u32 i = 0; i < buffers.size(); i++) {
            if (buffers[i].uniform_buffer_size_log2 != other.buffers[i].uniform_buffer_size_log2 ||
                (other.bitset[binding] && buffers[i] != other.buffers[i])) {
                return false;
            }
            ++binding;
        }
        for (u32 i = 0; i < images.size(); i++) {
            if (other.bitset[binding++] && images[i] != other.images[i]) {
                return false;
            }
        }

        for (u32 i = 0; i < samplers.size(); i++) {
            if (samplers[i] != other.samplers[i]) {
                return false;
            }
        }
        return true;
    }

    void Serialize(Serialization::Archive& ar) const;
    bool Deserialize(Serialization::Archive& ar);
};

/// bbport: everything StageSpecialization's constructor reads, as bytes: the parsed fetch shader, each sharp it
/// fetches (same GetSharp calls, in the same order) with its memory address cleared and its validity kept, the
/// runtime info and the start bindings. Equal keys give equal specializations, so a program whose key matches its
/// previous lookup reuses that permutation without building and comparing a StageSpecialization (BB_SPEC_MEMO).
/// Tessellation stages also read constant buffers from memory: no key for them.
struct StageSpecializationKey {
    boost::container::small_vector<u8, 1024> bytes;
    RuntimeInfo runtime_info{};
    Backend::Bindings start{};

    using FetchView = std::optional<const Gcn::FetchShaderData*>;

    bool Matches(const Info& info, const RuntimeInfo& current, Backend::Bindings bindings,
                 FetchView* lookup_fetch = nullptr, bool* reused_inline_data = nullptr) const {
        if (start != bindings || runtime_info != current) {
            return false;
        }
        if (reused_inline_data && inline_source == &info && inline_dwords && CanCompareInline(info)) {
            const auto flat = info.FlatUserData();
            if (inline_base == info.ProgramBase() && flat.size() == inline_dwords &&
                std::memcmp(flat.data(), inline_words.data(), flat.size_bytes()) == 0) {
                *reused_inline_data = true;
                return true;
            }
        }
        const Gcn::FetchShaderData* fetch;
        if (!lookup_fetch) {
            fetch = Gcn::ViewFetchShader(info);
        } else {
            // Both candidate keys refer to the same immutable draw snapshot.
            // Resolve and check the guest fetch program once per lookup.
            if (!lookup_fetch->has_value()) {
                lookup_fetch->emplace(Gcn::ViewFetchShader(info));
            }
            fetch = **lookup_fetch;
        }
        const size_t size = Size(info, fetch);
        if (bytes.size() != size) {
            return false;
        }
        const u8* expected = bytes.data();
        return Visit(info, fetch, [&](const auto& value) {
            const bool same = std::memcmp(expected, &value, sizeof(value)) == 0;
            expected += sizeof(value);
            return same;
        });
    }

    static bool Supported(const Info& info) {
        return info.sw_stage != SwStage::TessellationControl && info.sw_stage != SwStage::TessellationEval;
    }

    void Build(const Info& info, const RuntimeInfo& runtime_info_, Backend::Bindings start_,
               const Profile& profile = {}) {
        runtime_info = runtime_info_;
        start = start_;
        uniform_profile.uniform_buffer_max_range = profile.uniform_buffer_max_range;
        uniform_profile.uniform_buffer_alignment = profile.uniform_buffer_alignment;
        uniform_profile.uniform_buffer_slots = profile.uniform_buffer_slots;
        inline_source = nullptr;
        inline_dwords = 0;
        if (CanCompareInline(info)) {
            const auto flat = info.FlatUserData();
            if (!flat.empty() && flat.size() <= inline_words.size()) {
                inline_source = &info;
                inline_dwords = static_cast<u32>(flat.size());
                inline_base = info.ProgramBase();
                std::memcpy(inline_words.data(), flat.data(), flat.size_bytes());
            }
        }
        const auto* fetch = Gcn::ViewFetchShader(info);
        bytes.resize(Size(info, fetch), boost::container::default_init);
        u8* out = bytes.data();
        Visit(info, fetch, [&](const auto& value) {
            std::memcpy(out, &value, sizeof(value));
            out += sizeof(value);
            return true;
        });
    }

private:
    // Without a walker or vertex fetch, the flat words are the only
    // descriptor input. Identical words and program base give the same key.
    static bool CanCompareInline(const Info& info) {
        return !info.has_fetch_shader && !info.srt_info.walker_func;
    }

    std::array<u32, NUM_USER_DATA_REGS> inline_words{};
    const Info* inline_source{};
    u32 inline_dwords{};
    VAddr inline_base{};
    Profile uniform_profile{};

    static size_t Size(const Info& info, const Gcn::FetchShaderData* fetch) {
        size_t bytes = sizeof(u8) + info.buffers.size() * sizeof(AmdGpu::Buffer) +
                       (info.images.size() + info.fmasks.size()) * (sizeof(AmdGpu::Image) + sizeof(u8)) +
                       info.samplers.size() * sizeof(AmdGpu::Sampler);
        if (fetch) {
            bytes += sizeof(fetch->size) + sizeof(fetch->vertex_offset_sgpr) +
                     sizeof(fetch->instance_offset_sgpr) + sizeof(u32) +
                     fetch->attributes.size() * sizeof(Gcn::VertexAttribute);
            if (info.sw_stage == SwStage::Vertex) {
                bytes += fetch->attributes.size() * sizeof(AmdGpu::Buffer);
            }
        }
        return bytes;
    }

    struct ResourceInputs {
        std::span<const u32> flat;
        VAddr pgm_base;

        std::span<const u32> FlatUserData() const { return flat; }
        VAddr ProgramBase() const { return pgm_base; }

        template <typename T>
        T ReadUdSharp(u32 index) const {
            T value;
            std::memcpy(&value, flat.data() + index, sizeof(T));
            return value;
        }
    };

    template <typename Field>
    bool Visit(const Info& info, const Gcn::FetchShaderData* fetch, Field&& field) const {
        const auto buffer = [&](AmdGpu::Buffer sharp, u8 uniform_class = 0) {
            // Preserve validity and the compiled array-size class, not the exact
            // runtime descriptor range or address. Equal classes use identical
            // SPIR-V; the recorder still binds the real range on each draw.
            sharp.base_address = 0;
            sharp.num_records = sharp.num_records ? 1u + uniform_class : 0u;
            return field(sharp);
        };
        const auto image = [&](AmdGpu::Image sharp) {
            const u8 valid = static_cast<bool>(sharp);
            sharp.base_address = 0;
            return field(sharp) && field(valid);
        };
        if (!field(u8(fetch != nullptr))) {
            return false;
        }
        if (fetch) {
            if (!field(fetch->size) || !field(fetch->vertex_offset_sgpr) ||
                !field(fetch->instance_offset_sgpr) || !field(u32(fetch->attributes.size())) ||
                !std::ranges::all_of(fetch->attributes, field)) {
                return false;
            }
            if (info.sw_stage == SwStage::Vertex &&
                !std::ranges::all_of(fetch->attributes, [&](const auto& attrib) {
                    return buffer(attrib.GetSharp(info));
                })) {
                return false;
            }
        }
        // Resolve the current draw's flattened resource table once. Fetch-program
        // vertex descriptors still use the ordered guest reads above.
        const ResourceInputs inputs{info.FlatUserData(), info.ProgramBase()};
        const auto matches = [&](const auto& resources, const auto& compare) {
            return std::ranges::all_of(resources, [&](const auto& desc) {
                return compare(desc.GetSharp(inputs));
            });
        };
        // Preserve the 0.84 storage-buffer fast path, with no UBO eligibility
        // calculation or extra per-buffer branch when the profile is disabled.
        if (!uniform_profile.uniform_buffer_max_range) {
            if (!matches(info.buffers, [&](AmdGpu::Buffer sharp) { return buffer(sharp); })) return false;
        } else {
            u32 index = 0;
            for (const auto& desc : info.buffers) {
                const auto sharp = desc.GetSharp(inputs);
                if (!buffer(sharp, UniformBufferSizeLog2(uniform_profile, info, desc, sharp, index++))) {
                    return false;
                }
            }
        }
        return matches(info.images, image) && matches(info.fmasks, image) &&
               matches(info.samplers, field);
    }
};

} // namespace Shader
