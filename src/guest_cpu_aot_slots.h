// SPDX-License-Identifier: GPL-2.0-or-later
// Native AOT hook slot ABI from Bloodborne-Android b6d4cfb.
#pragma once

#include "guest_cpu.h"

#ifdef __cplusplus
extern "C" {
#endif
#pragma GCC visibility push(default)
typedef struct {
    uint64_t gpr[GUEST_GPRS];
    uint64_t rip;
    uint64_t rflags;
    uint32_t mxcsr, reserved;
    uint8_t ymm[16][32];
} GuestRegsEx;
enum { GUEST_HOOK_CONTINUE = 0, GUEST_HOOK_JUMP = 1, GUEST_HOOK_RETURN = 2 };
typedef uint32_t (*GuestHookEx)(void *context, GuestRegsEx *regs);
int guest_cpu_hook_slot(uintptr_t address, size_t size, GuestHookEx hook, void *context);
/* For instruction helpers that return to the next instruction and never reenter guest code. */
typedef void (*GuestVectorHook)(void *context, uint64_t rip, const uint64_t gpr[GUEST_GPRS],
                               uint64_t xmm[16][2], uint64_t upper[16][2]);
int guest_cpu_hook_slot_vector(uintptr_t address, GuestVectorHook hook, void *context);
/* 1 when guest_cpu_hook_slot / guest_cpu_hook at `address` would use a slot now. */
int guest_cpu_has_hook_slot(uintptr_t address);
/* The hook set by guest_cpu_hook_slot / guest_cpu_hook at `address` is removed (the slot test then runs the instruction as usual). */
void guest_cpu_hook_slot_clear(uintptr_t address);
#pragma GCC visibility pop
#ifdef __cplusplus
}
#endif
