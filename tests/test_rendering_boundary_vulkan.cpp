// SPDX-License-Identifier: GPL-2.0-or-later
// Real Vulkan regression for attachment STORE -> LOAD/CLEAR dependencies
// between separate dynamic-rendering instances. No shaders or game assets.
// Requires Vulkan 1.3 and VVL >= 1.4.335 with synchronization validation.
// Older VVL incorrectly assumes rasterization order across dynamic instances.
// Negative controls record the old missing dependency but never submit invalid
// commands. Positive controls use the production policy and compare GPU bytes.
// Build after android/tools/fetch-validation-layer.sh:
// c++ -std=c++20 -O2 -Wall -Wextra -Werror -pthread -Iout/validation-layer/prefix/include tests/test_rendering_boundary_vulkan.cpp -lvulkan -o out/test-rendering-boundary-vulkan
// Run with VK_LAYER_PATH=$PWD/out/validation-layer/prefix/share/vulkan/explicit_layer.d
// and LD_LIBRARY_PATH=$PWD/out/validation-layer/prefix/lib.

#include "../gpu/shadps4/video_core/renderer_vulkan/rendering_boundary.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
constexpr uint32_t Width = 32, Height = 24;
constexpr uint8_t Canary = 0xa5;
constexpr VkDeviceSize Prefix = 16;

template <typename T>
T Structure(VkStructureType type) {
    T value{};
    value.sType = type;
    return value;
}

void Require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

void Check(VkResult result, const char* operation) {
    Require(result == VK_SUCCESS,
            std::string(operation) + " failed: VkResult " + std::to_string(result));
}

struct ValidationMessage {
    std::string id, text;
    bool IsSynchronizationHazard() const {
        return id.find("SYNC-HAZARD") != std::string::npos ||
               text.find("SYNC-HAZARD") != std::string::npos;
    }
};

struct ValidationLog {
    std::mutex mutex;
    std::vector<ValidationMessage> messages;

    void Add(const VkDebugUtilsMessengerCallbackDataEXT& message) {
        std::lock_guard lock{mutex};
        messages.push_back({message.pMessageIdName ? message.pMessageIdName : "",
                            message.pMessage ? message.pMessage : ""});
    }
    std::vector<ValidationMessage> Take() {
        std::lock_guard lock{mutex};
        std::vector<ValidationMessage> result;
        result.swap(messages);
        return result;
    }
    void ExpectClean(const char* operation) {
        const auto errors = Take();
        for (const auto& error : errors) {
            std::fprintf(stderr, "%s: %s: %s\n", operation, error.id.c_str(), error.text.c_str());
        }
        Require(errors.empty(), std::string(operation) + ": Vulkan validation reported an error");
    }
};

VKAPI_ATTR VkBool32 VKAPI_CALL DebugMessage(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT,
    const VkDebugUtilsMessengerCallbackDataEXT* data, void* user) {
    if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) && data && user) {
        static_cast<ValidationLog*>(user)->Add(*data);
    }
    return VK_FALSE;
}

struct Context {
    ValidationLog validation;
    VkInstance instance{};
    VkDebugUtilsMessengerEXT messenger{};
    VkPhysicalDevice physical{};
    VkDevice device{};
    VkQueue queue{};
    VkCommandPool pool{};
    VkCommandBuffer command{};
    VkFence fence{};
    VkPhysicalDeviceMemoryProperties memory{};
    PFN_vkDestroyDebugUtilsMessengerEXT destroy_messenger{};

