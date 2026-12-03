// SPDX-FileCopyrightText: Copyright 2020 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <limits>
#ifdef __ANDROID__
#include <chrono>
#endif
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_semaphore.h"
#include "video_core/renderer_vulkan/vk_timeline_reuse.h"

#include "common/assert.h"

namespace Vulkan {

constexpr u64 WAIT_TIMEOUT = std::numeric_limits<u64>::max();

Semaphore::Semaphore(const Instance& instance_) : instance{instance_} {
    const vk::StructureChain semaphore_chain = {
        vk::SemaphoreCreateInfo{},
        vk::SemaphoreTypeCreateInfo{
            .semaphoreType = vk::SemaphoreType::eTimeline,
            .initialValue = 0,
        },
    };
    auto [semaphore_result, sem] =
        instance.GetDevice().createSemaphoreUnique(semaphore_chain.get());
    ASSERT_MSG(semaphore_result == vk::Result::eSuccess, "Failed to create master semaphore: {}",
               vk::to_string(semaphore_result));
    semaphore = std::move(sem);
}

Semaphore::~Semaphore() = default;

void Semaphore::Refresh() {
    // The current recording tick has no submitted signal yet. Once the earlier
    // ticks are known complete, a new query cannot advance this snapshot.
    if (KnownGpuTick() >= CurrentTick() - 1) {
#ifdef __ANDROID__
        refreshes_skipped.fetch_add(1, std::memory_order_relaxed);
#endif
        return;
    }
#ifdef __ANDROID__
    const auto start = std::chrono::steady_clock::now();
#endif
    const auto [result, counter] = instance.GetDevice().getSemaphoreCounterValue(*semaphore);
#ifdef __ANDROID__
    driver_queries.fetch_add(1, std::memory_order_relaxed);
    driver_query_ns.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                  std::chrono::steady_clock::now() - start).count(),
                              std::memory_order_relaxed);
#endif
    ASSERT_MSG(result == vk::Result::eSuccess, "Failed to get master semaphore value: {}",
               vk::to_string(result));
    PublishCompletedTick(gpu_tick, counter);
}

#ifdef __ANDROID__
Semaphore::DriverStats Semaphore::ReadDriverStats() const noexcept {
    return {driver_queries.load(std::memory_order_relaxed),
            driver_query_ns.load(std::memory_order_relaxed),
            refreshes_skipped.load(std::memory_order_relaxed),
            pool_growths.load(std::memory_order_relaxed)};
}
#endif

void Semaphore::Wait(u64 tick) {
    // No need to wait if the GPU is ahead of the tick
    if (IsFree(tick)) {
        return;
    }
    // Update the GPU tick and try again
    Refresh();
    if (IsFree(tick)) {
        return;
    }

    // If none of the above is hit, fallback to a regular wait
    const vk::SemaphoreWaitInfo wait_info = {
        .semaphoreCount = 1,
        .pSemaphores = &semaphore.get(),
        .pValues = &tick,
    };

    while (instance.GetDevice().waitSemaphores(&wait_info, WAIT_TIMEOUT) != vk::Result::eSuccess) {
    }
    // The successful wait itself proves completion of this value.
    PublishCompletedTick(gpu_tick, tick);
}

bool Semaphore::WaitFor(u64 tick, u64 timeout_ns) {
    if (IsFree(tick)) {
        return true;
    }
    Refresh();
    if (IsFree(tick)) {
        return true;
    }
    const vk::SemaphoreWaitInfo wait_info = {
        .semaphoreCount = 1,
        .pSemaphores = &semaphore.get(),
        .pValues = &tick,
    };
    if (instance.GetDevice().waitSemaphores(&wait_info, timeout_ns) == vk::Result::eSuccess) {
        PublishCompletedTick(gpu_tick, tick);
        return true;
    }
    Refresh();
    return false;
}

} // namespace Vulkan
