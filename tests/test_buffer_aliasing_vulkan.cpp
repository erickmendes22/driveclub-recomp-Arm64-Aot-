// SPDX-License-Identifier: GPL-2.0-or-later
// Executes the production buffer-copy and range-tracking methods, extracted by
// test_buffer_aliasing.py, against real Vulkan buffers and validation layers.
// Two ordinary VkBuffers share a real VkDeviceMemory allocation. Their wrapper
// metadata models migrated sparse arenas; this does not test vkQueueBindSparse.
// Syncval has known alias/sparse limitations, so dependency decisions are also
// asserted explicitly. Invalid negative controls are recorded, never submitted.

#define VULKAN_HPP_NO_CONSTRUCTORS
#include <vulkan/vulkan.hpp>
#include "video_core/renderer_vulkan/vk_barrier_tracker.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
void Require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}
void Check(VkResult value, const char* message) { Require(value == VK_SUCCESS, message); }
template <typename T> T Structure(VkStructureType type) {
    T value{};
    value.sType = type;
    return value;
}
struct Validation {
    std::mutex mutex;
    std::vector<std::string> errors;
    void Clean() {
        std::lock_guard lock{mutex};
        for (const auto& error : errors) std::fprintf(stderr, "%s\n", error.c_str());
        Require(errors.empty(), "positive Vulkan operation reported validation errors");
    }
    bool TakeOverlapError() {
        std::lock_guard lock{mutex};
        const bool found = std::ranges::any_of(errors, [](const auto& text) {
            return text.find("pRegions-00117") != std::string::npos;
        });
        errors.clear();
        return found;
    }
};
VKAPI_ATTR VkBool32 VKAPI_CALL Debug(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT* data, void* user) {
    if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) && data) {
        auto& log = *static_cast<Validation*>(user);
        std::lock_guard lock{log.mutex};
        log.errors.emplace_back(data->pMessage ? data->pMessage : "validation error");
    }
    return VK_FALSE;
}
struct Context {
    Validation validation;
    VkInstance instance{};
    VkDebugUtilsMessengerEXT messenger{};
    VkPhysicalDevice physical{};
    VkDevice device{};
    VkQueue queue{};
    VkCommandPool pool{};
    VkCommandBuffer command{};
    VkPhysicalDeviceMemoryProperties memory{};
    Context() {
        constexpr const char* layer = "VK_LAYER_KHRONOS_validation";
        auto debug = Structure<VkDebugUtilsMessengerCreateInfoEXT>(VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT);
        debug.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        debug.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
            VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        debug.pfnUserCallback = Debug;
        debug.pUserData = &validation;
        const VkValidationFeatureEnableEXT enable = VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT;
        auto validation_features = Structure<VkValidationFeaturesEXT>(VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT);
        validation_features.pNext = &debug;
        validation_features.enabledValidationFeatureCount = 1;
        validation_features.pEnabledValidationFeatures = &enable;
        auto application = Structure<VkApplicationInfo>(VK_STRUCTURE_TYPE_APPLICATION_INFO);
        application.pApplicationName = "Driveclub buffer alias regression";
        application.apiVersion = VK_API_VERSION_1_3;
        const char* extensions[] = {VK_EXT_DEBUG_UTILS_EXTENSION_NAME, VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME};
        auto create = Structure<VkInstanceCreateInfo>(VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);
        create.pNext = &validation_features;
        create.pApplicationInfo = &application;
        create.enabledLayerCount = 1;
        create.ppEnabledLayerNames = &layer;
        create.enabledExtensionCount = 2;
        create.ppEnabledExtensionNames = extensions;
        Check(vkCreateInstance(&create, nullptr, &instance), "vkCreateInstance requires Vulkan validation");
        auto create_debug = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT"));
        Require(create_debug != nullptr, "missing debug messenger function");
        Check(create_debug(instance, &debug, nullptr, &messenger), "vkCreateDebugUtilsMessengerEXT");
        uint32_t count{};
        Check(vkEnumeratePhysicalDevices(instance, &count, nullptr), "vkEnumeratePhysicalDevices");
        Require(count != 0, "no Vulkan device");
        std::vector<VkPhysicalDevice> devices(count);
        Check(vkEnumeratePhysicalDevices(instance, &count, devices.data()), "vkEnumeratePhysicalDevices");
        physical = devices.front();
        for (const auto candidate : devices) {
            VkPhysicalDeviceProperties props{};
            vkGetPhysicalDeviceProperties(candidate, &props);
            if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) { physical = candidate; break; }
        }
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(physical, &props);
        Require(props.apiVersion >= VK_API_VERSION_1_3, "Vulkan 1.3 required");
        std::printf("Buffer alias Vulkan device: %s\n", props.deviceName);
        vkGetPhysicalDeviceMemoryProperties(physical, &memory);
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
        std::vector<VkQueueFamilyProperties> families(count);
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families.data());
        uint32_t family = count;
        for (uint32_t i = 0; i < count; ++i) {
            if (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) { family = i; break; }
        }
        Require(family != count, "no graphics queue");
        auto feature13 = Structure<VkPhysicalDeviceVulkan13Features>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES);
        feature13.synchronization2 = VK_TRUE;
        const float priority = 1;
        auto queue_info = Structure<VkDeviceQueueCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO);
        queue_info.queueFamilyIndex = family;
        queue_info.queueCount = 1;
        queue_info.pQueuePriorities = &priority;
        auto device_info = Structure<VkDeviceCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO);
        device_info.pNext = &feature13;
        device_info.queueCreateInfoCount = 1;
        device_info.pQueueCreateInfos = &queue_info;
        Check(vkCreateDevice(physical, &device_info, nullptr, &device), "vkCreateDevice");
        vkGetDeviceQueue(device, family, 0, &queue);
        auto pool_info = Structure<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
        pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pool_info.queueFamilyIndex = family;
        Check(vkCreateCommandPool(device, &pool_info, nullptr, &pool), "vkCreateCommandPool");
        auto allocate = Structure<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
        allocate.commandPool = pool;
        allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocate.commandBufferCount = 1;
        Check(vkAllocateCommandBuffers(device, &allocate, &command), "vkAllocateCommandBuffers");
        validation.Clean();
    }
    ~Context() {
        if (device) {
            vkDeviceWaitIdle(device);
            vkDestroyCommandPool(device, pool, nullptr);
            vkDestroyDevice(device, nullptr);
        }
        if (messenger) {
            auto destroy = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
                vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT"));
            destroy(instance, messenger, nullptr);
        }
        if (instance) vkDestroyInstance(instance, nullptr);
    }
    uint32_t MemoryType(uint32_t bits) {
        const auto flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        for (uint32_t i = 0; i < memory.memoryTypeCount; ++i)
            if ((bits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & flags) == flags) return i;
        throw std::runtime_error("no host coherent Vulkan buffer memory");
    }
    void Begin() {
        Check(vkResetCommandBuffer(command, 0), "vkResetCommandBuffer");
        auto begin = Structure<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
        Check(vkBeginCommandBuffer(command, &begin), "vkBeginCommandBuffer");
    }
    void Submit() {
        Check(vkEndCommandBuffer(command), "vkEndCommandBuffer");
        auto submit = Structure<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &command;
        Check(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE), "vkQueueSubmit");
        Check(vkQueueWaitIdle(queue), "vkQueueWaitIdle");
        validation.Clean();
    }
};
} // namespace