    Context() {
        constexpr const char* layer = "VK_LAYER_KHRONOS_validation";
        uint32_t count{};
        Check(vkEnumerateInstanceLayerProperties(&count, nullptr), "vkEnumerateInstanceLayerProperties");
        std::vector<VkLayerProperties> layers(count);
        Check(vkEnumerateInstanceLayerProperties(&count, layers.data()), "vkEnumerateInstanceLayerProperties");
        const auto validation_layer = std::find_if(layers.begin(), layers.end(), [](const auto& entry) {
            return std::strcmp(entry.layerName, "VK_LAYER_KHRONOS_validation") == 0;
        });
        Require(validation_layer != layers.end(),
                "VK_LAYER_KHRONOS_validation is required; run android/tools/fetch-validation-layer.sh");
        Require(validation_layer->specVersion >= VK_MAKE_API_VERSION(0, 1, 4, 335),
                "VVL >= 1.4.335 is required to diagnose attachment accesses across rendering instances; "
                "run android/tools/fetch-validation-layer.sh and set VK_LAYER_PATH to its prefix");
        std::printf("Validation layer: %u.%u.%u; LoadOp-after-StoreOp checking required\n",
                    VK_API_VERSION_MAJOR(validation_layer->specVersion),
                    VK_API_VERSION_MINOR(validation_layer->specVersion),
                    VK_API_VERSION_PATCH(validation_layer->specVersion));

        std::vector<std::string> available_extensions;
        for (const char* owner : {static_cast<const char*>(nullptr), layer}) {
            Check(vkEnumerateInstanceExtensionProperties(owner, &count, nullptr),
                  "vkEnumerateInstanceExtensionProperties");
            std::vector<VkExtensionProperties> extensions(count);
            Check(vkEnumerateInstanceExtensionProperties(owner, &count, extensions.data()),
                  "vkEnumerateInstanceExtensionProperties");
            for (const auto& extension : extensions) available_extensions.emplace_back(extension.extensionName);
        }
        const std::array extensions{VK_EXT_DEBUG_UTILS_EXTENSION_NAME,
                                    VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME,
                                    VK_EXT_LAYER_SETTINGS_EXTENSION_NAME};
        for (const auto* extension : extensions) {
            Require(std::find(available_extensions.begin(), available_extensions.end(), extension) !=
                        available_extensions.end(), std::string("Required instance extension unavailable: ") + extension);
        }
        auto debug = Structure<VkDebugUtilsMessengerCreateInfoEXT>(VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT);
        debug.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        debug.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                            VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                            VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        debug.pfnUserCallback = DebugMessage;
        debug.pUserData = &validation;
        const VkValidationFeatureEnableEXT enabled_validation =
            VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT;
        // VVL deliberately disables this diagnostic by default, even when
        // general synchronization validation is enabled. Enable it explicitly,
        // as VVL's own synchronization tests do. Do not suppress repeated errors:
        // every negative control must independently prove the checker is active.
        const VkBool32 enable_load_after_store = VK_TRUE;
        const VkBool32 limit_messages = VK_FALSE;
        const std::array layer_settings{
            VkLayerSettingEXT{layer, "syncval_load_op_after_store_op_validation",
                              VK_LAYER_SETTING_TYPE_BOOL32_EXT, 1, &enable_load_after_store},
            VkLayerSettingEXT{layer, "enable_message_limit",
                              VK_LAYER_SETTING_TYPE_BOOL32_EXT, 1, &limit_messages},
        };
        auto settings_info = Structure<VkLayerSettingsCreateInfoEXT>(VK_STRUCTURE_TYPE_LAYER_SETTINGS_CREATE_INFO_EXT);
        settings_info.pNext = &debug;
        settings_info.settingCount = uint32_t(layer_settings.size());
        settings_info.pSettings = layer_settings.data();
        auto validation_features = Structure<VkValidationFeaturesEXT>(VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT);
        validation_features.pNext = &settings_info;
        validation_features.enabledValidationFeatureCount = 1;
        validation_features.pEnabledValidationFeatures = &enabled_validation;
        auto application = Structure<VkApplicationInfo>(VK_STRUCTURE_TYPE_APPLICATION_INFO);
        application.pApplicationName = "Driveclub rendering boundary regression";
        application.applicationVersion = 1;
        application.apiVersion = VK_API_VERSION_1_3;
        auto create = Structure<VkInstanceCreateInfo>(VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);
        create.pNext = &validation_features;
        create.pApplicationInfo = &application;
        create.enabledLayerCount = 1;
        create.ppEnabledLayerNames = &layer;
        create.enabledExtensionCount = uint32_t(extensions.size());
        create.ppEnabledExtensionNames = extensions.data();
        Check(vkCreateInstance(&create, nullptr, &instance), "vkCreateInstance");
        const auto create_messenger = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT"));
        destroy_messenger = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT"));
        Require(create_messenger && destroy_messenger, "Debug messenger functions unavailable");
        Check(create_messenger(instance, &debug, nullptr, &messenger), "vkCreateDebugUtilsMessengerEXT");

        Check(vkEnumeratePhysicalDevices(instance, &count, nullptr), "vkEnumeratePhysicalDevices");
        Require(count != 0, "No Vulkan device; CI requires Mesa lavapipe");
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
        Require(properties.apiVersion >= VK_API_VERSION_1_3, "Vulkan 1.3 is required");
        std::printf("Rendering boundary device: %s; synchronization validation required and enabled\n",
                    properties.deviceName);
        auto support13 = Structure<VkPhysicalDeviceVulkan13Features>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES);
        auto support = Structure<VkPhysicalDeviceFeatures2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2);
        support.pNext = &support13;
        vkGetPhysicalDeviceFeatures2(physical, &support);
        Require(support13.dynamicRendering && support13.synchronization2,
                "dynamicRendering and synchronization2 are required");
        vkGetPhysicalDeviceMemoryProperties(physical, &memory);
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
        std::vector<VkQueueFamilyProperties> families(count);
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families.data());
        uint32_t family = count;
        for (uint32_t i = 0; i < count; ++i) {
            if (families[i].queueCount && (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
                family = i;
                break;
            }
        }
        Require(family != count, "A graphics queue is required");
        const float priority = 1.0f;
        auto queue_info = Structure<VkDeviceQueueCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO);
        queue_info.queueFamilyIndex = family;
        queue_info.queueCount = 1;
        queue_info.pQueuePriorities = &priority;
        auto features13 = Structure<VkPhysicalDeviceVulkan13Features>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES);
        features13.dynamicRendering = VK_TRUE;
        features13.synchronization2 = VK_TRUE;
        auto device_info = Structure<VkDeviceCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO);
        device_info.pNext = &features13;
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
        const auto fence_info = Structure<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
        Check(vkCreateFence(device, &fence_info, nullptr, &fence), "vkCreateFence");
        validation.ExpectClean("context initialization");
    }

    ~Context() {
        if (device) {
            vkDeviceWaitIdle(device);
            if (fence) vkDestroyFence(device, fence, nullptr);
            if (pool) vkDestroyCommandPool(device, pool, nullptr);
            vkDestroyDevice(device, nullptr);
        }
        if (messenger && destroy_messenger) destroy_messenger(instance, messenger, nullptr);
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
        auto info = Structure<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
        info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        Check(vkBeginCommandBuffer(command, &info), "vkBeginCommandBuffer");
    }
    void Submit() {
        Check(vkEndCommandBuffer(command), "vkEndCommandBuffer");
        Check(vkResetFences(device, 1, &fence), "vkResetFences");
        auto submit = Structure<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &command;
        Check(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit");
        Check(vkWaitForFences(device, 1, &fence, VK_TRUE, 10'000'000'000ULL), "vkWaitForFences");
    }
};

struct Image {
    Context& context;
    VkFormat format;
    VkImageAspectFlags aspects;
    VkImageLayout attachment_layout;
    VkImage handle{};
    VkDeviceMemory memory{};
    std::array<VkImageView, 2> views{};

    Image(Context& c, bool depth_stencil) : context(c),
        format(depth_stencil ? VK_FORMAT_D32_SFLOAT_S8_UINT : VK_FORMAT_R8G8B8A8_UINT),
        aspects(depth_stencil ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_COLOR_BIT),
        attachment_layout(depth_stencil ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) {
        VkFormatProperties properties{};
        vkGetPhysicalDeviceFormatProperties(c.physical, format, &properties);
        const VkFormatFeatureFlags required = VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
            (depth_stencil ? VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT);
        Require((properties.optimalTilingFeatures & required) == required,
                depth_stencil ? "D32S8 attachment/readback support is required" : "RGBA8_UINT attachment/readback support is required");
        auto create = Structure<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
        create.imageType = VK_IMAGE_TYPE_2D;
        create.format = format;
        create.extent = {Width, Height, 1};
        create.mipLevels = 1;
        create.arrayLayers = 1;
        create.samples = VK_SAMPLE_COUNT_1_BIT;
        create.tiling = VK_IMAGE_TILING_OPTIMAL;
        create.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
            (depth_stencil ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
        create.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        create.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        Check(vkCreateImage(c.device, &create, nullptr, &handle), "vkCreateImage");
        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(c.device, handle, &requirements);
        auto allocate = Structure<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
        allocate.allocationSize = requirements.size;
        allocate.memoryTypeIndex = c.MemoryType(requirements.memoryTypeBits, 0);
        Check(vkAllocateMemory(c.device, &allocate, nullptr, &memory), "vkAllocateMemory(image)");
        Check(vkBindImageMemory(c.device, handle, memory, 0), "vkBindImageMemory");
        auto view_info = Structure<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
        view_info.image = handle;
        view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view_info.format = format;
        view_info.subresourceRange = {aspects, 0, 1, 0, 1};
        for (auto& view : views) Check(vkCreateImageView(c.device, &view_info, nullptr, &view), "vkCreateImageView");
    }
    ~Image() {
        for (const auto view : views) if (view) vkDestroyImageView(context.device, view, nullptr);
        if (handle) vkDestroyImage(context.device, handle, nullptr);
        if (memory) vkFreeMemory(context.device, memory, nullptr);
    }
    VkPipelineStageFlags2 AttachmentStages() const {
        return aspects & VK_IMAGE_ASPECT_COLOR_BIT ? VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT :
            VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
    }
    VkAccessFlags2 AttachmentAccess() const {
        return aspects & VK_IMAGE_ASPECT_COLOR_BIT ?
            VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT :
            VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    }
    void Transition(bool initial) const {
        auto barrier = Structure<VkImageMemoryBarrier2>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2);
        barrier.srcStageMask = initial ? VK_PIPELINE_STAGE_2_NONE : AttachmentStages();
        barrier.srcAccessMask = initial ? VK_ACCESS_2_NONE : AttachmentAccess();
        barrier.dstStageMask = initial ? AttachmentStages() : VK_PIPELINE_STAGE_2_COPY_BIT;
        barrier.dstAccessMask = initial ? AttachmentAccess() : VK_ACCESS_2_TRANSFER_READ_BIT;
        barrier.oldLayout = initial ? VK_IMAGE_LAYOUT_UNDEFINED : attachment_layout;
        barrier.newLayout = initial ? attachment_layout : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = handle;
        barrier.subresourceRange = {aspects, 0, 1, 0, 1};
        auto dependency = Structure<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
        dependency.imageMemoryBarrierCount = 1;
        dependency.pImageMemoryBarriers = &barrier;
        vkCmdPipelineBarrier2(context.command, &dependency);
    }
};

struct Readback {
    Context& context;
    VkImageAspectFlags aspect;
    uint32_t texel_bytes;
    uint32_t pitch = Width + 4, physical_height = Height + 2;
    VkDeviceSize size;
    VkBuffer handle{};
    VkDeviceMemory memory{};
    uint8_t* mapped{};

    Readback(Context& c, VkImageAspectFlags aspect_, uint32_t bytes) : context(c), aspect(aspect_),
        texel_bytes(bytes), size(Prefix + VkDeviceSize(pitch) * physical_height * bytes + 16) {
        auto create = Structure<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
        create.size = size;
        create.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        create.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        Check(vkCreateBuffer(c.device, &create, nullptr, &handle), "vkCreateBuffer");
        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(c.device, handle, &requirements);
        auto allocate = Structure<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
        allocate.allocationSize = requirements.size;
        allocate.memoryTypeIndex = c.MemoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
        Check(vkAllocateMemory(c.device, &allocate, nullptr, &memory), "vkAllocateMemory(readback)");
        Check(vkBindBufferMemory(c.device, handle, memory, 0), "vkBindBufferMemory");
        void* address{};
        Check(vkMapMemory(c.device, memory, 0, VK_WHOLE_SIZE, 0, &address), "vkMapMemory");
        mapped = static_cast<uint8_t*>(address);
        std::memset(mapped, Canary, size);
        const auto range = MappedRange();
        Check(vkFlushMappedMemoryRanges(c.device, 1, &range), "vkFlushMappedMemoryRanges");
    }
    ~Readback() {
        if (mapped) vkUnmapMemory(context.device, memory);
        if (handle) vkDestroyBuffer(context.device, handle, nullptr);
        if (memory) vkFreeMemory(context.device, memory, nullptr);
    }
    VkMappedMemoryRange MappedRange() const {
        auto range = Structure<VkMappedMemoryRange>(VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE);
        range.memory = memory;
        range.size = VK_WHOLE_SIZE;
        return range;
    }
    void Record(const Image& image) const {
        const VkBufferImageCopy copy{Prefix, pitch, physical_height, {aspect, 0, 0, 1},
                                     {0, 0, 0}, {Width, Height, 1}};
        vkCmdCopyImageToBuffer(context.command, image.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               handle, 1, &copy);
    }
};

void MemoryBarrier(Context& context, VkPipelineStageFlags2 source_stage, VkAccessFlags2 source_access,
                   VkPipelineStageFlags2 destination_stage, VkAccessFlags2 destination_access) {
    auto barrier = Structure<VkMemoryBarrier2>(VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
    barrier.srcStageMask = source_stage;
    barrier.srcAccessMask = source_access;
    barrier.dstStageMask = destination_stage;
    barrier.dstAccessMask = destination_access;
    auto dependency = Structure<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(context.command, &dependency);
}

struct Case {
    const char* name;
    bool color, depth_stencil, clear_second, alias_view, partial_area;
};

VkClearValue Clear(bool depth_stencil, unsigned phase) {
    VkClearValue value{};
    if (depth_stencil) {
        value.depthStencil = {phase ? 0.75f : 0.25f, phase ? 193u : 17u};
    } else {
        const std::array<uint32_t, 4> channels = phase ? std::array<uint32_t, 4>{211, 197, 83, 41} :
                                                       std::array<uint32_t, 4>{17, 53, 101, 229};
        std::copy(channels.begin(), channels.end(), value.color.uint32);
    }
    return value;
}

VkRect2D Area(const Case& test, unsigned phase) {
    return phase && test.partial_area ? VkRect2D{{int32_t(Width / 4), int32_t(Height / 4)}, {Width / 2, Height / 2}} :
                                       VkRect2D{{0, 0}, {Width, Height}};
}

void Pass(Context& context, const Case& test, Image* color, Image* depth_stencil,
          unsigned phase, bool use_policy) {
    auto color_info = Structure<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
    auto depth_info = Structure<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
    const VkAttachmentLoadOp load = phase && !test.clear_second ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
    for (const auto& pair : {std::pair{color, &color_info}, std::pair{depth_stencil, &depth_info}}) {
        if (!pair.first) continue;
        pair.second->imageView = pair.first->views[phase && test.alias_view ? 1 : 0];
        pair.second->imageLayout = pair.first->attachment_layout;
        pair.second->loadOp = load;
        pair.second->storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        pair.second->clearValue = Clear(pair.first == depth_stencil, phase);
    }
    if (phase && use_policy) {
        // Convert the real attachments used below, then call the exact policy
        // used by Scheduler::BeginRendering. No duplicated barrier constants.
        const std::array colors{vk::RenderingAttachmentInfo{color_info}};
        const vk::RenderingAttachmentInfo depth{depth_info};
        const auto policy = Vulkan::RenderingBoundaryBarrier(
            color ? std::span<const vk::RenderingAttachmentInfo>{colors} : std::span<const vk::RenderingAttachmentInfo>{},
            depth_stencil ? &depth : nullptr, depth_stencil ? &depth : nullptr);
        const VkMemoryBarrier2 barrier = policy;
        Require(barrier.dstStageMask != 0, "Production policy returned no attachment dependency");
        auto dependency = Structure<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
        dependency.memoryBarrierCount = 1;
        dependency.pMemoryBarriers = &barrier;
        vkCmdPipelineBarrier2(context.command, &dependency);
    }
    auto info = Structure<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
    info.renderArea = Area(test, phase);
    info.layerCount = 1;
    info.colorAttachmentCount = color ? 1u : 0u;
    info.pColorAttachments = color ? &color_info : nullptr;
    info.pDepthAttachment = depth_stencil ? &depth_info : nullptr;
    info.pStencilAttachment = depth_stencil ? &depth_info : nullptr;
    vkCmdBeginRendering(context.command, &info);
    vkCmdEndRendering(context.command);
}

void Verify(const Readback& buffer, const Case& test) {
    const auto range = buffer.MappedRange();
    Check(vkInvalidateMappedMemoryRanges(buffer.context.device, 1, &range), "vkInvalidateMappedMemoryRanges");
    std::vector<uint8_t> expected(buffer.size, Canary);
    const auto area = Area(test, 1);
    for (uint32_t y = 0; y < Height; ++y) {
        for (uint32_t x = 0; x < Width; ++x) {
            const bool inside = x >= uint32_t(area.offset.x) && y >= uint32_t(area.offset.y) &&
                x < uint32_t(area.offset.x) + area.extent.width && y < uint32_t(area.offset.y) + area.extent.height;
            const unsigned phase = test.clear_second && inside ? 1u : 0u;
            const auto clear = Clear(buffer.aspect != VK_IMAGE_ASPECT_COLOR_BIT, phase);
            const size_t offset = Prefix + (size_t(y) * buffer.pitch + x) * buffer.texel_bytes;
            if (buffer.aspect == VK_IMAGE_ASPECT_COLOR_BIT) {
                for (size_t i = 0; i < 4; ++i) expected[offset + i] = uint8_t(clear.color.uint32[i]);
            } else if (buffer.aspect == VK_IMAGE_ASPECT_DEPTH_BIT) {
                std::memcpy(expected.data() + offset, &clear.depthStencil.depth, sizeof(float));
            } else {
                expected[offset] = uint8_t(clear.depthStencil.stencil);
            }
        }
    }
    const auto first = std::mismatch(expected.begin(), expected.end(), buffer.mapped);
    Require(first.first == expected.end(), std::string(test.name) + ": readback/padding mismatch in aspect " +
            std::to_string(buffer.aspect) + " at byte " + std::to_string(first.first - expected.begin()));
}

void Exercise(Context& context, const Case& test, bool use_policy) {
    context.validation.ExpectClean("before case");
    auto color = test.color ? std::make_unique<Image>(context, false) : nullptr;
    auto depth = test.depth_stencil ? std::make_unique<Image>(context, true) : nullptr;
    auto color_out = use_policy && color ? std::make_unique<Readback>(context, VK_IMAGE_ASPECT_COLOR_BIT, 4) : nullptr;
    auto depth_out = use_policy && depth ? std::make_unique<Readback>(context, VK_IMAGE_ASPECT_DEPTH_BIT, 4) : nullptr;
    auto stencil_out = use_policy && depth ? std::make_unique<Readback>(context, VK_IMAGE_ASPECT_STENCIL_BIT, 1) : nullptr;
    context.Begin();
    if (color) color->Transition(true);
    if (depth) depth->Transition(true);
    Pass(context, test, color.get(), depth.get(), 0, false);
    context.validation.ExpectClean("first rendering instance");
    Pass(context, test, color.get(), depth.get(), 1, use_policy);
    if (!use_policy) {
        Check(vkEndCommandBuffer(context.command), "vkEndCommandBuffer(negative control)");
        const auto errors = context.validation.Take();
        size_t hazards{};
        for (const auto& error : errors) {
            if (error.IsSynchronizationHazard()) {
                ++hazards;
            } else {
                throw std::runtime_error(std::string(test.name) + ": unrelated validation error: " + error.id + " " + error.text);
            }
        }
        Require(hazards != 0, std::string(test.name) + ": negative control produced no SYNC-HAZARD; synchronization validation is not effective");
        // Do not execute a known-invalid dependency on any device.
        Check(vkResetCommandBuffer(context.command, 0), "vkResetCommandBuffer(negative control)");
        std::printf("NEGATIVE %s: %zu expected SYNC-HAZARD messages, commands not submitted\n", test.name, hazards);
        return;
    }
    context.validation.ExpectClean("production rendering boundary");
    if (color) color->Transition(false);
    if (depth) depth->Transition(false);
    MemoryBarrier(context, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_WRITE_BIT,
                  VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    if (color_out) color_out->Record(*color);
    if (depth_out) depth_out->Record(*depth);
    if (stencil_out) stencil_out->Record(*depth);
    MemoryBarrier(context, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                  VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
    context.Submit();
    if (color_out) Verify(*color_out, test);
    if (depth_out) Verify(*depth_out, test);
    if (stencil_out) Verify(*stencil_out, test);
    context.validation.ExpectClean("positive readback and submission");
    Check(vkResetCommandBuffer(context.command, 0), "vkResetCommandBuffer(positive control)");
    std::printf("POSITIVE %s: GPU attachment bytes and readback padding preserved, zero validation errors\n", test.name);
}
} // namespace

int main() {
    try {
        Context context;
        constexpr std::array cases{
            Case{"color LOAD", true, false, false, false, false},
            Case{"color CLEAR via alias view", true, false, true, true, false},
            Case{"D32S8 LOAD", false, true, false, false, false},
            Case{"D32S8 CLEAR via alias view", false, true, true, true, false},
            Case{"color+D32S8 LOAD partial area and alias views", true, true, false, true, true},
            Case{"color+D32S8 CLEAR partial area and alias views", true, true, true, true, true},
        };
        for (const auto& test : cases) {
            Exercise(context, test, false);
            Exercise(context, test, true);
        }
        context.validation.ExpectClean("resource destruction");
        std::printf("Rendering boundary Vulkan: %zu/%zu negative controls detected hazards; %zu/%zu production-policy cases passed\n",
                    cases.size(), cases.size(), cases.size(), cases.size());
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Rendering boundary Vulkan FAILED: %s\n", error.what());
        return 1;
    }
}
