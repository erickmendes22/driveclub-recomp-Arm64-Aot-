// SPDX-FileCopyrightText: Copyright 2020 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <atomic>
#include <condition_variable>
#include <thread>
#include <queue>
#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan {

class Instance;
class Scheduler;

class Semaphore {
public:
    explicit Semaphore(const Instance& instance_);
    ~Semaphore();

    [[nodiscard]] u64 CurrentTick() const noexcept {
        return current_tick.load(std::memory_order_acquire);
    }

    [[nodiscard]] u64 KnownGpuTick() const noexcept {
        return gpu_tick.load(std::memory_order_acquire);
    }

    [[nodiscard]] bool IsFree(u64 tick) const noexcept {
        return KnownGpuTick() >= tick;
    }

    [[nodiscard]] u64 NextTick() noexcept {
        return current_tick.fetch_add(1, std::memory_order_release);
    }

    [[nodiscard]] vk::Semaphore Handle() const noexcept {
        return semaphore.get();
    }

    /// Refresh the known GPU tick
    void Refresh();

    /// Waits for a tick to be hit on the GPU
    void Wait(u64 tick);

    /// bbport: Wait with a timeout; false when the tick was not hit in time (background readers).
    bool WaitFor(u64 tick, u64 timeout_ns);

#ifdef __ANDROID__
    struct DriverStats {
        u64 queries{};
        u64 query_ns{};
        u64 refreshes_skipped{};
        u64 pool_growths{};
    };
    [[nodiscard]] DriverStats ReadDriverStats() const noexcept;
    void NotePoolGrowth() noexcept { pool_growths.fetch_add(1, std::memory_order_relaxed); }
#endif

protected:
    const Instance& instance;
    vk::UniqueSemaphore semaphore;    ///< Timeline semaphore.
    std::atomic<u64> gpu_tick{0};     ///< Current known GPU tick.
    std::atomic<u64> current_tick{1}; ///< Current logical tick.

#ifdef __ANDROID__
private:
    std::atomic<u64> driver_queries{0};
    std::atomic<u64> driver_query_ns{0};
    std::atomic<u64> refreshes_skipped{0};
    std::atomic<u64> pool_growths{0};
#endif
};

} // namespace Vulkan