namespace VideoCore {
enum class MemoryType { DeviceLocal, Sparse };
struct Buffer {
    Context& context;
    u64 cpu_addr{}, size{};
    MemoryType mem_type;
    VkBuffer buffer{};
    VkDeviceMemory memory{};
    u8* mapped{};
    bool owner{};
    Buffer(Context& c, u64 length, MemoryType type, u64 guest = 0,
           Buffer* alias = nullptr, u64 physical_offset = 0)
        : context(c), cpu_addr(guest), size(length), mem_type(type), owner(alias == nullptr) {
        auto create = Structure<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
        create.size = length;
        create.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        Check(vkCreateBuffer(c.device, &create, nullptr, &buffer), "vkCreateBuffer");
        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(c.device, buffer, &requirements);
        Require(physical_offset % requirements.alignment == 0, "alias binding offset alignment");
        if (owner) {
            auto allocation = Structure<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
            allocation.allocationSize = requirements.size;
            allocation.memoryTypeIndex = c.MemoryType(requirements.memoryTypeBits);
            Check(vkAllocateMemory(c.device, &allocation, nullptr, &memory), "vkAllocateMemory");
            void* pointer{};
            Check(vkMapMemory(c.device, memory, 0, VK_WHOLE_SIZE, 0, &pointer), "vkMapMemory");
            mapped = static_cast<u8*>(pointer);
        } else { memory = alias->memory; mapped = alias->mapped + physical_offset; }
        Check(vkBindBufferMemory(c.device, buffer, memory, physical_offset), "vkBindBufferMemory");
    }
    ~Buffer() {
        vkDestroyBuffer(context.device, buffer, nullptr);
        if (owner) { vkUnmapMemory(context.device, memory); vkFreeMemory(context.device, memory, nullptr); }
    }
    u64 SizeBytes() const { return size; }
    vk::Buffer Handle() const { return buffer; }
};
} // namespace VideoCore
namespace BbToggle {
enum Toggle { CoarseReadTracking, AccessMemo };
bool Disabled(Toggle) { return false; }
} // namespace BbToggle
#define ASSERT_MSG(condition, ...) Require(condition, "production buffer assertion")
#define LOG_INFO(...) ((void)0)
#define LOG_WARNING(...) ((void)0)
namespace fmt {
template <typename... T> std::string format(const char*, T&&...) { return {}; }
} // namespace fmt

