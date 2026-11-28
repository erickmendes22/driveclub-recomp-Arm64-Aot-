// Exercise real Vulkan buffer<->stencil-aspect transfers with the padded guest
// layouts seen in Driveclub. No game data, ARM execution, or renderer mocks.
// Build: c++ -std=c++17 -O2 -Wall -Wextra -Werror tests/test_stencil_vulkan.cpp -lvulkan -o test-stencil-vulkan
// CI runs this against Mesa lavapipe. D32S8 is required; D16S8 is optional.

#include <vulkan/vulkan.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
void Check(VkResult result, const char* operation) {
    if (result != VK_SUCCESS) {
        throw std::runtime_error(std::string(operation) + " failed: VkResult " + std::to_string(result));
    }
}

struct Context {
    VkInstance instance{};
    VkPhysicalDevice physical{};
    VkDevice device{};
    VkQueue queue{};
    VkCommandPool pool{};
    VkCommandBuffer command{};
    VkFence fence{};
    VkPhysicalDeviceMemoryProperties memory{};

    Context() {
        const VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr,
                                            "Driveclub stencil transfer regression", 1, nullptr, 0,
                                            VK_API_VERSION_1_1};
        const VkInstanceCreateInfo create{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, nullptr, 0,
                                          &application, 0, nullptr, 0, nullptr};
        Check(vkCreateInstance(&create, nullptr, &instance), "vkCreateInstance");
        uint32_t count = 0;
        Check(vkEnumeratePhysicalDevices(instance, &count, nullptr), "vkEnumeratePhysicalDevices");
        if (!count) throw std::runtime_error("No Vulkan device; CI requires Mesa lavapipe");
        std::vector<VkPhysicalDevice> devices(count);
        Check(vkEnumeratePhysicalDevices(instance, &count, devices.data()), "vkEnumeratePhysicalDevices");
        physical = devices.front();
        for (const auto candidate : devices) {
            VkPhysicalDeviceProperties properties{};
            vkGetPhysicalDeviceProperties(candidate, &properties);
            if (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) {
                physical = candidate;
                break;
            }
        }
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(physical, &properties);
        std::printf("Vulkan stencil regression device: %s\n", properties.deviceName);
        vkGetPhysicalDeviceMemoryProperties(physical, &memory);
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
        std::vector<VkQueueFamilyProperties> queues(count);
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, queues.data());
        uint32_t family = count;
        for (uint32_t i = 0; i < count; ++i) {
            if (queues[i].queueCount && (queues[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
                family = i;
                break;
            }
        }
        if (family == count) throw std::runtime_error("No graphics queue for depth/stencil copies");
        const float priority = 1.0f;
        const VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr,
                                                 0, family, 1, &priority};
        const VkDeviceCreateInfo device_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, nullptr, 0,
                                             1, &queue_info, 0, nullptr, 0, nullptr, nullptr};
        Check(vkCreateDevice(physical, &device_info, nullptr, &device), "vkCreateDevice");
        vkGetDeviceQueue(device, family, 0, &queue);
        const VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr,
                                                VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, family};
        Check(vkCreateCommandPool(device, &pool_info, nullptr, &pool), "vkCreateCommandPool");
        const VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                                   nullptr, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        Check(vkAllocateCommandBuffers(device, &allocate, &command), "vkAllocateCommandBuffers");
        const VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, 0};
        Check(vkCreateFence(device, &fence_info, nullptr, &fence), "vkCreateFence");
    }
    ~Context() {
        if (device) {
            vkDeviceWaitIdle(device);
            if (fence) vkDestroyFence(device, fence, nullptr);
            if (pool) vkDestroyCommandPool(device, pool, nullptr);
            vkDestroyDevice(device, nullptr);
        }
        if (instance) vkDestroyInstance(instance, nullptr);
    }
    uint32_t MemoryType(uint32_t bits, VkMemoryPropertyFlags required) const {
        for (uint32_t i = 0; i < memory.memoryTypeCount; ++i) {
            if ((bits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & required) == required) return i;
        }
        throw std::runtime_error("Required Vulkan memory type unavailable");
    }
    void Begin() {
        Check(vkResetCommandBuffer(command, 0), "vkResetCommandBuffer");
        const VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
                                             VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
        Check(vkBeginCommandBuffer(command, &begin), "vkBeginCommandBuffer");
    }
    void Submit() {
        Check(vkEndCommandBuffer(command), "vkEndCommandBuffer");
        Check(vkResetFences(device, 1, &fence), "vkResetFences");
        const VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr,
                                  1, &command, 0, nullptr};
        Check(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit");
        Check(vkWaitForFences(device, 1, &fence, VK_TRUE, 10'000'000'000ULL), "vkWaitForFences");
    }
};

struct Buffer {
    Context& context;
    VkBuffer handle{};
    VkDeviceMemory memory{};
    uint8_t* mapped{};
    VkDeviceSize size;
    Buffer(Context& c, VkDeviceSize bytes) : context(c), size(bytes) {
        const VkBufferCreateInfo create{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, size,
                                        VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                        VK_SHARING_MODE_EXCLUSIVE, 0, nullptr};
        Check(vkCreateBuffer(c.device, &create, nullptr, &handle), "vkCreateBuffer");
        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(c.device, handle, &requirements);
        const VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr,
                                            requirements.size,
                                            c.MemoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)};
        Check(vkAllocateMemory(c.device, &allocate, nullptr, &memory), "vkAllocateMemory(buffer)");
        Check(vkBindBufferMemory(c.device, handle, memory, 0), "vkBindBufferMemory");
        void* address{};
        Check(vkMapMemory(c.device, memory, 0, VK_WHOLE_SIZE, 0, &address), "vkMapMemory");
        mapped = static_cast<uint8_t*>(address);
    }
    ~Buffer() {
        if (mapped) vkUnmapMemory(context.device, memory);
        if (handle) vkDestroyBuffer(context.device, handle, nullptr);
        if (memory) vkFreeMemory(context.device, memory, nullptr);
    }
    void Flush() const {
        const VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, memory, 0, VK_WHOLE_SIZE};
        Check(vkFlushMappedMemoryRanges(context.device, 1, &range), "vkFlushMappedMemoryRanges");
    }
    void Invalidate() const {
        const VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, memory, 0, VK_WHOLE_SIZE};
        Check(vkInvalidateMappedMemoryRanges(context.device, 1, &range), "vkInvalidateMappedMemoryRanges");
    }
};

