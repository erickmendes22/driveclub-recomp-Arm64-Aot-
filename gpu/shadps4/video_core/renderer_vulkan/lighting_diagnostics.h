// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <utility>

namespace Vulkan::LightingDiagnostics {

inline constexpr std::uint64_t MaxCaptureBytes = 1u << 20;
inline constexpr std::uint32_t TileBytes = 100;
inline constexpr std::uint32_t TileCapacity = 24;

// Read the same constant snapshot that is submitted to the compute shader.
struct Grid {
    std::uint32_t width{}, height{};
    constexpr std::uint64_t Tiles() const {
        if (!width || !height || width > 8192 || height > 8192) return 0;
        return ((width + 15) / 16) * ((height + 15) / 16);
    }
    constexpr std::uint64_t Bytes() const { return Tiles() * TileBytes; }
};

inline Grid ReadGrid(const void* constants, std::uint64_t bytes) {
    if (!constants || bytes < 24 * sizeof(std::uint32_t)) return {};
    const auto* data = static_cast<const std::uint8_t*>(constants);
    Grid grid;
    std::memcpy(&grid.width, data + 22 * sizeof(std::uint32_t), sizeof(grid.width));
    std::memcpy(&grid.height, data + 23 * sizeof(std::uint32_t), sizeof(grid.height));
    return grid;
}

struct Key {
    std::uint64_t shader{};
    std::uint32_t slot{}, width{}, height{};
    bool operator==(const Key&) const = default;
};

// Independent keys keep small reflection passes from using the main scene's
// allowance. Capacity and milestones bound both work and log volume per session.
template <std::size_t Capacity, bool IncludeLaterSamples = false>
class Budget {
public:
    bool Observe(const Key& key, std::uint64_t& observation) {
        for (auto& entry : entries) {
            if (entry.used && entry.key == key) {
                observation = ++entry.observations;
                return observation == 64 ||
                       (IncludeLaterSamples && observation <= 2400 && observation % 600 == 0);
            }
        }
        for (auto& entry : entries) {
            if (!entry.used) {
                entry = {key, 1, true};
                observation = 1;
                return true;
            }
        }
        observation = 0;
        return false;
    }

private:
    struct Entry {
        Key key;
        std::uint64_t observations{};
        bool used{};
    };
    std::array<Entry, Capacity> entries{};
};

inline std::uint64_t CaptureBytes(std::uint64_t buffer_bytes, std::uint64_t offset,
                                  std::uint64_t binding_bytes, std::uint64_t required) {
    if (offset > buffer_bytes) {
        return 0;
    }
    return std::min({buffer_bytes - offset, binding_bytes,
                     required ? required : binding_bytes, MaxCaptureBytes}) & ~std::uint64_t{3};
}

struct Summary {
    std::uint32_t tiles{}, nonempty{}, over_capacity{}, max_count{};
    std::array<std::uint32_t, 4> first_counts{};
};

// Counts are raw observations of the existing 100-byte tile layout. A count
// above the expected 24 IDs is evidence to inspect, not a diagnosis of pixels.
inline Summary Summarize(std::span<const std::uint8_t> bytes, std::uint64_t expected_tiles) {
    Summary result;
    const auto tiles = std::min<std::uint64_t>(bytes.size() / TileBytes, expected_tiles);
    result.tiles = static_cast<std::uint32_t>(tiles);
    for (std::uint32_t tile = 0; tile < result.tiles; ++tile) {
        std::uint32_t count{};
        std::memcpy(&count, bytes.data() + std::size_t(tile) * TileBytes, sizeof(count));
        result.nonempty += count != 0;
        result.over_capacity += count > TileCapacity;
        result.max_count = std::max(result.max_count, count);
        if (tile < result.first_counts.size()) {
            result.first_counts[tile] = count;
        }
    }
    return result;
}

// The deferred operation owns the staging allocation, never the rasterizer or
// source buffer. The scheduler calls it only after the transfer's tick finishes.
template <typename Buffer, typename Report>
auto OwnReadback(std::unique_ptr<Buffer> staging, std::uint64_t bytes, Report report) {
    return [staging = std::move(staging), bytes, report = std::move(report)]() mutable {
        staging->Invalidate(0, bytes);
        report(std::span<const std::uint8_t>{staging->mapped_data.data(),
                                            static_cast<std::size_t>(bytes)});
    };
}

} // namespace Vulkan::LightingDiagnostics
