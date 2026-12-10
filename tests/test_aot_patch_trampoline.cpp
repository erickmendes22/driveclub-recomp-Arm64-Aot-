// SPDX-License-Identifier: GPL-2.0-or-later
// Execute the actual compiler's output against the same patched bytes as the loader.
#include "../src/guest_cpu.h"
#include "../src/guest_cpu_aot_slots.h"
#include <cstdint>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <sys/mman.h>

extern "C" void* runtime_low_map(size_t, int);

#include "../src/runtime_aot_effects.inc"

static uint32_t SwitchBranch(void* target, GuestRegsEx* regs) {
    regs->rip = reinterpret_cast<uintptr_t>(target);
    return GUEST_HOOK_JUMP;
}

static void SetVector(void* context, uint64_t rip, const uint64_t gpr[GUEST_GPRS],
                      uint64_t xmm[16][2], uint64_t upper[16][2]) {
    if (rip != *static_cast<const uintptr_t*>(context) || gpr[GUEST_RAX] != 40) std::abort();
    xmm[0][0] = 7;
    upper[0][0] = 9;
}

int main(int argc, char** argv) {
    if (argc != 5 || setenv("BB_AOT", argv[1], 1)) return 1;
    unsetenv("BB_AOT_ELF");
    FILE* f = std::fopen(argv[2], "rb");
    if (!f || std::fseek(f,0,SEEK_END)) return 2;
    long length = std::ftell(f);
    if (length <= 0 || std::fseek(f,0,SEEK_SET)) return 3;
    size_t size = static_cast<size_t>(length);
    void* image = runtime_low_map(size, PROT_READ | PROT_WRITE);
    if (!image || std::fread(image,1,size,f)!=size) return 4;
    std::fclose(f);
    auto entry = std::strtoull(argv[3], nullptr, 0);
    if (entry >= size) return 5;
    guest_cpu_init(runtime_low_map);
    uintptr_t base = reinterpret_cast<uintptr_t>(image);
    guest_cpu_code(base,size);
    uint64_t result = guest_cpu_call(base+entry,0,nullptr);
    if (result!=42) { std::fprintf(stderr,"unexpected guest result: %llu\n",static_cast<unsigned long long>(result)); return 6; }
    uintptr_t hook = base + entry + 5;
    if (!guest_cpu_hook_slot_vector(hook, SetVector, &hook)) return 7;
    result = guest_cpu_call(base+entry,0,nullptr);
    if (result!=49) { std::fprintf(stderr,"unexpected vector hook result: %llu\n",static_cast<unsigned long long>(result)); return 8; }
    if (!aot_install_effect_hooks(static_cast<unsigned char*>(image), size, 0) ||
        aot_install_effect_hooks(static_cast<unsigned char*>(image), size, 1)) return 9;
    uintptr_t effect = base + entry + 14;
    if (!guest_cpu_hook_slot(effect, 3, aot_disable_effect, nullptr)) return 10;
    if (guest_cpu_call(base+entry, 0, nullptr) != 0) return 11;
    guest_cpu_hook_slot_clear(effect);
    if (guest_cpu_call(base+entry, 0, nullptr) != 49) return 12;
    auto target = std::strtoull(argv[4], nullptr, 0);
    if (target >= size || !guest_cpu_hook_slot(effect, 3, SwitchBranch,
                                                  reinterpret_cast<void*>(base + target))) return 13;
    if (guest_cpu_call(base+entry, 0, nullptr) != 60) return 14;
    guest_cpu_hook_slot_clear(effect);
    if (guest_cpu_call(base+entry, 0, nullptr) != 49) return 15;
    guest_cpu_thread_end();
    std::puts("PASS: native units ran both patched padding routines and switched effects and branches on the same ARM64 library");
    return 0;
}
