#!/usr/bin/env python3
"""Check the boot image dimensions and the GPU's plan for every FSR preset."""
import os
from pathlib import Path
import subprocess
import tempfile


root = Path(__file__).resolve().parents[1]
probe = (root / "src/probe.c").read_text()
size_code = probe[probe.index("static int upscale_render_size("):probe.index("/* Pop-in:")]
read64 = probe[probe.index("static uint64_t read64(FILE *f)"):probe.index(
    "int32_t runtime_linked_module_handle(")]
fixture = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void fail(const char *message) {
    fputs(message, stderr);
    exit(1);
}

READ64
SIZE_CODE

static void put_u32(unsigned char *image, size_t at, uint32_t value) {
    memcpy(image + at, &value, sizeof(value));
}

int main(void) {
    static const struct {
        uint32_t out_w, out_h, render_w, render_h;
        const char *preset;
    } cases[] = {
        {1280, 720, 856, 480, "quality"},
        {1280, 720, 752, 424, "balanced"},
        {1280, 720, 640, 360, "performance"},
        {1920, 1080, 1280, 720, "quality"},
        {1920, 1080, 1128, 632, "balanced"},
        {1920, 1080, 960, 544, "performance"},
        {1280, 720, 960, 540, "native"},
        {1920, 1080, 960, 540, "native"},
        {1280, 720, 960, 540, "ultra_performance"},
        {1920, 1080, 960, 540, "ultra_performance"},
    };
    const size_t size = 0x12d0558;
    unsigned char *image = calloc(size, 1);
    assert(image);
    image[0x754c19] = image[0x754c1f] = 0x41;
    image[0x754c1a] = 0xb8;
    image[0x754c20] = 0xb9;
    assert(setenv("BB_AA", "fsr3", 1) == 0);
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        put_u32(image, 0x754c1b, cases[i].out_w);
        put_u32(image, 0x754c21, cases[i].out_h);
        put_u32(image, 0x12d0544, 960);
        put_u32(image, 0x12d0554, 540);
        assert(setenv("BB_AA_SCALE", cases[i].preset, 1) == 0);
        assert(planned_render_height(image, size, NULL) == (int32_t)cases[i].render_h);
        apply_upscale_render_size(image, size);
        assert(peek_patched_u32(image, size, NULL, 0x12d0544) == cases[i].render_w);
        assert(peek_patched_u32(image, size, NULL, 0x12d0554) == cases[i].render_h);
        assert(peek_patched_u32(image, size, NULL, 0x754c1b) == cases[i].out_w);
        assert(peek_patched_u32(image, size, NULL, 0x754c21) == cases[i].out_h);
    }
    free(image);
    puts("PASS: six Android FSR scales, native AA and rejection of the retired Ultra preset");
}
"""

with tempfile.TemporaryDirectory() as directory:
    source = Path(directory) / "fsr_sizes.c"
    binary = source.with_suffix("")
    source.write_text(fixture.replace("READ64", read64).replace("SIZE_CODE", size_code))
    subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-D_POSIX_C_SOURCE=200809L",
                    "-D__ANDROID__", "-Wall", "-Wextra", "-Werror", str(source),
                    "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