namespace Vulkan {
struct Scheduler {
    vk::CommandBuffer command;
    void EndRendering() {}
    template <typename F> void Record(F&& f) { f(command); }
    template <typename T> std::span<const T> RecordData(std::span<const T> data) { return data; }
};
struct Pool {
    Context& context;
    std::vector<std::unique_ptr<VideoCore::Buffer>> buffers;
    u64 bytes{};
    struct Slice { const VideoCore::Buffer* buffer; u64 offset; };
    Slice Request(u64 size, VideoCore::MemoryType type, u64 alignment) {
        Require(type == VideoCore::MemoryType::DeviceLocal && alignment == 4, "scratch request contract");
        bytes += size;
        buffers.push_back(std::make_unique<VideoCore::Buffer>(context, size + 128, type));
        std::memset(buffers.back()->mapped, 0xa5, size + 128);
        return {buffers.back().get(), 64}; // exercise a real nonzero suballocation offset
    }
};
struct GpuProfiler {
    static GpuProfiler* Get() { return nullptr; }
    bool Records(Scheduler*) const { return false; }
    u64 Current() const { return 0; }
    template <typename F> void Mark(u64, F&&) {}
    void Resume(u64) {}
};
struct Runtime {
    Scheduler scheduler;
    Pool staging_pool;
    BarrierTracker barrier_tracker;
    vk::MemoryBarrier2 memory_barrier{};
    std::vector<vk::ImageMemoryBarrier2> image_barriers;
    struct AccessMemo { u64 resource, start, end; u32 epoch, access; };
    std::array<AccessMemo, 512> access_memo{};
    u32 access_epoch = 1;
    void (*sparse_write_hook)(void*, VAddr, u64) = nullptr;
    void* sparse_write_context = nullptr;
    explicit Runtime(Context& context) : scheduler{context.command}, staging_pool{context, {}, 0} {
        memory_barrier.dstStageMask = vk::PipelineStageFlagBits2::eAllCommands;
        memory_barrier.dstAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite;
    }
    struct BufferCopyHazards { bool source_destination{}, destinations{}; };
    static AddressRange BufferAccessRange(const VideoCore::Buffer*, u64, u64);
    static BufferCopyHazards CheckBufferCopyHazards(const VideoCore::Buffer*, const VideoCore::Buffer*, std::span<const vk::BufferCopy>);
    void CopyBuffer(const VideoCore::Buffer*, const VideoCore::Buffer*, std::span<const vk::BufferCopy>);
    bool IsBufferAccessed(const VideoCore::Buffer*, u64, u64, bool = false);
    void AccessBuffer(const VideoCore::Buffer*, u64, u64, vk::PipelineStageFlags2, vk::AccessFlags2);
    void BeforeImageAccess() {}
    void FlushBarriers(bool include_buffers = true);
    unsigned FlushCount() const { return access_epoch - 1; }
};
#include "buffer_alias_runtime.inc"
} // namespace Vulkan

