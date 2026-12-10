// SPDX-License-Identifier: GPL-2.0-or-later
#include "video_core/renderer_vulkan/vk_drive_aa.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <vk_mem_alloc.h>

#include "bbport_frame_info.h"
#include "bbport_settings.h"
#include "ffx_vk_portable.h"
#include "video_core/host_shaders/drive_aa_copy_comp.h"
#include "video_core/host_shaders/drive_aa_sharpen_comp.h"
#include "video_core/host_shaders/dc_motion_comp.h"
#include "video_core/renderer_vulkan/vk_dlss.h"
#include "bbport_neural_settings.h"
#include "video_core/renderer_vulkan/vk_drive_motion.h"
#include "video_core/renderer_vulkan/vk_camera_motion.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/texture_cache/texture_cache.h"
#ifdef __ANDROID__
#include "video_core/renderer_vulkan/vk_android_graphics_capture.h"
#include "video_core/host_shaders/dc_gsr2_convert_comp.h"
#include "video_core/host_shaders/dc_gsr2_upscale_comp.h"
#include <stdexcept>
#endif

namespace Vulkan {

namespace {

float Halton(u32 index, u32 base) {
    float f = 1.0f, r = 0.0f;
    while (index > 0) {
        f /= float(base);
        r += f * float(index % base);
        index /= base;
    }
    return r;
}

[[maybe_unused]] FfxVkPortableImage Describe(vk::Image image, vk::Format format, u32 width, u32 height,
                            vk::ImageUsageFlags usage, vk::ImageAspectFlags aspect,
                            FfxVkPortableResourceState state) {
    FfxVkPortableImage out{};
    out.structSize = sizeof(out);
    out.image = image;
    out.format = static_cast<VkFormat>(format);
    out.extent = {width, height};
    out.mipCount = 1;
    out.arrayLayers = 1;
    out.usage = static_cast<VkImageUsageFlags>(usage);
    out.aspect = static_cast<VkImageAspectFlags>(aspect);
    out.state = state;
    return out;
}

// FSR's Vulkan calls, logged when they fail. AMD's backend inside the FSR library loads its Vulkan functions through
// the getDeviceProcAddr it is given, and the library reports any failure as one result code: these wrappers say which
// call failed, with what and why, so a context that cannot be created on a driver names the reason in the log.
struct FsrCalls {
    PFN_vkGetDeviceProcAddr get = nullptr;
    PFN_vkCreateImage create_image = nullptr;
    PFN_vkCreateBuffer create_buffer = nullptr;
    PFN_vkAllocateMemory allocate_memory = nullptr;
    PFN_vkBindImageMemory bind_image = nullptr;
    PFN_vkBindBufferMemory bind_buffer = nullptr;
    PFN_vkCreateImageView create_view = nullptr;
    PFN_vkCreateShaderModule create_module = nullptr;
    PFN_vkCreateComputePipelines create_pipelines = nullptr;
    PFN_vkCreatePipelineLayout create_layout = nullptr;
    PFN_vkCreateDescriptorSetLayout create_set_layout = nullptr;
    PFN_vkCreateDescriptorPool create_pool = nullptr;
    PFN_vkAllocateDescriptorSets allocate_sets = nullptr;
    PFN_vkCreateSampler create_sampler = nullptr;
    u32 images = 0, buffers = 0, pipelines = 0, modules = 0, failures = 0;
    size_t last_module_bytes = 0;
    std::string missing; // functions the driver does not have
} g_fsr;

void FsrFailed(const char* call, VkResult result, const std::string& what) {
    ++g_fsr.failures;
    std::printf("Anti-aliasing: FSR 3 %s failed (%s)%s%s\n", call, vk::to_string(vk::Result(result)).c_str(),
                what.empty() ? "" : ": ", what.c_str());
}

VKAPI_ATTR VkResult VKAPI_CALL FsrCreateImage(VkDevice d, const VkImageCreateInfo* ci, const VkAllocationCallbacks* a,
                                              VkImage* out) {
    const VkResult r = g_fsr.create_image(d, ci, a, out);
    if (r != VK_SUCCESS) {
        char what[200];
        std::snprintf(what, sizeof(what), "%ux%u %s, usage %s, flags %#x, %u mips", ci->extent.width, ci->extent.height,
                      vk::to_string(vk::Format(ci->format)).c_str(),
                      vk::to_string(vk::ImageUsageFlags(ci->usage)).c_str(), ci->flags, ci->mipLevels);
        FsrFailed("vkCreateImage", r, what);
    } else {
        ++g_fsr.images;
    }
    return r;
}
VKAPI_ATTR VkResult VKAPI_CALL FsrCreateBuffer(VkDevice d, const VkBufferCreateInfo* ci, const VkAllocationCallbacks* a,
                                               VkBuffer* out) {
    const VkResult r = g_fsr.create_buffer(d, ci, a, out);
    if (r != VK_SUCCESS) {
        FsrFailed("vkCreateBuffer", r, std::to_string(ci->size) + " bytes, usage " +
                                           vk::to_string(vk::BufferUsageFlags(ci->usage)));
    } else {
        ++g_fsr.buffers;
    }
    return r;
}
VKAPI_ATTR VkResult VKAPI_CALL FsrAllocateMemory(VkDevice d, const VkMemoryAllocateInfo* ai,
                                                 const VkAllocationCallbacks* a, VkDeviceMemory* out) {
    const VkResult r = g_fsr.allocate_memory(d, ai, a, out);
    if (r != VK_SUCCESS) {
        FsrFailed("vkAllocateMemory", r, std::to_string(ai->allocationSize) + " bytes, memory type " +
                                             std::to_string(ai->memoryTypeIndex));
    }
    return r;
}
VKAPI_ATTR VkResult VKAPI_CALL FsrBindImage(VkDevice d, VkImage i, VkDeviceMemory m, VkDeviceSize o) {
    const VkResult r = g_fsr.bind_image(d, i, m, o);
    if (r != VK_SUCCESS) FsrFailed("vkBindImageMemory", r, "");
    return r;
}
VKAPI_ATTR VkResult VKAPI_CALL FsrBindBuffer(VkDevice d, VkBuffer b, VkDeviceMemory m, VkDeviceSize o) {
    const VkResult r = g_fsr.bind_buffer(d, b, m, o);
    if (r != VK_SUCCESS) FsrFailed("vkBindBufferMemory", r, "");
    return r;
}
VKAPI_ATTR VkResult VKAPI_CALL FsrCreateView(VkDevice d, const VkImageViewCreateInfo* ci, const VkAllocationCallbacks* a,
                                             VkImageView* out) {
    const VkResult r = g_fsr.create_view(d, ci, a, out);
    if (r != VK_SUCCESS) FsrFailed("vkCreateImageView", r, vk::to_string(vk::Format(ci->format)));
    return r;
}
VKAPI_ATTR VkResult VKAPI_CALL FsrCreateModule(VkDevice d, const VkShaderModuleCreateInfo* ci,
                                               const VkAllocationCallbacks* a, VkShaderModule* out) {
    g_fsr.last_module_bytes = ci->codeSize;
    const VkResult r = g_fsr.create_module(d, ci, a, out);
    if (r != VK_SUCCESS) FsrFailed("vkCreateShaderModule", r, std::to_string(ci->codeSize) + " bytes of SPIR-V");
    else ++g_fsr.modules;
    return r;
}
VKAPI_ATTR VkResult VKAPI_CALL FsrCreatePipelines(VkDevice d, VkPipelineCache c, uint32_t n,
                                                  const VkComputePipelineCreateInfo* ci, const VkAllocationCallbacks* a,
                                                  VkPipeline* out) {
    const VkResult r = g_fsr.create_pipelines(d, c, n, ci, a, out);
    if (r != VK_SUCCESS) {
        u32 subgroup = 0;
        for (auto* next = static_cast<const VkBaseInStructure*>(ci->stage.pNext); next; next = next->pNext) {
            if (next->sType == VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO) {
                subgroup = reinterpret_cast<const VkPipelineShaderStageRequiredSubgroupSizeCreateInfo*>(next)
                               ->requiredSubgroupSize;
            }
        }
        FsrFailed("vkCreateComputePipelines", r,
                  "pipeline " + std::to_string(g_fsr.pipelines + 1) + " (in FSR's order: luma pyramid, RCAS, ...), " +
                      std::to_string(g_fsr.last_module_bytes) + " bytes of SPIR-V, required subgroup size " +
                      (subgroup ? std::to_string(subgroup) : std::string("none")));
    } else {
        g_fsr.pipelines += n;
    }
    return r;
}
VKAPI_ATTR VkResult VKAPI_CALL FsrCreateLayout(VkDevice d, const VkPipelineLayoutCreateInfo* ci,
                                               const VkAllocationCallbacks* a, VkPipelineLayout* out) {
    const VkResult r = g_fsr.create_layout(d, ci, a, out);
    if (r != VK_SUCCESS) {
        FsrFailed("vkCreatePipelineLayout", r, std::to_string(ci->setLayoutCount) + " set layouts, " +
                                                   std::to_string(ci->pushConstantRangeCount) + " push constant ranges");
    }
    return r;
}
VKAPI_ATTR VkResult VKAPI_CALL FsrCreateSetLayout(VkDevice d, const VkDescriptorSetLayoutCreateInfo* ci,
                                                  const VkAllocationCallbacks* a, VkDescriptorSetLayout* out) {
    const VkResult r = g_fsr.create_set_layout(d, ci, a, out);
    if (r != VK_SUCCESS) {
        std::string what = std::to_string(ci->bindingCount) + " bindings:";
        for (u32 i = 0; i < ci->bindingCount && i < 24; ++i) {
            what += " " + vk::to_string(vk::DescriptorType(ci->pBindings[i].descriptorType)) + "x" +
                    std::to_string(ci->pBindings[i].descriptorCount);
        }
        FsrFailed("vkCreateDescriptorSetLayout", r, what);
    }
    return r;
}
VKAPI_ATTR VkResult VKAPI_CALL FsrCreatePool(VkDevice d, const VkDescriptorPoolCreateInfo* ci,
                                             const VkAllocationCallbacks* a, VkDescriptorPool* out) {
    const VkResult r = g_fsr.create_pool(d, ci, a, out);
    if (r != VK_SUCCESS) {
        std::string what = std::to_string(ci->maxSets) + " sets:";
        for (u32 i = 0; i < ci->poolSizeCount; ++i) {
            what += " " + vk::to_string(vk::DescriptorType(ci->pPoolSizes[i].type)) + "x" +
                    std::to_string(ci->pPoolSizes[i].descriptorCount);
        }
        FsrFailed("vkCreateDescriptorPool", r, what);
    }
    return r;
}
VKAPI_ATTR VkResult VKAPI_CALL FsrAllocateSets(VkDevice d, const VkDescriptorSetAllocateInfo* ai, VkDescriptorSet* out) {
    const VkResult r = g_fsr.allocate_sets(d, ai, out);
    if (r != VK_SUCCESS) FsrFailed("vkAllocateDescriptorSets", r, std::to_string(ai->descriptorSetCount) + " sets");
    return r;
}
VKAPI_ATTR VkResult VKAPI_CALL FsrCreateSampler(VkDevice d, const VkSamplerCreateInfo* ci, const VkAllocationCallbacks* a,
                                                VkSampler* out) {
    const VkResult r = g_fsr.create_sampler(d, ci, a, out);
    if (r != VK_SUCCESS) FsrFailed("vkCreateSampler", r, "");
    return r;
}

[[maybe_unused]] VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL FsrGetDeviceProcAddr(VkDevice device, const char* name) {
    const PFN_vkVoidFunction real = g_fsr.get(device, name);
    if (!real) {
        if (g_fsr.missing.size() < 600) g_fsr.missing += std::string(g_fsr.missing.empty() ? "" : ", ") + name;
        return real;
    }
#define DC_FSR_WRAP(fn, member, wrapper)                                                                               \
    if (std::strcmp(name, #fn) == 0) {                                                                                 \
        g_fsr.member = reinterpret_cast<PFN_##fn>(real);                                                               \
        return reinterpret_cast<PFN_vkVoidFunction>(wrapper);                                                          \
    }
    DC_FSR_WRAP(vkCreateImage, create_image, FsrCreateImage)
    DC_FSR_WRAP(vkCreateBuffer, create_buffer, FsrCreateBuffer)
    DC_FSR_WRAP(vkAllocateMemory, allocate_memory, FsrAllocateMemory)
    DC_FSR_WRAP(vkBindImageMemory, bind_image, FsrBindImage)
    DC_FSR_WRAP(vkBindBufferMemory, bind_buffer, FsrBindBuffer)
    DC_FSR_WRAP(vkCreateImageView, create_view, FsrCreateView)
    DC_FSR_WRAP(vkCreateShaderModule, create_module, FsrCreateModule)
    DC_FSR_WRAP(vkCreateComputePipelines, create_pipelines, FsrCreatePipelines)
    DC_FSR_WRAP(vkCreatePipelineLayout, create_layout, FsrCreateLayout)
    DC_FSR_WRAP(vkCreateDescriptorSetLayout, create_set_layout, FsrCreateSetLayout)
    DC_FSR_WRAP(vkCreateDescriptorPool, create_pool, FsrCreatePool)
    DC_FSR_WRAP(vkAllocateDescriptorSets, allocate_sets, FsrAllocateSets)
    DC_FSR_WRAP(vkCreateSampler, create_sampler, FsrCreateSampler)
#undef DC_FSR_WRAP
    return real;
}

[[maybe_unused]] const char* PortableResultName(FfxVkPortableResult result) {
    switch (result) {
    case FFX_VK_PORTABLE_OK: return "ok";
    case FFX_VK_PORTABLE_ERROR_INVALID_POINTER: return "invalid pointer";
    case FFX_VK_PORTABLE_ERROR_INVALID_STRUCT_SIZE: return "invalid struct size";
    case FFX_VK_PORTABLE_ERROR_VULKAN: return "a Vulkan call failed (its own images)";
    case FFX_VK_PORTABLE_ERROR_INVALID_ARGUMENT: return "invalid argument";
    case FFX_VK_PORTABLE_ERROR_OUT_OF_MEMORY: return "out of memory";
    case FFX_VK_PORTABLE_ERROR_UNSUPPORTED: return "unsupported (the device's capabilities, or a format or memory type)";
    case FFX_VK_PORTABLE_ERROR_BACKEND: return "AMD's FSR backend failed (its pipelines or resources)";
    }
    return "unknown";
}

[[maybe_unused]] void PrintIssues(const char* what, u64 issues) {
    std::printf("Anti-aliasing: %s invalid:", what);
    for (u32 bit = 0; bit < 64; ++bit) {
        if (issues & (1ull << bit)) {
            std::printf(" %s", ffxVkPortableValidationIssueName(1ull << bit));
        }
    }
    std::puts("");
}

struct CaptureImage {
    vk::Image image;
    u32 width, height, bytes_per_pixel;
    const char* name;
    const char* format;
    vk::ImageAspectFlagBits aspect = vk::ImageAspectFlagBits::eColor;
};

void DumpDlssCapture(const Instance& instance, Scheduler& scheduler, vk::CommandBuffer cmdbuf,
                     const std::string& directory, int frame,
                     const std::vector<CaptureImage>& images) {
    const vk::MemoryBarrier2 before{
        .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
        .dstAccessMask = vk::AccessFlagBits2::eTransferRead,
    };
    cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &before});
    for (const auto& image : images) {
        const VkDeviceSize size = VkDeviceSize(image.width) * image.height * image.bytes_per_pixel;
        const VkBufferCreateInfo buffer_ci{
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = size,
            .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        };
        const VmaAllocationCreateInfo alloc_ci{
            .flags = VMA_ALLOCATION_CREATE_MAPPED_BIT |
                     VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT,
            .usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
        };
        VkBuffer buffer{};
        VmaAllocation allocation{};
        VmaAllocationInfo info{};
        if (vmaCreateBuffer(instance.GetAllocator(), &buffer_ci, &alloc_ci, &buffer, &allocation,
                            &info) != VK_SUCCESS) {
            std::printf("DLSS capture: no host memory for %s\n", image.name);
            continue;
        }
        const vk::BufferImageCopy region{
            .imageSubresource = {image.aspect, 0, 0, 1},
            .imageExtent = {image.width, image.height, 1},
        };
        cmdbuf.copyImageToBuffer(image.image, vk::ImageLayout::eGeneral, buffer, region);
        char path[1024];
        std::snprintf(path, sizeof(path), "%s/f%02d_%s_%ux%u_%s.raw", directory.c_str(), frame,
                      image.name, image.width, image.height, image.format);
        scheduler.DeferPriorityOperation(
            [allocator = instance.GetAllocator(), buffer, allocation, info, size,
             file = std::string{path}] {
                vmaInvalidateAllocation(allocator, allocation, 0, VK_WHOLE_SIZE);
                if (FILE* f = std::fopen(file.c_str(), "wb")) {
                    std::fwrite(info.pMappedData, 1, size, f);
                    std::fclose(f);
                }
                vmaDestroyBuffer(allocator, buffer, allocation);
            });
    }
    const vk::MemoryBarrier2 after{
        .srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
        .srcAccessMask = vk::AccessFlagBits2::eNone,
        .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .dstAccessMask = vk::AccessFlagBits2::eNone,
    };
    cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &after});
}

