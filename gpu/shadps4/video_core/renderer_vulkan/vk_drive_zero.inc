// SPDX-License-Identifier: GPL-2.0-or-later
// Inline Android backend. All commands use the game's queue and loader.
// The existing Presenter owns swapchain recreation, pacing and frame retirement.
struct FrameGenerator::ZeroState {
    static constexpr u32 Slots = 8;
    VideoCore::UniqueImage history;
    vk::UniqueImageView view;
    std::unique_ptr<zerofg::Interpolator> engine;
    std::array<u64, Slots> ticks{};
    u64 serial{};
    u32 cursor{}, width{}, height{}, real{}, generated{}, busy{};
    bool valid{};
};

u32 FrameGenerator::GenerateZero(vk::CommandBuffer cb, vk::Image color,
                                  vk::ImageView view, u32 w, u32 h,
                                  std::span<const Output> outputs, float gap) {
    if (outputs.empty() || !w || !h) {
        if (zero) zero->valid = false;
        return 0;
    }
    auto fail = [](const char* where, zerofg::Status status) -> u32 {
        std::printf("PERF_ZEROFG disabled=%s status=%d\n", where, int(status));
        BbSettings::Get().frame_gen = BbSettings::FrameGenOff;
        return 0;
    };
    if (!zero || zero->width != w || zero->height != h) {
        if (zero) scheduler.WaitSubmitted();
        zero = std::make_unique<ZeroState>();
        auto& z = *zero;
        zerofg::CreateInfo ci{};
        ci.mode = zerofg::Mode::kDenseFlow;
        ci.frame_context_count = ZeroState::Slots;
        ci.vulkan.instance = VkInstance(instance.GetInstance());
        ci.vulkan.physical_device = VkPhysicalDevice(instance.GetPhysicalDevice());
        ci.vulkan.device = VkDevice(instance.GetDevice());
        ci.vulkan.get_instance_proc_addr = VULKAN_HPP_DEFAULT_DISPATCHER.vkGetInstanceProcAddr;
        ci.capabilities.effective_api_version = VK_API_VERSION_1_3;
        ci.capabilities.synchronization2_enabled = true;
        ci.capabilities.shader_storage_image_extended_formats_enabled =
            instance.GetPhysicalDevice().getFeatures().shaderStorageImageExtendedFormats;
        zerofg::Status status{};
        z.engine = zerofg::Interpolator::Create(ci, &status);
        if (!z.engine) return fail("create", status);
        status = z.engine->Resize(w, h, VkFormat(ColorFormat), VkFormat(ColorFormat));
        if (status != zerofg::Status::kSuccess) return fail("resize", status);
        const auto device = instance.GetDevice();
        z.history = VideoCore::UniqueImage(device, instance.GetAllocator());
        z.history.Create(vk::ImageCreateInfo{
            .imageType = vk::ImageType::e2D, .format = ColorFormat, .extent = {w,h,1},
            .mipLevels = 1, .arrayLayers = 1, .samples = vk::SampleCountFlagBits::e1,
            .tiling = vk::ImageTiling::eOptimal,
            .usage = vk::ImageUsageFlagBits::eTransferDst | vk::ImageUsageFlagBits::eSampled,
            .initialLayout = vk::ImageLayout::eUndefined});
        z.view = Check(device.createImageViewUnique({
            .image = vk::Image(z.history), .viewType = vk::ImageViewType::e2D,
            .format = ColorFormat, .subresourceRange = {vk::ImageAspectFlagBits::eColor,0,1,0,1}}));
        z.width = w;
        z.height = h;
        std::printf("PERF_ZEROFG ready=1 size=%ux%u mode=dense inline=1\n",w,h);
    }
    auto& z = *zero;
    const auto general = vk::ImageLayout::eGeneral;
    const auto all = vk::PipelineStageFlagBits2::eAllCommands;
    const auto rw = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite;
    const auto barrier = [&](vk::Image image, bool discard) {
        const vk::ImageMemoryBarrier2 b{
            .srcStageMask = all, .srcAccessMask = rw, .dstStageMask = all, .dstAccessMask = rw,
            .oldLayout = discard ? vk::ImageLayout::eUndefined : general, .newLayout = general,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = image, .subresourceRange = {vk::ImageAspectFlagBits::eColor,0,1,0,1}};
        cb.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b});
    };
    const auto image = [&](vk::Image img, vk::ImageView iv, VkImageUsageFlags usage, u64 seq) {
        zerofg::Image r{};
        r.image = VkImage(img);
        r.view = VkImageView(iv);
        r.layout = VK_IMAGE_LAYOUT_GENERAL;
        r.format = VkFormat(ColorFormat);
        r.width = w;
        r.height = h;
        r.usage = usage;
        r.sequence = seq;
        return r;
    };
    const auto prev = vk::Image(z.history);
    barrier(color, false);
    u32 count = 0;
    if (z.valid && gap > 0 && gap < 100.0f) {
        for (u32 i = 0; i < outputs.size(); ++i) {
            const auto tick = z.ticks[(z.cursor+i)%ZeroState::Slots];
            if (tick && !scheduler.IsFree(tick)) {
                ++z.busy;
                break;
            }
            ++count;
        }
        const auto previous = image(prev, *z.view, VK_IMAGE_USAGE_SAMPLED_BIT |
            VK_IMAGE_USAGE_TRANSFER_DST_BIT, z.serial);
        const auto current = image(color, view, VK_IMAGE_USAGE_SAMPLED_BIT |
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, z.serial+1);
        for (u32 i = 0; i < count; ++i) {
            const auto& dst = outputs[i];
            barrier(dst.image, true);
            const auto result = image(dst.image, dst.view, VK_IMAGE_USAGE_STORAGE_BIT |
                VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                VK_IMAGE_USAGE_TRANSFER_DST_BIT, 0);
            const auto status = z.engine->Interpolate(VkCommandBuffer(cb), z.cursor,
                previous, current, float(i+1)/float(count+1), result);
            if (status != zerofg::Status::kSuccess) return fail("interpolate", status);
            z.ticks[z.cursor] = scheduler.CurrentTick();
            z.cursor = (z.cursor+1)%ZeroState::Slots;
        }
    }
    // The last interpolation must finish reading the previous picture before reuse.
    barrier(prev, true);
    const vk::ImageSubresourceLayers layers{vk::ImageAspectFlagBits::eColor,0,0,1};
    const vk::ImageCopy copy{layers, {0,0,0}, layers, {0,0,0}, {w,h,1}};
    cb.copyImage(color, general, prev, general, 1, &copy);
    barrier(prev, false);
    ++z.serial;
    z.valid = true;
    z.generated += count;
    if (++z.real == 240) {
        std::printf("PERF_ZEROFG real=240 recorded=%u busy=%u size=%ux%u\n",
                    z.generated,z.busy,w,h);
        z.real = z.generated = z.busy = 0;
    }
    return count;
}
