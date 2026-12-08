#!/usr/bin/env python3
"""Exercise production sparse-buffer tracking and copies with aliased backing bytes.

The command transport is controlled, but Runtime methods and BarrierTracker are
compiled verbatim. The fake Vulkan endpoint rejects physically overlapping copy
regions and unsynchronized accesses, then compares actual bytes to a snapshot
reference. --emit-runtime also supplies the same methods to real Vulkan tests.
"""
import argparse
from pathlib import Path
import subprocess
import tempfile


METHODS = (
    "AddressRange Runtime::BufferAccessRange(",
    "Runtime::BufferCopyHazards Runtime::CheckBufferCopyHazards(",
    "void Runtime::CopyBuffer(",
    "bool Runtime::IsBufferAccessed(",
    "void Runtime::AccessBuffer(",
    "void Runtime::FlushBarriers(",
)


def extract_runtime_functions(source_text, include_flush=True):
    result = []
    for signature in METHODS:
        if signature not in source_text:  # old revisions lack the new identity/check methods
            continue
        if not include_flush and "FlushBarriers" in signature:
            continue
        start = source_text.index(signature)
        opening = source_text.index("{", start)
        depth = 1
        end = opening + 1
        while depth:
            depth += (source_text[end] == "{") - (source_text[end] == "}")
            end += 1
        result.append(source_text[start:end])
    return "\n\n".join(result) + "\n"


