// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <array>
#include <cstddef>
#include <cstring>
#include <span>
#include <vulkan/vulkan.hpp>

namespace Vulkan {

struct GraphicsPushTemplatePlan {
    static constexpr std::size_t MaxDescriptors = 64;
    using Entry = vk::DescriptorUpdateTemplateEntry;
    // Vulkan reads VkDescriptorBufferInfo for buffers and VkDescriptorImageInfo for images.
    // Both have the same size and alignment on ARM64.
    static_assert(sizeof(vk::DescriptorImageInfo) == sizeof(vk::DescriptorBufferInfo));
    struct alignas(vk::DescriptorBufferInfo) Slot {
        std::byte bytes[sizeof(vk::DescriptorBufferInfo)];
    };
    using Payload = std::array<Slot, MaxDescriptors>;

    static std::size_t Build(std::span<const vk::DescriptorSetLayoutBinding> bindings,
                             std::span<Entry> entries) {
        if (bindings.empty() || bindings.size() > entries.size()) return 0;
        for (std::size_t i = 0; i < bindings.size(); ++i) {
            const auto& binding = bindings[i];
            if (binding.descriptorCount != 1 || binding.pImmutableSamplers ||
                (binding.descriptorType != vk::DescriptorType::eStorageBuffer &&
                 binding.descriptorType != vk::DescriptorType::eStorageImage &&
                 binding.descriptorType != vk::DescriptorType::eSampledImage &&
                 binding.descriptorType != vk::DescriptorType::eSampler)) {
                return 0;
            }
            entries[i] = Entry{.dstBinding = binding.binding,
                               .dstArrayElement = 0,
                               .descriptorCount = 1,
                               .descriptorType = binding.descriptorType,
                               .offset = i * sizeof(Slot),
                               .stride = sizeof(Slot)};
        }
        return bindings.size();
    }

    bool Pack(std::span<const vk::WriteDescriptorSet> writes, Payload& payload) const {
        if (writes.size() != count) return false;
        for (std::size_t i = 0; i < writes.size(); ++i) {
            const auto& write = writes[i];
            if (write.pNext || write.descriptorCount != 1 || write.dstArrayElement ||
                write.dstBinding != first_binding + i || write.descriptorType != types[i]) {
                return false;
            }
            const void* source = write.descriptorType == vk::DescriptorType::eStorageBuffer
                                 ? static_cast<const void*>(write.pBufferInfo)
                                 : static_cast<const void*>(write.pImageInfo);
            if (!source) return false;
            std::memcpy(payload[i].bytes, source, sizeof(Slot));
        }
        return true;
    }

    std::array<vk::DescriptorType, MaxDescriptors> types{};
    std::size_t count{};
    uint32_t first_binding{};
};

} // namespace Vulkan
