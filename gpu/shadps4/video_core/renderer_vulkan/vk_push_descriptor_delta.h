// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <array>
#include <bit>
#include <cstdint>
#include <optional>
#include <span>

#include <vulkan/vulkan.hpp>

namespace Vulkan {

/// Values pushed at set 0 on the graphics bind point of one recording.
/// Invalidate when a different layout, a new recording or a host draw can
/// disturb that set. Unsupported shapes always issue the original writes.
class PushDescriptorDelta {
public:
    void Invalidate() {
        previous_layout = nullptr;
    }

    std::span<vk::WriteDescriptorSet> Filter(vk::PipelineLayout layout, std::uint64_t epoch,
                                             std::span<vk::WriteDescriptorSet> writes) {
        if (writes.empty() || writes.size() > values.size()) {
            Invalidate();
            return writes;
        }
        const bool can_reuse = layout == previous_layout && epoch == previous_epoch &&
                               writes.size() == previous_count;
        std::uint64_t changed = 0;
        for (std::size_t i = 0; i < writes.size(); ++i) {
            const auto& write = writes[i];
            if (write.dstBinding != i || write.dstArrayElement != 0 ||
                write.descriptorCount != 1 || write.pNext) {
                Invalidate();
                return writes;
            }
            const auto value = ReadValue(write);
            if (!value) {
                Invalidate();
                return writes;
            }
            if (!can_reuse || *value != values[i]) {
                changed |= std::uint64_t{1} << i;
                values[i] = *value;
            }
        }
        previous_layout = layout;
        previous_epoch = epoch;
        previous_count = writes.size();
        if (!can_reuse) {
            return writes;
        }
        std::size_t count = 0;
        while (changed) {
            const auto i = std::countr_zero(changed);
            writes[count++] = writes[i];
            changed &= changed - 1;
        }
        return writes.first(count);
    }

private:
    struct Value {
        std::uint64_t resource;
        std::uint64_t sampler_or_offset;
        std::uint64_t layout_or_range;
        vk::DescriptorType type;
        bool operator==(const Value&) const = default;
    };

    static std::optional<Value> ReadValue(const vk::WriteDescriptorSet& write) {
        switch (write.descriptorType) {
        case vk::DescriptorType::eUniformBuffer:
        case vk::DescriptorType::eStorageBuffer:
            if (const auto* info = write.pBufferInfo) {
                return Value{std::bit_cast<std::uint64_t>(info->buffer), info->offset,
                             info->range, write.descriptorType};
            }
            break;
        case vk::DescriptorType::eSampler:
        case vk::DescriptorType::eCombinedImageSampler:
        case vk::DescriptorType::eSampledImage:
        case vk::DescriptorType::eStorageImage:
            if (const auto* info = write.pImageInfo) {
                return Value{std::bit_cast<std::uint64_t>(info->imageView),
                             std::bit_cast<std::uint64_t>(info->sampler),
                             static_cast<std::uint64_t>(info->imageLayout), write.descriptorType};
            }
            break;
        case vk::DescriptorType::eUniformTexelBuffer:
        case vk::DescriptorType::eStorageTexelBuffer:
            if (const auto* view = write.pTexelBufferView) {
                return Value{std::bit_cast<std::uint64_t>(*view), 0, 0, write.descriptorType};
            }
            break;
        default:
            break;
        }
        return std::nullopt;
    }

    std::array<Value, 64> values{};
    vk::PipelineLayout previous_layout{};
    std::uint64_t previous_epoch{};
    std::size_t previous_count{};
};

} // namespace Vulkan