HARNESS = r'''
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <random>
#include <span>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/renderer_vulkan/vk_barrier_tracker.h"
VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE
#define ASSERT_MSG(condition, ...) do { if (!(condition)) throw std::runtime_error(#__VA_ARGS__); } while (0)
#define LOG_INFO(...) ((void)0)
namespace BbToggle {
enum Toggle { CoarseReadTracking, AccessMemo };
bool disabled[2]{};
bool Disabled(Toggle toggle) { return disabled[toggle]; }
}
namespace fmt {
template<class... T> std::string format(const char*, T&&...) { return {}; }
}
namespace Test {
void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
struct Memory { std::unordered_map<u64, u8> bytes; };
struct Access { Memory* memory; u64 first, last; bool write; };
std::vector<Access> pending;
std::string gpu_error;
unsigned barriers{}, image_barriers{}, copies{};
bool Overlap(u64 a, u64 a_size, u64 b, u64 b_size) {
    return a < b + b_size && b < a + a_size;
}
}
namespace VideoCore {
enum class MemoryType { DeviceLocal, HostUncached, Sparse };
struct Buffer {
    u64 cpu_addr{}, size_bytes{};
    MemoryType mem_type{MemoryType::DeviceLocal};
    std::shared_ptr<Test::Memory> backing;
    u64 physical_offset{};
    explicit Buffer(u64 size, MemoryType type = MemoryType::DeviceLocal, u64 guest = 0,
                    std::shared_ptr<Test::Memory> memory = {}, u64 physical = 0)
        : cpu_addr(guest), size_bytes(size), mem_type(type),
          backing(memory ? std::move(memory) : std::make_shared<Test::Memory>()),
          physical_offset(physical) {}
    vk::Buffer Handle() const { return vk::Buffer{reinterpret_cast<VkBuffer>(const_cast<Buffer*>(this))}; }
    u64 SizeBytes() const { return size_bytes; }
};
}
namespace Test {
VideoCore::Buffer& Get(VkBuffer buffer) { return *reinterpret_cast<VideoCore::Buffer*>(buffer); }
u8 Read(const VideoCore::Buffer& buffer, u64 offset) {
    const auto at = buffer.backing->bytes.find(buffer.physical_offset + offset);
    return at == buffer.backing->bytes.end() ? 0 : at->second;
}
void Write(VideoCore::Buffer& buffer, u64 offset, u8 value) {
    buffer.backing->bytes[buffer.physical_offset + offset] = value;
}
void Initialize(VideoCore::Buffer& buffer, u64 start, u64 size, u8 seed = 17) {
    for (u64 i = 0; i < size; ++i) Write(buffer, start + i, u8(seed + i * 23));
}
std::vector<u8> Snapshot(const VideoCore::Buffer& buffer, u64 offset, u64 size) {
    std::vector<u8> result(size);
    for (u64 i = 0; i < size; ++i) result[i] = Read(buffer, offset + i);
    return result;
}
void BarrierImpl(const VkDependencyInfo* info) {
    if (!info->memoryBarrierCount) {
        Require(info->imageMemoryBarrierCount > 0, "empty Vulkan dependency");
        ++image_barriers;
        return;
    }
    Require(info->memoryBarrierCount == 1, "copy hazard lacks global memory barrier");
    const auto& barrier = info->pMemoryBarriers[0];
    Require(barrier.srcStageMask != 0 &&
                (barrier.dstStageMask & VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT),
            "inadequate copy execution barrier");
    Require((barrier.dstAccessMask & VK_ACCESS_2_MEMORY_READ_BIT) &&
                (barrier.dstAccessMask & VK_ACCESS_2_MEMORY_WRITE_BIT),
            "inadequate destination access scope");
    for (const auto& access : pending) {
        if (access.write) {
            Require(barrier.srcAccessMask & (VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT),
                    "inadequate source write scope");
        }
    }
    pending.clear();
    ++barriers;
}
VKAPI_ATTR void VKAPI_CALL Barrier(VkCommandBuffer, const VkDependencyInfo* info) {
    try { BarrierImpl(info); }
    catch (const std::exception& error) { gpu_error = error.what(); }
}
void CopyImpl(VkBuffer src_handle, VkBuffer dst_handle, u32 count, const VkBufferCopy* regions) {
    Require(count != 0, "zero Vulkan regionCount");
    auto& src = Get(src_handle);
    auto& dst = Get(dst_handle);
    for (u32 i = 0; i < count; ++i) {
        const auto& r = regions[i];
        Require(r.size && r.srcOffset <= src.SizeBytes() && r.size <= src.SizeBytes() - r.srcOffset &&
                    r.dstOffset <= dst.SizeBytes() && r.size <= dst.SizeBytes() - r.dstOffset,
                "invalid Vulkan copy range");
        for (u32 j = 0; j < count; ++j) {
            if (src.backing == dst.backing) {
                Require(!Overlap(src.physical_offset + r.srcOffset, r.size,
                                 dst.physical_offset + regions[j].dstOffset, regions[j].size),
                        "VUID-vkCmdCopyBuffer-pRegions-00117: physical source/destination overlap");
            }
            if (i != j) {
                Require(!Overlap(r.dstOffset, r.size, regions[j].dstOffset, regions[j].size),
                        "overlapping destinations in one copy command");
            }
        }
        for (const auto& access : pending) {
            if (access.memory == src.backing.get() && access.write) {
                Require(!Overlap(access.first, access.last - access.first,
                                 src.physical_offset + r.srcOffset, r.size), "missing RAW barrier");
            }
            if (access.memory == dst.backing.get()) {
                Require(!Overlap(access.first, access.last - access.first,
                                 dst.physical_offset + r.dstOffset, r.size), "missing WAR/WAW barrier");
            }
        }
    }
    for (u32 i = 0; i < count; ++i) {
        const auto& r = regions[i];
        for (u64 byte = 0; byte < r.size; ++byte) Write(dst, r.dstOffset + byte, Read(src, r.srcOffset + byte));
        pending.push_back({src.backing.get(), src.physical_offset + r.srcOffset,
                           src.physical_offset + r.srcOffset + r.size, false});
        pending.push_back({dst.backing.get(), dst.physical_offset + r.dstOffset,
                           dst.physical_offset + r.dstOffset + r.size, true});
    }
    ++copies;
}
VKAPI_ATTR void VKAPI_CALL Copy(VkCommandBuffer, VkBuffer src_handle, VkBuffer dst_handle,
                               u32 count, const VkBufferCopy* regions) {
    try { CopyImpl(src_handle, dst_handle, count, regions); }
    catch (const std::exception& error) { gpu_error = error.what(); }
}
struct Scheduler {
    std::vector<std::function<void(vk::CommandBuffer)>> commands;
    void EndRendering() {}
    template<class F> void Record(F command) { commands.emplace_back(std::move(command)); }
    template<class T> std::vector<T> RecordData(std::span<const T> data) {
        return {data.begin(), data.end()};
    }
    void Drain() {
        auto work = std::move(commands);
        commands.clear();
        for (auto& command : work) {
            command(vk::CommandBuffer{reinterpret_cast<VkCommandBuffer>(1)});
            if (!gpu_error.empty()) throw std::runtime_error(std::exchange(gpu_error, {}));
        }
    }
};
struct Pool {
    struct Ref { VideoCore::Buffer* buffer; u64 offset; };
    std::vector<std::unique_ptr<VideoCore::Buffer>> buffers;
    std::vector<u64> requests;
    u64 maximum = ~0ULL;
    Ref Request(u64 size, VideoCore::MemoryType type, u64 alignment = 0) {
        Require(size && size <= maximum, "scratch allocated a bounding span instead of packed bytes");
        Require(type == VideoCore::MemoryType::DeviceLocal, "scratch is not device local");
        Require(alignment <= 4, "unexpected scratch alignment");
        requests.push_back(size);
        // Nonzero pool offset detects a common error in scratch copy rewriting.
        buffers.push_back(std::make_unique<VideoCore::Buffer>(size + 20));
        return {buffers.back().get(), 20};
    }
};
}
namespace Vulkan {
struct GpuProfiler {
    static GpuProfiler* Get() { return nullptr; }
    bool Records(Test::Scheduler*) { return false; }
    u64 Current() { return 0; }
    template<class F> void Mark(u64, F) {}
    void Resume(u64) {}
};
class Runtime {
public:
    struct BufferCopyHazards { bool source_destination{}, destinations{}; };
    static AddressRange BufferAccessRange(const VideoCore::Buffer*, u64, u64);
    static BufferCopyHazards CheckBufferCopyHazards(const VideoCore::Buffer*, const VideoCore::Buffer*,
                                                   std::span<const vk::BufferCopy>);
    void CopyBuffer(const VideoCore::Buffer*, const VideoCore::Buffer*, std::span<const vk::BufferCopy>);
    bool IsBufferAccessed(const VideoCore::Buffer*, u64, u64, bool = false);
    void AccessBuffer(const VideoCore::Buffer*, u64, u64, vk::PipelineStageFlags2, vk::AccessFlags2);
    void FlushBarriers(bool include_buffers = true);
    void BeforeImageAccess() {}
    Test::Scheduler scheduler;
    Test::Pool staging_pool;
    BarrierTracker barrier_tracker;
    std::vector<vk::ImageMemoryBarrier2> image_barriers;
    vk::MemoryBarrier2 memory_barrier{
        .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .dstAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite};
    struct AccessMemo { u64 resource, start, end; u32 epoch, access; };
    std::array<AccessMemo, 512> access_memo{};
    u32 access_epoch = 1;
    void (*sparse_write_hook)(void*, VAddr, u64) = nullptr;
    void* sparse_write_context = nullptr;
};
@RUNTIME@
}
using Test::Require;
using VideoCore::Buffer;
using VideoCore::MemoryType;
using Vulkan::Runtime;

void CheckCopies(Runtime& runtime, Buffer& src, Buffer& dst, std::span<const vk::BufferCopy> regions) {
    std::vector<std::vector<u8>> snapshots;
    auto expected = dst.backing->bytes;
    for (const auto& r : regions) snapshots.push_back(Test::Snapshot(src, r.srcOffset, r.size));
    for (size_t i = 0; i < regions.size(); ++i) {
        for (u64 byte = 0; byte < regions[i].size; ++byte) {
            expected[dst.physical_offset + regions[i].dstOffset + byte] = snapshots[i][byte];
        }
    }
    runtime.CopyBuffer(&src, &dst, regions);
    runtime.scheduler.Drain();
    Require(dst.backing->bytes == expected, "copy bytes differ from complete pre-write snapshot");
}
int main(int argc, char** argv) {
    VULKAN_HPP_DEFAULT_DISPATCHER.vkCmdPipelineBarrier2 = Test::Barrier;
    VULKAN_HPP_DEFAULT_DISPATCHER.vkCmdCopyBuffer = Test::Copy;
    unsigned passed = 0, failed = 0;
    const auto run = [&](const char* name, auto test) {
        if (argc > 1 && std::string(name).find(argv[1]) == std::string::npos) return;
        Test::pending.clear(); Test::gpu_error.clear();
        Test::barriers = Test::image_barriers = Test::copies = 0;
        try { test(); ++passed; }
        catch (const std::exception& error) { ++failed; std::printf("FAIL %s: %s\n", name, error.what()); }
    };
    run("image-only transitions preserve unrelated buffer writes", [] {
        Runtime runtime;
        Buffer src(1024), dst(1024);
        Test::Initialize(src, 0, 512);
        Test::pending.push_back({src.backing.get(), 0, 511, true});
        runtime.AccessBuffer(&src, 0, 512, vk::PipelineStageFlagBits2::eCopy,
                             vk::AccessFlagBits2::eTransferWrite);
        runtime.image_barriers.emplace_back();
        runtime.FlushBarriers(false);
        runtime.scheduler.Drain();
        Require(Test::image_barriers == 1 && Test::barriers == 0,
                "an image dependency flushed an unrelated buffer");
        Require(runtime.IsBufferAccessed(&src, 0, 512),
                "image dependency lost an outstanding buffer write");
        Require(runtime.image_barriers.empty(), "image dependency remained pending");
        const std::array copy{vk::BufferCopy{.srcOffset = 0, .dstOffset = 16, .size = 512}};
        CheckCopies(runtime, src, dst, copy);
        Require(Test::barriers == 1, "subsequent buffer consumer missed its dependency");
    });
    run("sparse migration RAW and WAR identity", [] {
        for (unsigned flags = 0; flags < 4; ++flags) {
            BbToggle::disabled[0] = flags & 1; BbToggle::disabled[1] = flags & 2;
            Runtime runtime;
            Buffer old(8192, MemoryType::Sparse, 0x6000);
            Buffer migrated(16384, MemoryType::Sparse, 0x4000, old.backing);
            Buffer ordinary(16384);
            runtime.AccessBuffer(&old, 32, 32, vk::PipelineStageFlagBits2::eCopy,
                                 vk::AccessFlagBits2::eTransferWrite);
            Require(runtime.IsBufferAccessed(&migrated, 0x2020, 32), "missed write through old sparse handle");
            Require(!runtime.IsBufferAccessed(&migrated, 32, 32), "same offsets are different guest bytes");
            Require(!runtime.IsBufferAccessed(&ordinary, 0x2020, 32), "ordinary allocation aliased guest VA");
            runtime.FlushBarriers();
            runtime.AccessBuffer(&old, 32, 32, vk::PipelineStageFlagBits2::eCopy,
                                 vk::AccessFlagBits2::eTransferRead);
            Require(!runtime.IsBufferAccessed(&migrated, 0x2020, 32), "read/read gained dependency");
            Require(runtime.IsBufferAccessed(&migrated, 0x2020, 32, true), "missed sparse WAR dependency");
        }
        BbToggle::disabled[0] = BbToggle::disabled[1] = false;
    });
    run("zero regions are no-ops", [] {
        Runtime runtime; Buffer buffer(64);
        runtime.AccessBuffer(&buffer, 0, 0, vk::PipelineStageFlagBits2::eCopy, vk::AccessFlagBits2::eTransferWrite);
        Require(!runtime.IsBufferAccessed(&buffer, 1, 1), "empty access covered unrelated bytes");
        Require(!runtime.IsBufferAccessed(&buffer, 0, 0), "empty query found hazard");
        runtime.CopyBuffer(nullptr, nullptr, {});
        const std::array<vk::BufferCopy, 1> empty{{{0, 0, 0}}};
        runtime.CopyBuffer(&buffer, &buffer, empty);
        runtime.scheduler.Drain();
        Require(Test::copies == 0 && runtime.staging_pool.requests.empty(), "empty copy allocated or dispatched");
    });
    run("readback invalidation follows sparse writes even on memo hits", [] {
        Runtime runtime;
        Buffer old(8192, MemoryType::Sparse, 0x6000);
        Buffer migrated(16384, MemoryType::Sparse, 0x4000, old.backing);
        Buffer ordinary(64);
        std::vector<std::pair<VAddr, u64>> writes;
        runtime.sparse_write_context = &writes;
        runtime.sparse_write_hook = [](void* context, VAddr address, u64 size) {
            static_cast<decltype(writes)*>(context)->emplace_back(address, size);
        };
        constexpr auto copy = vk::PipelineStageFlagBits2::eCopy;
        constexpr auto write = vk::AccessFlagBits2::eTransferWrite;
        runtime.AccessBuffer(&old, 32, 16, copy, write);
        runtime.AccessBuffer(&migrated, 0x2020, 16, copy, write);
        runtime.AccessBuffer(&ordinary, 32, 16, copy, write);
        runtime.AccessBuffer(&old, 32, 16, copy, vk::AccessFlagBits2::eTransferRead);
        Require(writes == std::vector<std::pair<VAddr, u64>>{{0x6020, 16}, {0x6020, 16}},
                "a real sparse write missed invalidation or a read invalidated the copy");
    });
    run("migration actual copy barrier", [] {
        Runtime runtime; Buffer upload(64), output(64);
        Buffer old(64, MemoryType::Sparse, 0x6000);
        Buffer migrated(0x2040, MemoryType::Sparse, 0x4000, old.backing);
        old.physical_offset = 0x2000;
        Test::Initialize(upload, 0, 64);
        const std::array<vk::BufferCopy, 1> write{{{0, 0, 64}}}, read{{{0x2000, 0, 64}}};
        runtime.CopyBuffer(&upload, &old, write);
        runtime.CopyBuffer(&migrated, &output, read);
        runtime.scheduler.Drain();
        Require(Test::Snapshot(upload, 0, 64) == Test::Snapshot(output, 0, 64), "migration copy lost bytes");
        Require(Test::barriers == 1, "migration read did not receive one memory dependency");
    });
    run("DMA read waits for upload and orders later overwrite", [] {
        Runtime runtime; Buffer upload(64), replacement(64);
        Buffer old(64, MemoryType::Sparse, 0x6000);
        Buffer migrated(0x2040, MemoryType::Sparse, 0x4000, old.backing);
        old.physical_offset = 0x2000;
        Test::Initialize(upload, 0, 64); Test::Initialize(replacement, 0, 64, 97);
        const std::array<vk::BufferCopy, 1> first{{{0, 0, 64}}}, second{{{0, 0x2000, 64}}};
        runtime.CopyBuffer(&upload, &old, first);
        Require(runtime.IsBufferAccessed(&migrated, 0x2000, 64), "DMA missed prior upload");
        runtime.FlushBarriers();
        runtime.scheduler.Record([&](vk::CommandBuffer) {
            Test::pending.push_back({old.backing.get(), 0x2000, 0x2040, false});
        });
        runtime.AccessBuffer(&old, 0, 64, vk::PipelineStageFlagBits2::eComputeShader,
                             vk::AccessFlagBits2::eShaderRead);
        Require(!runtime.IsBufferAccessed(&migrated, 0x2000, 64), "DMA read/read gained dependency");
        Require(runtime.IsBufferAccessed(&migrated, 0x2000, 64, true), "overwrite missed prior DMA read");
        runtime.CopyBuffer(&replacement, &migrated, second);
        runtime.scheduler.Drain();
        Require(Test::barriers == 2, "DMA upload/read/overwrite dependencies missing");
        Require(Test::Snapshot(old, 0, 64) == Test::Snapshot(replacement, 0, 64), "DMA overwrite lost data");
    });
    run("ordinary disjoint buffers avoid scratch", [] {
        Runtime runtime; Buffer src(64), dst(64); Test::Initialize(src, 0, 64);
        const std::array<vk::BufferCopy, 1> regions{{{0, 0, 64}}};
        CheckCopies(runtime, src, dst, regions);
        Require(runtime.staging_pool.requests.empty(), "independent allocations used scratch");
    });
    run("same buffer forward overlap", [] {
        Runtime runtime; Buffer buffer(64); Test::Initialize(buffer, 0, 64);
        const std::array<vk::BufferCopy, 1> regions{{{0, 4, 27}}};
        CheckCopies(runtime, buffer, buffer, regions);
        Require(runtime.staging_pool.requests == std::vector<u64>{28}, "scratch did not preserve unaligned size");
    });
    run("same buffer backward overlap", [] {
        Runtime runtime; Buffer buffer(64); Test::Initialize(buffer, 0, 64);
        const std::array<vk::BufferCopy, 1> regions{{{4, 0, 27}}};
        CheckCopies(runtime, buffer, buffer, regions);
    });
    run("cross-region swap snapshots all sources", [] {
        Runtime runtime; Buffer buffer(64); Test::Initialize(buffer, 0, 64);
        const std::array<vk::BufferCopy, 2> regions{{{0, 16, 16}, {16, 0, 16}}};
        CheckCopies(runtime, buffer, buffer, regions);
    });
    run("distinct sparse handles physical overlap", [] {
        Runtime runtime; Buffer old(64, MemoryType::Sparse, 0x6000);
        Buffer migrated(0x2040, MemoryType::Sparse, 0x4000, old.backing);
        old.physical_offset = 0x2000; Test::Initialize(old, 0, 64);
        const std::array<vk::BufferCopy, 1> regions{{{0, 0x2004, 28}}};
        CheckCopies(runtime, old, migrated, regions);
    });
    run("distant ranges pack bounded scratch", [] {
        constexpr u64 distant = 1ull << 33;
        Runtime runtime; runtime.staging_pool.maximum = 8;
        Buffer buffer(distant + 64, MemoryType::Sparse, 0x1000000000);
        Test::Initialize(buffer, 0, 4, 17); Test::Initialize(buffer, distant, 4, 73);
        const std::array<vk::BufferCopy, 2> regions{{{0, distant, 4}, {distant, 0, 4}}};
        CheckCopies(runtime, buffer, buffer, regions);
        Require(runtime.staging_pool.requests == std::vector<u64>{8}, "scratch follows sparse bounding span");
    });
    run("disjoint ranges inside overlapping bounds", [] {
        Runtime runtime; Buffer buffer(4096, MemoryType::Sparse, 0x100000);
        Test::Initialize(buffer, 0, 4); Test::Initialize(buffer, 4000, 4, 91);
        const std::array<vk::BufferCopy, 2> regions{{{0, 128, 4}, {4000, 64, 4}}};
        CheckCopies(runtime, buffer, buffer, regions);
        Require(runtime.staging_pool.requests.empty(), "bounding boxes caused false overlap");
    });
    run("overlapping destinations retain order", [] {
        Runtime runtime; Buffer src(64), dst(64); Test::Initialize(src, 0, 64);
        const std::array<vk::BufferCopy, 2> regions{{{0, 0, 16}, {16, 4, 16}}};
        CheckCopies(runtime, src, dst, regions);
        Require(Test::copies == 2 && Test::barriers == 1, "destination writes were not serialized");
        Require(runtime.staging_pool.requests.empty(), "disjoint sources required no snapshot");
    });
    run("overlapping sources and destinations", [] {
        Runtime runtime; Buffer buffer(64); Test::Initialize(buffer, 0, 64);
        const std::array<vk::BufferCopy, 2> regions{{{0, 4, 16}, {16, 8, 16}}};
        CheckCopies(runtime, buffer, buffer, regions);
    });
    for (bool backwards : {false, true}) {
        run(backwards ? "large shift towards higher offsets" : "large shift towards lower offsets", [backwards] {
            Runtime runtime; Buffer buffer(64); Test::Initialize(buffer, 0, 64);
            const std::array<vk::BufferCopy, 1> regions{{
                {backwards ? 0u : 24u, backwards ? 24u : 0u, 32u},
            }};
            CheckCopies(runtime, buffer, buffer, regions);
            Require(Test::copies == 2 && Test::barriers == 1, "overlap did not use two ordered commands");
            Require(runtime.staging_pool.requests.empty(), "ordered copy allocated scratch");
        });
    }
    run("invalid range rejected before recording", [] {
        Runtime runtime; Buffer buffer(64);
        const std::array<vk::BufferCopy, 1> regions{{{63, 0, 4}}};
        bool rejected = false;
        try { runtime.CopyBuffer(&buffer, &buffer, regions); }
        catch (const std::runtime_error&) { rejected = true; }
        Require(rejected && runtime.scheduler.commands.empty(), "invalid range reached Vulkan recording");
    });
    run("scratch total overflow rejected", [] {
        Runtime runtime; Buffer buffer(~0ULL);
        const std::array<vk::BufferCopy, 2> regions{{{0, 0, ~0ULL - 3}, {0, 0, 16}}};
        bool rejected = false;
        try { runtime.CopyBuffer(&buffer, &buffer, regions); }
        catch (const std::runtime_error&) { rejected = true; }
        Require(rejected && runtime.staging_pool.requests.empty() && runtime.scheduler.commands.empty(),
                "scratch overflow was truncated or recorded");
    });
    for (unsigned seed = 0; seed < 128; ++seed) {
        const auto label = std::string("snapshot permutation ") + std::to_string(seed);
        run(label.c_str(), [seed] {
            std::mt19937 random(seed);
            Runtime runtime; Buffer buffer(256); Test::Initialize(buffer, 0, 256);
            std::vector<vk::BufferCopy> regions;
            for (unsigned i = 0, count = 1 + random() % 12; i < count; ++i) {
                regions.emplace_back(random() % 128, random() % 128, 1 + random() % 32);
            }
            CheckCopies(runtime, buffer, buffer, regions);
        });
    }
    std::printf("Buffer alias/copy production cases: %u passed, %u failed\n", passed, failed);
    return failed ? 1 : 0;
}
'''


