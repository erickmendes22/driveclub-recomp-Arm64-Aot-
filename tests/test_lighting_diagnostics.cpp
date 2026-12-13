// SPDX-License-Identifier: GPL-2.0-or-later
// Bounded scene sampling, exact byte ranges and deferred staging ownership.
#include <cassert>
#include <cstdio>
#include <limits>
#include <vector>

#include "video_core/renderer_vulkan/lighting_diagnostics.h"

using namespace Vulkan::LightingDiagnostics;

struct FakeStaging {
    explicit FakeStaging(unsigned& destroyed, bool& invalidated)
        : destroyed{destroyed}, invalidated{invalidated}, storage(300), mapped_data(storage) {}
    ~FakeStaging() { ++destroyed; }
    void Invalidate(std::uint64_t offset, std::uint64_t size) {
        assert(offset == 0 && size == storage.size());
        invalidated = true;
    }
    unsigned& destroyed;
    bool& invalidated;
    std::vector<std::uint8_t> storage;
    std::span<std::uint8_t> mapped_data;
};

int main() {
    std::array<std::uint32_t, 24> snapshot{};
    snapshot[22] = 960;
    snapshot[23] = 540;
    auto live = snapshot;
    live[22] = live[23] = 256;
    assert(ReadGrid(snapshot.data(), sizeof(snapshot)).Bytes() == 204000);
    assert(ReadGrid(live.data(), sizeof(live)).Bytes() == 25600);
    assert(ReadGrid(snapshot.data(), 95).Bytes() == 0);
    assert(ReadGrid(nullptr, 96).Bytes() == 0);
    static_assert(Grid{640, 360}.Bytes() == 92000);
    static_assert(Grid{8193, 720}.Bytes() == 0);
    Budget<24> budget;
    std::uint64_t observation{};
    const Key reflection{0xbfce517c, 5, 256, 256}, scene{0xbfce517c, 5, 1280, 720};
    unsigned reflection_samples{};
    for (unsigned i = 1; i <= 100000; ++i) {
        const bool sample = budget.Observe(reflection, observation);
        assert(observation == i);
        assert(sample == (i == 1 || i == 64));
        reflection_samples += sample;
    }
    assert(reflection_samples == 2);
    assert(budget.Observe(scene, observation) && observation == 1);
    // Reader evidence has its own key; boot writers cannot spend it.
    assert(budget.Observe({0x2c918c06, 1, 1280, 720}, observation));
    for (unsigned i = 0; i < 21; ++i) {
        assert(budget.Observe({1, 1, i + 1, 1}, observation));
    }
    assert(!budget.Observe({9, 9, 9, 9}, observation) && observation == 0);
    Budget<1, true> race_budget;
    for (unsigned count = 1; count <= 3001; ++count) {
        const bool expected = count == 1 || count == 64 ||
                              (count <= 2400 && count % 600 == 0);
        assert(race_budget.Observe(scene, observation) == expected && observation == count);
    }

    assert(CaptureBytes(4096, 4097, 1024, 1024) == 0);
    assert(CaptureBytes(4096, 4096, 1024, 1024) == 0);
    assert(CaptureBytes(4096, 4093, 1024, 1024) == 0);
    assert(CaptureBytes(4096, 4000, 1024, 1024) == 96);
    assert(CaptureBytes(4096, 0, 512, 1024) == 512);
    assert(CaptureBytes(4096, 0, 1024, 512) == 512);
    assert(CaptureBytes(4096, 0, 1024, 0) == 1024);
    assert(CaptureBytes(1ull << 33, 0, 1ull << 33, 1ull << 33) == MaxCaptureBytes);
    const auto maximum = std::numeric_limits<std::uint64_t>::max();
    assert(CaptureBytes(maximum, maximum - 8, maximum, maximum) == 8);

    // Deliberately unaligned bytes and an incomplete fourth tile. Summarizing
    // must neither read the tail nor require aligned host pointers.
    std::vector<std::uint8_t> storage(302, 0xff);
    auto data = std::span<std::uint8_t>{storage}.subspan(1, 300);
    const std::array<std::uint32_t, 3> counts{0, 24, 25};
    for (std::size_t tile = 0; tile < counts.size(); ++tile) {
        std::memcpy(data.data() + tile * TileBytes, &counts[tile], sizeof(counts[tile]));
    }
    auto summary = Summarize(data, 100);
    assert(summary.tiles == 3 && summary.nonempty == 2 && summary.over_capacity == 1);
    assert(summary.max_count == 25 && summary.first_counts[2] == 25);
    summary = Summarize(data.first(299), 100);
    assert(summary.tiles == 2 && summary.over_capacity == 0);
    summary = Summarize(data, 1);
    assert(summary.tiles == 1 && summary.nonempty == 0);
    assert(Summarize({}, maximum).tiles == 0);

    unsigned destroyed{}, reports{};
    bool invalidated{};
    {
        auto staging = std::make_unique<FakeStaging>(destroyed, invalidated);
        auto* allocation = staging.get();
        auto complete = OwnReadback(std::move(staging), 300,
            [&](std::span<const std::uint8_t> bytes) {
                assert(invalidated && destroyed == 0);
                const auto result = Summarize(bytes, 3);
                assert(result.max_count == 24 && result.nonempty == 1);
                ++reports;
            });
        assert(!staging && destroyed == 0 && !invalidated && reports == 0);
        // GPU writes happen after recording, while only the deferred operation
        // owns staging. Host inspection is delayed until completion is signalled.
        const std::uint32_t gpu_count = 24;
        std::memcpy(allocation->mapped_data.data() + TileBytes, &gpu_count, sizeof(gpu_count));
        complete();
        assert(destroyed == 0 && reports == 1);
    }
    assert(destroyed == 1);
    // Even an operation discarded during teardown releases its owned staging.
    {
        auto unused = OwnReadback(std::make_unique<FakeStaging>(destroyed, invalidated), 300,
                                 [](std::span<const std::uint8_t>) { assert(false); });
        (void)unused;
    }
    assert(destroyed == 2);
    std::puts("Lighting diagnostics: bounded sampling, copy bounds, tile parsing and deferred ownership PASS");
}
