#!/usr/bin/env python3
"""Check graphics descriptor recording, PM4 dirty ranges and coherent readback tickets."""
from pathlib import Path
import argparse
import os
import subprocess
import tempfile

from test_stencil_plane import function

ROOT = Path(__file__).resolve().parents[1]
RENDER = ROOT / "gpu/shadps4/video_core/renderer_vulkan"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--vulkan-headers", required=True, type=Path)
    args = parser.parse_args()
    liverpool = (RENDER.parent / "amdgpu/liverpool.cpp").read_text()
    liverpool_header = (RENDER.parent / "amdgpu/liverpool.h").read_text()
    buffer_cache = (RENDER.parent / "buffer_cache/buffer_cache.cpp").read_text()
    pipeline = (RENDER / "vk_pipeline_common.cpp").read_text()
    graphics = (RENDER / "vk_graphics_pipeline.cpp").read_text()
    assert "pushDescriptorSetWithTemplate" not in pipeline
    assert "createDescriptorUpdateTemplate" not in graphics
    assert "cmdbuf.pushDescriptorSetKHR" in pipeline
    code = '''
#define VULKAN_HPP_NO_CONSTRUCTORS
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <queue>
#include <semaphore>
#include <thread>
#include <type_traits>
#include <vector>
#include <vulkan/vulkan.hpp>
#include <cassert>
#include <cstdint>
#include "common/unique_function.h"
#include "video_core/amdgpu/pm4_graphics_route.h"
constexpr u64 READBACK_WINDOW_SIZE = 65536;
struct BufferCache {
    bool early_readback{true}, early_binding_guard{true};
    struct SubmittedReadback { VAddr window, arena_base; u64 generation, tick; };
    std::array<SubmittedReadback, 4096> submitted_readbacks{};
    struct Scheduler { u64 tick{19}; u64 CurrentTick() const { return tick; } } scheduler;
    struct Memory { u64 generation{8}; u64 GpuWriteSeq(VAddr, u64) const { return generation; } };
    Memory memory;
    Memory* memory_tracker{&memory};
    u64 SubmittedReadbackTick(VAddr, VAddr, u64) const;
};
bool PrioritizeReadback() { return true; }
''' + function(buffer_cache, "u64 BufferCache::SubmittedReadbackTick") + '''
void TestRegisterUpdate() {
    struct { std::array<u32, 64> reg_array{}; } regs;
    struct Dirty {
        u32 first{}, count{}, writes{};
        void Mark(u32 word, u32 words) { first = word; count = words; ++writes; }
    } state;
    Dirty* dirty = &state;
    std::array<u32, 16> data{};
    const u32* payload = data.data();
''' + function(liverpool, "const auto write_registers =") + ''';
    write_registers(5, 1);
    assert(state.writes == 0);
    data[0] = 21;
    write_registers(31, 2);
    assert(state.writes == 1 && state.first == 31 && state.count == 2);
    assert(regs.reg_array[31] == 21);
    write_registers(31, 2);
    assert(state.writes == 1);
    data[1] = 19;
    write_registers(31, 2);
    assert(state.writes == 2 && regs.reg_array[32] == 19);
    data[0] = 27;
    write_registers(10, 1);
    assert(state.writes == 3 && regs.reg_array[10] == 27);
    write_registers(10, 4);
    assert(state.writes == 4 && regs.reg_array[11] == 19);
    write_registers(10, 4);
    assert(state.writes == 4);
    dirty = nullptr;
    data[0] = 31;
    write_registers(10, 1);
    assert(state.writes == 4 && regs.reg_array[10] == 31);
    dirty = &state;
    data[8] = 32;
    write_registers(0, 9);
    assert(regs.reg_array[8] == 32 && state.writes == 5);
}

namespace BbToggle { constexpr u64 PipelinedTasks = 1; }
namespace BbAndroidPerf { std::atomic<unsigned> pm4_queued_retirements{}; }
namespace Platform {
enum class InterruptId { GpuIdle };
struct IrqC {
    static IrqC* Instance() { static IrqC irq; return &irq; }
    unsigned signals{};
    void Signal(InterruptId) { ++signals; }
};
}
namespace Vulkan {
struct DrawPipe { static constexpr unsigned ReasonCommands = 1; };
struct Rasterizer {
    using Task = void (*)(Rasterizer&, const u8*);
    struct Packet { Task task; std::vector<u8> data; };
    std::queue<Packet> pending;
    unsigned drains{};
    unsigned frame_completions{}, flushes{}, fence_publications{};
    bool queue_work{true};

    void OnSubmit() { ++frame_completions; }
    void Flush() {
        assert(frame_completions == flushes + 1);
        ++flushes;
    }
    void WaitDeferredSignals() { ++fence_publications; }

    bool RunInOrder(Task task, const void* data, u32 size, u64, bool writes_guest_memory) {
        assert(!writes_guest_memory);
        const auto* bytes = static_cast<const u8*>(data);
        if (queue_work) {
            pending.push({task, {bytes, bytes + size}});
            return true;
        }
        DrainDrawPipe(0);
        task(*this, bytes);
        return false;
    }
    void DrainDrawPipe(unsigned) {
        ++drains;
        while (!pending.empty()) {
            const auto& p = pending.front();
            p.task(*this, p.data.data());
            pending.pop();
        }
    }
};
}
struct Liverpool {
    struct HostCommand {
        Common::UniqueFunction<void> callback{};
        bool needs_drain{};
    };
    std::queue<HostCommand> command_queue;
    std::atomic<u32> num_commands{};
    std::atomic<u32> num_submits{};
    bool work_retired{}, submit_done{};
    u64 work_generation{};
    std::mutex submit_mutex;
    std::condition_variable_any submit_cv;
    Vulkan::Rasterizer* rasterizer{};
    void ProcessCommands();
    void EndWork(u64, bool);
    void RetireWork(u64);
    void QueueHostCommand(Common::UniqueFunction<void>, bool);
    void RunOrderedHostCommand(void (*)(Vulkan::Rasterizer&, const u8*), const void*, u32, bool);
    template <bool wait_done = false>
''' + function(liverpool_header, "void SendCommand(auto&& func)") + '''
    template <typename Callback>
''' + function(liverpool_header, "void SendOrderedDrawCommand(Callback callback)") + '''
    template <typename Callback>
''' + function(liverpool_header, "void RecordReadbackInOrder(Callback&& callback)") + '''
    template <typename Callback>
''' + function(liverpool_header, "void QueueOrderedDrawCommand(Callback callback, bool readback)") + '''
};
''' + function(liverpool, "void Liverpool::QueueHostCommand(") + '''
''' + function(liverpool, "void Liverpool::RunOrderedHostCommand(") + '''
''' + function(liverpool, "void Liverpool::ProcessCommands(") + '''
''' + function(liverpool, "void Liverpool::EndWork(").replace("#ifdef __ANDROID__", "#if 1") + '''
''' + function(liverpool, "void Liverpool::RetireWork(") + '''
void TestOrderedCommands() {
    Liverpool engine;
    Vulkan::Rasterizer rasterizer;
    engine.rasterizer = &rasterizer;
    std::vector<int> order;
    engine.SendOrderedDrawCommand([&order, value = 7] { order.push_back(value); });
    engine.ProcessCommands();
    assert(rasterizer.drains == 0 && order.empty() && rasterizer.pending.size() == 1);
    engine.SendOrderedDrawCommand([&order] { order.push_back(11); });
    engine.SendCommand([&order] { order.push_back(17); });
    engine.ProcessCommands();
    assert((order == std::vector<int>{7, 11, 17}) && rasterizer.drains == 1);
    rasterizer.queue_work = false;
    engine.SendOrderedDrawCommand([&order] { order.push_back(19); });
    engine.ProcessCommands();
    assert(order.back() == 19 && rasterizer.drains == 2);
    engine.rasterizer = nullptr;
    engine.SendOrderedDrawCommand([&order] { order.push_back(23); });
    engine.ProcessCommands();
    assert(order.back() == 23 && rasterizer.drains == 2);
}

void TestReadbackBacklog() {
    Liverpool engine;
    Vulkan::Rasterizer rasterizer;
    engine.rasterizer = &rasterizer;
    std::vector<int> order;
    unsigned exclusive_drains = 0;
    constexpr unsigned requests = 128;
    for (unsigned i = 0; i < requests; ++i) {
        engine.SendOrderedDrawCommand([&order] { order.push_back(1); });
        std::atomic<bool> completed{false};
        int result = 0;
        std::jthread guest([&] {
            engine.RecordReadbackInOrder([&] {
                order.push_back(2);
                result = 42;
            });
            assert(result == 42);
            completed = true;
        });
        while (engine.num_commands.load() < 2) {
            std::this_thread::yield();
        }
        engine.ProcessCommands();
        exclusive_drains += rasterizer.drains;
        assert(!completed && order.empty() && rasterizer.pending.size() == 2);
        engine.SendOrderedDrawCommand([&order] { order.push_back(3); });
        engine.ProcessCommands();
        rasterizer.DrainDrawPipe(0);
        guest.join();
        assert(completed && (order == std::vector<int>{1, 2, 3}));
        order.clear();
        rasterizer.drains = 0;
    }
    std::printf("Readback backlog: %u ordered jobs completed; exclusive decoder drains %u to %u\\n",
                requests, requests, exclusive_drains);
}

void TestRaceWindowRetirement() {
    Liverpool engine;
    Vulkan::Rasterizer rasterizer;
    engine.rasterizer = &rasterizer;
    // Counts from the 0.83 five-second window with 240 frames and
    // 451 blocked submit drains. Exercise the same retirement volume.
    constexpr unsigned markers = 451, frames = 240;
    std::vector<int> order;
    const auto initial_irqs = Platform::IrqC::Instance()->signals;
    for (unsigned i = 0; i < markers; ++i) {
        engine.work_retired = false;
        ++engine.work_generation;
        engine.SendOrderedDrawCommand([&order] { order.push_back(1); });
        engine.ProcessCommands();
        engine.EndWork(engine.work_generation, i < frames);
        assert(!engine.work_retired);
    }
    assert(rasterizer.drains == 0 && rasterizer.pending.size() == 2 * markers);
    rasterizer.DrainDrawPipe(0);
    assert(engine.work_retired && order.size() == markers);
    assert(rasterizer.flushes == frames && rasterizer.fence_publications == markers);
    assert(Platform::IrqC::Instance()->signals == initial_irqs + 1);

    engine.work_retired = false;
    engine.EndWork(engine.work_generation, false);
    engine.submit_done = true;
    rasterizer.DrainDrawPipe(0);
    assert(!engine.work_retired);
    engine.submit_done = false;
    engine.num_submits = 1;
    engine.EndWork(engine.work_generation, false);
    rasterizer.DrainDrawPipe(0);
    assert(!engine.work_retired);
    std::puts("Retirement workload: 451 markers queued without decoder drains; 240 frame flushes preserved");
}

using namespace AmdGpu;
constexpr auto route(PM4ItOpcode op) { return GraphicsPacketRoutes[static_cast<u32>(op)]; }
static_assert(route(PM4ItOpcode::SetConfigReg) == GraphicsPacketRoute::RegistersOnly);
static_assert(route(PM4ItOpcode::NumInstances) == GraphicsPacketRoute::RegistersOnly);
static_assert(route(PM4ItOpcode::SetContextReg) == GraphicsPacketRoute::ContextRegisters);
static_assert(route(PM4ItOpcode::SetShReg) == GraphicsPacketRoute::ShaderRegisters);
static_assert(route(PM4ItOpcode::CopyData) == GraphicsPacketRoute::Drain);
static_assert(route(PM4ItOpcode::MemSemaphore) == GraphicsPacketRoute::Drain);
static_assert(route(PM4ItOpcode::DispatchDirect) == GraphicsPacketRoute::Pipelined);
static_assert(route(PM4ItOpcode::WaitRegMem) == GraphicsPacketRoute::Pipelined);
static_assert(route(static_cast<PM4ItOpcode>(0xff)) == GraphicsPacketRoute::Unknown);
static_assert(IsComputeShRegister(0x200, 40));
static_assert(IsComputeShRegister(0x228, 40));
static_assert(!IsComputeShRegister(0x229, 40));

int main() {
    TestRegisterUpdate();
    TestOrderedCommands();
    TestReadbackBacklog();
    TestRaceWindowRetirement();
    BufferCache cache;
    constexpr u64 window = READBACK_WINDOW_SIZE;
    cache.submitted_readbacks[1] = {window, 0, 8, 18};
    assert(cache.SubmittedReadbackTick(window, 0, window) == 18);
    assert(cache.SubmittedReadbackTick(window, 65536, window) == 0);
    assert(cache.SubmittedReadbackTick(window + 1, 0, window) == 0);
    assert(cache.SubmittedReadbackTick(window, 0, window/2) == 0);
    assert(cache.SubmittedReadbackTick(window + 4096 * window, 0, window) == 0);
    cache.scheduler.tick = 18;
    assert(cache.SubmittedReadbackTick(window, 0, window) == 0);
    cache.scheduler.tick = 20;
    cache.memory.generation++;
    assert(cache.SubmittedReadbackTick(window, 0, window) == 0);
}
'''
    with tempfile.TemporaryDirectory(prefix="driveclub-hot-paths-") as directory:
        source = Path(directory) / "test.cpp"
        binary = Path(directory) / "test"
        source.write_text(code)
        subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", "-Wall", "-Wextra",
                        "-Werror", "-Wno-missing-field-initializers", "-I", str(ROOT / "gpu/shadps4"),
                        "-I", str(args.vulkan_headers.resolve()),
                        str(source), "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True)
    print("Android descriptor, PM4 register and ordered callback tests passed, including submitted readback tickets.")


if __name__ == "__main__":
    main()
