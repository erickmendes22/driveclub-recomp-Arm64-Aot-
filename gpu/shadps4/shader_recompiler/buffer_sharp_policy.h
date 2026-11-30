// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
namespace Shader::BufferSharpPolicy {
// shadPS4 #5352 / The Order: s_and_b32 V#.dw1,0xffff clears stride
// and s_lshl_b32 V#.dw2,imm scales num_records. GCN 32-bit shifts mask
// the shift amount to 5 bits; retain the guest's 32-bit wrap semantics.
template <typename Buffer>
constexpr void ClearStrideAndShiftRecords(Buffer& buffer, std::uint32_t amount) {
    buffer.stride = 0;
    buffer.num_records = static_cast<std::uint32_t>(buffer.num_records) << (amount & 31u);
}
} // namespace Shader::BufferSharpPolicy
