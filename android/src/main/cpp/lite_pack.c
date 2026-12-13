// SPDX-License-Identifier: GPL-2.0-or-later
#include <jni.h>
#include <stdio.h>
#include <stdlib.h>
#include <zstd.h>

// Input is a private file verified against the pinned archive SHA-256 by LitePack.
JNIEXPORT jboolean JNICALL Java_org_driveclub_port_LitePack_decompress(
    JNIEnv* env, jclass cls, jstring input, jstring output) {
    const char* from = (*env)->GetStringUTFChars(env, input, NULL);
    if (!from) return JNI_FALSE;
    FILE* in = fopen(from, "rb");
    (*env)->ReleaseStringUTFChars(env, input, from);
    if (!in) return JNI_FALSE;
    const char* to = (*env)->GetStringUTFChars(env, output, NULL);
    FILE* out = to ? fopen(to, "wb") : NULL;
    if (to) (*env)->ReleaseStringUTFChars(env, output, to);
    ZSTD_DStream* stream = ZSTD_createDStream();
    unsigned char* buf = malloc(262144);
    int ok = out && stream && buf && !ZSTD_isError(ZSTD_initDStream(stream));
    size_t left = 1, total = 0;
    while (ok) {
        ZSTD_inBuffer src = {buf, fread(buf, 1, 131072, in), 0};
        if (!src.size) break;
        while (ok && src.pos < src.size) {
            ZSTD_outBuffer dst = {buf + 131072, 131072, 0};
            left = ZSTD_decompressStream(stream, &dst, &src);
            total += dst.pos;
            ok = !ZSTD_isError(left) && total <= (512u << 20) &&
                 fwrite(dst.dst, 1, dst.pos, out) == dst.pos;
        }
    }
    ok = ok && total && left == 0 && !ferror(in);
    if (out && fclose(out)) ok = 0;
    fclose(in);
    free(buf);
    ZSTD_freeDStream(stream);
    return ok ? JNI_TRUE : JNI_FALSE;
}
