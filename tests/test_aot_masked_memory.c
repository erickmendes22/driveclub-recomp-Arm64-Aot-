/* cc -std=c11 -O2 -Wall -Wextra -Werror -I src tests/test_aot_masked_memory.c -o test-aot-masked */
#define _GNU_SOURCE
#include "driveclub_aot_masked.h"
#include "guest_cpu_aot_slots.h"
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

typedef struct { uintptr_t base, size; char name[32]; } LinkedModule;
static LinkedModule modules[1];
static uint64_t module_count, runtime_image_size;
static unsigned char *image;
static unsigned hook_count;
static _Noreturn void fail(const char *message) { fprintf(stderr, "%s\n", message); abort(); }

int guest_cpu_hook_slot(uintptr_t address, size_t size, GuestHookEx hook, void *context) {
    const DriveclubMaskedGroup *group = context;
    assert(size == 1 && hook);
    assert(address == (uintptr_t)image + group->padding + 2);
    ++hook_count;
    return 1;
}

#include "runtime_aot_masked.inc"

static uint32_t lane(const uint8_t *vector, unsigned n) {
    uint32_t v;
    memcpy(&v, vector + 4 * n, 4);
    return v;
}

int main(void) {
    long page = sysconf(_SC_PAGESIZE);
    assert(page > 0);
    uint8_t *pages = mmap(NULL, page * 2, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(pages != MAP_FAILED && !mprotect(pages + page, page, PROT_NONE));
    uint8_t *edge = pages + page - 9;
    const uint32_t initial[] = {0x7fc01234, 0x80000000};
    memcpy(edge, initial, sizeof(initial));

    GuestRegsEx regs = {0};
    regs.rflags = 0x8d5;
    regs.gpr[GUEST_R8] = (uintptr_t)edge - 12;
    regs.gpr[GUEST_RSI] = 3;
    regs.ymm[0][3] = 0x80;
    regs.ymm[0][7] = 0x7f;
    memset(regs.ymm[1], 0xff, 32);
    DriveclubMaskedSite load_r8 = driveclub_masked_sites[16];
    assert(aot_masked_move(&load_r8, &regs) == GUEST_HOOK_CONTINUE);
    assert(lane(regs.ymm[1], 0) == initial[0]);
    for (unsigned i = 1; i < 8; ++i) assert(lane(regs.ymm[1], i) == 0);
    assert(regs.gpr[GUEST_RSI] == 3 && regs.rflags == 0x8d5);

    regs.gpr[GUEST_RSI] = (uintptr_t)edge - 4;
    regs.gpr[GUEST_RAX] = 1;
    memset(regs.ymm[1], 0, 32);
    regs.ymm[1][7] = 0x80;
    const uint32_t value = 0xff800000;
    memcpy(regs.ymm[0] + 4, &value, 4);
    DriveclubMaskedSite store = driveclub_masked_sites[1];
    assert(aot_masked_move(&store, &regs) == GUEST_HOOK_CONTINUE);
    assert(lane(edge, 0) == initial[0] && lane(edge, 1) == value);

    memset(regs.ymm[1], 0, 32);
    regs.gpr[GUEST_RDI] = (uintptr_t)(pages + page) - 4;
    memset(regs.ymm[2], 0xff, 32);
    DriveclubMaskedSite load = driveclub_masked_sites[0];
    assert(aot_masked_move(&load, &regs) == GUEST_HOOK_CONTINUE);
    for (unsigned i = 0; i < 8; ++i) assert(lane(regs.ymm[2], i) == 0);
    assert(!munmap(pages, page * 2));

    runtime_image_size = 0xa90000;
    image = calloc(1, runtime_image_size);
    assert(image);
    const DriveclubMaskedGroup *group = &driveclub_masked_groups[0];
    image[group->padding] = 0xeb;
    image[group->padding + 1] = group->length - 2;
    image[group->padding + 2] = 0xc3;
    for (unsigned i = 0; i < group->count; ++i) {
        const DriveclubMaskedSite *site = &driveclub_masked_sites[group->first + i];
        driveclub_masked_call(image + site->offset, group, site);
        int32_t displacement;
        memcpy(&displacement, image + site->offset + 1, 4);
        assert(site->offset + 5 + displacement == group->padding + 2u);
    }
    aot_install_masked_moves();
    assert(hook_count == 1);
    free(image);
    puts("PASS: VMASKMOVPS inactive lanes, unaligned load/store, fault suppression, index and hook registration");
}