def main():
    root = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, default=root / "gpu/shadps4/video_core/renderer_vulkan/vk_runtime.cpp")
    parser.add_argument("--vulkan-headers", type=Path)
    parser.add_argument("--emit-runtime", type=Path)
    parser.add_argument("--emit-flush", action="store_true", help="include FlushBarriers in --emit-runtime output")
    parser.add_argument("--case", default="")
    args = parser.parse_args()
    methods = extract_runtime_functions(args.source.read_text(), include_flush=not args.emit_runtime or args.emit_flush)
    if args.emit_runtime:
        args.emit_runtime.parent.mkdir(parents=True, exist_ok=True)
        args.emit_runtime.write_text(methods)
        return
    candidates = [args.vulkan_headers, root / "out/android-gpu/prefix/include",
                  root / "out/android-vulkan-sources/Vulkan-Headers/include", Path("/usr/include")]
    headers = next((path for path in candidates if path and (path / "vulkan/vulkan.hpp").is_file()), None)
    if headers is None:
        parser.error("Vulkan headers unavailable; pass --vulkan-headers <include directory>")
    with tempfile.TemporaryDirectory(prefix="driveclub-buffer-alias-") as folder:
        source = Path(folder) / "test.cpp"
        output = Path(folder) / "test"
        source.write_text(HARNESS.replace("@RUNTIME@", methods))
        subprocess.run(["c++", "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unknown-pragmas",
                        "-isystem", str(headers), f"-I{root / 'gpu/shadps4'}", str(source),
                        str(root / "gpu/shadps4/video_core/renderer_vulkan/vk_barrier_tracker.cpp"),
                        "-o", str(output)], check=True)
        subprocess.run([str(output), args.case] if args.case else [str(output)], check=True)


if __name__ == "__main__":
    main()
