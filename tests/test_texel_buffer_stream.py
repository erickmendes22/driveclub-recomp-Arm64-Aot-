#!/usr/bin/env python3
"""Exercise production small-buffer/ring paths and explicit BDA residency.

The two production functions are compiled unchanged against dependency fakes.
Distinct guest/image words expose a host-copy shortcut which bypasses the image
and metadata synchronization required by formatted buffers. Isolated 16-KiB
fault pages must reach the arena path even though ordinary reads of that size
can use the stream. This is a routing regression; it does not emulate Vulkan,
tiling, or a game shader.
"""
from pathlib import Path
import argparse
import os
import subprocess
import tempfile


def function(text, signature):
    start = text.index(signature)
    brace = text.index("{", start)
    depth, end = 1, brace + 1
    while depth:
        if text[end] == "{":
            depth += 1
        elif text[end] == "}":
            depth -= 1
        end += 1
    return text[start:end]


def main():
    root = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser()
    parser.add_argument("--cxx", default=os.environ.get("CXX", "c++"))
    parser.add_argument("--buffer-source", type=Path, default=root /
                        "gpu/shadps4/video_core/buffer_cache/buffer_cache.cpp")
    parser.add_argument("--rasterizer-source", type=Path, default=root /
                        "gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.cpp")
    args = parser.parse_args()
    buffer_function = function(args.buffer_source.read_text(),
                               "std::pair<const Buffer*, u64> BufferCache::ObtainBuffer(")
    ring_function = function(args.rasterizer_source.read_text(),
                             "void Rasterizer::CollectRingBindings(")
    # The residency request is a new API argument. Old-source negative controls
    # call the previous four-argument API used by FaultManager; no eligibility
    # predicate is duplicated or rewritten in this harness.
    has_residency_request = "BufferRequest request" in buffer_function
    has_ring_sharing = "std::span<const RingBindings>" in ring_function
    harness = r'''
#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <span>
#include <utility>
#include <vector>
using u8 = std::uint8_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using VAddr = u64;
#define BB_PIPE_CHECK(...) ((void)0)
namespace BbToggle {
constexpr u64 DeferredStreamCopies = 1, PreparedResources = 2;
bool deferred = false;
bool Disabled(u64 feature) { return feature == DeferredStreamCopies && !deferred; }
}
namespace BbStats {
std::atomic<u64> buffer_upload_bytes{};
void CheckCeConflict(VAddr, u64, const char*) {}
}
struct Region { u64 stream_count{}, stream_bytes{}, arena_count{}, arena_bytes{}, upload_bytes{}; };
struct Statistics { std::array<Region, 1> regions{}; };
Statistics& Stats() { static Statistics stats; return stats; }
u64 RegionKey(VAddr) { return 0; }
bool BufferStatsEnabled() { return false; }
void PrintBufferStats() {}
void NoteHotUse(VAddr, u32) {}
struct Instance {
    u64 UniformMinAlignment() const { return 1; }
    u64 StorageMinAlignment() const { return 1; }
};
struct Memory {
    std::vector<u8> guest = std::vector<u8>(32768, 0x11);
    unsigned reads = 0;
    void CopySparseMemory(VAddr, u8* target, u64 size) {
        ++reads;
        std::memcpy(target, guest.data(), size);
    }
    u64 ClampRangeSize(VAddr, u64 size) const { return size; }
};
struct CopyItem {
    void (*run)(const CopyItem&);
    void* context;
    u64 source, destination, size, extra;
};
void SmallGuestCopy(CopyItem item) { item.run(item); }
namespace VideoCore {
struct Buffer {
    VAddr cpu_addr = 0x10000;
    std::vector<u8> mapped_data = std::vector<u8>(32768, 0);
    u64 Offset(VAddr address) const { return address - cpu_addr; }
};
struct StreamBuffer : Buffer {
    std::optional<u64> Reserve(u64, u64) { return 0; }
    std::pair<u8*, u64> Map(u64, u64) { return {mapped_data.data(), 0}; }
    void Commit() {}
    void CommitDeferred() {}
};
struct RangeSet { void Add(VAddr, u32) {} void Mark(VAddr, u32) {} };
struct BufferCache {
    static constexpr u64 STREAM_THRESHOLD = 16 * 1024;
    enum class BufferRequest { AllowStream, RequireResident };
    Instance instance;
    Memory backing;
    Memory* memory = &backing;
    StreamBuffer stream_buffer;
    struct StreamMapping { StreamBuffer* buffer; u8* data; u64 offset; };
    StreamMapping MapStream(u64 size, u64 alignment) {
        const auto [data, offset] = stream_buffer.Map(size, alignment);
        return {&stream_buffer, data, offset};
    }
    Buffer arena;
    RangeSet gpu_modified_ranges, gpu_byte_map;
    u32 block_shift = 14;
    bool buffer_gpu_written = false;
    bool image_gpu_written = true;
    bool metadata = false;
    unsigned synchronizations = 0, resident = 0;
    bool IsRegionGpuModified(VAddr, u32) const { return buffer_gpu_written; }
    const Buffer* GetArena(u64, u64) { return &arena; }
    void EnsureResident(const Buffer*, u64, u64) { ++resident; }
    void StampGpuWrite(VAddr, u32) { buffer_gpu_written = true; }
    void SynchronizeMemory(const Buffer*, VAddr, u32 size, bool is_written, bool is_texel) {
        ++synchronizations;
        // Image::GpuModified and buffer write tracking are independent. The real
        // synchronization retile/downloads the GPU image, or expands metadata.
        const u8 current = is_texel && !is_written && metadata ? 0xff
                         : is_texel && !is_written && image_gpu_written ? 0x77 : 0x11;
        std::fill_n(arena.mapped_data.begin(), size, current);
    }
    static void RunGuestCopy(const CopyItem& item) {
        static_cast<BufferCache*>(item.context)->memory->CopySparseMemory(
            item.source, reinterpret_cast<u8*>(item.destination), item.size);
    }
    std::pair<const Buffer*, u64> ObtainBuffer(VAddr, u32, bool, bool BUFFER_REQUEST_PARAMETER);
};
PRODUCTION_BUFFER
}
namespace Shader {
enum class BufferType { Flatbuf };
enum class SwStage { Compute, Vertex };
constexpr size_t NUM_BUFFERS = 16;
struct Info;
struct Sharp {
    VAddr base_address = 0x10000;
    u32 size = 4096;
    u32 GetSize() const { return size; }
};
struct Descriptor {
    bool is_written = false, is_formatted = false, special = false;
    BufferType buffer_type = BufferType::Flatbuf;
    Sharp sharp{};
    bool IsSpecial() const { return special; }
    Sharp GetSharp(const Info&) const { return sharp; }
};
struct Info {
    std::vector<Descriptor> buffers;
    std::vector<u32> flattened_ud_buf;
    u64 pgm_hash = 0;
    SwStage sw_stage = SwStage::Compute;
};
}
namespace boost::container {
template <typename T, size_t N> using static_vector = std::vector<T>;
}
struct Program { Shader::Info info; };
struct PreparedStage {
    Program* program = nullptr;
    u32 num_buffers = 0;
    std::vector<Shader::Sharp> buffer_sharps;
};
struct PreparedDraw { u32 num_stages = 0; std::vector<PreparedStage> stages; };
struct RingBinding {
    u32 index, size;
    u64 offset;
    VAddr address;
    bool host_copy;
    bool shareable = false;
};
namespace GraphicsCompat { inline constexpr bool AndroidBuild = true; }
namespace BbAndroidPerf { std::atomic<u64> draw_constant_bytes_reused{}; }
struct ConstantRing {
    std::vector<u8> bytes = std::vector<u8>(32768, 0);
    u64 position{};
    std::optional<u64> Allocate(u64 size, u64) {
        const auto offset = position;
        position += size;
        return offset;
    }
    u8* Data(u64 offset) { return bytes.data() + offset; }
    u8* HostCopy(u64 offset) { return Data(offset); }
    bool HasHostCopy() const { return false; }
    void Flush(u64, u64) {}
};
struct Rasterizer {
    VideoCore::BufferCache buffer_cache;
    Instance instance;
    Memory* memory = &buffer_cache.backing;
    ConstantRing ring;
    ConstantRing* constant_ring = &ring;
    unsigned pending_writes = 0;
    bool patch_motion = false;
    bool MotionBlurConstants(const Shader::Info&, u32, u64) const { return patch_motion; }
    void CorrectMotionBlur(const Shader::Info&, u8* data, u64) { data[0] = 0x99; }
    static constexpr u64 UnresolvedWrite = ~u64{0};
    void TrackPendingGpuWrite(VAddr, u64, u64 position) {
        assert(position == UnresolvedWrite);
        ++pending_writes;
    }
    bool PendingWriteOverlaps(VAddr, u64) const { return false; }
    using RingBindings = boost::container::static_vector<RingBinding, Shader::NUM_BUFFERS>;
    void CollectRingBindings(const Shader::Info&, const PreparedDraw*, RING_SHARING_PARAMETER
                             RingBindings&);
};
RING_SHARING_SWITCH
PRODUCTION_RING
int main() {
    unsigned cases = 0, failures = 0;
    const auto check = [&](bool condition, const char* name, u32 size) {
        ++cases;
        if (!condition) {
            ++failures;
            std::fprintf(stderr, "FAIL: %s (%u bytes)\n", name, size);
        }
    };
    for (const bool deferred : {false, true}) {
        BbToggle::deferred = deferred;
        for (const u32 size : {4096u, 16384u, 16388u}) {
            for (const bool metadata : {false, true}) {
                VideoCore::BufferCache cache;
                cache.metadata = metadata;
                const auto [buffer, offset] = cache.ObtainBuffer(0x10000, size, false, true);
                const u8 expected = metadata ? 0xff : 0x77;
                check(buffer->mapped_data[offset] == expected &&
                      buffer->mapped_data[offset + size - 1] == expected && cache.synchronizations == 1,
                      metadata ? "formatted metadata is expanded" : "formatted image reads current GPU texels", size);
            }
        }
        VideoCore::BufferCache constants;
        constants.image_gpu_written = false;
        const auto [buffer, offset] = constants.ObtainBuffer(0x10000, 4096, false, false);
        check(buffer == &constants.stream_buffer && buffer->mapped_data[offset] == 0x11 &&
              constants.synchronizations == 0, "ordinary constants retain stream fast path", 4096);
        VideoCore::BufferCache fault;
        fault.image_gpu_written = false;
        const auto [resident_buffer, resident_offset] =
            fault.ObtainBuffer(0x10000, 16384, false, false FAULT_BUFFER_REQUEST);
        check(resident_buffer == &fault.arena && fault.resident == 1 &&
              fault.synchronizations == 1 && !fault.buffer_gpu_written &&
              resident_buffer->mapped_data[resident_offset] == 0x11,
              "isolated 16-KiB BDA fault creates residency without a fake GPU write", 16384);
    }
    for (const bool metadata : {false, true}) {
        Rasterizer raster;
        raster.buffer_cache.metadata = metadata;
        Shader::Info info;
        info.buffers.push_back({.is_formatted = true});
        boost::container::static_vector<RingBinding, Shader::NUM_BUFFERS> bindings;
        raster.CollectRingBindings(info, nullptr, RING_SHARING_ARGUMENT bindings);
        u8 pixel = 0;
        if (!bindings.empty()) {
            pixel = raster.ring.bytes[bindings[0].offset];
        } else {
            const auto [buffer, offset] = raster.buffer_cache.ObtainBuffer(0x10000, 4096, false, true);
            pixel = buffer->mapped_data[offset];
        }
        check(pixel == (metadata ? 0xff : 0x77) && bindings.empty(),
              "ring defers formatted buffers to synchronized binding", 4096);
    }
    Rasterizer raster;
    Shader::Info info;
    info.buffers.push_back({});
    boost::container::static_vector<RingBinding, Shader::NUM_BUFFERS> bindings;
    raster.CollectRingBindings(info, nullptr, RING_SHARING_ARGUMENT bindings);
    check(bindings.size() == 1 && raster.ring.bytes[bindings[0].offset] == 0x11,
          "ordinary constants retain ring fast path", 4096);
#ifdef TEST_RING_SHARING
    const std::array<Rasterizer::RingBindings, 1> earlier{bindings};
    const auto reads_before = raster.memory->reads;
    Rasterizer::RingBindings second;
    raster.CollectRingBindings(info, nullptr, earlier, second);
    check(second.size() == 1 && second[0].offset == bindings[0].offset &&
          raster.memory->reads == reads_before && BbAndroidPerf::draw_constant_bytes_reused == 4096,
          "read-only stages of the same draw share a single immutable snapshot", 4096);
    raster.patch_motion = true;
    second.clear();
    raster.CollectRingBindings(info, nullptr, earlier, second);
    check(second.size() == 1 && second[0].offset != bindings[0].offset &&
          raster.ring.bytes[second[0].offset] == 0x99 && raster.ring.bytes[bindings[0].offset] == 0x11,
          "patched constants keep an independent copy", 4096);
    raster.patch_motion = false;
    second.clear();
    raster.CollectRingBindings(info, nullptr, {}, second);
    check(second.size() == 1 && second[0].offset != bindings[0].offset,
          "independently recorded draws do not reuse a prior packet's snapshot", 4096);
#endif
    for (const bool formatted : {false, true}) {
        bindings.clear(); raster.pending_writes = 0;
        info.buffers[0].is_written = true;
        info.buffers[0].is_formatted = formatted;
        raster.CollectRingBindings(info, nullptr, RING_SHARING_ARGUMENT bindings);
        check(bindings.empty() && raster.pending_writes == 1,
              "GPU writes retain pending-write tracking", 4096);
    }
    std::printf("%s: %u production small-buffer/ring cases, %u failures\n",
                failures ? "FAIL" : "PASS", cases, failures);
    return failures ? 1 : 0;
}
'''
    harness = harness.replace("PRODUCTION_BUFFER", buffer_function).replace("PRODUCTION_RING", ring_function)
    harness = harness.replace("RING_SHARING_PARAMETER",
                              "std::span<const RingBindings>," if has_ring_sharing else "")
    harness = harness.replace("RING_SHARING_ARGUMENT", "{}," if has_ring_sharing else "")
    harness = harness.replace("RING_SHARING_SWITCH",
                              "#define __ANDROID__\n#define TEST_RING_SHARING" if has_ring_sharing else "")
    harness = harness.replace("BUFFER_REQUEST_PARAMETER",
                              ", BufferRequest request = BufferRequest::AllowStream" if has_residency_request else "")
    harness = harness.replace("FAULT_BUFFER_REQUEST",
                              ", VideoCore::BufferCache::BufferRequest::RequireResident" if has_residency_request else "")
    with tempfile.TemporaryDirectory(prefix="driveclub-texel-stream-") as temporary:
        source = Path(temporary) / "texel_stream.cpp"
        binary = Path(temporary) / "texel_stream"
        source.write_text(harness)
        subprocess.run([args.cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
                        str(source), "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