int DlssCaptureFrame(bool dlss, const char* user_dir, std::string& directory) {
    static int remaining = 0;
    static int frame = 0;
    static int poll = 0;
    if (!dlss || !user_dir || !*user_dir) {
        return -1;
    }
    if (remaining == 0 && ++poll % 120 == 0) {
        const std::string trigger = std::string{user_dir} + "/dlss_capture.trigger";
        std::ifstream request(trigger);
        if (request) {
            std::getline(request, directory);
            request.close();
            std::remove(trigger.c_str());
            if (!directory.empty()) {
                std::error_code ec;
                std::filesystem::create_directories(directory, ec);
                remaining = 8;
                frame = 0;
                std::ofstream manifest(std::filesystem::path(directory) / "capture.txt");
                manifest << "Driveclub DLSS input capture\n"
                         << "8 consecutive game frames; lossless raw GPU inputs.\n"
                         << "color: B10G11R11_UFLOAT_PACK32 (4 bytes/pixel)\n"
                         << "depth: D32_SFLOAT depth aspect (4 bytes/pixel)\n"
                         << "motion: R16G16_SFLOAT, pixels, previous minus current (4 bytes/pixel)\n"
                         << "object: first frame only, RGBA16_SFLOAT; rg=object motion in pixels, "
                            "b=valid, a=depth (8 bytes/pixel)\n"
                         << "Inputs are captured before DLSS evaluation.\n";
                std::printf("DLSS capture: armed for 8 frames -> %s\n", directory.c_str());
            }
        }
    }
    if (remaining == 0) {
        return -1;
    }
    --remaining;
    return frame++;
}

} // namespace

#ifdef __ANDROID__
class DriveGsr2 {
public:
    DriveGsr2(const Instance& instance, u32 w, u32 h, u32 ow, u32 oh)
        : render_size{w, h}, output_size{ow, oh} {
        const auto device = instance.GetDevice();
        const auto physical_device = instance.GetPhysicalDevice();
        const auto check = []<typename T>(vk::ResultValue<T> result) {
            if (result.result != vk::Result::eSuccess)
                throw std::runtime_error(vk::to_string(result.result));
            return std::move(result.value);
        };
        constexpr auto rgba = vk::Format::eR16G16B16A16Sfloat;
        constexpr auto packed = vk::Format::eR32Uint;
        constexpr auto image_features =
            vk::FormatFeatureFlagBits::eStorageImage | vk::FormatFeatureFlagBits::eSampledImage;
        if ((physical_device.getFormatProperties(rgba).optimalTilingFeatures &
             (image_features | vk::FormatFeatureFlagBits::eSampledImageFilterLinear)) !=
                (image_features | vk::FormatFeatureFlagBits::eSampledImageFilterLinear) ||
            (physical_device.getFormatProperties(packed).optimalTilingFeatures & image_features) !=
                image_features) {
            throw std::runtime_error("GSR 2 requires filterable RGBA16F and R32UI storage images");
        }
        const auto make = [&](Image& image, vk::Format format, const std::array<u32, 2>& size) {
            image.storage = VideoCore::UniqueImage(device, instance.GetAllocator());
            image.storage.Create({
                .imageType = vk::ImageType::e2D, .format = format,
                .extent = {size[0], size[1], 1}, .mipLevels = 1, .arrayLayers = 1,
                .samples = vk::SampleCountFlagBits::e1, .tiling = vk::ImageTiling::eOptimal,
                .usage = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eStorage,
                .initialLayout = vk::ImageLayout::eUndefined,
            });
            image.view = check(device.createImageViewUnique({
                .image = vk::Image(image.storage), .viewType = vk::ImageViewType::e2D,
                .format = format, .subresourceRange = Range,
            }));
        };
        make(converted_motion, rgba, render_size);
        make(converted_color, packed, render_size);
        for (auto& image : history) make(image, rgba, output_size);

        const auto sampler = [&](vk::Filter filter) {
            return check(device.createSamplerUnique({
                .magFilter = filter, .minFilter = filter,
                .mipmapMode = vk::SamplerMipmapMode::eNearest,
                .addressModeU = vk::SamplerAddressMode::eClampToEdge,
                .addressModeV = vk::SamplerAddressMode::eClampToEdge,
                .addressModeW = vk::SamplerAddressMode::eClampToEdge,
            }));
        };
        nearest = sampler(vk::Filter::eNearest);
        linear = sampler(vk::Filter::eLinear);

        std::array<vk::DescriptorSetLayoutBinding, Types.size()> bindings{};
        for (u32 i = 0; i < bindings.size(); ++i) {
            bindings[i] = {i + 1, Types[i], 1, vk::ShaderStageFlagBits::eCompute};
        }
        descriptors = check(device.createDescriptorSetLayoutUnique({
            .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
            .bindingCount = static_cast<u32>(bindings.size()), .pBindings = bindings.data(),
        }));
        const vk::PushConstantRange range{vk::ShaderStageFlagBits::eCompute, 0, sizeof(Parameters)};
        layout = check(device.createPipelineLayoutUnique({
            .setLayoutCount = 1, .pSetLayouts = &*descriptors,
            .pushConstantRangeCount = 1, .pPushConstantRanges = &range,
        }));
        const auto compute = [&](std::span<const u32> code) {
            const auto module = check(device.createShaderModuleUnique({
                .codeSize = code.size_bytes(), .pCode = code.data(),
            }));
            return check(device.createComputePipelineUnique({}, {
                .stage = {.stage = vk::ShaderStageFlagBits::eCompute, .module = *module, .pName = "main"},
                .layout = *layout,
            }));
        };
        convert = compute(DC_GSR2_CONVERT_COMP);
        upscale = compute(DC_GSR2_UPSCALE_COMP);
    }

