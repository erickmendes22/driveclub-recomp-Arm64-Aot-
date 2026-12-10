/* Switch verified Driveclub 1.28 patches without rebuilding translated code. */
struct AotProfile {
    unsigned render_h, output_h, timing, flags;
};
static struct AotProfile android_aot_profile;

static bool aot_read_profile(const char *encoded, struct AotProfile *profile) {
    *profile = (struct AotProfile){0};
    if (!encoded) return true;
    char trailing;
    if (sscanf(encoded, "%u:%u:%u:%u%c", &profile->render_h, &profile->output_h,
               &profile->timing, &profile->flags, &trailing) != 4) return false;
    return (profile->render_h == 540 || profile->render_h == 720 || profile->render_h == 900 ||
            profile->render_h == 1080) && (profile->output_h == 720 || profile->output_h == 1080) &&
           profile->timing <= 3 && profile->flags <= 7;
}

static bool aot_profile_signature(const unsigned char *boot, uint64_t size, uint64_t site,
                                  size_t length, uint64_t expected) {
    if (site > size || length > size - site) return false;
    uint64_t hash = UINT64_C(0xcbf29ce484222325);
    for (size_t i = 0; i < length; ++i)
        hash = (hash ^ boot[site + i]) * UINT64_C(0x100000001b3);
    return hash == expected;
}

static uint32_t aot_output_size(void *context, GuestRegsEx *regs) {
    const struct AotProfile *profile = context;
    regs->gpr[GUEST_R8] = profile->output_h * 16u / 9u;
    regs->gpr[GUEST_R9] = profile->output_h;
    return GUEST_HOOK_CONTINUE;
}

static uint32_t aot_delta_low_byte(void *context, GuestRegsEx *regs) {
    (void)context;
    regs->gpr[GUEST_RAX] = (regs->gpr[GUEST_RAX] & ~UINT64_C(255)) | 1;
    return GUEST_HOOK_CONTINUE;
}

static uint32_t aot_delta_mode(void *context, GuestRegsEx *regs) {
    (void)context;
    regs->gpr[GUEST_RAX] = 1;
    return GUEST_HOOK_CONTINUE;
}

static uint32_t aot_profile_branch(void *target, GuestRegsEx *regs) {
    regs->rip = (uintptr_t)target;
    return GUEST_HOOK_JUMP;
}

static bool aot_profile_slot(unsigned char *boot, uint64_t site, size_t length,
                             GuestHookEx hook, void *context) {
    const uintptr_t address = (uintptr_t)(boot + site);
    return guest_cpu_has_hook_slot(address) && guest_cpu_hook_slot(address, length, hook, context);
}

static bool aot_apply_profile_data(unsigned char *boot, uint64_t size, const struct AotProfile *profile) {
    if (!profile->output_h) return true;
    const uint32_t width = profile->render_h * 16u / 9u, height = profile->render_h;
    static const char cadence_key[] = "fixedFramesPerSecond";
    if (size < 0x1362801 + sizeof(cadence_key) || size < 0x12d0558 ||
        memcmp(boot + 0x1362801, cadence_key, sizeof(cadence_key))) return false;
    memcpy(boot + 0x12d0544, &width, sizeof(width));
    memcpy(boot + 0x12d0554, &height, sizeof(height));
    if (profile->timing == 1) boot[0x1362801] = 'g';
    if (profile->flags & 4) {
        uint32_t limit;
        memcpy(&limit, boot + 0x135c8dc, sizeof(limit));
        if (limit != UINT32_C(0x41a00000)) return false;
        limit = UINT32_C(0x4e6e6b28);
        memcpy(boot + 0x135c8dc, &limit, sizeof(limit));
    }
    return true;
}

static bool aot_install_profile(unsigned char *boot, uint64_t size, struct AotProfile *profile) {
    if (!profile->output_h) return true;
    if (!aot_profile_signature(boot, size, 0x754c19, 15, UINT64_C(0xe9eb1e9d7ae8b2a1)) ||
        !aot_profile_slot(boot, 0x754c25, 3, aot_output_size, profile)) return false;
    if (profile->timing >= 2) {
        if (size <= 0x1551b00 || boot[0x1551b00] != 0x48 ||
            !aot_profile_signature(boot, size, 0xd84725, 11, UINT64_C(0x89c345432b015f45)) ||
            !aot_profile_signature(boot, size, 0xd84800, 13, UINT64_C(0xebd29644c210872a)) ||
            !aot_profile_signature(boot, size, 0x66306e, 14, UINT64_C(0xd64251c9e88908e2)) ||
            !aot_profile_slot(boot, 0xd84728, 3, aot_delta_low_byte, NULL) ||
            !aot_profile_slot(boot, 0xd84805, 8, aot_delta_mode, NULL) ||
            !aot_profile_slot(boot, 0x66306e, 2, aot_profile_branch, boot + 0x1551b00)) return false;
    }
    if (profile->flags & 1) {
        if (!aot_profile_signature(boot, size, 0x6109e7, 15, UINT64_C(0x71ffe3e3895faab3)) ||
            !aot_profile_slot(boot, 0x6109f3, 3, aot_disable_effect, NULL)) return false;
    }
    if (profile->flags & 2) {
        if (size <= 0x1551b40 || boot[0x1551b40] != 0x78 ||
            !aot_profile_signature(boot, size, 0x5bdd65, 51, UINT64_C(0xbf9281c73ba6f74d)) ||
            !aot_profile_slot(boot, 0x5bdd65, 9, aot_profile_branch, boot + 0x1551b40)) return false;
    }
    if (profile->flags & 4) {
        if (!aot_profile_signature(boot, size, 0xce9098, 6, UINT64_C(0x5e4900809bfed6fa)) ||
            !aot_profile_signature(boot, size, 0xce8d96, 2, UINT64_C(0x08cf0707b5708a5c)) ||
            !aot_profile_slot(boot, 0xce9098, 6, aot_profile_branch, boot + 0xce92b2) ||
            !aot_profile_slot(boot, 0xce8d96, 2, aot_profile_branch, boot + 0xce8dd5)) return false;
    }
    printf("AOT: runtime profile render=%u output=%u timing=%u flags=%u\n",
           profile->render_h, profile->output_h, profile->timing, profile->flags);
    return true;
}
