// SPDX-License-Identifier: GPL-2.0-or-later
#include "bbport_performance.h"
#include <algorithm>
#include <atomic>
#include <chrono>

namespace BbPerformance {
namespace {
Tracker tracker;
#ifdef __ANDROID__
std::atomic<int> draw_load_permille{-1};
#endif
std::int64_t NowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
} // namespace

void Tracker::Reset() {
    std::scoped_lock lock{mutex_};
    next_ = size_ = 0;
    frames_ = 0;
    width_ = height_ = output_width_ = output_height_ = 0;
}

void Tracker::Present(std::int64_t now_ns, int width, int height,
                      int output_width, int output_height) {
    std::scoped_lock lock{mutex_};
    if (size_) {
        // steady_clock is monotonic; also keep a malformed test sample from
        // producing a negative duration or an unbounded rate.
        now_ns = std::max(now_ns, times_[(next_ + times_.size() - 1) % times_.size()]);
    }
    times_[next_] = now_ns;
    next_ = (next_ + 1) % times_.size();
    size_ = std::min(size_ + 1, times_.size());
    ++frames_;
    width_ = width;
    height_ = height;
    output_width_ = output_width;
    output_height_ = output_height;
}

BbGpuPerformance Tracker::Read(std::int64_t now_ns) const {
    std::scoped_lock lock{mutex_};
    BbGpuPerformance value{};
    value.mean_frame_ms = value.frame_age_ms = -1.0;
    value.frame_count = frames_;
    if (!size_) return value;
    const auto at = [&](std::size_t index) {
        return times_[(next_ + times_.size() - size_ + index) % times_.size()];
    };
    const auto last = at(size_ - 1);
    now_ns = std::max(now_ns, last);
    value.frame_age_ms = double(now_ns - last) / 1000000.0;
    value.frame_width = width_;
    value.frame_height = height_;
    value.output_width = output_width_;
    value.output_height = output_height_;
    if (now_ns - last >= WindowNs) {
        value.state = 2; // No new game frame for at least one second.
        return value;
    }
    if (size_ < 2) return value;
    value.state = 1;
    const auto start = std::max(at(0), now_ns - WindowNs);
    const auto elapsed = now_ns - start;
    if (elapsed <= 0) return value;

    std::size_t intervals = 0, counted = 0;
    std::int64_t interval_ns = 0;
    for (std::size_t i = 0; i < size_; ++i) {
        if (at(i) <= start) continue;
        ++counted;
        if (i) {
            interval_ns += at(i) - at(i - 1);
            ++intervals;
        }
    }
    // Include the current wait in FPS, so a frozen display does not retain the
    // last good rate. Frame time remains the measured interval between frames;
    // it is neither a GPU timestamp nor the cost of rendering a frame.
    value.fps = double(counted) * 1000000000.0 / double(elapsed);
    if (intervals) value.mean_frame_ms = double(interval_ns) / double(intervals) / 1000000.0;
    return value;
}

void Reset() {
    tracker.Reset();
#ifdef __ANDROID__
    SetDrawQueueLoad(-1);
#endif
}
#ifdef __ANDROID__
void SetDrawQueueLoad(double fraction) {
    const int permille = fraction >= 0 ? int(std::min(fraction, 1.0) * 1000.0) : -1;
    draw_load_permille.store(permille, std::memory_order_relaxed);
}
#endif
void GameFramePresented(int width, int height, int output_width, int output_height) {
    tracker.Present(NowNs(), width, height, output_width, output_height);
}
} // namespace BbPerformance

extern "C" void bbgpu_performance_read(BbGpuPerformance* out) {
    if (out) *out = BbPerformance::tracker.Read(BbPerformance::NowNs());
}

#ifdef __ANDROID__
extern "C" double bbgpu_draw_queue_load() {
    const auto permille = BbPerformance::draw_load_permille.load(std::memory_order_relaxed);
    return permille < 0 ? -1.0 : permille / 1000.0;
}
#endif
