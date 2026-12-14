// SPDX-License-Identifier: GPL-3.0-or-later
// Included inside namespace Vulkan. No implicit Vulkan layer or Windows bridge.
struct DriveAA::Lite {
    Scheduler& scheduler;
    WlFsr412Lite* context{};
    std::deque<u64> pending;
    bool npu{}, failed{};
    int last{-1};
    u64 count{};

    Lite(const Instance& instance, Scheduler& sched) : scheduler(sched) {
        const char* mode = std::getenv("DC_LITE");
        if (!mode || std::string_view(mode) == "off") return;
        const char* dir = std::getenv("DC_LITE_DIR");
        if (!dir || !instance.SupportsLite()) {
            std::puts("GPU_LITE fallback=FSR31 reason=assets_or_fp16_dot_derivatives_storage");
            return;
        }
        npu = std::string_view(mode) == "npu";
        WlVkDispatch d{};
        d.instance = instance.GetInstance();
        d.phys_dev = instance.GetPhysicalDevice();
        d.device = instance.GetDevice();
        d.graphics_qf = instance.GetGraphicsQueueFamilyIndex();
        d.has_f16 = d.has_int_dot = d.has_compute_derivs = d.has_sync2 = 1;
        d.has_ext_ahb = instance.LiteHardwareBuffer();
#include "dispatch.inc"
        context = wl_fsr412_lite_create(&d, dir, "balanced");
        failed = !wl_fsr412_lite_is_gpu_ready(context);
        if (failed) std::printf("GPU_LITE fallback=FSR31 reason=%s\n",
                                context ? wl_fsr412_lite_fail_reason(context) : "create");
    }

    ~Lite() {
        if (context) {
            if (!pending.empty()) scheduler.Finish();
            wl_fsr412_lite_destroy(context);
        }
    }

    std::optional<u32> timing;
    static void Mark(void* opaque, int phase) {
        using Work = Scheduler::SampledWork;
        auto& l = *static_cast<Lite*>(opaque);
        if (phase == 0) {
            if (l.timing) l.scheduler.EndTemporalTiming(*l.timing);
            l.timing.reset();
        } else {
            constexpr Work stages[] = {Work::LiteWait, Work::LitePost, Work::LiteExposure,
                                       Work::LitePre, Work::LiteRetire, Work::LiteK2};
            l.timing = l.scheduler.BeginTemporalTiming(stages[phase - 1]);
        }
    }

