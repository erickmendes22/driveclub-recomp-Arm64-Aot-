/* Native VMASKMOVPS for the verified Driveclub encodings in
 * driveclub_aot_masked.h: YMM operands and a SIB address with no displacement. */
static void aot_masked_move(const DriveclubMaskedSite *site, const uint64_t gpr[GUEST_GPRS],
                            uint64_t xmm[16][2], uint64_t upper[16][2]) {
    const unsigned inverted = site->code[1] ^ 0xffu;
    const unsigned sib = site->code[5];
    const unsigned base = (sib & 7u) | ((inverted & 0x20u) >> 2);
    const unsigned index = ((sib >> 3) & 7u) | ((inverted & 0x40u) >> 3);
    const unsigned vector = ((site->code[4] >> 3) & 7u) | ((inverted & 0x80u) >> 4);
    const unsigned mask = ((site->code[2] ^ 0xffu) >> 3) & 15u;
    const uint64_t address = gpr[base] + (gpr[index] << (sib >> 6));
    const int store = site->code[3] == 0x2e;
    // Load into temporaries first, including when the mask and destination alias.
    uint32_t loaded[2][4] = {{0}};
    for (unsigned half = 0; half < 2; ++half) {
        uint64_t (*bank)[2] = half == 0 ? xmm : upper;
        const uint8_t *mask_bytes = (const uint8_t *)bank[mask];
        const uint8_t *values = (const uint8_t *)bank[vector];
        for (unsigned lane = 0; lane < 4; ++lane) {
            const unsigned byte = lane * 4;
            if (!(mask_bytes[byte + 3] & 0x80u)) continue;
            void *memory = (void *)(uintptr_t)(address + half * 16 + byte);
            if (store) memcpy(memory, values + byte, 4);
            else memcpy(&loaded[half][lane], memory, 4);
        }
    }
    if (!store) {
        memcpy(xmm[vector], loaded[0], 16);
        memcpy(upper[vector], loaded[1], 16);
    }
}

static void aot_masked_call(void *context, uint64_t rip, const uint64_t gpr[GUEST_GPRS],
                            uint64_t xmm[16][2], uint64_t upper[16][2]) {
    const DriveclubMaskedGroup *group = context;
    const uint64_t owner = rip - (group->padding + 2u);
    uint64_t return_address;
    memcpy(&return_address, (const void *)(uintptr_t)gpr[GUEST_RSP], sizeof(return_address));
    for (unsigned i = 0; i < group->count; ++i) {
        const DriveclubMaskedSite *site = &driveclub_masked_sites[group->first + i];
        if (return_address == owner + site->offset + 5u) {
            aot_masked_move(site, gpr, xmm, upper);
            return;
        }
    }
    fprintf(stderr, "AOT: unexpected VMASKMOVPS return site +%#" PRIx64 "\n", return_address - (uintptr_t)image);
    fail("incorrect masked-memory call target");
}

static void aot_install_masked_moves(void) {
    const uint64_t main_size = module_count ? modules[0].base : runtime_image_size;
    const LinkedModule *fmod = NULL;
    for (uint64_t i = 0; i < module_count; ++i)
        if (!strcmp(modules[i].name, "libfmod.prx")) fmod = &modules[i];
    unsigned installed = 0;
    for (size_t i = 0; i < sizeof(driveclub_masked_groups) / sizeof(*driveclub_masked_groups); ++i) {
        const DriveclubMaskedGroup *group = &driveclub_masked_groups[i];
        const DriveclubMaskedSite *first = &driveclub_masked_sites[group->first];
        if (first->in_fmod && !fmod) continue;
        const uint64_t base = first->in_fmod ? fmod->base : 0;
        const uint64_t size = first->in_fmod ? fmod->size : main_size;
        if (group->padding + group->length > size || first->offset + sizeof(first->code) > size) continue;
        unsigned char *padding = image + base + group->padding;
        uint8_t call[6];
        driveclub_masked_call(call, group, first);
        if (memcmp(image + base + first->offset, call, sizeof(call))) continue;
        for (unsigned j = 1; j < group->count; ++j) {
            const DriveclubMaskedSite *site = first + j;
            driveclub_masked_call(call, group, site);
            if (site->offset + sizeof(call) > size || memcmp(image + base + site->offset, call, sizeof(call)))
                fail("incorrect masked-memory patch");
        }
        if (padding[0] != 0xeb || padding[1] != group->length - 2u || padding[2] != 0xc3 ||
            !guest_cpu_hook_slot_vector((uintptr_t)(padding + 2), aot_masked_call, (void *)group)) {
            fprintf(stderr, "AOT: missing VMASKMOVPS hook at +%#" PRIx64 "\n", base + group->padding + 2u);
            fail("compiled image is missing a required masked-memory hook");
        }
        installed += group->count;
    }
    printf("AOT: installed native handlers for %u VMASKMOVPS instructions\n", installed);
}