    void Record(vk::CommandBuffer command, vk::ImageView color, vk::ImageView reference, vk::ImageView depth,
                vk::ImageView motion, vk::ImageView result, std::array<float, 2> jitter,
                float horizontal_fov, bool reset, bool game_motion) {
        using Access = vk::AccessFlagBits2;
        const bool reset_history = reset || !initialized || previous_game_motion != game_motion;
        if (reset_history && reset_reports++ < 12) {
            std::printf("GPU_GSR2 history reset=%s motion=%s jitter=(%.4f,%.4f)\n",
                        !initialized ? "initial" : previous_game_motion != game_motion ? "motion-source" : "scene-gap",
                        game_motion ? "game-temporal" : "camera", jitter[0], jitter[1]);
        }
        const auto previous = initialized ? vk::ImageLayout::eGeneral : vk::ImageLayout::eUndefined;
        const vk::AccessFlags2 prior = initialized ? Access::eShaderRead | Access::eShaderWrite
                                                   : vk::AccessFlags2{};
        const u32 next = latest ^ 1u;
        const std::array before{
            Dependency(converted_motion.storage, previous, prior, Access::eShaderWrite),
            Dependency(converted_color.storage, previous, prior, Access::eShaderWrite),
            Dependency(history[latest].storage, previous, prior, Access::eShaderRead),
            Dependency(history[next].storage, previous, prior, Access::eShaderWrite),
        };
        command.pipelineBarrier2({.imageMemoryBarrierCount = static_cast<u32>(before.size()),
                                  .pImageMemoryBarriers = before.data()});
        const Parameters params{
            render_size, output_size, {1.0f / render_size[0], 1.0f / render_size[1]},
            {1.0f / output_size[0], 1.0f / output_size[1]}, jitter, 1.0f,
            horizontal_fov, reset_history ? 1u : 0u, reference != color ? 1u : 0u,
        };
        const auto dispatch = [&](vk::Pipeline pipeline, std::span<const vk::DescriptorImageInfo> images,
                                  const std::array<u32, 2>& size) {
            std::array<vk::WriteDescriptorSet, Types.size()> writes{};
            for (u32 i = 0; i < images.size(); ++i) {
                writes[i] = {.dstBinding = i + 1, .descriptorCount = 1,
                             .descriptorType = Types[i], .pImageInfo = &images[i]};
            }
            command.bindPipeline(vk::PipelineBindPoint::eCompute, pipeline);
            command.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *layout, 0,
                                         static_cast<u32>(images.size()), writes.data());
            command.pushConstants(*layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(params), &params);
            command.dispatch((size[0] + 7) / 8, (size[1] + 7) / 8, 1);
        };
        const auto image = [](vk::ImageView view, vk::Sampler sampler = {}) {
            return vk::DescriptorImageInfo{sampler, view, vk::ImageLayout::eGeneral};
        };
        const std::array convert_images{image(color, *nearest), image(depth, *nearest),
            image(motion, *nearest), image(*converted_motion.view), image(*converted_color.view),
            image(reference, *nearest)};
        dispatch(*convert, convert_images, render_size);
        const std::array converted{
            Dependency(converted_motion.storage, vk::ImageLayout::eGeneral, Access::eShaderWrite, Access::eShaderRead),
            Dependency(converted_color.storage, vk::ImageLayout::eGeneral, Access::eShaderWrite, Access::eShaderRead),
        };
        command.pipelineBarrier2({.imageMemoryBarrierCount = static_cast<u32>(converted.size()),
                                  .pImageMemoryBarriers = converted.data()});
        const std::array upscale_images{image(*history[latest].view, *linear),
            image(*converted_motion.view, *nearest), image(*converted_color.view, *nearest),
            image(result), image(*history[next].view)};
        dispatch(*upscale, upscale_images, output_size);
        initialized = true;
        previous_game_motion = game_motion;
        latest = next;
    }

private:
    static constexpr vk::ImageSubresourceRange Range{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
    static constexpr std::array Types{
        vk::DescriptorType::eCombinedImageSampler, vk::DescriptorType::eCombinedImageSampler,
        vk::DescriptorType::eCombinedImageSampler, vk::DescriptorType::eStorageImage,
        vk::DescriptorType::eStorageImage, vk::DescriptorType::eCombinedImageSampler,
    };
    struct Parameters {
        std::array<u32, 2> render, output;
        std::array<float, 2> render_inverse, output_inverse, jitter;
        float pre_exposure, horizontal_fov;
        u32 reset, has_reference;
    };
    static_assert(offsetof(Parameters, reset) == 48 && sizeof(Parameters) == 56);
    struct Image {
        VideoCore::UniqueImage storage;
        vk::UniqueImageView view;
    };
    static vk::ImageMemoryBarrier2 Dependency(vk::Image image, vk::ImageLayout old_layout,
            vk::AccessFlags2 source, vk::AccessFlags2 destination) {
        constexpr auto compute = vk::PipelineStageFlagBits2::eComputeShader;
        return {.srcStageMask = compute, .srcAccessMask = source,
                .dstStageMask = compute, .dstAccessMask = destination,
                .oldLayout = old_layout, .newLayout = vk::ImageLayout::eGeneral,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = image, .subresourceRange = Range};
    }

    std::array<u32, 2> render_size, output_size;
    Image converted_motion, converted_color;
    std::array<Image, 2> history;
    vk::UniqueSampler nearest, linear;
    vk::UniqueDescriptorSetLayout descriptors;
    vk::UniquePipelineLayout layout;
    vk::UniquePipeline convert, upscale;
    bool initialized = false, previous_game_motion = false;
    u32 latest = 0, reset_reports = 0;
};
#endif

DriveAA::DriveAA(const Instance& instance_, Scheduler& scheduler_,
                 VideoCore::TextureCache& texture_cache_, Runtime& runtime_, DriveMotion& motion_,
                 CameraMotion& camera_motion_)
    : instance{instance_}, scheduler{scheduler_}, texture_cache{texture_cache_},
      runtime{runtime_}, motion{motion_}, camera_motion{camera_motion_},
      neural{std::make_unique<NeuralRendering>(instance_, scheduler_)} {}

DriveAA::~DriveAA() {
    if (context) {
        ffxVkPortableUpscaleContextDestroy(context);
    }
}

bool DriveAA::Active() const {
    return !failed && BbSettings::Get().aa_mode != BbSettings::AaOff;
}

// The render size is the output size over the scale (src/probe.c sets it at start).
bool DriveAA::Upscaling() const {
    return Active() && BbSettings::Get().aa_scale != BbSettings::AaScaleNative;
}

// The scale measured on the last run (render to output), else the chosen one.
float DriveAA::MipBias() const {
    if (!Upscaling()) {
        return 0.0f;
    }
    return -std::log2(scale > 1.0f ? scale : BbSettings::AaScaleFactor(BbSettings::Get().aa_scale));
}

void DriveAA::NextFrame() {
    neural->BeginFrame();
    const int mode = BbSettings::Get().aa_mode;
    const bool mode_changed = mode != applied_mode;
    if (mode_changed) {
        applied_mode = mode;
        reset = true;
        failed = false;
        BbSettings::Get().aa_failed = false;
        jitter_index = 0;
    }
    // Called for every draw into the display buffer: "running" means it ran lately.
    BbSettings::Get().aa_running =
        std::chrono::steady_clock::now() - last_run < std::chrono::milliseconds(300);
    // The upscaled picture stands in for the game's during the one draw that scales it to the
    // output (OnComposite runs after this, for that draw).
    redirect_valid = false;
    if (!Active()) {
        jitter = {};
        return;
    }
    // Driveclub: once per scene, not per display draw (multiple draws a frame would step the
    // Halton sequence multiple times and leave x in one half of the pixel).
    if (!mode_changed) {
        if (!jitter_due) {
            return;
        }
        jitter_due = false;
    }
    // 8 phases per 1:1 (16 for the native anti-aliasing), more as the scale grows.
    const float factor = Upscaling() && scale > 1.0f ? scale : 1.0f;
    const u32 phases = factor > 1.0f ? u32(std::ceil(8.0f * factor * factor)) : 16u;
    jitter_index = jitter_index % phases + 1;
    jitter = {Halton(jitter_index, 2) - 0.5f, Halton(jitter_index, 3) - 0.5f};
    // The game's lighting and shadows rebuild positions from depth with the unshifted camera (it
    // does not jitter its own), so a shift of the geometry moves every lookup by as much: shadows
    // and the road mirage flickered when upscaling, where a render pixel covers several output
    // pixels. A shift of half an output pixel (render / output of a render pixel) errs no more than
    // at the render size, and still reaches the output pixels' centres. BB_AA_JITTER=<scale>: this
    // scale instead (0: none).
    static const float forced_scale = [] {
        const char* env = std::getenv("BB_AA_JITTER");
        if (!env || !*env) {
            env = std::getenv("BB_DC_UPSCALE_JITTER");
        }
        return env && *env ? float(std::atof(env)) : -1.0f;
    }();
    // Scaled GSR 2 uses the same scene sampling grid as FSR 3.1. The native
    // AA mode still consumes the already filtered color at the original size.
#ifdef __ANDROID__
    const bool native_gsr2 = mode == BbSettings::AaGsr2 && !Upscaling();
    const float default_jitter = native_gsr2 ? 0.0f : 1.0f / factor;
#else
    const float default_jitter = 1.0f / factor;
#endif
    const float jitter_scale = forced_scale >= 0.0f ? forced_scale : default_jitter;
    jitter = {jitter[0] * jitter_scale, jitter[1] * jitter_scale};
}

vk::ImageView DriveAA::View(const VideoCore::Image& image, vk::Format format,
                            vk::ImageAspectFlags aspect) {
    const vk::Image handle = image.GetImage();
    CachedView* oldest = &views[0];
    for (auto& entry : views) {
        if (entry.view && entry.image == handle && entry.uid == image.image_uid &&
            entry.format == format && entry.aspect == aspect) {
            entry.last_use = ++view_uses;
            return entry.view;
        }
        if (entry.last_use < oldest->last_use) {
            oldest = &entry;
        }
    }
    const auto device = instance.GetDevice();
    if (oldest->view) {
        scheduler.DeferOperation([device, view = oldest->view] { device.destroyImageView(view); });
    }
    *oldest = {
        .image = handle,
        .uid = image.image_uid,
        .format = format,
        .aspect = aspect,
        .view = Check(device.createImageView({
            .image = handle,
            .viewType = vk::ImageViewType::e2D,
            .format = format,
            .subresourceRange = {aspect, 0, 1, 0, 1},
        })),
        .last_use = ++view_uses,
    };
    return oldest->view;
}