namespace {
constexpr u64 Bytes = 128 * 1024, Guest = 0x1000000000ull;
std::vector<u8> Pattern(u64 bytes_count) {
    std::vector<u8> bytes(bytes_count);
    for (u64 i = 0; i < bytes_count; ++i) {
        bytes[i] = u8((i * 73 + (i >> 8) * 19 + (i >> 16) * 29) ^ 0xa6);
    }
    return bytes;
}
void HostReadBarrier(Context& context) {
    auto barrier = Structure<VkMemoryBarrier2>(VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    auto info = Structure<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
    info.memoryBarrierCount = 1;
    info.pMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(context.command, &info);
}
void CopyCase(Context& context, const char* name, bool alias, u64 alias_offset,
              std::vector<vk::BufferCopy> regions, bool snapshot, u64 allocation_size = Bytes,
              bool ordered_overlap = false) {
    using VideoCore::MemoryType;
    VideoCore::Buffer allocation(context, allocation_size, MemoryType::Sparse, Guest);
    std::unique_ptr<VideoCore::Buffer> second;
    if (alias) second = std::make_unique<VideoCore::Buffer>(context, allocation_size - alias_offset,
        MemoryType::Sparse, Guest + alias_offset, &allocation, alias_offset);
    auto* destination = alias ? second.get() : &allocation;
    auto initial = Pattern(allocation_size), expected = initial;
    std::memcpy(allocation.mapped, initial.data(), allocation_size);
    for (const auto& region : regions)
        for (u64 j = 0; j < region.size; ++j)
            expected[alias_offset + region.dstOffset + j] = initial[region.srcOffset + j];
    Require(initial != expected, "fixture must detect a missing copy");
    context.Begin();
    Vulkan::Runtime runtime(context);
    runtime.CopyBuffer(&allocation, destination, regions);
    Require(bool(runtime.staging_pool.bytes) == snapshot, "unexpected scratch-copy decision");
    if (snapshot) {
        u64 packed = 0;
        for (const auto& region : regions) packed += (region.size + 3) & ~u64{3};
        Require(runtime.staging_pool.bytes == packed, "scratch must be bounded by packed bytes");
        Require(runtime.FlushCount() >= 1, "snapshot read/write dependency missing");
    }
    if (ordered_overlap) {
        Require(runtime.FlushCount() >= 1, "overlap read/write dependency missing");
    }
    HostReadBarrier(context);
    context.Submit();
    Require(std::memcmp(allocation.mapped, expected.data(), allocation_size) == 0,
            "copy output or untouched bytes differ");
    for (const auto& scratch : runtime.staging_pool.buffers) {
        for (u64 i = 0; i < 64; ++i) {
            Require(scratch->mapped[i] == 0xa5, "scratch prefix corrupted");
            Require(scratch->mapped[scratch->size - 64 + i] == 0xa5, "scratch suffix corrupted");
        }
    }
    std::printf("PASS %s: bytes, padding, dependency decision and clean Vulkan validation\n", name);
}
void DependencyCase(Context& context) {
    using VideoCore::MemoryType;
    VideoCore::Buffer original(context, Bytes, MemoryType::Sparse, Guest);
    VideoCore::Buffer migrated(context, Bytes - 4096, MemoryType::Sparse, Guest + 4096, &original, 4096);
    VideoCore::Buffer readback(context, 8192, MemoryType::DeviceLocal);
    struct UnrelatedImage {
        VkDevice device;
        VkImage image{};
        VkDeviceMemory memory{};
        ~UnrelatedImage() {
            if (image) vkDestroyImage(device, image, nullptr);
            if (memory) vkFreeMemory(device, memory, nullptr);
        }
    } image{context.device};
    auto create = Structure<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
    create.imageType = VK_IMAGE_TYPE_2D;
    create.format = VK_FORMAT_R8G8B8A8_UNORM;
    create.extent = {32, 32, 1};
    create.mipLevels = 1;
    create.arrayLayers = 1;
    create.samples = VK_SAMPLE_COUNT_1_BIT;
    create.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    Check(vkCreateImage(context.device, &create, nullptr, &image.image), "vkCreateImage");
    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(context.device, image.image, &requirements);
    auto allocate = Structure<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    allocate.allocationSize = requirements.size;
    allocate.memoryTypeIndex = context.MemoryType(requirements.memoryTypeBits);
    Check(vkAllocateMemory(context.device, &allocate, nullptr, &image.memory), "image allocation");
    Check(vkBindImageMemory(context.device, image.image, image.memory, 0), "vkBindImageMemory");
    context.Begin();
    Vulkan::Runtime runtime(context);
    vkCmdFillBuffer(context.command, original.buffer, 8192, 4096, 0x5a1bc3d7);
    runtime.AccessBuffer(&original, 8192, 4096, vk::PipelineStageFlagBits2::eClear, vk::AccessFlagBits2::eTransferWrite);
    runtime.image_barriers.push_back(vk::ImageMemoryBarrier2{
        .dstStageMask = vk::PipelineStageFlagBits2::eClear,
        .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
        .oldLayout = vk::ImageLayout::eUndefined,
        .newLayout = vk::ImageLayout::eTransferDstOptimal,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image.image,
        .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
    });
    runtime.FlushBarriers(false);
    Require(runtime.FlushCount() == 0 && runtime.image_barriers.empty(),
            "image transition synchronized unrelated buffers");
    const VkClearColorValue clear{.uint32 = {17, 31, 47, 63}};
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(context.command, image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         &clear, 1, &range);
    Require(runtime.IsBufferAccessed(&migrated, 4096, 4096), "migrated sparse alias missed prior write");
    const vk::BufferCopy copy{4096, 128, 4096};
    runtime.CopyBuffer(&migrated, &readback, std::span{&copy, 1});
    Require(runtime.FlushCount() == 1, "alias write-to-read did not emit one dependency");
    Require(runtime.IsBufferAccessed(&original, 8192, 4096, true), "alias read-to-write tracking lost");
    HostReadBarrier(context);
    context.Submit();
    for (u64 i = 128; i < 4224; i += 4) {
        uint32_t value{};
        std::memcpy(&value, readback.mapped + i, sizeof(value));
        Require(value == 0x5a1bc3d7, "alias readback bytes differ");
    }
    std::puts("PASS migrated alias dependency across an unrelated image transition");
}
void Negative(Context& context, bool distinct_handles) {
    using VideoCore::MemoryType;
    VideoCore::Buffer first(context, Bytes, MemoryType::Sparse, Guest);
    VideoCore::Buffer second(context, Bytes, MemoryType::Sparse, Guest, &first);
    context.Begin();
    const VkBufferCopy copy{0, 4, 512};
    vkCmdCopyBuffer(context.command, first.buffer, distinct_handles ? second.buffer : first.buffer, 1, &copy);
    Check(vkEndCommandBuffer(context.command), "end negative command buffer");
    Require(context.validation.TakeOverlapError(), "negative overlapping copy was not diagnosed");
    Check(vkResetCommandBuffer(context.command, 0), "discard invalid negative command buffer");
    std::printf("PASS negative overlap (%s): pRegions-00117 reported; not submitted\n",
                distinct_handles ? "different aliases" : "same buffer");
}
} // namespace

int main() {
    try {
        Context context;
        Negative(context, false);
        Negative(context, true);
        CopyCase(context, "same buffer forward overlap", false, 0, {{0, 16, 4096}}, true);
        CopyCase(context, "same buffer backward overlap", false, 0, {{16, 0, 4096}}, true);
        CopyCase(context, "cross-region cycle", false, 0, {{0, 8192, 128}, {8192, 0, 128}}, true);
        CopyCase(context, "sparse aliases with rebased offsets", true, 4096, {{4096, 16, 4096}}, true);
        CopyCase(context, "Driveclub 768x512 depth alias from the FSR race", true, 0x80000,
                 {{0, 0, 0x180000}}, true, 0x210000);
        CopyCase(context, "Driveclub FSR depth alias with a 0x120000 shift", true, 0x120000,
                 {{0, 0, 0x180000}}, false, 0x2a0000, true);
        CopyCase(context, "backward destination depth alias", false, 0,
                 {{0x120000, 0, 0x180000}}, false, 0x2a0000, true);
        CopyCase(context, "overlapping destinations retain region order", false, 0,
                 {{0, 32768, 512}, {8192, 33024, 512}}, false);
        CopyCase(context, "cross-region snapshot and destination ordering", true, 0,
                 {{0, 8192, 512}, {8192, 8448, 512}}, true);
        CopyCase(context, "distant regions use packed scratch", true, 0,
                 {{0, 65536, 64}, {65536, 0, 64}}, true);
        CopyCase(context, "disjoint alias regions avoid scratch", true, 0,
                 {{0, 128, 64}, {8192, 8320, 64}}, false);
        CopyCase(context, "bounding fast path with mixed empty regions", true, 0,
                 {{0, 128, 32}, {8192, 8320, 32}, {16384, 16512, 32}, {24576, 24704, 32},
                  {32768, 32896, 32}, {65536, 65664, 0}}, false);
        DependencyCase(context);
        context.validation.Clean();
        std::puts("PASS buffer aliases: 2 invalid controls rejected, 13 production GPU cases passed");
        std::puts("Coverage: real VkDeviceMemory aliases; sparse arena metadata modeled; no vkQueueBindSparse claim.");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL: %s\n", error.what());
        return 1;
    }
}
