#include <stdbool.h>

/* Runtime equivalents of the five guarded ViewportQuality patches.
 * The original instruction is movzx eax, al. An enabled hook replaces it
 * with the same zero result and defined flags as xor eax, eax in DriveClub.xml. */
struct AotEffect {
    uint64_t site;
    uint64_t signature;
    const char *name;
};

static const struct AotEffect aot_effects[] = {
    {0x610b35, UINT64_C(0x488a38a15fa97647), "SSR"},
    {0x610b88, UINT64_C(0xed412509760c8320), "heat haze"},
    {0x611a1f, UINT64_C(0x2f00e51736a708b2), "additional FXAA"},
    {0x610dcd, UINT64_C(0x474ea26316741136), "lens dust"},
    {0x610e41, UINT64_C(0xc6960b167f455794), "ambient occlusion volumes"},
};

static uint32_t aot_disable_effect(void *context, GuestRegsEx *regs) {
    (void)context;
    regs->gpr[GUEST_RAX] = 0;
    regs->rflags = (regs->rflags & ~UINT64_C(0x8c5)) | UINT64_C(0x44);
    return GUEST_HOOK_CONTINUE;
}

static bool aot_install_effect_hooks(unsigned char *boot, uint64_t size, unsigned mask) {
    for (unsigned i = 0; i < sizeof(aot_effects) / sizeof(aot_effects[0]); ++i) {
        if (!(mask & (1u << i))) continue;
        const struct AotEffect *effect = &aot_effects[i];
        if (size < effect->site + 3) return false;
        unsigned char *site = boot + effect->site;
        uint64_t signature = UINT64_C(0xcbf29ce484222325);
        for (const unsigned char *p = site - 12; p < site + 3; ++p)
            signature = (signature ^ *p) * UINT64_C(0x100000001b3);
        if (signature != effect->signature || !guest_cpu_has_hook_slot((uintptr_t)site) ||
            !guest_cpu_hook_slot((uintptr_t)site, 3, aot_disable_effect, NULL)) {
            fprintf(stderr, "AOT: incompatible effect selector %s at +%#" PRIx64 "\n", effect->name, effect->site);
            return false;
        }
        printf("AOT: disabled %s through the runtime effect selector\n", effect->name);
    }
    return true;
}
