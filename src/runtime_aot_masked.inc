/* Native VMASKMOVPS for the verified Driveclub encodings in
 * driveclub_aot_masked.h: YMM operands and a SIB address with no displacement. */
static uint32_t aot_masked_move(void *context, GuestRegsEx *regs) {
    const DriveclubMaskedSite *site = context;
    const unsigned inverted = site->code[1] ^ 0xffu;
    const unsigned sib = site->code[5];
    const unsigned base = (sib & 7u) | ((inverted & 0x20u) >> 2);
    const unsigned index = ((sib >> 3) & 7u) | ((inverted & 0x40u) >> 3);
    const unsigned vector = ((site->code[4] >> 3) & 7u) | ((inverted & 0x80u) >> 4);
    const unsigned mask = ((site->code[2] ^ 0xffu) >> 3) & 15u;
    const uint64_t address = regs->gpr[base] + (regs->gpr[index] << (sib >> 6));
    const int store = site->code[3] == 0x2e;
    unsigned char loaded[32] = {0};
    for (unsigned lane = 0; lane < 32; lane += 4) {
        if (!(regs->ymm[mask][lane + 3] & 0x80u)) continue;
        void *memory = (void *)(uintptr_t)(address + lane);
        if (store) memcpy(memory, regs->ymm[vector] + lane, 4);
        else memcpy(loaded + lane, memory, 4);
    }
    if (!store) memcpy(regs->ymm[vector], loaded, sizeof(loaded));
    return GUEST_HOOK_CONTINUE;
}

static uint32_t aot_masked_call(void *context, GuestRegsEx *regs) {
    const DriveclubMaskedGroup *group = context;
    const uint64_t owner = regs->rip - (group->padding + 2u);
    uint64_t return_address;
    memcpy(&return_address, (const void *)(uintptr_t)regs->gpr[GUEST_RSP], sizeof(return_address));
    for (unsigned i = 0; i < group->count; ++i) {
        const DriveclubMaskedSite *site = &driveclub_masked_sites[group->first + i];
        if (return_address == owner + site->offset + 5u) return aot_masked_move((void *)site, regs);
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
            !guest_cpu_hook_slot((uintptr_t)(padding + 2), 1, aot_masked_call, (void *)group)) {
            fprintf(stderr, "AOT: missing VMASKMOVPS hook at +%#" PRIx64 "\n", base + group->padding + 2u);
            fail("compiled image is missing a required masked-memory hook");
        }
        installed += group->count;
    }
    printf("AOT: installed native handlers for %u VMASKMOVPS instructions\n", installed);
}