struct Layout {
    uint32_t width, height, pitch, physical_height, layers;
    size_t Pixels() const { return size_t(pitch) * physical_height * layers; }
};

struct Image {
    Context& context;
    VkImage handle{};
    VkDeviceMemory memory{};
    Image(Context& c, VkFormat format, const Layout& layout) : context(c) {
        const VkImageCreateInfo create{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, nullptr, 0, VK_IMAGE_TYPE_2D,
                                       format, {layout.width, layout.height, 1}, 1, layout.layers,
                                       VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL,
                                       VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                       VK_SHARING_MODE_EXCLUSIVE, 0, nullptr, VK_IMAGE_LAYOUT_UNDEFINED};
        Check(vkCreateImage(c.device, &create, nullptr, &handle), "vkCreateImage");
        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(c.device, handle, &requirements);
        const VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr,
                                            requirements.size, c.MemoryType(requirements.memoryTypeBits, 0)};
        Check(vkAllocateMemory(c.device, &allocate, nullptr, &memory), "vkAllocateMemory(image)");
        Check(vkBindImageMemory(c.device, handle, memory, 0), "vkBindImageMemory");
    }
    ~Image() {
        if (handle) vkDestroyImage(context.device, handle, nullptr);
        if (memory) vkFreeMemory(context.device, memory, nullptr);
    }
};