void DriveAA::Redirect(const vk::ComponentMapping& mapping, vk::ImageView& view,
                       vk::ImageLayout& layout) {
    layout = vk::ImageLayout::eGeneral;
    if (mapping == vk::ComponentMapping{}) {
        view = *result_view;
        return;
    }
    for (const auto& [key, cached] : swizzled_views) {
        if (cached && key == mapping) {
            view = *cached;
            return;
        }
    }
    // Few swizzles read it (the game's passes agree on one); the oldest slot is reused.
    static u32 next = 0;
    auto& slot = swizzled_views[next++ % swizzled_views.size()];
    if (slot.second) {
        scheduler.DeferOperation([old = std::make_shared<vk::UniqueImageView>(std::move(slot.second))] {});
    }
    slot.first = mapping;
    slot.second = Check(instance.GetDevice().createImageViewUnique({
        .image = vk::Image(result_image),
        .viewType = vk::ImageViewType::e2D,
        .format = vk::Format::eR16G16B16A16Sfloat,
        .components = mapping,
        .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
    }));
    view = *slot.second;
}

void DriveAA::CreatePipeline() {
    if (copy_pipeline) {
        return;
    }
    const auto device = instance.GetDevice();
    const std::array<vk::DescriptorSetLayoutBinding, 2> bindings = {{
        {.binding = 0,
         .descriptorType = vk::DescriptorType::eStorageImage,
         .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
        {.binding = 1,
         .descriptorType = vk::DescriptorType::eStorageImage,
         .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
    }};
    copy_desc_layout = Check(device.createDescriptorSetLayoutUnique({
        .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
        .bindingCount = static_cast<u32>(bindings.size()),
        .pBindings = bindings.data(),
    }));
    const vk::PushConstantRange range{.stageFlags = vk::ShaderStageFlagBits::eCompute,
                                      .offset = 0,
                                      .size = 2 * sizeof(float)};
    copy_pipeline_layout = Check(device.createPipelineLayoutUnique({
        .setLayoutCount = 1,
        .pSetLayouts = &*copy_desc_layout,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &range,
    }));
    // Both take two storage images and up to two floats: the copy its size, the sharpening its
    // strength.
    const auto compute = [&](const auto& code) {
        const auto module = CompileSPV(code, device);
        auto pipeline = Check(device.createComputePipelineUnique(
            {}, vk::ComputePipelineCreateInfo{
                    .stage = {.stage = vk::ShaderStageFlagBits::eCompute,
                              .module = module,
                              .pName = "main"},
                    .layout = *copy_pipeline_layout,
                }));
        device.destroyShaderModule(module);
        return pipeline;
    };
    copy_pipeline = compute(DRIVE_AA_COPY_COMP);

    const std::array<vk::DescriptorSetLayoutBinding, 4> sharpen_bindings = {{
        {.binding = 0,
         .descriptorType = vk::DescriptorType::eStorageImage,
         .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
        {.binding = 1,
         .descriptorType = vk::DescriptorType::eStorageImage,
         .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
        {.binding = 2,
         .descriptorType = vk::DescriptorType::eSampledImage,
         .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
        {.binding = 3,
         .descriptorType = vk::DescriptorType::eSampledImage,
         .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
    }};
    sharpen_desc_layout = Check(device.createDescriptorSetLayoutUnique({
        .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
        .bindingCount = static_cast<u32>(sharpen_bindings.size()),
        .pBindings = sharpen_bindings.data(),
    }));
    const vk::PushConstantRange sharpen_range{.stageFlags = vk::ShaderStageFlagBits::eCompute,
                                              .offset = 0,
                                              .size = 4 * sizeof(float)};
    sharpen_pipeline_layout = Check(device.createPipelineLayoutUnique({
        .setLayoutCount = 1,
        .pSetLayouts = &*sharpen_desc_layout,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &sharpen_range,
    }));
    const auto sharpen_module = CompileSPV(DRIVE_AA_SHARPEN_COMP, device);
    sharpen_pipeline = Check(device.createComputePipelineUnique(
        {}, vk::ComputePipelineCreateInfo{
                .stage = {.stage = vk::ShaderStageFlagBits::eCompute,
                          .module = sharpen_module,
                          .pName = "main"},
                .layout = *sharpen_pipeline_layout,
            }));
    device.destroyShaderModule(sharpen_module);

    const std::array<vk::DescriptorSetLayoutBinding, 6> dc_bindings = {{
        {.binding = 0,
         .descriptorType = vk::DescriptorType::eStorageBuffer,
         .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
        {.binding = 1,
         .descriptorType = vk::DescriptorType::eStorageBuffer,
         .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
        {.binding = 2,
         .descriptorType = vk::DescriptorType::eStorageBuffer,
         .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
        {.binding = 3,
         .descriptorType = vk::DescriptorType::eSampledImage,
         .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
        {.binding = 4,
         .descriptorType = vk::DescriptorType::eSampledImage,
         .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
        {.binding = 5,
         .descriptorType = vk::DescriptorType::eStorageImage,
         .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
    }};
    dc_motion_desc_layout = Check(device.createDescriptorSetLayoutUnique({
        .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
        .bindingCount = static_cast<u32>(dc_bindings.size()),
        .pBindings = dc_bindings.data(),
    }));
    const vk::PushConstantRange dc_range{.stageFlags = vk::ShaderStageFlagBits::eCompute,
                                         .offset = 0,
                                         .size = 8 * sizeof(u32)};
    dc_motion_pipeline_layout = Check(device.createPipelineLayoutUnique({
        .setLayoutCount = 1,
        .pSetLayouts = &*dc_motion_desc_layout,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &dc_range,
    }));
    const auto dc_module = CompileSPV(DC_MOTION_COMP, device);
    dc_motion_pipeline = Check(device.createComputePipelineUnique(
        {}, vk::ComputePipelineCreateInfo{
                .stage = {.stage = vk::ShaderStageFlagBits::eCompute,
                          .module = dc_module,
                          .pName = "main"},
                .layout = *dc_motion_pipeline_layout,
            }));
    device.destroyShaderModule(dc_module);

}

bool DriveAA::EnsureResources(u32 w, u32 h, u32 ow, u32 oh, bool dlss) {
#ifdef __ANDROID__
    const bool use_gsr2 = !dlss && BbSettings::Get().aa_mode == BbSettings::AaGsr2;
    const bool gsr_matches = bool(gsr2) == use_gsr2;
#else
    constexpr bool use_gsr2 = false, gsr_matches = true;
#endif
    const bool use_fsr31 = !dlss && !use_gsr2;
    if (ready && w == width && h == height && ow == out_width && oh == out_height &&
        gsr_matches && (context != nullptr) == use_fsr31) {
        return true;
    }
    scheduler.Finish();
    ready = false;
    for (auto& slot : swizzled_views) {
        slot.second.reset();
    }
    if (context) {
        ffxVkPortableUpscaleContextDestroy(context);
        context = nullptr;
    }
    width = w;
    height = h;
    out_width = ow;
    out_height = oh;
#ifdef __ANDROID__
    gsr2.reset();
    if (use_gsr2) {
        try {
            gsr2 = std::make_unique<DriveGsr2>(instance, w, h, ow, oh);
        } catch (const std::exception& error) {
            std::printf("GPU_GSR2 initialization failed: %s\n", error.what());
            return false;
        }
    }
#endif
    if (use_fsr31) {
        FfxVkPortableDeviceInfo device_info{};
        device_info.structSize = sizeof(device_info);
        device_info.instance = instance.GetInstance();
        device_info.physicalDevice = instance.GetPhysicalDevice();
        device_info.device = instance.GetDevice();
        g_fsr = {};
        g_fsr.get = VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDeviceProcAddr;
        device_info.getDeviceProcAddr = FsrGetDeviceProcAddr;
        device_info.queue = instance.GetGraphicsQueue();
        device_info.queueFamilyIndex = instance.GetGraphicsQueueFamilyIndex();
        device_info.shaderFloat16Enabled = instance.IsShaderFloat16Enabled();
        device_info.subgroupSizeControlEnabled = instance.IsSubgroupSizeControlEnabled();
        device_info.synchronization2Enabled = VK_TRUE;
        device_info.shaderStorageImageWriteWithoutFormatEnabled =
            instance.IsStorageImageWriteWithoutFormatEnabled();
        FfxVkPortableUpscaleCreateInfo create_info{};
        create_info.structSize = sizeof(create_info);
        // The game renders reversed Z with an infinite far plane.
        create_info.flags = FFX_VK_PORTABLE_CONTEXT_HDR_COLOR_INPUT |
                            FFX_VK_PORTABLE_CONTEXT_AUTO_EXPOSURE |
                            FFX_VK_PORTABLE_CONTEXT_DEPTH_INVERTED |
                            FFX_VK_PORTABLE_CONTEXT_DEPTH_INFINITE;
        create_info.maxRenderSize = {w, h};
        create_info.maxOutputSize = {ow, oh};
        if (const u64 issues = ffxVkPortableValidateUpscaleCreateInfo(&create_info)) {
            PrintIssues("create info", issues);
            return false;
        }
        const FfxVkPortableResult created = ffxVkPortableUpscaleContextCreate(&device_info, &create_info, &context);
        if (created != FFX_VK_PORTABLE_OK) {
            std::printf("Anti-aliasing: FSR 3 context creation failed: %s (%d), %ux%u to %ux%u\n",
                        PortableResultName(created), int(created), w, h, ow, oh);
            // What FSR checks the device for, and how far it got.
            FfxVkPortableDeviceCapabilities caps{};
            caps.structSize = sizeof(caps);
            if (ffxVkPortableQueryDeviceCapabilities(instance.GetPhysicalDevice(), &caps) == FFX_VK_PORTABLE_OK) {
                std::printf("Anti-aliasing: FSR 3 device check: prerequisites %d (compute queue %d, subgroup operations %d, "
                            "storage formats %d), subgroup size %u (%u to %u, size control %d), float16 %d; device "
                            "float16 %d, size control %d, storage writes without format %d\n",
                            caps.fsr3ComputePrerequisites, caps.hasComputeQueue, caps.subgroupOperations,
                            caps.requiredFsr3StorageFormats, caps.subgroupSize, caps.minSubgroupSize,
                            caps.maxSubgroupSize, caps.subgroupSizeControl, caps.shaderFloat16,
                            int(device_info.shaderFloat16Enabled), int(device_info.subgroupSizeControlEnabled),
                            int(device_info.shaderStorageImageWriteWithoutFormatEnabled));
            }
            std::printf("Anti-aliasing: FSR 3 created %u images, %u buffers, %u shader modules, %u pipelines before it "
                        "stopped; %u Vulkan calls failed%s%s\n",
                        g_fsr.images, g_fsr.buffers, g_fsr.modules, g_fsr.pipelines, g_fsr.failures,
                        g_fsr.missing.empty() ? "" : "; not offered by the driver (FSR falls back to others): ", g_fsr.missing.c_str());
            context = nullptr;
            return false;
        }
    }
    const char* temporal_name = use_gsr2 ? "GSR 2" : "FSR 3.1";
    const auto device = instance.GetDevice();
    const auto allocator = instance.GetAllocator();
    const auto make = [&](VideoCore::UniqueImage& image, vk::UniqueImageView& view,
                          vk::Format format, vk::ImageUsageFlags usage, u32 iw, u32 ih) {
        view.reset();
        image = VideoCore::UniqueImage(device, allocator);
        image.Create(vk::ImageCreateInfo{
            .imageType = vk::ImageType::e2D,
            .format = format,
            .extent = {iw, ih, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = vk::SampleCountFlagBits::e1,
            .tiling = vk::ImageTiling::eOptimal,
            .usage = usage,
            .initialLayout = vk::ImageLayout::eUndefined,
        });
        view = Check(device.createImageViewUnique({
            .image = vk::Image(image),
            .viewType = vk::ImageViewType::e2D,
            .format = format,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        }));
    };
    make(motion_image, motion_view, vk::Format::eR16G16Sfloat,
         vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled, w, h);
    make(result_image, result_view, vk::Format::eR16G16B16A16Sfloat,
         vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled |
             vk::ImageUsageFlagBits::eTransferSrc,
         ow, oh);
    if (dlss) {
        make(raw_image, raw_view, vk::Format::eR16G16B16A16Sfloat,
             vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled, ow, oh);
    }
    CreatePipeline();
    ready = true;
    reset = true;
    if (ow == w && oh == h) {
        std::printf("Anti-aliasing: %s %ux%u", dlss ? "DLAA" : temporal_name, w, h);
    } else {
        std::printf("Upscaling: %s %ux%u to %ux%u", dlss ? "DLSS" : temporal_name, w, h, ow, oh);
    }
    std::puts("");
    return true;
}

bool DriveAA::OnTaa(VideoCore::ImageId color_id, VideoCore::ImageId depth_id,
                   VideoCore::ImageId output_id, VideoCore::ImageId gbuffer_id,
                   const DcInputs* dc_inputs, bool base_color_bound, bool copy_only) {
    static int reported = 0;
#ifdef __ANDROID__
    const bool use_gsr2 = BbSettings::Get().aa_mode == BbSettings::AaGsr2;
#else
    constexpr bool use_gsr2 = false;
#endif
    const auto skip = [&](const char* why) {
        if (!copy_only) {
            reset = true;
            if (reported++ < 6) {
                std::printf("Anti-aliasing: skipped, %s\n", why);
            }
        }
        return false;
    };
    const auto begin_temporal = [&] {
#ifdef __ANDROID__
        if (use_gsr2 && late_pending) reset = true;
#endif
        late_pending = false;
        redirect_valid = false;
        jitter_due = true;
    };
    if (!copy_only) {
        begin_temporal();
    }
    if (!Active() || !color_id || !depth_id || !output_id) {
        return skip("no image");
    }
    if (!dc_inputs && !motion.Ready()) {
        return skip("the game camera is not known yet");
    }
    auto& color = texture_cache.GetImage(color_id);
    auto& depth = texture_cache.GetImage(depth_id);
    auto& output = texture_cache.GetImage(output_id);
    const u32 w = color.info.size.width, h = color.info.size.height;
    if (depth.info.size.width != w || depth.info.size.height != h || output.info.size.width != w ||
        output.info.size.height != h || !(output.usage_flags & vk::ImageUsageFlagBits::eStorage)) {
        if (!copy_only) {
            std::printf("Anti-aliasing: sizes color %ux%u depth %ux%u output %ux%u storage %d\n",
                        w, h, depth.info.size.width, depth.info.size.height, output.info.size.width,
                        output.info.size.height,
                        int(bool(output.usage_flags & vk::ImageUsageFlagBits::eStorage)));
        }
        return skip("image sizes or usage differ");
    }
    const u32 display_w = BbFrame::output_w.load(std::memory_order_relaxed);
    const u32 display_h = BbFrame::output_h.load(std::memory_order_relaxed);
    const bool forward = Upscaling() && display_w > w && display_h > h;
    // The game binds a 2D base view. Mips and layers outside that view are irrelevant.
    const auto& src = color.backing->image.image_ci;
    const auto& dst = output.backing->image.image_ci;
    const auto supports_hdr_copy = [w, h](const vk::ImageCreateInfo& image) {
        return image.imageType == vk::ImageType::e2D &&
               image.format == vk::Format::eB10G11R11UfloatPack32 &&
               image.samples == vk::SampleCountFlagBits::e1 &&
               image.extent.width >= w && image.extent.height >= h;
    };
    const bool copy_color = forward && base_color_bound && w && h &&
                            color.GetImage() != output.GetImage() &&
                            color.aspect_mask == vk::ImageAspectFlagBits::eColor &&
                            output.aspect_mask == vk::ImageAspectFlagBits::eColor &&
                            supports_hdr_copy(src) && supports_hdr_copy(dst) &&
                            (src.usage & vk::ImageUsageFlagBits::eTransferSrc) &&
                            (dst.usage & vk::ImageUsageFlagBits::eTransferDst);
    // Omitting the guest dispatch still requires a whole-image replacement.
    if (copy_only && (!copy_color || !dc_inputs || src.mipLevels != 1 || dst.mipLevels != 1 ||
                      src.arrayLayers != 1 || dst.arrayLayers != 1 ||
                      src.extent != vk::Extent3D{w, h, 1} || dst.extent != src.extent)) {
        return false;
    }
    if (copy_only) {
        begin_temporal();
    }
    if (dc_inputs) {
        has_dc_inputs = true;
        current_dc_inputs = *dc_inputs;
        current_gbuffer_id = gbuffer_id;
    } else {
        has_dc_inputs = false;
        current_dc_inputs = {};
        current_gbuffer_id = {};
    }
    if (!forward) {
        // At the render size: the reconstructed picture replaces the pass's result.
        Reconstruct(use_gsr2 ? output_id : color_id, depth_id, output_id, jitter, false);
        return false;
    }
    if (copy_color) {
        // The following effects feed 0x9eff1777 with the jittered pre-TAA color.
        constexpr VideoCore::SubresourceRange base_color{};
        scheduler.EndRendering();
        runtime.Transit(&color, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eCopy,
                        vk::AccessFlagBits2::eTransferRead, base_color);
        runtime.Transit(&output, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eCopy,
                        vk::AccessFlagBits2::eTransferWrite, base_color);
        runtime.FlushImageBarriers();
        scheduler.Record([source = color.GetImage(), destination = output.GetImage(), w, h](
                             vk::CommandBuffer cmdbuf) {
            const vk::ImageCopy region{
                .srcSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
                .dstSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
                .extent = {w, h, 1},
            };
            cmdbuf.copyImage(source, vk::ImageLayout::eGeneral, destination,
                             vk::ImageLayout::eGeneral, region);
        });
    }
    late_pending = true;
#ifdef __ANDROID__
    if (use_gsr2 && late_color_forwarded != copy_color) {
        reset = true;
    }
    if (use_gsr2 && !copy_color) {
        static int reported_fallback = 0;
        if (reported_fallback < 4) {
            ++reported_fallback;
            std::printf("GPU_GSR2 color forwarding unavailable: using guest TAA; base_views=%d "
                        "src=%d/%ux%u/%u mips/%u layers dst=%d/%ux%u/%u mips/%u layers\n",
                        int(base_color_bound), int(src.format), src.extent.width, src.extent.height,
                        src.mipLevels, src.arrayLayers, int(dst.format), dst.extent.width,
                        dst.extent.height, dst.mipLevels, dst.arrayLayers);
        }
    }
    late_color_forwarded = copy_color;
    late_temporal_color = base_color_bound ? output_id : VideoCore::ImageId{};
    late_temporal_uid = output.image_uid;
#endif
    late_depth = depth_id;
    late_jitter = jitter;  // the jitter the scene was drawn with (NextFrame moves on before the composite)
    late_width = w;
    late_height = h;
    late_has_dc_inputs = has_dc_inputs;
    late_dc_inputs = current_dc_inputs;
    late_gbuffer_id = current_gbuffer_id;
    return true;
}

bool DriveAA::WantsComposite(const VideoCore::Image& image, [[maybe_unused]] u64 shader_hash) const {
#ifdef __ANDROID__
    // The port's capture identifies the actual scene-to-display composite.
    // Other display draws can sample an HDR image of the same size.
    if (BbSettings::Get().aa_mode == BbSettings::AaGsr2 && shader_hash != 0xcf007151) return false;
#endif
    return late_pending && image.info.size.width == late_width &&
           image.info.size.height == late_height &&
           image.info.pixel_format == vk::Format::eB10G11R11UfloatPack32;
}

void DriveAA::OnComposite(VideoCore::ImageId color_id) {
    late_pending = false;
    has_dc_inputs = late_has_dc_inputs;
    current_dc_inputs = late_dc_inputs;
    current_gbuffer_id = late_gbuffer_id;
    static int reported = 0;
    if (reported++ < 2) {
        const auto& color = texture_cache.GetImage(color_id);
        std::printf("Upscaling: the game's picture %#llx (%ux%u) upscaled where it is scaled to the output\n",
                    static_cast<unsigned long long>(color.info.guest_address), color.info.size.width,
                    color.info.size.height);
    }
    Reconstruct(color_id, late_depth, {}, late_jitter, true);
}

void DriveAA::Reconstruct(VideoCore::ImageId color_id, VideoCore::ImageId depth_id,
                          VideoCore::ImageId output_id, std::array<float, 2> frame_jitter,
                          bool upscale) {
    // The draw attached this frame's object vectors before the display composite. Preserve
    // them through capture and temporal evaluation, then advance history for the next scene.
    struct AdvanceObjectMotionFrame {
        CameraMotion& camera_motion;
        ~AdvanceObjectMotionFrame() {
            camera_motion.AdvanceObjectMotionFrame();
        }
    } advance_object_motion_frame{camera_motion};

    auto& color = texture_cache.GetImage(color_id);
    auto& depth = texture_cache.GetImage(depth_id);
    const u32 w = color.info.size.width, h = color.info.size.height;
    if (depth.info.size.width != w || depth.info.size.height != h) {
        reset = true;
        return;
    }
    BbFrame::NoteScene(w, h);  // the overlay's Render size, also when it equals the output size
    const bool want_dlss = BbSettings::Get().aa_mode == BbSettings::AaDlss;
    Dlss* dlss = want_dlss ? Dlss::Get() : nullptr;
    if (want_dlss && (!dlss || !dlss->Available())) {
        std::puts("Anti-aliasing: DLSS is not available; using FSR 3.1");
        BbSettings::Get().aa_mode = BbSettings::AaFsr3;
        reset = true;
        return;
    }
    const int selected_upscaler = BbSettings::Get().upscaler;
    const bool want_amd = !want_dlss && !amd_failed && selected_upscaler == BbSettings::UpscalerAmd;
    const bool want_fsr4 = !want_dlss && !want_amd && !fsr4_failed && BbSettings::IsFsr4(selected_upscaler) &&
                           (selected_upscaler == BbSettings::UpscalerFsr411 ? instance.IsFsr411Supported()
                                                                            : instance.IsFsr4Int8Supported());
    // Upscaled to the game's output size (its display buffer).
    const u32 ow = upscale ? BbFrame::output_w.load(std::memory_order_relaxed) : w;
    const u32 oh = upscale ? BbFrame::output_h.load(std::memory_order_relaxed) : h;
    const float factor = float(ow) / float(w);
    scale = factor;
    if (!EnsureResources(w, h, ow, oh, want_dlss)) {
        failed = true;
        BbSettings::Get().aa_failed = true;
        return;
    }
    const auto color_format = color.info.pixel_format;
    const auto depth_format = depth.info.pixel_format;
    const auto color_view = View(color, color_format, vk::ImageAspectFlagBits::eColor);
    const auto depth_view = View(depth, depth_format, vk::ImageAspectFlagBits::eDepth);

    // A new size or model makes a new DLSS feature. The old one's images and buffers may still be
    // used by recorded or submitted work (this command buffer can already hold an evaluation), so
    // all of it finishes on the GPU before they are released; then this command buffer starts
    // afresh. WaitSubmitted released them while the GPU still wrote to them: a device loss
    // (WriteInvalid) when leaving a race, where the sizes change.
    const Dlss::FeatureDesc dlss_desc{w, h, ow, oh, upscale ? Dlss::QualityForScale(factor) : 0, true, true,
                                      u32(BbSettings::Get().dlss_model.load())};
    const bool new_feature = dlss && !dlss->HasFeature(dlss_desc);
    if (new_feature) {
        scheduler.Finish();
        dlss->ReleaseFeature();
    }

    scheduler.EndRendering();
    runtime.Transit(&depth, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
                    vk::AccessFlagBits2::eShaderRead);
    vk::PipelineStageFlags2 color_stages = vk::PipelineStageFlagBits2::eComputeShader;
    vk::AccessFlags2 color_access = vk::AccessFlagBits2::eShaderRead;
#ifdef __ANDROID__
    const auto fsr_capture = upscale && AndroidGraphicsCapture::TraceTarget()
                                 ? AndroidGraphicsCapture::Trace() : nullptr;
    const bool can_read_color = color.info.num_samples == 1 &&
                                bool(color.usage_flags & vk::ImageUsageFlagBits::eTransferSrc);
    if (fsr_capture && can_read_color) {
        color_stages |= vk::PipelineStageFlagBits2::eTransfer;
        color_access |= vk::AccessFlagBits2::eTransferRead;
    }
#endif
    runtime.Transit(&color, vk::ImageLayout::eGeneral, color_stages, color_access);
#ifdef __ANDROID__
    vk::ImageView reference_view = color_view;
    if (upscale && gsr2 && late_temporal_color) {
        auto* reference = texture_cache.TryGetImage(late_temporal_color, late_temporal_uid);
        if (reference && reference->GetImage() != color.GetImage() &&
            reference->info.size == color.info.size && reference->info.num_samples == 1 &&
            reference->info.pixel_format == color_format &&
            (reference->usage_flags & vk::ImageUsageFlagBits::eSampled)) {
            reference_view = View(*reference, color_format, vk::ImageAspectFlagBits::eColor);
            runtime.Transit(reference, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
                            vk::AccessFlagBits2::eShaderRead, VideoCore::SubresourceRange{});
        }
    }
#endif
    VideoCore::Image* output = output_id ? &texture_cache.GetImage(output_id) : nullptr;
    if (output) {
        runtime.Transit(output, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
                        vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite);
    }
    if (has_dc_inputs && current_gbuffer_id) {
        auto& gbuffer = texture_cache.GetImage(current_gbuffer_id);
        runtime.Transit(&gbuffer, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
                        vk::AccessFlagBits2::eShaderRead);
    }
    runtime.FlushBarriers();
    const auto cmdbuf = scheduler.CommandBuffer();

    const auto all = vk::PipelineStageFlagBits2::eAllCommands;
    const auto rw = vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite;
    const auto image_barrier = [](vk::Image image, vk::ImageLayout old_layout,
                                  vk::PipelineStageFlags2 src_stage, vk::AccessFlags2 src_access,
                                  vk::PipelineStageFlags2 dst_stage, vk::AccessFlags2 dst_access) {
        return vk::ImageMemoryBarrier2{
            .srcStageMask = src_stage,
            .srcAccessMask = src_access,
            .dstStageMask = dst_stage,
            .dstAccessMask = dst_access,
            .oldLayout = old_layout,
            .newLayout = vk::ImageLayout::eGeneral,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = image,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        };
    };
    const auto barrier = [&](vk::Image image, vk::ImageLayout old_layout,
                             vk::PipelineStageFlags2 src_stage, vk::AccessFlags2 src_access,
                             vk::PipelineStageFlags2 dst_stage, vk::AccessFlags2 dst_access) {
        const auto b = image_barrier(image, old_layout, src_stage, src_access, dst_stage, dst_access);
        cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b});
    };
    const std::array initial_barriers{
        image_barrier(vk::Image(motion_image), vk::ImageLayout::eUndefined, all,
                      vk::AccessFlagBits2::eNone, vk::PipelineStageFlagBits2::eComputeShader,
                      vk::AccessFlagBits2::eShaderWrite),
        image_barrier(vk::Image(result_image), vk::ImageLayout::eUndefined, all,
                      vk::AccessFlagBits2::eNone, all, rw),
    };
    cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = static_cast<u32>(initial_barriers.size()),
                            .pImageMemoryBarriers = initial_barriers.data()});

    const bool has_stencil = depth.info.pixel_format == vk::Format::eD32SfloatS8Uint ||
                             depth.info.pixel_format == vk::Format::eD24UnormS8Uint ||
                             depth.info.pixel_format == vk::Format::eD16UnormS8Uint;
    const auto mask_view = has_stencil
                               ? View(depth, depth.info.pixel_format, vk::ImageAspectFlagBits::eStencil)
                               : depth_view;

    vk::ImageView gbuffer_view{};
    if (has_dc_inputs && current_gbuffer_id) {
        auto& gbuffer = texture_cache.GetImage(current_gbuffer_id);
        const auto gbuffer_format = gbuffer.info.pixel_format;
        gbuffer_view = View(gbuffer, gbuffer_format, vk::ImageAspectFlagBits::eColor);
        const vk::DescriptorBufferInfo buf0_info{
            current_dc_inputs.buffers[0].buffer,
            current_dc_inputs.buffers[0].offset,
            current_dc_inputs.buffers[0].size,
        };
        const vk::DescriptorBufferInfo buf1_info{
            current_dc_inputs.buffers[1].buffer,
            current_dc_inputs.buffers[1].offset,
            current_dc_inputs.buffers[1].size,
        };
        const vk::DescriptorBufferInfo buf2_info{
            current_dc_inputs.buffers[2].buffer,
            current_dc_inputs.buffers[2].offset,
            current_dc_inputs.buffers[2].size,
        };
        const vk::DescriptorImageInfo gbuffer_desc_info{
            .imageView = gbuffer_view,
            .imageLayout = vk::ImageLayout::eGeneral,
        };
        const vk::DescriptorImageInfo depth_desc_info{
            .imageView = depth_view,
            .imageLayout = vk::ImageLayout::eGeneral,
        };
        const vk::DescriptorImageInfo motion_desc_info{
            .imageView = *motion_view,
            .imageLayout = vk::ImageLayout::eGeneral,
        };
        const std::array<vk::WriteDescriptorSet, 6> writes = {{
            {.dstBinding = 0,
             .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eStorageBuffer,
             .pBufferInfo = &buf0_info},
            {.dstBinding = 1,
             .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eStorageBuffer,
             .pBufferInfo = &buf1_info},
            {.dstBinding = 2,
             .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eStorageBuffer,
             .pBufferInfo = &buf2_info},
            {.dstBinding = 3,
             .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eSampledImage,
             .pImageInfo = &gbuffer_desc_info},
            {.dstBinding = 4,
             .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eSampledImage,
             .pImageInfo = &depth_desc_info},
            {.dstBinding = 5,
             .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eStorageImage,
             .pImageInfo = &motion_desc_info},
        }};
        const struct {
            float size_x, size_y;
            float jitter_x, jitter_y;
            u32 offset_frame, offset_camera, offset_objects, pad;
        } dc_push{
            .size_x = float(w),
            .size_y = float(h),
            .jitter_x = frame_jitter[0],
            .jitter_y = frame_jitter[1],
            .offset_frame = current_dc_inputs.dword_offsets[0],
            .offset_camera = current_dc_inputs.dword_offsets[1],
            .offset_objects = current_dc_inputs.dword_offsets[2],
            .pad = 0,
        };
        cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, *dc_motion_pipeline);
        cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *dc_motion_pipeline_layout, 0,
                                    writes);
        cmdbuf.pushConstants(*dc_motion_pipeline_layout, vk::ShaderStageFlagBits::eCompute, 0,
                             sizeof(dc_push), &dc_push);
#ifdef __ANDROID__
        const auto motion_timing =
            scheduler.BeginTemporalTiming(Scheduler::SampledWork::FsrMotionPreparation);
#endif
        cmdbuf.dispatch((w + 7) / 8, (h + 7) / 8, 1);
#ifdef __ANDROID__
        if (motion_timing) {
            scheduler.EndTemporalTiming(*motion_timing);
        }
#endif
    } else if (dlss && camera_motion.Ready()) {
        camera_motion.RecordMotion(cmdbuf, depth_view, *motion_view, w, h, color_view);
    } else {
        vk::ImageView object_view{};
        if (dlss) {
            bool object_valid = false;
            object_view = camera_motion.PrepareObjectMotion(cmdbuf, w, h, object_valid);
            if (!object_valid) object_view = vk::ImageView{};
        }
        motion.Record(cmdbuf, depth_view, mask_view, *motion_view, w, h, w, h, false,
                      object_view, object_view ? color_view : vk::ImageView{}, frame_jitter);
    }
    barrier(vk::Image(motion_image), vk::ImageLayout::eGeneral,
            vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderWrite, all,
            vk::AccessFlagBits2::eShaderRead);

    static std::string capture_directory;
    static bool object_map_dumped = false;
    const int capture_frame =
        DlssCaptureFrame(dlss != nullptr, std::getenv("BB_GPU_USER_DIR"), capture_directory);
    if (capture_frame == 0) {
        object_map_dumped = false;
    }
    if (capture_frame >= 0) {
        const bool camera_ready = camera_motion.Ready();
        const vk::Image object_image = camera_motion.ObjectMotionImage(w, h);
        bool object_map_valid = false;
        if (object_image && !(dlss && camera_ready)) {
            camera_motion.PrepareObjectMotion(cmdbuf, w, h, object_map_valid);
        } else {
            object_map_valid = object_image && camera_ready;
        }
        const bool dump_object = object_image && !object_map_dumped;
        std::vector<CaptureImage> images{
            {color.GetImage(), w, h, 4, "color", "b10g11r11"},
            {depth.GetImage(), w, h, 4, "depth", "d32", vk::ImageAspectFlagBits::eDepth},
            {vk::Image(motion_image), w, h, 4, "motion", "rg16f"},
        };
        if (dump_object) {
            images.push_back({object_image, w, h, 8, "object_motion", "rgba16f"});
            object_map_dumped = true;
        }
        DumpDlssCapture(instance, scheduler, cmdbuf, capture_directory, capture_frame, images);
        std::ofstream frame_log(std::filesystem::path(capture_directory) /
                                ("f" + std::to_string(capture_frame) + "_meta.txt"));
        frame_log << "capture_frame=" << capture_frame << "\nrender=" << w << 'x' << h << "\noutput=" << ow
                  << 'x' << oh << "\njitter_x=" << frame_jitter[0]
                  << "\njitter_y=" << frame_jitter[1]
                  << "\nmotion_source=" << (dlss && camera_ready ? "scene_camera_object" :
                       (dlss && object_map_valid ? "game_taa_camera_object_fused" : "game_taa_camera"))
                  << "\ncamera_ready=" << camera_ready
                  << "\nobject_map_available=" << bool(object_image)
                  << "\nobject_map_valid=" << object_map_valid
                  << "\nobject_map_in_this_file=" << dump_object
                  << "\nobject_motion_setting=" << bool(BbSettings::Get().object_motion)
                  << "\nupscale=" << upscale << "\n";
        std::printf("DLSS capture: frame %d saved (motion=%s, object-map=%s)\n", capture_frame,
                    dlss && camera_ready ? "scene/object" : "game-camera+object-fusion",
                    dump_object ? "yes" : "no");
    }

    // Optional neural rendering (off by default) before the upscale: the pass runs on the game's render pixels
    // and DLSS or FSR then carries its result to the output size.
    neural->Record(cmdbuf, BbNeural::PreUpscale,
                   {color.GetImage(), color_view, color_format, w, h, true, true},
                   {*motion_view, depth_view, w, h}, reset);

    const auto now = std::chrono::steady_clock::now();
    float frame_ms = std::chrono::duration<float, std::milli>(now - last_frame).count();
    if (!(frame_ms > 0.0f && frame_ms < 200.0f)) {
#ifdef __ANDROID__
        // A skipped composite or pause must not reproject an older scene
        // with current game motion transforms.
        reset = true;
#endif
        frame_ms = 16.6f;
    }
    last_frame = now;

    bool dispatched = false;
    const u32 upscale_frame_id = frame_id++;
    const auto& settings = BbSettings::Get();
    const float sharpness = settings.sharpen ? std::min(settings.sharpness.load(), 1.0f) : 0.0f;
    // DLSS ignores its sharpness since 2.5.1: RCAS sharpens its result afterwards (FSR has its own).
    // Always route DLSS through raw_image so sharpen_pipeline sanitizes and clamps its output.
    const bool dlss_sanitize = dlss && raw_image;
    if (dlss_sanitize) {
        barrier(vk::Image(raw_image), vk::ImageLayout::eUndefined, all, vk::AccessFlagBits2::eNone,
                all, rw);
    }
    // The menu's invert-jitter option applies to FSR 3 and DLSS here too (A/B of the convention).
    const float sign = BbToggle::Disabled(1u << 26) != BbSettings::Get().fsr4_invert_jitter.load()
                           ? -1.0f
                           : 1.0f;
    if (dlss) {
        bool ok = true;
        if (new_feature) {
            ok = dlss->CreateFeature(cmdbuf, dlss_desc);
            reset = true;
        }
        if (ok) {
            ok = dlss->Evaluate(
                cmdbuf,
                {.color = {color.GetImage(), color_view, color_format,
                           vk::ImageAspectFlagBits::eColor, w, h},
                 .depth = {depth.GetImage(), depth_view, depth_format,
                           vk::ImageAspectFlagBits::eDepth, w, h},
                 .motion = {vk::Image(motion_image), *motion_view, vk::Format::eR16G16Sfloat,
                            vk::ImageAspectFlagBits::eColor, w, h},
                 .output = {dlss_sanitize ? vk::Image(raw_image) : vk::Image(result_image),
                            dlss_sanitize ? *raw_view : *result_view, vk::Format::eR16G16B16A16Sfloat,
                            vk::ImageAspectFlagBits::eColor, ow, oh},
                 .jitter_x = sign * frame_jitter[0],
                 .jitter_y = sign * frame_jitter[1],
                 .reset = reset,
                 .frame_ms = frame_ms,
                 .sharpness = dlss_sanitize ? 0.0f : sharpness});
        }
        if (!ok) {
            std::puts("Anti-aliasing: DLSS failed; using FSR 3.1");
            BbSettings::Get().aa_mode = BbSettings::AaFsr3;
            reset = true;
            return;
        }
        dispatched = true;
    } else if (want_amd) {
        if (!amd_ffx) {
            amd_ffx = std::make_unique<AmdFfxUpscaler>(instance, scheduler);
        }
        const bool ok = amd_ffx->Record({
            .cmdbuf = cmdbuf,
            .color = {color.GetImage(), color_format, color.usage_flags, w, h},
            .depth = {depth.GetImage(), depth_format, depth.usage_flags, w, h},
            .motion = {vk::Image(motion_image), vk::Format::eR16G16Sfloat,
                       vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled, w, h},
            .output = {vk::Image(result_image), vk::Format::eR16G16B16A16Sfloat,
                       vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled |
                           vk::ImageUsageFlagBits::eTransferSrc,
                       ow, oh},
            .render_width = w,
            .render_height = h,
            .jitter = {frame_jitter[0], frame_jitter[1]},
            .frame_ms = frame_ms,
            .near_plane = motion.Near(),
            .far_plane = 3000.0f,
            .vertical_fov = motion.VerticalFov(),
            .sharpness = sharpness,
            .sharpen = settings.sharpen,
            .reset = reset,
            .auto_exposure = settings.fsr4_auto_exposure,
        });
        if (!ok) {
            if (amd_ffx->Fatal()) {
                const bool int8 = instance.IsFsr4Int8Supported();
                std::printf("Anti-aliasing: AMD FSR 4.1 is not available; using %s\n", int8 ? "FSR 4 (INT8)" : "FSR 3.1");
                BbSettings::Get().upscaler = int8 ? BbSettings::UpscalerFsr4 : BbSettings::UpscalerFsr3;
                amd_failed = true;
            }
            reset = true;
            return;
        }
        dispatched = true;
    } else if (want_fsr4) {
        if (!fsr4) {
            fsr4 = std::make_unique<Fsr4Upscaler>(instance, scheduler);
        }
        // The model is per preset: the one whose ratio is closest to the real render / output ratio.
        const int preset = factor < 1.05f   ? BbSettings::NativeAA
                           : factor < 1.6f  ? BbSettings::Quality
                           : factor < 1.85f ? BbSettings::Balanced
                           : factor < 2.5f  ? BbSettings::Performance
                                            : BbSettings::UltraPerformance;
        const bool ok = fsr4->Record({
            .cmdbuf = cmdbuf,
            .color = {color.GetImage(), color_view, w, h},
            .depth = {depth.GetImage(), depth_view, w, h},
            .motion = {vk::Image(motion_image), *motion_view, w, h},
            .output = {vk::Image(result_image), *result_view, ow, oh},
            .render_width = w,
            .render_height = h,
            .preset = preset,
            .jitter = {frame_jitter[0], frame_jitter[1]},
            .frame_ms = frame_ms,
            .near_plane = motion.Near(),
            .far_plane = 3000.0f,
            .vertical_fov = motion.VerticalFov(),
            .sharpness = sharpness,
            .sharpen = settings.sharpen,
            .reset = reset,
            .auto_exposure = settings.fsr4_auto_exposure,
        });
        if (!ok) {
            static std::string shown;
            const char* problem = fsr4->Problem();
            if (problem && shown != problem) {
                shown = problem;
                std::printf("Anti-aliasing: FSR 4 failed: %s\n", problem);
            }
            if (fsr4->Fatal()) {
                std::puts("Anti-aliasing: FSR 4 is not available; using FSR 3.1");
                BbSettings::Get().upscaler = BbSettings::UpscalerFsr3;
                fsr4_failed = true;
            }
            reset = true;
            return;
        }
        dispatched = true;
#ifdef __ANDROID__
    } else if (gsr2) {
        using CaptureStage = AndroidGraphicsCapture::Stage;
        const bool uses_pre_taa_color = upscale && late_color_forwarded;
        if (fsr_capture && fsr_capture->Reserve(CaptureStage::FsrInput)) {
            if (can_read_color) {
                fsr_capture->Read(CaptureStage::FsrInput, instance, scheduler, cmdbuf, color.GetImage(),
                                  vk::ImageLayout::eGeneral, color_format, {w, h},
                                  uses_pre_taa_color ? "GSR 2 scene after effects (pre-TAA color forwarded)"
                                                     : "GSR 2 input (guest TAA color)");
                barrier(color.GetImage(), vk::ImageLayout::eGeneral,
                        vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferRead,
                        vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderRead);
            } else {
                fsr_capture->Skip(CaptureStage::FsrInput, "scene image cannot be copied to a buffer");
            }
        }
        const float tangent = (has_dc_inputs && current_dc_inputs.tan_half_fov_y != 0.0f)
                                  ? std::abs(current_dc_inputs.tan_half_fov_y)
                                  : std::tan(motion.VerticalFov() * 0.5f);
        const auto timing = scheduler.BeginTemporalTiming(Scheduler::SampledWork::Gsr2Dispatch);
        // GSR samples the input at outputUV + jitter/renderSize. The
        // viewport was shifted by +frame_jitter: no FSR/DLSS sign override.
        gsr2->Record(cmdbuf, color_view, reference_view, depth_view, *motion_view, *result_view,
                     frame_jitter, std::max(tangent, 0.01f) * float(w) / float(h),
                     reset, has_dc_inputs);
        if (timing) scheduler.EndTemporalTiming(*timing);
        if (fsr_capture && fsr_capture->Reserve(CaptureStage::FsrOutput)) {
            const vk::Image result{result_image};
            barrier(result, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
                    vk::AccessFlagBits2::eShaderWrite, vk::PipelineStageFlagBits2::eTransfer,
                    vk::AccessFlagBits2::eTransferRead);
            fsr_capture->Read(CaptureStage::FsrOutput, instance, scheduler, cmdbuf, result,
                              vk::ImageLayout::eGeneral, vk::Format::eR16G16B16A16Sfloat, {ow, oh},
                              "GSR 2 reconstructed color before HUD");
            barrier(result, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eTransfer,
                    vk::AccessFlagBits2::eTransferRead, all, rw);
        }
        if (upscale_frame_id == 0) {
            std::printf("GPU_GSR2 recorded render=%ux%u output=%ux%u motion=%s stage=%s "
                        "post_input=%s reference=%s jitter=(%.4f,%.4f)\n",
                        w, h, ow, oh, has_dc_inputs ? "game-temporal" : "camera",
                        upscale ? "scene-composite" : "native-aa", uses_pre_taa_color ? "pre-taa" : "guest-taa",
                        reference_view != color_view ? "temporal-output" : "same-scene",
                        frame_jitter[0], frame_jitter[1]);
        }
        dispatched = true;
#endif
    } else {
        FfxVkPortableUpscaleDispatchInfo info{};
        info.structSize = sizeof(info);
        info.commandBuffer = cmdbuf;
        info.color = Describe(color.GetImage(), color_format, w, h, color.usage_flags,
                              vk::ImageAspectFlagBits::eColor,
                              FFX_VK_PORTABLE_RESOURCE_STATE_GENERIC_READ);
        info.depth = Describe(depth.GetImage(), depth_format, w, h, depth.usage_flags,
                              vk::ImageAspectFlagBits::eDepth,
                              FFX_VK_PORTABLE_RESOURCE_STATE_GENERIC_READ);
        info.motionVectors =
            Describe(vk::Image(motion_image), vk::Format::eR16G16Sfloat, w, h,
                     vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled,
                     vk::ImageAspectFlagBits::eColor, FFX_VK_PORTABLE_RESOURCE_STATE_GENERIC_READ);
        info.output = Describe(vk::Image(result_image), vk::Format::eR16G16B16A16Sfloat, ow, oh,
                               vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled |
                                   vk::ImageUsageFlagBits::eTransferSrc,
                               vk::ImageAspectFlagBits::eColor,
                               FFX_VK_PORTABLE_RESOURCE_STATE_UNORDERED_ACCESS);
        info.exposure.structSize = sizeof(info.exposure);
        info.reactiveMask.structSize = sizeof(info.reactiveMask);
        info.transparencyAndCompositionMask.structSize =
            sizeof(info.transparencyAndCompositionMask);
        info.jitterOffset = {sign * frame_jitter[0], sign * frame_jitter[1]};
        info.motionVectorScale = {1.0f, 1.0f};
        info.renderSize = {w, h};
        info.outputSize = {ow, oh};
        info.frameTimeMilliseconds = frame_ms;
        info.preExposure = 1.0f;
        info.cameraNear = motion.Near();
        info.cameraFar = 1.0e6f;
        info.cameraVerticalFovRadians = (has_dc_inputs && current_dc_inputs.tan_half_fov_y != 0.0f)
                                            ? 2.0f * std::atan(std::abs(current_dc_inputs.tan_half_fov_y))
                                            : motion.VerticalFov();
        info.viewSpaceToMeters = 1.0f;
        info.sharpness = sharpness;
        info.enableSharpening = settings.sharpen ? VK_TRUE : VK_FALSE;
        info.reset = reset ? VK_TRUE : VK_FALSE;
        info.frameId = upscale_frame_id;
        FfxVkPortableUpscaleCreateInfo create_info{};
        create_info.structSize = sizeof(create_info);
        create_info.flags = FFX_VK_PORTABLE_CONTEXT_HDR_COLOR_INPUT |
                            FFX_VK_PORTABLE_CONTEXT_AUTO_EXPOSURE |
                            FFX_VK_PORTABLE_CONTEXT_DEPTH_INVERTED |
                            FFX_VK_PORTABLE_CONTEXT_DEPTH_INFINITE;
        create_info.maxRenderSize = {w, h};
        create_info.maxOutputSize = {ow, oh};
        if (const u64 issues = ffxVkPortableValidateUpscaleDispatchInfo(&create_info, &info)) {
            PrintIssues("dispatch", issues);
            failed = true;
            BbSettings::Get().aa_failed = true;
            return;
        }
#ifdef __ANDROID__
        using CaptureStage = AndroidGraphicsCapture::Stage;
        if (fsr_capture && fsr_capture->Reserve(CaptureStage::FsrInput)) {
            if (can_read_color) {
                fsr_capture->Read(CaptureStage::FsrInput, instance, scheduler, cmdbuf, color.GetImage(),
                                  vk::ImageLayout::eGeneral, color_format, {w, h},
                                  "FSR 3.1 color before reconstruction");
                barrier(color.GetImage(), vk::ImageLayout::eGeneral,
                        vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferRead,
                        vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderRead);
            } else {
                fsr_capture->Skip(CaptureStage::FsrInput, "scene image cannot be copied to a buffer");
            }
        }
        const auto timing = scheduler.BeginTemporalTiming(Scheduler::SampledWork::Fsr31Dispatch);
#endif
        const auto recorded = ffxVkPortableUpscaleContextRecordDispatch(context, &info);
#ifdef __ANDROID__
        if (timing) scheduler.EndTemporalTiming(*timing);
#endif
        if (recorded != FFX_VK_PORTABLE_OK) {
            std::printf("GPU_FSR31 dispatch failed: %s (%d)\n", PortableResultName(recorded), int(recorded));
            failed = true;
            BbSettings::Get().aa_failed = true;
            return;
        }
#ifdef __ANDROID__
        if (fsr_capture && fsr_capture->Reserve(CaptureStage::FsrOutput)) {
            const vk::Image result{result_image};
            barrier(result, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
                    vk::AccessFlagBits2::eShaderWrite, vk::PipelineStageFlagBits2::eTransfer,
                    vk::AccessFlagBits2::eTransferRead);
            fsr_capture->Read(CaptureStage::FsrOutput, instance, scheduler, cmdbuf, result,
                              vk::ImageLayout::eGeneral, vk::Format::eR16G16B16A16Sfloat, {ow, oh},
                              "FSR 3.1 reconstructed color before HUD");
            barrier(result, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eTransfer,
                    vk::AccessFlagBits2::eTransferRead, all, rw);
        }
        if (upscale_frame_id == 0) {
            std::printf("GPU_FSR31 recorded render=%ux%u output=%ux%u motion=%s stage=%s\n", w, h, ow, oh,
                        has_dc_inputs ? "game-temporal" : "camera", upscale ? "before-hud" : "native-aa");
        }
#endif
        dispatched = true;
    }
    if (!dispatched) {
        return;
    }
    const bool was_reset = reset;
    reset = false;
    last_run = std::chrono::steady_clock::now();
    BbSettings::Get().aa_running = true;

    if (dlss_sanitize) {
        barrier(vk::Image(raw_image), vk::ImageLayout::eGeneral, all, rw,
                vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderRead);
        const vk::DescriptorImageInfo raw_info{.imageView = *raw_view,
                                               .imageLayout = vk::ImageLayout::eGeneral};
        const vk::DescriptorImageInfo result_info{.imageView = *result_view,
                                                  .imageLayout = vk::ImageLayout::eGeneral};
        const vk::DescriptorImageInfo input_color_info{.imageView = color_view,
                                                       .imageLayout = vk::ImageLayout::eGeneral};
        const vk::DescriptorImageInfo gbuffer_desc_info{
            .imageView = gbuffer_view ? gbuffer_view : color_view,
            .imageLayout = vk::ImageLayout::eGeneral,
        };
        const std::array<vk::WriteDescriptorSet, 4> writes = {{
            {.dstBinding = 0,
             .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eStorageImage,
             .pImageInfo = &raw_info},
            {.dstBinding = 1,
             .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eStorageImage,
             .pImageInfo = &result_info},
            {.dstBinding = 2,
             .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eSampledImage,
             .pImageInfo = &input_color_info},
            {.dstBinding = 3,
             .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eSampledImage,
             .pImageInfo = &gbuffer_desc_info},
        }};
        const float active_sharpness = settings.sharpen ? sharpness : 0.0f;
        const struct {
            float strength;
            float pad;
            float jitter_x;
            float jitter_y;
        } sharpen_push{
            .strength = active_sharpness,
            .pad = 0.0f,
            .jitter_x = frame_jitter[0],
            .jitter_y = frame_jitter[1],
        };
        cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, *sharpen_pipeline);
        cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *sharpen_pipeline_layout, 0, writes);
        cmdbuf.pushConstants(*sharpen_pipeline_layout, vk::ShaderStageFlagBits::eCompute, 0,
                             sizeof(sharpen_push), &sharpen_push);
        cmdbuf.dispatch((ow + 7) / 8, (oh + 7) / 8, 1);
        barrier(vk::Image(result_image), vk::ImageLayout::eGeneral,
                vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderWrite, all, rw);
    }

    // Optional neural rendering (off by default) on the upscaled picture. BB_NR_ENCODING: 0 sRGB, 1 linear SDR, 2 linear HDR.
    static const int nr_encoding = [] {
        const char* e = std::getenv("BB_NR_ENCODING");
        return e ? std::atoi(e) : 2;
    }();
    neural->Record(cmdbuf, BbNeural::PostUpscale,
                   {vk::Image(result_image), *result_view, vk::Format::eR16G16B16A16Sfloat, ow, oh,
                    nr_encoding >= 1, nr_encoding == 2},
                   {*motion_view, depth_view, w, h}, was_reset);

    if (upscale) {
        // The pass scaling the game's picture into its display buffer samples the upscaled one
        // instead (by UV, so the size does not matter); what reads the picture by pixel keeps
        // the game's.
        barrier(vk::Image(result_image), vk::ImageLayout::eGeneral, all,
                vk::AccessFlagBits2::eShaderWrite,
                vk::PipelineStageFlagBits2::eAllGraphics | vk::PipelineStageFlagBits2::eComputeShader,
                vk::AccessFlagBits2::eShaderRead);
        redirect_id = color_id;
        redirect_valid = true;
        return;
    }
    if (!output) {
        return;
    }
    // At native resolution GSR2 may read and then replace the same guest
    // image. Finish the compute read before writing it through the copy shader.
    if (output->GetImage() == color.GetImage()) {
        barrier(output->GetImage(), vk::ImageLayout::eGeneral,
                vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderRead,
                vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderWrite);
    }
    // The reconstructed picture replaces what the game's pass wrote.
    const auto out_view = View(*output, vk::Format::eB10G11R11UfloatPack32,
                               vk::ImageAspectFlagBits::eColor);
    barrier(vk::Image(result_image), vk::ImageLayout::eGeneral, all, rw,
            vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderRead);
    const vk::DescriptorImageInfo src_info{.imageView = *result_view,
                                           .imageLayout = vk::ImageLayout::eGeneral};
    const vk::DescriptorImageInfo dst_info{.imageView = out_view,
                                           .imageLayout = vk::ImageLayout::eGeneral};
    const std::array<vk::WriteDescriptorSet, 2> writes = {{
        {.dstBinding = 0,
         .descriptorCount = 1,
         .descriptorType = vk::DescriptorType::eStorageImage,
         .pImageInfo = &src_info},
        {.dstBinding = 1,
         .descriptorCount = 1,
         .descriptorType = vk::DescriptorType::eStorageImage,
         .pImageInfo = &dst_info},
    }};
    const std::array<float, 2> size{float(w), float(h)};
    cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, *copy_pipeline);
    cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *copy_pipeline_layout, 0, writes);
    cmdbuf.pushConstants(*copy_pipeline_layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(size),
                         size.data());
    cmdbuf.dispatch((w + 7) / 8, (h + 7) / 8, 1);
    const vk::MemoryBarrier2 done{
        .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .srcAccessMask = vk::AccessFlagBits2::eShaderWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .dstAccessMask = vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite,
    };
    cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &done});
}

} // namespace Vulkan
