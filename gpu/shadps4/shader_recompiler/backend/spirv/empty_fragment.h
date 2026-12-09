// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <array>
#include <cstdint>

namespace Shader::Backend::SPIRV {
// Valid SPIR-V 1.0 fragment entry point. No resources, input or output
// variables, discard, depth export, side effects or sample-rate operations.
inline constexpr std::array<std::uint32_t, 32> EmptyFragment{
    0x07230203, 0x00010000, 0, 5, 0,
    0x00020011, 1,                  // OpCapability Shader
    0x0003000e, 0, 1,              // OpMemoryModel Logical GLSL450
    0x0005000f, 4, 3, 0x6e69616d, 0, // OpEntryPoint Fragment %3 "main"
    0x00030010, 3, 7,              // OpExecutionMode %3 OriginUpperLeft
    0x00020013, 1,                 // %1 = OpTypeVoid
    0x00030021, 2, 1,              // %2 = OpTypeFunction %1
    0x00050036, 1, 3, 0, 2,        // %3 = OpFunction %1 None %2
    0x000200f8, 4,                 // %4 = OpLabel
    0x000100fd,                    // OpReturn
    0x00010038,                    // OpFunctionEnd
};
} // namespace Shader::Backend::SPIRV
