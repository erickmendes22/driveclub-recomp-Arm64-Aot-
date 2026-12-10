#!/usr/bin/env python3
"""Execute the production fault-parser GLSL and bounded CPU readback loop.

The integer-only shader runs as C++ with checked buffer views. The host/device
views are separate in the noncoherent cases, so the production Flush/Invalidate
calls must transfer both the reset counter and the resulting fault records.
"""
from pathlib import Path
import argparse
import os
import re
import subprocess
import tempfile


def block(text, marker):
    start = text.index(marker)
    brace = text.index("{", start)
    depth, end = 1, brace + 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def main():
    root = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser()
    parser.add_argument("--cxx", default=os.environ.get("CXX", "c++"))
    parser.add_argument("--shader", type=Path, default=root /
                        "gpu/shadps4/video_core/host_shaders/fault_buffer_process.comp")
    parser.add_argument("--manager", type=Path, default=root /
                        "gpu/shadps4/video_core/buffer_cache/fault_manager.cpp")
    args = parser.parse_args()
    shader, manager = args.shader.read_text(), args.manager.read_text()
    gpu_slots = re.search(r"const uint MAX_PAGE_FAULTS = (\d+);", shader).group(1)
    cpu_slots = re.search(r"constexpr size_t MaxPageFaults = (\d+);", manager).group(1)
    function = block(shader, "void main()").replace("void main()", "void ShaderInvocation()")
    count = re.search(r"const u32 fault_count = [^;]+;", manager).group(0)
    reported = re.search(r"const u32 reported_count = [^;]+;", manager)
    reset = re.search(r"std::memset\(mapped, 0, PageFaultAreaSize\);", manager).group(0)
    flush = re.search(r"download_buffer\.Flush\(offset, PageFaultAreaSize\);", manager)
    invalidate = re.search(r"download_buffer\.Invalidate\(offset, PageFaultAreaSize\);", manager)
    read_loop = block(manager, "for (u32 i = 1; i <= fault_count; ++i)")
    resolve = block(manager, "fault_ranges.ForEach([&](VAddr start, VAddr end)") + ");"
    harness = r'''
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <set>
#include <stdexcept>
#include <vector>
using uint = std::uint32_t; using u32 = uint; using u64 = std::uint64_t; using VAddr = u64;
constexpr uint MAX_PAGE_FAULTS = GPU_SLOTS, MaxPageFaults = CPU_SLOTS;
constexpr uint PageFaultAreaSize = MaxPageFaults * sizeof(u64);
uint CACHING_PAGEBITS = 12;
u64 sparse_pagesize = 1u << 12;
struct { uint x; } gl_GlobalInvocationID;
std::vector<uint> fault_buffer;
struct DownloadBuffer {
    std::array<uint, MaxPageFaults * 2> host{}, device{};
    bool coherent = false;
    auto& Gpu() { return coherent ? host : device; }
    struct Word {
        DownloadBuffer& owner; uint index;
        void operator=(u64 value) {
            owner.Gpu().at(index * 2) = uint(value);
            owner.Gpu().at(index * 2 + 1) = uint(value >> 32);
        }
    };
    Word operator[](uint index) { return {*this, index}; }
    void Flush(uint offset, uint size) {
        if (offset != 0 || size != PageFaultAreaSize) throw std::runtime_error("bad flush range");
        if (!coherent) device = host;
    }
    void Invalidate(uint offset, uint size) {
        if (offset != 0 || size != PageFaultAreaSize) throw std::runtime_error("bad invalidate range");
        if (!coherent) host = device;
    }
} download_buffer;
struct Gpu32 { uint& operator[](uint i) { return download_buffer.Gpu().at(i); } } download_buffer32;
struct CheckedHostRead {
    u64 operator[](uint i) const {
        return u64(download_buffer.host.at(i * 2)) | (u64(download_buffer.host.at(i * 2 + 1)) << 32);
    }
} fault_buf;
uint atomicAdd(uint& target, uint value) { const uint old = target; target += value; return old; }
uint findLSB(uint word) { return std::countr_zero(word); }
SHADER
#define LOG_INFO(...) ((void)0)
#define ASSERT_MSG(condition, ...) do { if (!(condition)) throw std::runtime_error("fault range too large"); } while (false)
struct FaultRanges {
    std::set<u64> pages;
    std::vector<u64> batch;
    void Clear() { batch.clear(); }
    void Add(u64 address, u64 size) {
        if (size != sparse_pagesize || address % size) throw std::runtime_error("bad fault address");
        if (!pages.insert(address / size).second) throw std::runtime_error("page queued twice");
        batch.push_back(address);
    }
    template<class Fn> void ForEach(Fn&& fn) {
        for (u64 address : batch) fn(address, address + sparse_pagesize);
    }
} fault_ranges;
struct BufferCache {
    enum class BufferRequest { AllowStream, RequireResident };
    std::set<u64> resolved;
    int ObtainBuffer(u64 address, u64 size, bool written, bool texel = false,
                     BufferRequest request = BufferRequest::AllowStream) {
        // The real BufferCache test checks that this request reaches its arena.
        // Here the actual FaultManager callback must ask for that persistent
        // residency without pretending the read is a write or a texel buffer.
        if (written || texel || request != BufferRequest::RequireResident || size != sparse_pagesize)
            throw std::runtime_error("BDA fault callback did not request read-only arena residency");
        resolved.insert(address / size);
        return 0;
    }
} buffer_cache;
int main() {
    uint cases = 0, overflow_batches = 0;
    try {
        for (uint bits : {12u, 14u, 16u}) for (bool coherent : {false, true})
        for (bool reverse : {false, true}) for (uint count : {0u, 1u, 32u, 1023u, 1024u, 1056u, 4097u}) {
            CACHING_PAGEBITS = bits; sparse_pagesize = u64(1) << bits;
            download_buffer.coherent = coherent;
            download_buffer.host.fill(0xccccccccu); download_buffer.device.fill(0xddddddddu);
            fault_ranges.pages.clear();
            buffer_cache.resolved.clear();
            // Spread faults across word boundaries, leaving non-faulted gaps.
            std::set<u64> expected;
            fault_buffer.assign((count * 3 + 17 + 31) / 32, 0);
            for (uint i = 0; i < count; ++i) {
                const uint page = 17 + i * 3;
                expected.insert(page); fault_buffer.at(page / 32) |= 1u << (page % 32);
            }
            bool drained = false;
            for (uint batch = 0; batch < 32; ++batch) {
                [[maybe_unused]] constexpr uint offset = 0;
                void* mapped = download_buffer.host.data();
                RESET
                FLUSH
                for (uint i = 0; i < fault_buffer.size(); ++i) {
                    gl_GlobalInvocationID.x = reverse ? uint(fault_buffer.size() - 1 - i) : i;
                    ShaderInvocation();
                }
                INVALIDATE
                fault_ranges.Clear();
                REPORTED
                COUNT
                READ_LOOP
                RESOLVE
                overflow_batches += fault_buf[0] >= MaxPageFaults;
                if (std::ranges::all_of(fault_buffer, [](uint word) { return word == 0; })) {
                    drained = true; break;
                }
            }
            if (!drained || fault_ranges.pages != expected || buffer_cache.resolved != expected)
                throw std::runtime_error("not every reported page survived the bounded drain");
            ++cases;
        }
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL after %u cases: %s\n", cases, error.what());
        return 1;
    }
    std::printf("PASS: %u production BDA fault-drain cases; %u overflow batches retained every page; coherent/noncoherent readbacks and resident 4/16/64 KiB pages\n",
                cases, overflow_batches);
}
'''
    replacements = {
        "GPU_SLOTS": gpu_slots, "CPU_SLOTS": cpu_slots, "SHADER": function,
        "RESET": reset, "FLUSH": flush.group(0) if flush else "",
        "INVALIDATE": invalidate.group(0) if invalidate else "",
        "REPORTED": reported.group(0) if reported else "", "COUNT": count,
        "READ_LOOP": read_loop,
        "RESOLVE": resolve,
    }
    for key, value in replacements.items():
        harness = harness.replace(key, value)
    with tempfile.TemporaryDirectory(prefix="driveclub-bda-fault-") as temporary:
        source, binary = Path(temporary) / "fault.cpp", Path(temporary) / "fault"
        source.write_text(harness)
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror",
                        str(source), "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
