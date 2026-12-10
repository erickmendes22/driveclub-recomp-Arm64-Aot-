// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <boost/container/set.hpp>
#include <boost/container/small_vector.hpp>
#include "common/arch.h"
#include "common/types.h"

namespace Serialization {
struct Archive;
}

namespace Shader {

#ifdef ARCH_X86_64
using PFN_SrtWalker = void PS4_SYSV_ABI (*)(const u32* /*user_data*/, u32* /*flat_dst*/);
inline const void* SrtWalkerCode(PFN_SrtWalker walker) {
    return reinterpret_cast<const void*>(walker);
}
#else
struct SrtProgramData;
void RunSrtWalker(const SrtProgramData* program, const u32* user_data, u32* flat_dst);
const void* SrtProgramCode(const SrtProgramData* program);
struct SrtWalker {
    const SrtProgramData* program{};
    void operator()(const u32* user_data, u32* flat_dst) const {
        RunSrtWalker(program, user_data, flat_dst);
    }
    explicit operator bool() const {
        return program != nullptr;
    }
};
using PFN_SrtWalker = SrtWalker;
inline const void* SrtWalkerCode(PFN_SrtWalker walker) {
    return SrtProgramCode(walker.program);
}
#endif
/// The walker for code from SrtWalkerCode (the shader cache); empty if it is not usable here.
PFN_SrtWalker RegisterWalkerCode(const u8* ptr, size_t size, u32 flat_dwords);

#if defined(__ANDROID__) && defined(ARCH_ARM64)
struct SrtWalkerStats {
    u64 native_calls{};
    u64 interpreted_calls{};
    u64 checks{};
    u64 fallbacks{};
    u64 native_check_ns{};
    u64 interpreter_check_ns{};
};
SrtWalkerStats ReadSrtWalkerStats();
#endif

struct PersistentSrtInfo {
    // Special case when fetch shader uses step rates.
    struct SrtSharpReservation {
        u32 sgpr_base;
        u32 dword_offset;
        u32 num_dwords;
    };

    PFN_SrtWalker walker_func{};
    size_t walker_func_size{};
    u32 flattened_bufsize_dw = 16; // NumUserDataRegs

    void Serialize(Serialization::Archive& ar) const;
    bool Deserialize(Serialization::Archive& ar);
};

} // namespace Shader
