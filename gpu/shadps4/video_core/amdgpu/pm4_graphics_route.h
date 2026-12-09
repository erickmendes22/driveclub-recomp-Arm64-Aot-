// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <array>

#include "common/types.h"
#include "video_core/amdgpu/pm4_opcodes.h"

namespace AmdGpu {

enum class GraphicsPacketRoute : u8 {
    Unknown,
    RegistersOnly,
    ContextRegisters,
    ShaderRegisters,
    Pipelined,
    Drain,
};

// One classification shared by the graphics decoder and stream recovery.
constexpr GraphicsPacketRoute RouteGraphicsPacket(PM4ItOpcode opcode) {
    switch (opcode) {
    case PM4ItOpcode::ContextControl:
    case PM4ItOpcode::ClearState:
    case PM4ItOpcode::SetConfigReg:
    case PM4ItOpcode::SetUconfigReg:
    case PM4ItOpcode::IndexType:
    case PM4ItOpcode::NumInstances:
    case PM4ItOpcode::IndexBase:
    case PM4ItOpcode::IndexBufferSize:
        return GraphicsPacketRoute::RegistersOnly;
    case PM4ItOpcode::SetContextReg:
        return GraphicsPacketRoute::ContextRegisters;
    case PM4ItOpcode::SetShReg:
        return GraphicsPacketRoute::ShaderRegisters;
    case PM4ItOpcode::Nop:
    case PM4ItOpcode::DrawIndex2:
    case PM4ItOpcode::DrawIndexOffset2:
    case PM4ItOpcode::DrawIndexAuto:
    case PM4ItOpcode::DrawIndirect:
    case PM4ItOpcode::DrawIndirectMulti:
    case PM4ItOpcode::DrawIndexIndirect:
    case PM4ItOpcode::DrawIndexIndirectMulti:
    case PM4ItOpcode::DrawIndexIndirectCountMulti:
    case PM4ItOpcode::DispatchDirect:
    case PM4ItOpcode::DispatchIndirect:
    case PM4ItOpcode::SetBase:
    case PM4ItOpcode::EventWrite:
    case PM4ItOpcode::EventWriteEos:
    case PM4ItOpcode::EventWriteEop:
    case PM4ItOpcode::DmaData:
    case PM4ItOpcode::WriteData:
    case PM4ItOpcode::AcquireMem:
    case PM4ItOpcode::Rewind:
    case PM4ItOpcode::WaitRegMem:
    case PM4ItOpcode::IndirectBuffer:
    case PM4ItOpcode::IncrementDeCounter:
    case PM4ItOpcode::WaitOnCeCounter:
    case PM4ItOpcode::PfpSyncMe:
        return GraphicsPacketRoute::Pipelined;
    case PM4ItOpcode::SetPredication:
    case PM4ItOpcode::CopyData:
    case PM4ItOpcode::MemSemaphore:
    case PM4ItOpcode::StrmoutBufferUpdate:
    case PM4ItOpcode::GetLodStats:
    case PM4ItOpcode::CondExec:
        return GraphicsPacketRoute::Drain;
    default:
        return GraphicsPacketRoute::Unknown;
    }
}

inline constexpr auto GraphicsPacketRoutes = [] {
    std::array<GraphicsPacketRoute, 256> routes{};
    for (u32 i = 0; i < routes.size(); ++i) {
        routes[i] = RouteGraphicsPacket(static_cast<PM4ItOpcode>(i));
    }
    return routes;
}();

constexpr bool IsComputeShRegister(u32 offset, u32 program_words) {
    return offset >= 0x200 && offset <= 0x200 + program_words;
}

} // namespace AmdGpu