void Transition(Context& context, const Image& image, const Layout& layout,
                VkImageLayout old_layout, VkImageLayout new_layout) {
    const bool initial = old_layout == VK_IMAGE_LAYOUT_UNDEFINED;
    const bool destination = new_layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    const VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr,
        initial ? 0u : VkAccessFlags(destination ? VK_ACCESS_TRANSFER_READ_BIT : VK_ACCESS_TRANSFER_WRITE_BIT),
        VkAccessFlags(destination ? VK_ACCESS_TRANSFER_WRITE_BIT : VK_ACCESS_TRANSFER_READ_BIT),
        old_layout, new_layout, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, image.handle,
        {VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, layout.layers}};
    vkCmdPipelineBarrier(context.command, initial ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
}

VkBufferImageCopy Copy(const Layout& layout, VkImageAspectFlags aspect) {
    return {0, layout.pitch, layout.physical_height, {aspect, 0, 0, layout.layers},
            {0, 0, 0}, {layout.width, layout.height, 1}};
}

uint8_t Stencil(uint32_t x, uint32_t y, uint32_t layer, unsigned phase) {
    return uint8_t((x * 7 + y * 11 + layer * 19 + phase * 37) % 251 + 1);
}
uint32_t Depth(uint32_t x, uint32_t y, uint32_t layer, uint32_t bytes) {
    const uint32_t sample = (x * 13 + y * 23 + layer * 17) % 1023 + 1;
    if (bytes == 2) return sample * 61;
    const float value = float(sample) / 1024.0f;
    uint32_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

void Exercise(Context& context, VkFormat format, const char* name, const Layout& layout) {
    const uint32_t depth_bytes = format == VK_FORMAT_D16_UNORM_S8_UINT ? 2 : 4;
    Image image(context, format, layout);
    Buffer stencil_in(context, layout.Pixels()), stencil_out(context, layout.Pixels());
    Buffer depth_in(context, layout.Pixels() * depth_bytes), depth_out(context, layout.Pixels() * depth_bytes);
    std::memset(depth_in.mapped, 0x7e, depth_in.size);
    for (uint32_t layer = 0; layer < layout.layers; ++layer)
        for (uint32_t y = 0; y < layout.height; ++y)
            for (uint32_t x = 0; x < layout.width; ++x) {
                const size_t at = (size_t(layer) * layout.physical_height + y) * layout.pitch + x;
                const uint32_t value = Depth(x, y, layer, depth_bytes);
                std::memcpy(depth_in.mapped + at * depth_bytes, &value, depth_bytes);
            }
    const auto stencil_copy = Copy(layout, VK_IMAGE_ASPECT_STENCIL_BIT);
    const auto depth_copy = Copy(layout, VK_IMAGE_ASPECT_DEPTH_BIT);
    for (unsigned phase = 0; phase < 2; ++phase) {
        std::memset(stencil_in.mapped, 0xa5 + phase, stencil_in.size);
        std::memset(stencil_out.mapped, 0xcd, stencil_out.size);
        std::memset(depth_out.mapped, 0xda, depth_out.size);
        for (uint32_t layer = 0; layer < layout.layers; ++layer)
            for (uint32_t y = 0; y < layout.height; ++y)
                for (uint32_t x = 0; x < layout.width; ++x) {
                    const size_t at = (size_t(layer) * layout.physical_height + y) * layout.pitch + x;
                    stencil_in.mapped[at] = Stencil(x, y, layer, phase);
                }
        // On the second pass RAM no longer contains the GPU depth pattern.
        // A stencil-only transfer must preserve that depth aspect exactly.
        if (phase != 0) std::memset(depth_in.mapped, 0, depth_in.size);
        stencil_in.Flush(); stencil_out.Flush(); depth_in.Flush(); depth_out.Flush();
        context.Begin();
        const VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
                                    VK_ACCESS_HOST_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
        vkCmdPipelineBarrier(context.command, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 1, &host, 0, nullptr, 0, nullptr);
        Transition(context, image, layout, phase ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        if (phase == 0) {
            vkCmdCopyBufferToImage(context.command, depth_in.handle, image.handle,
                                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &depth_copy);
            // Mirror the renderer's ordered uploads even on drivers that store
            // depth and stencil together internally.
            const VkMemoryBarrier ordered_upload{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
                                                  VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT};
            vkCmdPipelineBarrier(context.command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 0, 1, &ordered_upload, 0, nullptr, 0, nullptr);
        }
        vkCmdCopyBufferToImage(context.command, stencil_in.handle, image.handle,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &stencil_copy);
        Transition(context, image, layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        vkCmdCopyImageToBuffer(context.command, image.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               stencil_out.handle, 1, &stencil_copy);
        vkCmdCopyImageToBuffer(context.command, image.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               depth_out.handle, 1, &depth_copy);
        const VkMemoryBarrier download{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
                                        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(context.command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                             0, 1, &download, 0, nullptr, 0, nullptr);
        context.Submit();
        stencil_out.Invalidate(); depth_out.Invalidate();
        size_t stencil_errors = 0, depth_errors = 0, padding_errors = 0;
        for (uint32_t layer = 0; layer < layout.layers; ++layer)
            for (uint32_t y = 0; y < layout.physical_height; ++y)
                for (uint32_t x = 0; x < layout.pitch; ++x) {
                    const size_t at = (size_t(layer) * layout.physical_height + y) * layout.pitch + x;
                    if (x < layout.width && y < layout.height) {
                        stencil_errors += stencil_out.mapped[at] != Stencil(x, y, layer, phase);
                        const uint32_t expected = Depth(x, y, layer, depth_bytes);
                        depth_errors += std::memcmp(depth_out.mapped + at * depth_bytes, &expected, depth_bytes) != 0;
                    } else {
                        padding_errors += stencil_out.mapped[at] != 0xcd;
                        for (uint32_t b = 0; b < depth_bytes; ++b)
                            padding_errors += depth_out.mapped[at * depth_bytes + b] != 0xda;
                    }
                }
        if (stencil_errors || depth_errors || padding_errors)
            throw std::runtime_error(std::string(name) + " phase " + std::to_string(phase)
                + ": stencil=" + std::to_string(stencil_errors) + " depth=" + std::to_string(depth_errors)
                + " padding=" + std::to_string(padding_errors));
    }
    std::printf("PASS %s %ux%u pitch=%u physical_height=%u layers=%u: two patterns; depth intact; padding intact\n",
                name, layout.width, layout.height, layout.pitch, layout.physical_height, layout.layers);
}
} // namespace

int main() {
    try {
        Context context;
        const std::array<Layout, 3> layouts{{{1280, 720, 1280, 768, 1},
                                            {384, 136, 512, 256, 1},
                                            {384, 136, 512, 256, 2}}};
        unsigned passed = 0;
        for (const auto format : {VK_FORMAT_D32_SFLOAT_S8_UINT, VK_FORMAT_D16_UNORM_S8_UINT}) {
            const char* name = format == VK_FORMAT_D32_SFLOAT_S8_UINT ? "D32S8" : "D16S8";
            VkFormatProperties properties{};
            vkGetPhysicalDeviceFormatProperties(context.physical, format, &properties);
            constexpr VkFormatFeatureFlags required = VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
            if ((properties.optimalTilingFeatures & required) != required) {
                if (format == VK_FORMAT_D32_SFLOAT_S8_UINT)
                    throw std::runtime_error("Required D32S8 transfer support unavailable");
                std::printf("SKIP D16S8: optional format unsupported\n");
                continue;
            }
            for (const auto& layout : layouts) {
                Exercise(context, format, name, layout);
                ++passed;
            }
        }
        std::printf("Vulkan stencil transfers: %u layouts passed (two phases each)\n", passed);
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL Vulkan stencil transfers: %s\n", error.what());
        return 1;
    }
}
