#include "dc_k1_weights.inc"

int dc_lite_k1(WlFsr412Lite *c) {
    return __atomic_load_n(&c->dc_k1, __ATOMIC_ACQUIRE);
}

static int dc_round_s8(int v, int div) {
    int mag = v < 0 ? -v : v;
    int a = mag / div, r = mag % div;
    a += r * 2 > div || (r * 2 == div && (a & 1));
    if (v < 0) a = -a;
    return a < -128 ? -128 : a > 127 ? 127 : a;
}

// Integer reference of 0009.spv on one pixel of padded HTP output.
static void dc_reference(const int8_t *base, int x, int y, int8_t *out, int pitch,
                         const int8_t *observed, unsigned *errors_by_layer) {
    int a[16], b[32];
    for (int j = 0; j < 16; j++) {
        int v = dc_b0[j];
        for (int t = 0; t < 9; t++) {
            const int8_t *p = base + ((y + t/3)*pitch + x + t%3)*16;
            for (int i = 0; i < 16; i++) v += p[i]*dc_w0[(t*16+i)*16+j];
        }
        a[j] = dc_round_s8(v, 256);
        // Feed observed upstream results to isolate each layer's own errors.
        if (observed) {
            errors_by_layer[0] += a[j] != observed[j];
            a[j] = observed[j];
        }
    }
    for (int j = 0; j < 32; j++) {
        int v = dc_b1[j];
        for (int i = 0; i < 16; i++) v += a[i]*dc_w1[i*32+j];
        b[j] = dc_round_s8(v > 0 ? v : 0, 256);
        if (observed) {
            errors_by_layer[1] += b[j] != observed[16+j];
            b[j] = observed[16+j];
        }
    }
    for (int j = 0; j < 16; j++) {
        int v = dc_b2[j] + 32*base[((y+1)*pitch+x+1)*16+j];
        for (int i = 0; i < 32; i++) v += b[i]*dc_w2[i*16+j];
        out[j] = (int8_t)dc_round_s8(v, 64);
        if (observed) errors_by_layer[2] += out[j] != observed[48+j];
    }
}

// Run once in the init worker before either graph is visible to Vulkan.
static int dc_check_k1(const char *mode, wl_fsr4_qnn *orig, wl_fsr4_qnn *candidate,
                       const uint64_t in[2], const uint64_t out[2]) {
    int8_t *a = wl_fsr4_qnn_mapped(orig);
    int8_t *b = candidate ? wl_fsr4_qnn_mapped(candidate) : NULL;
    unsigned compared = 0, errors = 0, peak = 0, nonzero = 0;
    uint32_t seed = 1234567;
    for (int slot = 0; a && b && slot < 2; slot++) {
        int8_t *src = a + in[slot];
        memset(src, 0, WL_FSR4_LITE_IN_BYTES);
        for (int y = 1; y <= 360; y++)
            for (int i = 0; i < 640*16; i++) {
                seed = seed*1664525u + 1013904223u;
                src[(y*642+1)*16+i] = (int)(seed >> (27-slot)) - (16 << slot);
            }
        memcpy(b + in[slot], src, WL_FSR4_LITE_IN_BYTES);
        double ms = 0;
        if (!wl_fsr4_qnn_exec_offsets_zc(orig, slot, in[slot], WL_FSR4_LITE_IN_BYTES,
                out[slot], WL_FSR4_LITE_OUT_BYTES, 0, &ms) ||
            !wl_fsr4_qnn_exec_offsets_zc(candidate, slot, in[slot], WL_FSR4_LITE_IN_BYTES,
                out[slot], WL_FSR4_LITE_OUT_BYTES, 0, &ms)) break;
        for (int n = 0; n < 128; n++) {
            int x = n < 4 ? (n&1)*639 : (n*193+slot*311)%640;
            int y = n < 4 ? (n/2)*359 : (n*137+slot*113)%360;
            int8_t ref[16];
            dc_reference(a + out[slot], x, y, ref, 642, NULL, NULL);
            for (int j = 0; j < 16; j++) {
                int d = ref[j] - b[out[slot]+(y*640+x)*16+j];
                unsigned diff = (unsigned)(d < 0 ? -d : d);
                if (diff > peak) peak = diff;
                errors += diff != 0;
                nonzero += ref[j] != 0;
                compared++;
            }
        }
    }
    int ok = compared == 4096 && nonzero && !errors;
    printf("PERF_K1_CHECK mode=%s compiled=%d compared=%u mismatches=%u max_error=%u selected=%s\n",
           mode, candidate != NULL, compared, errors, peak, ok ? "HTP" : "GPU");
    return ok;
}

static wl_fsr4_qnn *dc_load_k1(WlFsr412Lite *c, const char *mode, int probe,
                               const uint64_t in[2], const uint64_t out[2]) {
    char model[80], cache[80], name[48];
    snprintf(name, sizeof name, "k1_%s%s_v2", mode, probe ? "_probe" : "");
    snprintf(model, sizeof model, "fsr412_lite/%s.wpack", name);
    snprintf(cache, sizeof cache, "cache720/%s.bin", name);
    return wl_fsr4_qnn_init_wpack_layout(c->dir, model, cache, name, c->power_mode,
            probe ? 262144u : WL_FSR4_LITE_AHB_BYTES, in, out);
}

