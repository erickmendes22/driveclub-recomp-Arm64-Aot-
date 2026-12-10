// Synthetic presentation timestamps only; no game or graphics driver required.
#include "../gpu/shim/bbport_performance.h"
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <thread>

static void near(double actual, double expected, double tolerance = 0.00001) {
    assert(std::isfinite(actual));
    assert(std::abs(actual - expected) <= tolerance);
}

int main() {
    using BbPerformance::Tracker;
    Tracker tracker;
    const auto initial = tracker.Read(1000000000);
    assert(initial.frame_count == 0 && initial.state == 0 && initial.fps == 0);
    assert(initial.frame_age_ms == -1 && initial.mean_frame_ms == -1);
    assert(initial.frame_width == 0 && initial.output_width == 0);

    // Exact 50 FPS for two seconds. Window edges do not count the same
    // presentation twice, and resolution comes from the presented image.
    constexpr std::int64_t start = 1000000000, step = 20000000;
    for (int i = 0; i <= 100; ++i) tracker.Present(start + i * step, 1280, 720, 2400, 1080);
    auto value = tracker.Read(start + 100 * step);
    assert(value.frame_count == 101 && value.state == 1);
    near(value.fps, 50);
    near(value.mean_frame_ms, 20);
    assert(value.frame_width == 1280 && value.frame_height == 720);
    assert(value.output_width == 2400 && value.output_height == 1080);

    // Real throughput falls while the game is stuck, then reaches zero. Do
    // not keep displaying the last good FPS, or pretend a stale frame is new.
    value = tracker.Read(start + 100 * step + 500000000);
    near(value.fps, 25);
    near(value.frame_age_ms, 500);
    near(value.mean_frame_ms, 20);
    value = tracker.Read(start + 100 * step + Tracker::WindowNs);
    assert(value.state == 2 && value.fps == 0 && value.mean_frame_ms == -1);
    near(value.frame_age_ms, 1000);

    // Resuming after a long pause preserves the real hitch interval. It does
    // not reset time to create a short, artificially high FPS sample.
    tracker.Present(start + 100 * step + 2000000000, 1920, 1080, 2400, 1080);
    value = tracker.Read(start + 100 * step + 2000000000);
    near(value.fps, 1);
    near(value.mean_frame_ms, 2000);
    assert(value.state == 1 && value.frame_width == 1920);

    // Ring wrap and sustained 1000 FPS remain bounded and accurate.
    tracker.Reset();
    for (int i = 0; i <= 5000; ++i) tracker.Present(start + i * 1000000LL, 960, 540, 1280, 720);
    value = tracker.Read(start + 5000000000LL);
    near(value.fps, 1000);
    near(value.mean_frame_ms, 1);
    assert(value.frame_count == 5001);

    tracker.Reset();
    tracker.Present(start, 1280, 720, 1280, 720);
    value = tracker.Read(start);
    assert(value.state == 0 && value.fps == 0 && value.mean_frame_ms == -1);
    // The output pointer is optional; this is also the actual exported ABI.
    bbgpu_performance_read(nullptr);
    BbGpuPerformance global{};
    bbgpu_performance_read(&global);
    assert(global.frame_count == 0 && global.frame_age_ms == -1);

    // JNI polls in another thread while the presenter writes. Each snapshot
    // must retain a complete dimension pair and monotonic frame count.
    tracker.Reset();
    std::atomic<bool> done{false};
    std::thread writer([&] {
        for (int i = 0; i < 10000; ++i)
            tracker.Present(start + i * step, i % 2 ? 1280 : 1920,
                            i % 2 ? 720 : 1080, 2400, 1080);
        done = true;
    });
    std::uint64_t previous = 0;
    do {
        value = tracker.Read(start + 10000 * step);
        assert(value.frame_count >= previous);
        previous = value.frame_count;
        assert(!value.frame_count ||
               (value.frame_width == 1280 && value.frame_height == 720) ||
               (value.frame_width == 1920 && value.frame_height == 1080));
    } while (!done);
    writer.join();
    std::puts("PASS: game presentation metrics, frame stalls, resolution and concurrent HUD reads");
}
