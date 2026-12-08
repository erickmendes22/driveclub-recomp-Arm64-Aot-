// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <memory>
#include <span>
#include <vector>

#include <boost/container/small_vector.hpp>
#include <boost/container/static_vector.hpp>

#include "shader_recompiler/resource.h"
#include "bbport_android_perf.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/renderer_vulkan/vk_pipeline_common.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"

namespace Vulkan {

Pipeline::Pipeline(const Instance& instance_, Scheduler& scheduler_, DescriptorHeap& desc_heap_,
                   const Shader::Profile& profile_, vk::PipelineCache pipeline_cache,
                   bool is_compute_ /*= false*/)
    : instance{instance_}, scheduler{scheduler_}, desc_heap{desc_heap_}, profile{profile_},
      is_compute{is_compute_} {}

Pipeline::~Pipeline() = default;

bool RetryPipelineCreation(vk::Result result, u32 attempt, const char* kind, const char* name) {
    constexpr u32 MaxAttempts = 5;
    const bool may_recover = result == vk::Result::eErrorUnknown ||
                             result == vk::Result::eErrorOutOfHostMemory ||
                             result == vk::Result::eErrorOutOfDeviceMemory ||
                             result == vk::Result::eErrorInitializationFailed;
    if (!may_recover || attempt >= MaxAttempts) {
        return false;
    }
    LOG_WARNING(Render_Vulkan, "Creating {} pipeline {} failed with {} (attempt {}), trying again",
                kind, name, vk::to_string(result), attempt);
    std::this_thread::sleep_for(std::chrono::milliseconds{100} * attempt);
    return true;
}


#ifdef __ANDROID__
namespace {
void ReuseDescriptorWrites(GraphicsResourceMemo& memo, Pipeline::DescriptorWrites& writes) {
    if (writes.size() > memo.descriptors.size()) {
        memo.count = 0;
        return;
    }
    for (size_t i = 0; i < writes.size(); ++i) {
        const auto& write = writes[i];
        const unsigned pointers = unsigned(write.pBufferInfo != nullptr) +
            unsigned(write.pImageInfo != nullptr) + unsigned(write.pTexelBufferView != nullptr);
        if (write.pNext || write.descriptorCount != 1 || write.dstArrayElement || pointers != 1 ||
            (i && writes[i - 1].dstBinding >= write.dstBinding)) {
            memo.count = 0;
            return;
        }
    }
    const auto previous_count = memo.count;
    memo.count = u32(writes.size());
    size_t changed = 0;
    for (size_t i = 0; i < writes.size(); ++i) {
        const auto& write = writes[i];
        GraphicsResourceMemo::Descriptor descriptor{.binding = write.dstBinding,
                                                    .type = write.descriptorType};
        if (write.pBufferInfo) descriptor.buffer = *write.pBufferInfo;
        else if (write.pImageInfo) descriptor.image = *write.pImageInfo;
        else descriptor.texel = *write.pTexelBufferView;
        if (i >= previous_count || descriptor != memo.descriptors[i]) {
            memo.descriptors[i] = descriptor;
            writes[changed++] = write;
        }
    }
    if (const size_t reused = writes.size() - changed) {
        BbAndroidPerf::descriptor_writes_reused.fetch_add(reused, std::memory_order_relaxed);
        writes.resize(changed);
    }
}
} // namespace
#endif

void Pipeline::BindResources(DescriptorWrites& set_writes,
                             const Shader::PushData& push_data) const {
    const auto bind_point =
        IsCompute() ? vk::PipelineBindPoint::eCompute : vk::PipelineBindPoint::eGraphics;
    const auto stage_flags = IsCompute() ? vk::ShaderStageFlagBits::eCompute : AllGraphicsStageBits;
    const vk::PipelineLayout layout = *pipeline_layout;
    bool record_constants = true;
#ifdef __ANDROID__
    static const bool reuse = [] {
        const char* setting = std::getenv("BB_ANDROID_RESOURCE_REUSE");
        return !setting || setting[0] != '0';
    }();
    if (reuse && !IsCompute()) {
        auto& memo = scheduler.ResourceMemo();
        const auto epoch = scheduler.GraphicsBindingEpoch();
        if (memo.layout != layout || memo.epoch != epoch) {
            memo.layout = layout;
            memo.epoch = epoch;
            memo.count = 0;
            memo.constants_valid = false;
        }
        static_assert(sizeof(push_data) <= sizeof(memo.constants));
        record_constants = !memo.constants_valid ||
            std::memcmp(memo.constants.data(), &push_data, sizeof(push_data)) != 0;
        if (record_constants) {
            std::memcpy(memo.constants.data(), &push_data, sizeof(push_data));
            memo.constants_valid = true;
        }
        if (uses_push_descriptors) {
            ReuseDescriptorWrites(memo, set_writes);
        }
    }
#endif
    if (record_constants) {
        scheduler.Record([layout, stage_flags, push_data](vk::CommandBuffer cmdbuf) {
            cmdbuf.pushConstants(layout, stage_flags, 0u, sizeof(push_data), &push_data);
        });
    }

    // Bind descriptor set.
    if (set_writes.empty()) {
        return;
    }

    if (uses_push_descriptors) {
        if (!scheduler.IsRecordingDeferred()) {
            scheduler.Record([&](vk::CommandBuffer cmdbuf) {
                cmdbuf.pushDescriptorSetKHR(bind_point, layout, 0, set_writes);
            });
            return;
        }
        // Writes and the infos they point to are laid out in the recording chunk, with the
        // pointers already aimed at those copies: the command only carries a span.
        size_t bytes = set_writes.size() * sizeof(vk::WriteDescriptorSet) + 64;
        for (const auto& write : set_writes) {
            bytes += write.descriptorCount *
                         (sizeof(vk::DescriptorBufferInfo) + sizeof(vk::DescriptorImageInfo) +
                          sizeof(vk::BufferView)) +
                     32;
        }
        // ssport: a shader can bind descriptor arrays far larger than one recording chunk
        // (128 KiB). Those writes and their infos are owned by the command on the heap.
        if (bytes + 1024 > RecordChunk::Capacity) {
            struct HeapWrites {
                std::vector<vk::WriteDescriptorSet> writes;
                std::vector<std::vector<vk::DescriptorBufferInfo>> buffers;
                std::vector<std::vector<vk::DescriptorImageInfo>> images;
                std::vector<std::vector<vk::BufferView>> texel_views;
            };
            auto heap = std::make_shared<HeapWrites>();
            heap->writes.assign(set_writes.begin(), set_writes.end());
            heap->buffers.resize(heap->writes.size());
            heap->images.resize(heap->writes.size());
            heap->texel_views.resize(heap->writes.size());
            for (size_t i = 0; i < heap->writes.size(); ++i) {
                auto& write = heap->writes[i];
                if (write.pBufferInfo) {
                    heap->buffers[i].assign(write.pBufferInfo, write.pBufferInfo + write.descriptorCount);
                    write.pBufferInfo = heap->buffers[i].data();
                }
                if (write.pImageInfo) {
                    heap->images[i].assign(write.pImageInfo, write.pImageInfo + write.descriptorCount);
                    write.pImageInfo = heap->images[i].data();
                }
                if (write.pTexelBufferView) {
                    heap->texel_views[i].assign(write.pTexelBufferView,
                                                write.pTexelBufferView + write.descriptorCount);
                    write.pTexelBufferView = heap->texel_views[i].data();
                }
            }
            scheduler.Record([bind_point, layout, heap](vk::CommandBuffer cmdbuf) {
                cmdbuf.pushDescriptorSetKHR(bind_point, layout, 0, heap->writes);
            });
            return;
        }
        scheduler.ReserveRecordData(bytes);
        const auto writes = scheduler.RecordData(std::span<const vk::WriteDescriptorSet>{set_writes});
        auto* patched = const_cast<vk::WriteDescriptorSet*>(writes.data());
        for (size_t i = 0; i < writes.size(); ++i) {
            auto& write = patched[i];
            if (write.pBufferInfo) {
                write.pBufferInfo = scheduler.RecordData(std::span{write.pBufferInfo, write.descriptorCount}).data();
            }
            if (write.pImageInfo) {
                write.pImageInfo = scheduler.RecordData(std::span{write.pImageInfo, write.descriptorCount}).data();
            }
            if (write.pTexelBufferView) {
                write.pTexelBufferView =
                    scheduler.RecordData(std::span{write.pTexelBufferView, write.descriptorCount}).data();
            }
        }
        scheduler.Record([bind_point, layout, writes](vk::CommandBuffer cmdbuf) {
            cmdbuf.pushDescriptorSetKHR(bind_point, layout, 0, writes);
        });
        return;
    }

    // Descriptor set updates are device calls: they stay on this thread.
    const auto desc_set = desc_heap.Commit(*desc_layout);
    for (auto& set_write : set_writes) {
        set_write.dstSet = desc_set;
    }
    instance.GetDevice().updateDescriptorSets(set_writes, {});
    scheduler.Record([bind_point, layout, desc_set](vk::CommandBuffer cmdbuf) {
        cmdbuf.bindDescriptorSets(bind_point, layout, 0, desc_set, {});
    });
}

std::string Pipeline::GetDebugString() const {
    std::string stage_desc;
    for (const auto& stage : stages) {
        if (stage) {
            const auto shader_name = PipelineCache::GetShaderName(stage->hw_stage, stage->pgm_hash);
            if (stage_desc.empty()) {
                stage_desc = shader_name;
            } else {
                stage_desc = fmt::format("{},{}", stage_desc, shader_name);
            }
        }
    }
    return stage_desc;
}

} // namespace Vulkan
