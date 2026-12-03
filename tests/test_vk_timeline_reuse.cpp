#include <array>
#include <cassert>
#include <cstdint>
#include <thread>

#include "../gpu/shadps4/video_core/renderer_vulkan/vk_timeline_reuse.h"

int main() {
    using Tick = std::uint64_t;
    unsigned queries = 0;
    const auto refresh = [&] {
        ++queries;
        return Tick{4};
    };
    const std::array<Tick, 3> pool{4, 6, 7};

    // A wrapped slot is already retired. No Vulkan query is necessary.
    assert(Vulkan::FindRetiredResource(std::span<const Tick>{pool}, 1, Tick{4}, Tick{7},
                                       refresh) == 0);
    assert(queries == 0);

    // A query retires the wrapped slot. The old pool searched with its original tick.
    assert(Vulkan::FindRetiredResource(std::span<const Tick>{pool}, 1, Tick{3}, Tick{7},
                                       refresh) == 0);
    assert(queries == 1);

    const std::array<Tick, 2> in_flight{5, 7};
    assert(!Vulkan::FindRetiredResource(std::span<const Tick>{in_flight}, 0, Tick{4}, Tick{7},
                                        refresh));
    assert(queries == 2);

    const std::array<Tick, 2> recording{7, 7};
    assert(!Vulkan::FindRetiredResource(std::span<const Tick>{recording}, 0, Tick{4}, Tick{7},
                                        refresh));
    assert(!Vulkan::FindRetiredResource(std::span<const Tick>{}, 0, Tick{4}, Tick{7}, refresh));
    assert(queries == 2);

    std::atomic<Tick> known{0};
    std::jthread first([&] {
        for (Tick tick = 2; tick <= 10000; tick += 2) {
            Vulkan::PublishCompletedTick(known, tick);
            assert(known.load(std::memory_order_acquire) >= tick);
        }
    });
    for (Tick tick = 1; tick <= 10001; tick += 2) {
        Vulkan::PublishCompletedTick(known, tick);
        assert(known.load(std::memory_order_acquire) >= tick);
    }
    first.join();
    Vulkan::PublishCompletedTick(known, Tick{7500});
    assert(known.load(std::memory_order_acquire) == 10001);
}
