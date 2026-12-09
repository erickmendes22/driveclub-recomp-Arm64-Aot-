// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "../bbgpu.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>

namespace BbPerformance {

// A bounded history of successful presentations of distinct game frames. The
// clock is supplied to the tracker so pause/resume and window boundaries can be
// tested without a display, Vulkan, or timing-dependent sleeps.
class Tracker {
public:
    static constexpr std::int64_t WindowNs = 1000000000;
    void Reset();
    void Present(std::int64_t now_ns, int width, int height, int output_width, int output_height);
    BbGpuPerformance Read(std::int64_t now_ns) const;

private:
    mutable std::mutex mutex_;
    // More than one second even at the launcher's experimental 1000 FPS cap.
    std::array<std::int64_t, 2048> times_{};
    std::size_t next_ = 0, size_ = 0;
    std::uint64_t frames_ = 0;
    int width_ = 0, height_ = 0, output_width_ = 0, output_height_ = 0;
};

void Reset();
#ifdef __ANDROID__
void SetDrawQueueLoad(double fraction);
#endif
void GameFramePresented(int width, int height, int output_width, int output_height);

} // namespace BbPerformance
