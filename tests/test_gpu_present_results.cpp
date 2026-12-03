// A suboptimal swapchain still presents frames. Exercise the same decision used
// by Presenter against real telemetry, including an entire suboptimal session.
#include "../gpu/shadps4/video_core/renderer_vulkan/swapchain_result.h"
#include "../gpu/shim/bbport_performance.h"
#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>

int main() {
    using Vulkan::SwapchainPresentResult;
    for (const VkResult result : {VK_SUCCESS, VK_SUBOPTIMAL_KHR}) {
        BbPerformance::Tracker tracker;
        const auto status = SwapchainPresentResult::From(result);
        assert(status.accepted && status.recreate == (result == VK_SUBOPTIMAL_KHR));
        constexpr std::int64_t start = 1000000000, step = 20000000;
        for (int frame = 0; frame <= 100; ++frame) {
            if (status.CountsGameFrame(true))
                tracker.Present(start + frame * step, 1280, 720, 2688, 1216);
        }
        const auto sample = tracker.Read(start + 100 * step);
        assert(sample.frame_count == 101 && sample.state == 1);
        assert(std::abs(sample.fps - 50.0) < 0.00001);
        assert(std::abs(sample.mean_frame_ms - 20.0) < 0.00001);
        assert(sample.output_width == 2688 && sample.output_height == 1216);
        assert(!status.CountsGameFrame(false)); // Paused/reused/generated images.
    }
    // An earlier suboptimal acquire can request recreation even when present
    // itself succeeds. That accepted frame must still reach the HUD.
    const auto acquired_suboptimal = SwapchainPresentResult::From(VK_SUCCESS, true);
    assert(acquired_suboptimal.CountsGameFrame(true) && acquired_suboptimal.recreate);
    for (const VkResult error : {VK_ERROR_OUT_OF_DATE_KHR, VK_ERROR_DEVICE_LOST, VK_ERROR_SURFACE_LOST_KHR}) {
        const auto failed = SwapchainPresentResult::From(error);
        assert(!failed.accepted && !failed.CountsGameFrame(true));
    }
    assert(SwapchainPresentResult::From(VK_ERROR_OUT_OF_DATE_KHR).recreate);
    // Android can reuse the same compatible swapchain while suboptimal frames
    // are still accepted. An actual invalidation always wins over this policy.
    const auto compatible = SwapchainPresentResult::From(VK_SUBOPTIMAL_KHR, false, false);
    assert(compatible.CountsGameFrame(true) && !compatible.recreate);
    assert(SwapchainPresentResult::From(VK_SUBOPTIMAL_KHR, true, false).recreate);
    const auto invalidated = SwapchainPresentResult::From(VK_ERROR_OUT_OF_DATE_KHR, false, false);
    assert(!invalidated.CountsGameFrame(true) && invalidated.recreate);
    Vulkan::MailboxPresentWait wait;
    for (int frame = 0; frame < 240; ++frame) {
        assert(!wait.UseTimelineWait());
        wait.ObserveDriver(0.12);
    }
    for (int frame = 0; frame < 8; ++frame) {
        assert(!wait.UseTimelineWait());
        wait.ObserveDriver(12.01);
    }
    for (int frame = 0; frame < 120; ++frame) assert(wait.UseTimelineWait());
    assert(!wait.UseTimelineWait());
    wait.ObserveDriver(0.12);
    assert(!wait.UseTimelineWait());
    std::puts("PASS: accepted/suboptimal game frames count; failed and repeated frames do not");
}