    int benchmark{-1};
    u32 trials{};
    bool previous_in_range{};
    u64 last_draws{};
    std::array<u32, 60> draw_window{};
    u32 draw_cursor{}, draw_sum{}, busy_frames{};
    bool record(vk::CommandBuffer cb, vk::Image color, vk::ImageView cv, vk::Format cf,
                vk::Image depth, vk::ImageView dv, vk::Format df, vk::Image motion,
                vk::ImageView mv, vk::Image output, vk::ImageView ov, u32 w, u32 h,
                u32 ow, u32 oh, float jx, float jy, bool reset, float sharpness, bool game_motion,
                vk::Image saved, vk::ImageView saved_view) {
        benchmark = -1;
        if (!context || failed) return false;
        if (ow != 1280 || oh != 720 || w > ow || h > oh || w < 426 || h < 240) {
            wl_fsr412_lite_reset(context);
            if (last != -2) std::printf("GPU_LITE fallback=FSR31 size=%ux%u->%ux%u\n",w,h,ow,oh);
            last = -2;
            return false;
        }
        // Up to three descriptor/constant slots per dispatch including NPU warmup.
        if (pending.size() >= 4) {
            if (pending.front() == scheduler.CurrentTick()) {
                wl_fsr412_lite_reset(context);
                return false;
            }
            scheduler.Wait(pending.front());
            pending.pop_front();
        }
        if (reset) wl_fsr412_lite_reset(context);
        dc_lite_frame(context, saved, saved_view, this, &Mark);
        const bool eligible = npu && w == 640 && h == 360 && saved_view && !reset && last == 1;
        const int choice = scheduler.LiteChoice();
        // Only sample sustained race-like loads. Skip startup, low-draw menus
        // and partial frames on camera cuts. One draw counter read per frame.
        const u64 draws = BbStats::draws.load(std::memory_order_relaxed);
        const u64 delta = last_draws && draws >= last_draws ? draws - last_draws : 0;
        last_draws = draws;
        if (!eligible || delta < 750) {
            draw_cursor = draw_sum = busy_frames = 0;
        } else {
            if (busy_frames == draw_window.size()) draw_sum -= draw_window[draw_cursor];
            else ++busy_frames;
            draw_window[draw_cursor] = u32(std::min<u64>(delta, 4000));
            draw_sum += draw_window[draw_cursor];
            draw_cursor = (draw_cursor + 1) % draw_window.size();
        }
        const bool in_range = std::abs(jx) <= 0.5f && std::abs(jy) <= 0.5f;
        const bool can_tile = in_range && previous_in_range;
        previous_in_range = in_range;
        const bool trial = can_tile && busy_frames == draw_window.size() && draw_sum >= 1500 * draw_window.size() &&
                           choice < 0 && trials < 2720;
        if (trial && trials == 0)
            std::printf("PERF_LITE_START sustained=60 draws=%llu\n", static_cast<unsigned long long>(delta));
        // Balanced 17-frame blocks. 0 = build 112, bit 0 = tile pre, bit 1 = tile post.
        constexpr int order[] = {0,1,3,2,2,3,1,0};
        const int variant = trial ? order[(trials / 17) % 8] : (can_tile && choice > 0 ? choice : 0);
        const int request = eligible ? 1 + variant : 0;
        const int perf = dc_lite_select(context, request);
        if (trial) ++trials;
        WlFsr4FrameDesc frame{};
        frame.seq = ++count;
        frame.render_w = w;
        frame.render_h = h;
        frame.output_w = ow;
        frame.output_h = oh;
        frame.flags = WLFSR4_FLAG_HDR | WLFSR4_FLAG_AUTO_EXPOSURE |
                      WLFSR4_FLAG_DEPTH_INVERTED | (reset ? WLFSR4_FLAG_RESET : 0);
        frame.mv_scale_x = frame.mv_scale_y = frame.pre_exposure = 1.0f;
        frame.jitter_x = jx;
        frame.jitter_y = jy;
        auto view = [](WlFsr4ImageRef& r, vk::ImageView v) {
            r.vk_view = reinterpret_cast<uintptr_t>(static_cast<VkImageView>(v));
            r.vk_layout = VK_IMAGE_LAYOUT_GENERAL;
        };
        view(frame.color, cv);
        view(frame.depth, dv);
        view(frame.motion, mv);
        view(frame.output, ov);
        int used{};
        uint32_t gpu{}, htp{};
        uint64_t passes{};
        const char* reason = nullptr;
        const int result = wl_fsr412_lite_dispatch(context, cb, &frame, color, VkFormat(cf), w, h,
            depth, VkFormat(df), motion, VK_FORMAT_R16G16_SFLOAT, VK_NULL_HANDLE, VK_FORMAT_UNDEFINED,
            output, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_STORAGE_BIT, ow, oh,
            npu, 0, sharpness, &used, &gpu, &htp, &passes, &reason);
        pending.push_back(scheduler.CurrentTick());
        if (result != 2) {
            std::printf("GPU_LITE fallback=FSR31 status=%s\n", reason ? reason : "failed");
            failed = true;
            return false;
        }
        if (trial && used && dc_lite_shared(context) && perf == int(request))
            benchmark = variant;
        if (used != last || count % 240 == 0) {
            std::printf("GPU_LITE render=%ux%u output=1280x720 path=%s htp=%s htp_us=%u async=%d motion=%s split=1 kernel=%d shared=%d trials=%u busy=%u\n",
                        w,h,used ? "HTP" : "GPU",wl_fsr412_lite_npu_state(context),htp,used,game_motion ? "game" : "camera",
                        perf, dc_lite_shared(context), trials, busy_frames);
            last = used;
        }
        return true;
    }
};