// Only used after rejection, never submitted during a race.
static void dc_probe_k1(WlFsr412Lite *c, const char *mode) {
    const uint64_t in[2] = {0,131072}, out[2] = {65536,196608};
    wl_fsr4_qnn *q = dc_load_k1(c, mode, 1, in, out);
    int8_t *buf = q ? wl_fsr4_qnn_mapped(q) : NULL;
    unsigned err[3] = {0}, pixels = 0;
    if (buf) {
        int8_t padded[34*34*16] = {0};
        uint32_t seed = 1234567;
        for (int y = 0; y < 32; y++) {
            for (int i = 0; i < 512; i++) {
                seed = seed*1664525u + 1013904223u;
                buf[y*512+i] = (int)(seed >> 26) - 32;
            }
            memcpy(padded+((y+1)*34+1)*16, buf+y*512, 512);
        }
        double ms = 0;
        if (wl_fsr4_qnn_exec_offsets_zc(q, 0, 0, 16384, out[0], 65536, 0, &ms)) {
            for (unsigned n = 0; n < 1024; n++) {
                int8_t ref[16];
                dc_reference(padded, n%32, n/32, ref, 34, buf+out[0]+n*64, err);
                pixels++;
            }
        }
    }
    printf("PERF_K1_PROBE mode=%s pixels=%u conv1=%u conv2_relu=%u conv3=%u\n",
           mode, pixels, err[0], err[1], err[2]);
    if (q) wl_fsr4_qnn_free(q);
}

// Only the HTP K2 variant needs the wider layout. Keep all offsets 4 KiB aligned.
enum { DC_HEAD_BYTES = 640*360*32*2,
       DC_HEAD_STRIDE = WL_FSR4_LITE_OUT_OFFSET + DC_HEAD_BYTES };

static wl_fsr4_qnn *dc_try_head(WlFsr412Lite *c, wl_fsr4_qnn *k1, const char *mode,
                                 const uint64_t in[2], const uint64_t out[2]) {
    const uint64_t hi[2] = {0, DC_HEAD_STRIDE};
    const uint64_t ho[2] = {WL_FSR4_LITE_OUT_OFFSET, DC_HEAD_STRIDE + WL_FSR4_LITE_OUT_OFFSET};
    char model[80], cache[80], name[48];
    snprintf(name, sizeof name, "k2_%s_v1", mode);
    snprintf(model, sizeof model, "fsr412_lite/%s.wpack", name);
    snprintf(cache, sizeof cache, "cache720/%s.bin", name);
    wl_fsr4_qnn *q = wl_fsr4_qnn_init_wpack_layout(c->dir, model, cache, name,
            c->power_mode, 2u*DC_HEAD_STRIDE, hi, ho);
    int8_t *a = wl_fsr4_qnn_mapped(k1);
    int8_t *b = q ? wl_fsr4_qnn_mapped(q) : NULL;
    unsigned compared = 0, errors = 0, peak = 0, clipped = 0;
    double ms = 0;
    for (int slot = 0; a && b && slot < 2; slot++) {
        // Reuse the two K1 test inputs and verified outputs before Vulkan binding.
        memcpy(b+hi[slot], a+in[slot], WL_FSR4_LITE_IN_BYTES);
        if (!wl_fsr4_qnn_exec_offsets_zc(q, slot, hi[slot], WL_FSR4_LITE_IN_BYTES,
                                        ho[slot], DC_HEAD_BYTES, 0, &ms)) break;
        for (int n = 0; n < 128; n++) {
            int x = n < 4 ? (n&1)*639 : (n*193+slot*311)%640;
            int y = n < 4 ? (n/2)*359 : (n*137+slot*113)%360;
            const int8_t *src = a+out[slot]+(y*640+x)*16;
            const uint16_t *dst = (const uint16_t *)(b+ho[slot])+(y*640+x)*32;
            for (int j = 0; j < 32; j++) {
                int v = dc_b3[j];
                for (int i = 0; i < 16; i++) v += src[i]*dc_w3[i*32+j];
                if (v < -32768 || v > 32767) clipped++;
                int d = v - ((int)dst[j]-32768);
                unsigned diff = (unsigned)(d < 0 ? -d : d);
                if (diff > peak) peak = diff;
                errors += diff != 0;
                compared++;
            }
        }
    }
    int ok = compared == 8192 && !errors;
    printf("PERF_K2_CHECK mode=%s compiled=%d compared=%u mismatches=%u max_error=%u clipped=%u htp_ms=%.3f selected=%s reason=%s\n",
           mode, q != NULL, compared, errors, peak, clipped, ms, ok ? "HTP" : "GPU",
           q ? "checked" : wl_fsr4_qnn_last_error());
    if (ok) return q;
    if (q) wl_fsr4_qnn_free(q);
    return NULL;
}

int dc_lite_head(WlFsr412Lite *c) {
    return __atomic_load_n(&c->dc_head, __ATOMIC_ACQUIRE);
}
