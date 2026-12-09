// SPDX-License-Identifier: GPL-2.0-or-later
#define VULKAN_HPP_NO_CONSTRUCTORS
#include "video_core/renderer_vulkan/vk_push_descriptor_delta.h"

#include <cassert>
#include <cstdio>

int main() {
    Vulkan::PushDescriptorDelta delta;
    const auto layout = std::bit_cast<vk::PipelineLayout>(std::uint64_t{1});
    const auto other_layout = std::bit_cast<vk::PipelineLayout>(std::uint64_t{2});
    vk::DescriptorBufferInfo buffer{.offset = 32, .range = 64};
    vk::DescriptorImageInfo image{.imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal};
    vk::BufferView texel{};
    const auto full = [&] {
        return std::array<vk::WriteDescriptorSet, 3>{{
            {.dstBinding = 0, .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eStorageBuffer, .pBufferInfo = &buffer},
            {.dstBinding = 1, .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eSampledImage, .pImageInfo = &image},
            {.dstBinding = 2, .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eUniformTexelBuffer, .pTexelBufferView = &texel},
        }};
    };

    auto writes = full();
    assert(delta.Filter(layout, 1, writes).size() == 3);
    assert(delta.Filter(layout, 1, writes).empty());

    buffer.range = 96;
    image.imageLayout = vk::ImageLayout::eGeneral;
    auto changed = delta.Filter(layout, 1, writes);
    assert(changed.size() == 2 && changed[0].dstBinding == 0 && changed[1].dstBinding == 1);

    texel = std::bit_cast<vk::BufferView>(std::uint64_t{3});
    writes = full();
    changed = delta.Filter(layout, 1, writes);
    assert(changed.size() == 1 && changed[0].dstBinding == 2 &&
           changed[0].pTexelBufferView == &texel);

    writes = full();
    assert(delta.Filter(layout, 2, writes).size() == 3);
    assert(delta.Filter(other_layout, 2, writes).size() == 3);

    buffer.offset = 128;
    writes[2].descriptorCount = 2;
    assert(delta.Filter(other_layout, 2, writes).size() == 3);
    assert(writes[0].dstBinding == 0 && writes[1].dstBinding == 1 && writes[2].dstBinding == 2);
    writes = full();
    assert(delta.Filter(other_layout, 2, writes).size() == 3);
    assert(delta.Filter(other_layout, 2, writes).empty());

    delta.Invalidate();
    assert(delta.Filter(other_layout, 2, writes).size() == 3);
    std::puts("PASS: exact descriptor updates, sparse writes and recording/layout invalidation");
}
